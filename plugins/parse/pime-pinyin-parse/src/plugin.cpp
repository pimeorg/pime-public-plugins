/*
 * pime-pinyin-parse: full-pinyin segmentation with typo correction.
 *
 * State: { buf: text, cur: uint } — the letters typed so far (max 96 bytes)
 * and the caret offset inside them. The caret is moved with left/right and
 * letters/backspace edit at it, so the preedit is an ordinary editable field.
 * Workspace out:
 *   raw        corrected letter stream consumed by translate
 *   input      original letter stream (what the user typed)
 *   syllables  display segmentation of `raw`
 *   marks      correction marks [{type, start, end}] (offsets into `input`)
 *
 * Correction follows the WeaveText rule: a correction is kept only when the
 * plain reading is not fully syllable-segmentable and the corrected reading
 * is. Adjacent swaps, one missing letter and one extra letter are tried;
 * tap-neighbour letters (event.neighbour) are tried first. Abbreviations such
 * as "hbg" have no fully segmentable correction and are left untouched.
 *
 * Workspace in: keymap action, shuangpin syllable/consumed.
 */
#include <pime/plugin_api.h>

#include <pimeplug/cbor.hpp>
#include <pimeplug/commands.hpp>
#include <pimeplug/pinyin.hpp>
#include <pimeplug/text.hpp>

using namespace pimeplug;

/* The wasm toolchain is freestanding, but clang still lowers some aggregate
 * zero-initialisation to a `memset` libcall. Without a local definition that
 * becomes an unresolved `env.memset` import, and WAMR links it to a stub that
 * traps the first time it is called -- which is every three-letter correction
 * (e.g. typing "nih"). Provide the few libc primitives the compiler may emit
 * so the calls resolve inside the module. `optnone` keeps the compiler from
 * turning these loops back into calls to themselves. Native builds link libc,
 * so this is wasm-only. */
#ifdef __wasm__
extern "C" __attribute__((optnone)) void* memset(void* dst, int c,
                                                  unsigned long n) {
    unsigned char* p = static_cast<unsigned char*>(dst);
    for (unsigned long i = 0; i < n; ++i) p[i] = static_cast<unsigned char>(c);
    return dst;
}

extern "C" __attribute__((optnone)) void* memcpy(void* dst, const void* src,
                                                  unsigned long n) {
    unsigned char* d = static_cast<unsigned char*>(dst);
    const unsigned char* s = static_cast<const unsigned char*>(src);
    for (unsigned long i = 0; i < n; ++i) d[i] = s[i];
    return dst;
}

extern "C" __attribute__((optnone)) void* memmove(void* dst, const void* src,
                                                   unsigned long n) {
    unsigned char* d = static_cast<unsigned char*>(dst);
    const unsigned char* s = static_cast<const unsigned char*>(src);
    if (d < s) {
        for (unsigned long i = 0; i < n; ++i) d[i] = s[i];
    } else {
        for (unsigned long i = n; i > 0; --i) d[i - 1] = s[i - 1];
    }
    return dst;
}
#endif

namespace {

constexpr uint32_t kScratchBytes = 16384;
constexpr uint32_t kMaxBuffer = 96;
constexpr uint32_t kMaxSegments = 32;
constexpr uint32_t kMaxMarks = 8;
/* How many equally-ranked corrected readings are handed to translate. Several
 * single-key readings can tie structurally ("wishi" -> "woshi"/"wushi"); only
 * the dictionary can pick between them, so the whole tier is passed along. */
constexpr uint32_t kMaxAlts = 6;
constexpr uint32_t kCorrectLimit = 24;
constexpr uint32_t kMaxSyllable = 6;
constexpr uint32_t kMaxSearchNodes = 6000;

alignas(8) uint8_t g_scratch[kScratchBytes];

bool g_auto_correct = true;
bool g_tap_correct = true;

/* Syllable membership is tested hundreds of times per correction; the shared
 * is_syllable() walks the whole ~400-entry table each time. Build a small
 * open-addressed index from the same list once, so a lookup is a couple of
 * probes instead of thousands of byte compares. */
constexpr uint32_t kSyllableSlots = 1024;
constexpr uint32_t kEmptySlot = 0xffffffffu;
uint32_t g_syllable_slots[kSyllableSlots];
bool g_syllable_index = false;

uint32_t syllable_hash(const char* text, uint32_t len) {
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < len; ++i) {
        h ^= static_cast<uint8_t>(text[i]);
        h *= 16777619u;
    }
    return h;
}

uint32_t syllable_length_at(uint32_t offset) {
    const char* list = syllable_list();
    uint32_t n = 0;
    while (list[offset + n] && list[offset + n] != ' ') ++n;
    return n;
}

void build_syllable_index() {
    for (uint32_t i = 0; i < kSyllableSlots; ++i) g_syllable_slots[i] = kEmptySlot;
    const char* list = syllable_list();
    uint32_t i = 0;
    while (list[i]) {
        while (list[i] == ' ') ++i;
        if (!list[i]) break;
        const uint32_t start = i;
        while (list[i] && list[i] != ' ') ++i;
        uint32_t slot =
            syllable_hash(list + start, i - start) & (kSyllableSlots - 1);
        while (g_syllable_slots[slot] != kEmptySlot)
            slot = (slot + 1) & (kSyllableSlots - 1);
        g_syllable_slots[slot] = start;
    }
    g_syllable_index = true;
}

bool is_syllable_fast(const char* text, uint32_t len) {
    if (len < 1 || len > kMaxSyllable) return false;
    if (!g_syllable_index) build_syllable_index();
    const char* list = syllable_list();
    uint32_t slot = syllable_hash(text, len) & (kSyllableSlots - 1);
    for (;;) {
        const uint32_t offset = g_syllable_slots[slot];
        if (offset == kEmptySlot) return false;
        if (syllable_length_at(offset) == len &&
            Frame::equal(list + offset, len, text, len))
            return true;
        slot = (slot + 1) & (kSyllableSlots - 1);
    }
}

/* QWERTY neighbours: same row left/right plus the keys above/below and the
 * diagonals (WeChat's KeyboardNeighbour set). Only consulted for input that
 * cannot be read as pinyin at all, so a real trailing initial ("shangh" while
 * typing shanghai) is never reinterpreted as a typo. */
const char* keyboard_neighbours(char c) {
    switch (c) {
        case 'q': return "wa";
        case 'w': return "qeas";
        case 'e': return "wrsd";
        case 'r': return "etdf";
        case 't': return "ryfg";
        case 'y': return "tugh";
        case 'u': return "yihj";
        case 'i': return "uojk";
        case 'o': return "ipkl";
        case 'p': return "ol";
        case 'a': return "qwsz";
        case 's': return "awedxz";
        case 'd': return "serfcx";
        case 'f': return "drtgvc";
        case 'g': return "ftyhbv";
        case 'h': return "gyujnb";
        case 'j': return "huikmn";
        case 'k': return "jiolm";
        case 'l': return "kop";
        case 'z': return "asx";
        case 'x': return "zsdc";
        case 'c': return "xdfv";
        case 'v': return "cfgb";
        case 'b': return "vghn";
        case 'n': return "bhjm";
        case 'm': return "njk";
        default: return "";
    }
}

bool are_neighbours(char a, char b) {
    const char* list = keyboard_neighbours(a);
    for (uint32_t i = 0; list[i]; ++i)
        if (list[i] == b) return true;
    return false;
}

bool is_vowel(char c) {
    return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' || c == 'v';
}

struct Segment {
    uint32_t start;
    uint32_t end;
    uint8_t type; /* 0 normal, 1 corrected, 2 incomplete/abbreviation */
};

/* One correction may touch several syllables ("zhnoguo" -> "zhongguo"), so the
 * marks are a list. `type`: 1 swap, 2 delete (extra key), 3 insert (missing
 * letter), 4 replace (a neighbouring key was hit). */
struct EditMark {
    uint8_t type;
    uint32_t start;
    uint32_t end;
};

struct Correction {
    char text[kMaxBuffer];
    uint32_t len = 0;
    uint32_t edits_count = 0;
    EditMark edits[kMaxMarks];
    bool valid = false;
    /* Equally-ranked alternative spellings (including `text` as the first
     * entry when the search produced them). translate scores each with its
     * dictionary instead of trusting the search's arbitrary tie-break. */
    uint8_t alt_count = 0;
    char alts[kMaxAlts][kMaxBuffer];
    uint8_t alt_len[kMaxAlts] = {};
};

uint32_t segment(const char* buffer, uint32_t len, Segment* out,
                 uint32_t max_segments, bool* complete) {
    uint32_t count = 0;
    uint32_t i = 0;
    bool all = true;
    while (i < len && count < max_segments) {
        if (buffer[i] == '\'') {
            ++i;
            continue;
        }
        uint32_t best = 0;
        uint32_t limit = len - i;
        if (limit > 6) limit = 6;
        for (uint32_t n = limit; n >= 1; --n) {
            if (is_syllable(buffer + i, n)) {
                best = n;
                break;
            }
        }
        uint8_t type = 0;
        if (best == 0) {
            const uint32_t rest = len - i;
            best = (rest <= 6 && is_syllable_prefix(buffer + i, rest)) ? rest : 1;
            type = 2;
            all = false;
        }
        out[count].start = i;
        out[count].end = i + best;
        out[count].type = type;
        ++count;
        i += best;
    }
    if (complete) *complete = all && i >= len;
    return count;
}

bool fully_segmented(const char* buffer, uint32_t len) {
    Segment parts[kMaxSegments];
    bool complete = false;
    segment(buffer, len, parts, kMaxSegments, &complete);
    return complete;
}

uint32_t count_letters(const char* buffer, uint32_t len) {
    uint32_t n = 0;
    for (uint32_t i = 0; i < len; ++i)
        if (ascii_alpha(buffer[i])) ++n;
    return n;
}

/* Acceptable = every segment but the last is a complete syllable and the last
 * is a prefix (or the string is fully segmented). "xianr" is acceptable
 * (xian + trailing initial); "zhogn" is not. */
bool acceptable(const char* buffer, uint32_t len) {
    bool reachable[kMaxBuffer + 1] = {};
    reachable[0] = true;
    for (uint32_t i = 0; i <= len; ++i) {
        if (!reachable[i]) continue;
        uint32_t limit = len - i;
        if (limit > 6) limit = 6;
        for (uint32_t n = 1; n <= limit; ++n) {
            if (is_syllable(buffer + i, n)) reachable[i + n] = true;
        }
    }
    if (reachable[len]) return true;
    for (uint32_t i = len; i > 0; --i) {
        if (!reachable[i - 1]) continue;
        const uint32_t rest = len - (i - 1);
        if (rest <= 6 && is_syllable_prefix(buffer + (i - 1), rest)) return true;
    }
    return false;
}

uint32_t common_prefix(const char* a, const char* b, uint32_t len) {
    uint32_t n = 0;
    while (n < len && a[n] == b[n]) ++n;
    return n;
}

/* Preference among equally long common prefixes and equal edit counts:
 * a doubled key (deleted, but not here — that uses rank 0) is the strongest
 * signal, then a swap, a wrong-but-adjacent key (a physical slip), an extra
 * key, and last a skipped/inserted letter. Insertion is the weakest prior: it
 * has no physical evidence and each skipped vowel can invent a different
 * syllable ("wi" -> "wai"/"wei"), so a neighbouring-key substitution that
 * yields a syllable ("wi" -> "wo") should win. The neighbour table is still a
 * prior — the host supplies physical tap evidence separately. */
uint8_t rank_of(uint8_t type) {
    switch (type) {
        case 1: return 1; /* swap */
        case 4: return 2; /* neighbouring key (substitution) */
        case 2: return 3; /* delete (extra key) */
        case 3: return 4; /* insert (missing letter) */
        default: return 4;
    }
}

/* Tap-neighbour only: the host says the finger landed on `alt`. Used even
 * when the plain reading is a valid abbreviation lattice, because there is
 * physical evidence; the neighbouring keys alone are not enough evidence. */
bool neighbour_correction(const char* buffer, uint32_t len, char alt,
                          Correction* out) {
    if (!ascii_alpha(alt)) return false;
    bool found = false;
    uint32_t best_prefix = 0;
    for (uint32_t i = 0; i < len; ++i) {
        if (!ascii_alpha(buffer[i]) || buffer[i] == alt) continue;
        if (i > 0 && buffer[i - 1] == '\'') continue;
        char candidate[kMaxBuffer];
        for (uint32_t k = 0; k < len; ++k) candidate[k] = k == i ? alt : buffer[k];
        if (!fully_segmented(candidate, len)) continue;
        const uint32_t prefix = common_prefix(candidate, buffer, len);
        if (found && prefix <= best_prefix) continue;
        found = true;
        best_prefix = prefix;
        out->len = len;
        for (uint32_t k = 0; k < len; ++k) out->text[k] = candidate[k];
        out->edits_count = 1;
        out->edits[0] = EditMark{4, i, i + 1};
        out->valid = true;
        out->alt_count = 1;
        for (uint32_t k = 0; k < len; ++k) out->alts[0][k] = candidate[k];
        out->alt_len[0] = static_cast<uint8_t>(len);
    }
    return found;
}

/* Bounded search for the best corrected reading.
 *
 * The references settle one question differently from the old ad-hoc loops:
 * a typo budget is spent per syllable, not for the string as a whole
 * (ifly: one edit per syllable; WeChat: roughly one per three letters, capped
 * at three). This search walks whole syllables instead of blind edits, so each
 * step can use at most one edit and the boundary rules come from the syllable
 * that is being built:
 *
 *   - a syllable never starts by deleting or inserting a letter (an unknown
 *     opening letter is an abbreviation, not a typo); the one exception is the
 *     duplicated boundary letter described below;
 *   - a delete/insert needs a correctly typed letter after it, except a
 *     plausibly-hand-slipped trailing extra key;
 *   - an extra key must look like a slip: doubled, or a neighbouring key;
 *   - a missing letter may close a syllable with a vowel ("n"+"hao" -> "ni"),
 *     but never appends n/g (that would invent an/ang fuzzy readings);
 *   - two syllables sharing one typed letter across the boundary
 *     ("zhonguo" -> "zhong"+"guo") may duplicate the previous letter at the
 *     start of the next syllable.
 *
 * Solutions are ranked by edit count, then by how much of the typed prefix
 * they keep, then by edit type. The node cap keeps a long mistyped buffer from
 * spending the plugin's whole sync budget.
 */
class CorrectionSearch {
  public:
    CorrectionSearch(const char* input, uint32_t len, uint32_t budget,
                     char neighbour, Correction* best)
        : input_(input), len_(len), budget_(budget), neighbour_(neighbour),
          best_(best) {}

    void run() { walk(0); }

  private:
    void walk(uint32_t pos);

    void emit(uint32_t pos, const char* syllable, uint32_t syl_len,
              uint8_t type, uint32_t mark_start, uint32_t mark_end,
              uint32_t consumed, uint8_t rank = 255) {
        if (out_len_ + syl_len > kMaxBuffer) return;
        if (type != 0 && edit_count_ >= budget_) return;
        const uint8_t use_rank = rank == 255 ? rank_of(type) : rank;
        for (uint32_t k = 0; k < syl_len; ++k) out_[out_len_ + k] = syllable[k];
        out_len_ += syl_len;
        if (type != 0) {
            edits_[edit_count_] = EditMark{type, mark_start, mark_end};
            ++edit_count_;
            rank_sum_ += use_rank;
        }
        walk(pos + consumed);
        if (type != 0) {
            --edit_count_;
            rank_sum_ -= use_rank;
        }
        out_len_ -= syl_len;
    }

    void record();

    /* Append `s` to the equally-ranked alternative set, skipping duplicates.
     * The set is reset whenever a strictly better reading is found. */
    void push_alt(const char* s, uint32_t n) {
        if (n == 0 || n > kMaxBuffer) return;
        for (uint32_t i = 0; i < best_->alt_count; ++i)
            if (best_->alt_len[i] == n &&
                Frame::equal(best_->alts[i], n, s, n))
                return;
        if (best_->alt_count >= kMaxAlts) return;
        for (uint32_t k = 0; k < n; ++k) best_->alts[best_->alt_count][k] = s[k];
        best_->alt_len[best_->alt_count] = static_cast<uint8_t>(n);
        ++best_->alt_count;
    }

    /* An unedited trailing initial may finish the reading ("xxiex" -> "xiex"
     * = 谢谢). It carries no edit, so it cannot turn a readable abbreviation
     * into a correction on its own. */
    bool trailing_initial(uint32_t pos) const {
        const uint32_t rest = len_ - pos;
        if (rest == 0 || rest > kMaxSyllable) return false;
        for (uint32_t k = 0; k < rest; ++k)
            if (!ascii_alpha(input_[pos + k])) return false;
        return is_syllable_prefix(input_ + pos, rest) &&
               !is_syllable_fast(input_ + pos, rest);
    }

    const char* input_;
    uint32_t len_;
    uint32_t budget_;
    char neighbour_;
    Correction* best_;
    char out_[kMaxBuffer];
    uint32_t out_len_ = 0;
    EditMark edits_[kMaxMarks];
    uint32_t edit_count_ = 0;
    uint32_t rank_sum_ = 0;
    uint32_t nodes_ = 0;
    bool found_ = false;
    uint32_t best_edits_ = 0;
    uint32_t best_prefix_ = 0;
    uint32_t best_rank_ = 0;
    uint32_t best_len_ = 0;
};

void CorrectionSearch::record() {
    if (edit_count_ == 0 || out_len_ == 0) return;
    const uint32_t span = out_len_ < len_ ? out_len_ : len_;
    const uint32_t prefix = common_prefix(out_, input_, span);

    bool better = false;
    bool tie = false;
    if (!found_) {
        better = true;
    } else if (edit_count_ != best_edits_) {
        better = edit_count_ < best_edits_;
    } else if (prefix != best_prefix_) {
        better = prefix > best_prefix_;
    } else if (rank_sum_ != best_rank_) {
        better = rank_sum_ < best_rank_;
    } else if (out_len_ != best_len_) {
        better = out_len_ < best_len_;
    } else {
        tie = true;
    }

    if (better) {
        found_ = true;
        best_edits_ = edit_count_;
        best_prefix_ = prefix;
        best_rank_ = rank_sum_;
        best_len_ = out_len_;
        best_->len = out_len_;
        for (uint32_t k = 0; k < out_len_; ++k) best_->text[k] = out_[k];
        best_->edits_count = edit_count_;
        for (uint32_t k = 0; k < edit_count_; ++k) best_->edits[k] = edits_[k];
        best_->valid = true;
        best_->alt_count = 0;
        push_alt(out_, out_len_);
    } else if (tie) {
        push_alt(out_, out_len_);
    }
}

void CorrectionSearch::walk(uint32_t pos) {
    if (++nodes_ > kMaxSearchNodes) return;

    /* Once a solution is known, a branch that would add another edit can no
     * longer beat it; exact syllables can still improve the kept prefix. */
    const uint32_t limit = found_ ? best_edits_ : budget_;

    if (pos < len_ && input_[pos] == '\'') {
        walk(pos + 1);
        return;
    }
    if (pos >= len_ || !ascii_alpha(input_[pos])) {
        if (pos >= len_ && edit_count_ > 0 && out_len_ > 0) record();
        return;
    }

    if (pos > 0 && out_len_ > 0 && edit_count_ > 0 && trailing_initial(pos)) {
        const uint32_t rest = len_ - pos;
        for (uint32_t k = 0; k < rest; ++k)
            out_[out_len_ + k] = input_[pos + k];
        out_len_ += rest;
        record();
        out_len_ -= rest;
    }

    uint32_t avail = 1;
    while (pos + avail < len_ && avail < kMaxSyllable + 1 &&
           ascii_alpha(input_[pos + avail]))
        ++avail;

    /* A syllable typed exactly right. */
    for (uint32_t c = 1; c <= avail && c <= kMaxSyllable; ++c)
        if (is_syllable_fast(input_ + pos, c))
            emit(pos, input_ + pos, c, 0, 0, 0, c);

    if (edit_count_ >= limit) return;

    /* Replace one letter with a keyboard neighbour (or the host-supplied
     * tap neighbour). Only syllables of two letters or more are targets: a
     * one-letter change is too easy to produce by accident. */
    for (uint32_t c = 2; c <= avail && c <= kMaxSyllable; ++c) {
        for (uint32_t p = 0; p < c; ++p) {
            const char original = input_[pos + p];
            char candidate[kMaxSyllable];
            for (uint32_t k = 0; k < c; ++k) candidate[k] = input_[pos + k];
            const char* list = keyboard_neighbours(original);
            for (uint32_t k = 0; list[k]; ++k) {
                if (list[k] == original) continue;
                candidate[p] = list[k];
                if (is_syllable_fast(candidate, c))
                    emit(pos, candidate, c, 4, pos + p, pos + p + 1, c);
            }
            if (neighbour_ && neighbour_ != original) {
                candidate[p] = neighbour_;
                if (is_syllable_fast(candidate, c))
                    emit(pos, candidate, c, 4, pos + p, pos + p + 1, c);
            }
        }
    }

    /* Two adjacent letters typed in the wrong order. */
    for (uint32_t c = 2; c <= avail && c <= kMaxSyllable; ++c) {
        for (uint32_t p = 0; p + 1 < c; ++p) {
            if (input_[pos + p] == input_[pos + p + 1]) continue;
            char candidate[kMaxSyllable];
            for (uint32_t k = 0; k < c; ++k) candidate[k] = input_[pos + k];
            const char t = candidate[p];
            candidate[p] = candidate[p + 1];
            candidate[p + 1] = t;
            if (is_syllable_fast(candidate, c))
                emit(pos, candidate, c, 1, pos + p, pos + p + 2, c);
        }
    }

    /* One extra key. It must look like a slip (doubled, or next to a
     * neighbouring key) and, unless it is the trailing key, the letters after
     * it must still line up with the corrected syllable. */
    for (uint32_t c = 3; c <= avail && c <= kMaxSyllable + 1; ++c) {
        for (uint32_t p = 0; p < c; ++p) {
            const char extra = input_[pos + p];
            bool plausible = false;
            if (p == 0) {
                plausible = c > 1 && input_[pos + 1] == extra;
            } else {
                plausible = input_[pos + p - 1] == extra ||
                            are_neighbours(input_[pos + p - 1], extra);
                if (!plausible && p + 1 < c)
                    plausible = input_[pos + p + 1] == extra ||
                                are_neighbours(input_[pos + p + 1], extra);
            }
            if (!plausible) continue;
            char candidate[kMaxSyllable];
            uint32_t n = 0;
            for (uint32_t k = 0; k < c; ++k) {
                if (k == p) continue;
                candidate[n++] = input_[pos + k];
            }
            if (!is_syllable_fast(candidate, n)) continue;
            if (p + 1 < c) {
                bool matched = false;
                for (uint32_t k = p + 1; k < c; ++k)
                    if (input_[pos + k] == candidate[k - 1]) {
                        matched = true;
                        break;
                    }
                if (!matched) continue;
            }
            const bool doubled = (p > 0 && input_[pos + p - 1] == extra) ||
                                 (p + 1 < c && input_[pos + p + 1] == extra);
            emit(pos, candidate, n, 2, pos + p, pos + p + 1, c,
                 doubled ? 0 : 255);
        }
    }

    /* One missing letter. Never before the first letter of a syllable, except
     * the boundary case where the previous letter was typed once for both
     * syllables ("zhonguo" -> "zhong"+"guo"). A missing vowel may close a
     * syllable ("nhao" -> "nihao"); a missing n/g at the end would only fake
     * an/ang fuzzy readings and is not tried. */
    static const char kInsertable[] = {'a', 'e', 'i', 'o', 'u', 'v', 'n', 'g'};
    for (uint32_t c = 1; c <= avail && c + 1 <= kMaxSyllable; ++c) {
        for (uint32_t p = 0; p <= c; ++p) {
            for (uint32_t k = 0; k < sizeof(kInsertable); ++k) {
                const char missing = kInsertable[k];
                if (p == 0) {
                    if (pos == 0 || !ascii_alpha(input_[pos - 1]) ||
                        input_[pos - 1] != missing)
                        continue;
                }
                if (p == c && !is_vowel(missing)) continue;
                char candidate[kMaxSyllable];
                uint32_t n = 0;
                for (uint32_t j = 0; j < c; ++j) {
                    if (j == p) candidate[n++] = missing;
                    candidate[n++] = input_[pos + j];
                }
                if (p == c) candidate[n++] = missing;
                if (!is_syllable_fast(candidate, n)) continue;
                /* The boundary duplicate must actually line up: "guo" needs
                 * "g"+"uo", not an arbitrary insertion. */
                if (p == 0 && (c == 0 || candidate[1] != input_[pos])) continue;
                /* The shared-letter boundary case is a strong, specific
                 * signal ("zhonguo" -> "zhong"+"guo"), so it outranks a
                 * generic swap that merely happens to produce another
                 * syllable ("zhongou", 中欧). */
                emit(pos, candidate, n, 3, pos + p, pos + p, c,
                     p == 0 ? 0 : 255);
            }
        }
    }
}

bool correct(const char* buffer, uint32_t len, const char* neighbour,
             uint32_t neighbour_len, Correction* out) {
    if (!g_auto_correct) return false;
    if (len < 3 || len > kCorrectLimit) return false;
    if (count_letters(buffer, len) < 3) return false;
    if (fully_segmented(buffer, len)) return false;

    const char alt = (neighbour && neighbour_len == 1)
                         ? lower_ascii(neighbour[0])
                         : 0;

    /* A physical tap next to the intended key is evidence on its own; use it
     * even when the typed string is a readable abbreviation lattice. */
    if (g_tap_correct && alt && neighbour_correction(buffer, len, alt, out))
        return true;

    /* Vowel-less strings are pure abbreviations ("zsh", "hbg", "dhrs"), not
     * typos. A trailing initial can also make an already-readable string
     * "acceptable" without being complete; both stay untouched. */
    bool has_vowel = false;
    for (uint32_t i = 0; i < len; ++i)
        if (is_vowel(lower_ascii(buffer[i]))) has_vowel = true;
    if (!has_vowel || acceptable(buffer, len)) return false;

    uint32_t letters = count_letters(buffer, len);
    uint32_t budget = letters / 3;
    if (budget < 1) budget = 1;
    if (budget > 3) budget = 3;
    CorrectionSearch search(buffer, len, budget, g_tap_correct ? alt : 0, out);
    search.run();
    return out->valid;
}

uint32_t load_buffer(const Frame& frame, char* buffer) {
    MapView state = MapView::of(frame.root.get("state"));
    const char* text = nullptr;
    uint32_t len = 0;
    if (!state.valid || !state.text("buf", &text, &len)) return 0;
    if (len > kMaxBuffer) len = kMaxBuffer;
    for (uint32_t i = 0; i < len; ++i) buffer[i] = text[i];
    return len;
}

/* Caret offset carried between keys. A session without one (first key, or an
 * older state) puts it at the end, which keeps the append-only behaviour. */
uint32_t load_cursor(const Frame& frame, uint32_t len) {
    MapView state = MapView::of(frame.root.get("state"));
    uint64_t value = 0;
    if (state.valid && state.uint("cur", &value) && value <= len)
        return static_cast<uint32_t>(value);
    return len;
}

bool append(char* buffer, uint32_t* len, uint32_t* cursor, const char* text,
            uint32_t text_len) {
    bool changed = false;
    for (uint32_t i = 0; i < text_len && *len < kMaxBuffer; ++i) {
        char c = text[i];
        const char lc = lower_ascii(c);
        /* An apostrophe separates syllables inside an active pinyin buffer
         * ("xi'an"); a leading "'" when idle is a quotation mark, not pinyin. */
        const bool letter = (lc >= 'a' && lc <= 'z') || (*len > 0 && c == '\'');
        /* v-mode: after a leading `v` the composition is a number or an
         * arithmetic expression, so digits and operators belong to it. The
         * special-candidate translator consumes the buffer verbatim. */
        const bool v_body = *len > 0 && lower_ascii(buffer[0]) == 'v' &&
                            ((lc >= '0' && lc <= '9') ||
                             (c == '+' || c == '-' || c == '*' || c == '/' ||
                              c == '(' || c == ')' || c == '%' || c == '^' ||
                              c == '.' || c == '='));
        if (letter || v_body) {
            /* Insert at the caret, shifting the tail right, so typing in the
             * middle of the preedit edits where the caret blinks. */
            uint32_t at = *cursor <= *len ? *cursor : *len;
            for (uint32_t j = *len; j > at; --j) buffer[j] = buffer[j - 1];
            buffer[at] = c;
            ++(*len);
            *cursor = at + 1;
            changed = true;
        }
    }
    return changed;
}

/* Deletes the byte before the caret (backspace) or at it (delete). */
bool erase_at(char* buffer, uint32_t* len, uint32_t* cursor, bool before) {
    const uint32_t at = before ? (*cursor == 0 ? 0 : *cursor - 1) : *cursor;
    if (*cursor == 0 && before) return false;
    if (at >= *len) return false;
    for (uint32_t j = at; j + 1 < *len; ++j) buffer[j] = buffer[j + 1];
    --(*len);
    if (*cursor > at) --(*cursor);
    return true;
}

bool text_is(const char* text, uint32_t len, const char* expected) {
    return text && len == cstr_len(expected) &&
           Frame::equal(text, len, expected, len);
}

bool text_ieq(const char* text, uint32_t len, const char* expected) {
    if (!text || len != cstr_len(expected)) return false;
    for (uint32_t i = 0; i < len; ++i) {
        if (lower_ascii(text[i]) != expected[i]) return false;
    }
    return true;
}

void mark_type_name(uint8_t type, const char** name) {
    switch (type) {
        case 1: *name = "swap"; break;
        case 2: *name = "delete"; break;
        case 3: *name = "insert"; break;
        case 4: *name = "replace"; break;
        default: *name = "none"; break;
    }
}


constexpr uint32_t kMaxUrl = 1024;

/* URL mode: the address lives in the candidate strip, not the document. The
 * engine sets PIME_KEY_LITERAL on keys while this state is active, so the
 * punctuation plugin leaves them alone; this plugin owns the whole address
 * (start with "." or "scheme:", edit with Backspace, commit on Space/Enter). */
bool load_url(const Frame& frame, char* url, uint32_t* url_len, bool* active) {
    *url_len = 0;
    *active = false;
    MapView state = MapView::of(frame.root.get("state"));
    if (!state.valid) return false;
    bool flag = false;
    if (!state.boolean("uact", &flag) || !flag) return false;
    const char* text = nullptr;
    uint32_t n = 0;
    if (state.text("url", &text, &n) && text && n) {
        if (n > kMaxUrl) n = kMaxUrl;
        for (uint32_t i = 0; i < n; ++i) url[i] = text[i];
        *url_len = n;
    }
    *active = true;
    return true;
}

void pop_utf8(char* url, uint32_t* len) {
    if (*len == 0) return;
    uint32_t i = *len - 1;
    while (i > 0 && (static_cast<unsigned char>(url[i]) & 0xC0) == 0x80) --i;
    *len = i;
}

bool is_scheme_buffer(const char* buffer, uint32_t len) {
    return text_ieq(buffer, len, "http") || text_ieq(buffer, len, "https") ||
           text_ieq(buffer, len, "ftp") || text_ieq(buffer, len, "ftps") ||
           text_ieq(buffer, len, "file") || text_ieq(buffer, len, "mailto") ||
           text_ieq(buffer, len, "ws") || text_ieq(buffer, len, "wss");
}

bool is_url_dot_prefix(const char* buffer, uint32_t len) {
    return text_ieq(buffer, len, "www") || text_ieq(buffer, len, "ftp") ||
           text_ieq(buffer, len, "bbs") ||
           text_ieq(buffer, len, "localhost");
}

bool url_terminator(const char* action, uint32_t len) {
    return text_is(action, len, "enter") || text_is(action, len, "space") ||
           text_is(action, len, "tab") || text_is(action, len, "left") ||
           text_is(action, len, "right") || text_is(action, len, "up") ||
           text_is(action, len, "down") || text_is(action, len, "home") ||
           text_is(action, len, "end") || text_is(action, len, "pageup") ||
           text_is(action, len, "pagedown") || text_is(action, len, "delete");
}

pime_status respond_url(uint8_t* out, uint32_t cap, uint32_t* out_len,
                        const char* url, uint32_t len, bool active,
                        bool handled, bool commit, bool strip,
                        bool clear_composition) {
    const uint32_t cmd_count =
        (commit ? 1u : 0u) + (strip ? 1u : 0u) +
        (clear_composition ? 1u : 0u);
    Writer w(out, cap);
    w.map(4);
    w.key("state");
    w.map(4);
    w.key("buf");
    w.text("", 0);
    w.key("cur");
    w.u64(0);
    w.key("uact");
    w.boolean(active);
    w.key("url");
    w.text(url, active ? len : 0);
    w.key("workspace");
    w.map(0);
    w.key("handled");
    w.boolean(handled);
    w.key("commands");
    w.array(cmd_count);
    if (commit) cmd_commit(w, url, len);
    if (strip) cmd_strip(w, active ? url : "", active ? len : 0);
    if (clear_composition) cmd_set_composition(w, "", 0, 0);
    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

pime_status process_url(const Frame& frame, uint8_t* out, uint32_t cap,
                        uint32_t* out_len, char* url, uint32_t len) {
    const char* type = nullptr;
    uint32_t type_len = 0;
    const bool has_type = frame.event.text("type", &type, &type_len);
    if (has_type && text_is(type, type_len, "reset")) {
        return respond_url(out, cap, out_len, url, 0, false, true, false, true,
                           true);
    }
    if (has_type && text_is(type, type_len, "focus")) {
        bool focused = true;
        frame.event.boolean("focused", &focused);
        if (!focused) {
            /* Losing focus commits the address, matching a preedit commit. */
            return respond_url(out, cap, out_len, url, len, false, false, true,
                               true, false);
        }
        return respond_url(out, cap, out_len, url, len, true, false, false,
                           false, false);
    }
    const bool is_key = has_type && text_is(type, type_len, "key");
    const bool is_text = has_type && text_is(type, type_len, "text");
    if (!is_key && !is_text)
        return respond_url(out, cap, out_len, url, len, true, false, false,
                           false, false);

    const char* action = nullptr;
    uint32_t action_len = 0;
    span_text(frame.workspace_value("plugin/pime-keymap-default/action"),
              &action, &action_len);
    if (text_is(action, action_len, "escape")) {
        return respond_url(out, cap, out_len, url, 0, false, true, false, true,
                           false);
    }
    if (text_is(action, action_len, "backspace")) {
        pop_utf8(url, &len);
        return respond_url(out, cap, out_len, url, len, len > 0, true, false,
                           true, false);
    }
    const char* text = nullptr;
    uint32_t text_len = 0;
    /* Printable non-space text ('.', '-', '=', ...) belongs to the URL even
     * when keymap maps its keycode to a paging/delete action (e.g. '-'/'=' ->
     * pageup/pagedown, or '.' scalar 46 colliding with VK_DELETE). */
    if (frame.event.text("text", &text, &text_len) && text_len > 0 &&
        static_cast<unsigned char>(text[0]) > 0x20 &&
        static_cast<unsigned char>(text[0]) != 0x7F) {
        for (uint32_t i = 0; i < text_len && len < kMaxUrl; ++i)
            url[len++] = text[i];
        return respond_url(out, cap, out_len, url, len, true, true, false, true,
                           false);
    }
    if (url_terminator(action, action_len)) {
        /* Commit the address, then let the key itself reach the app. */
        return respond_url(out, cap, out_len, url, len, false, false, true,
                           true, false);
    }
    /* A key that is not part of the address: keep the strip and pass it on. */
    return respond_url(out, cap, out_len, url, len, true, false, false, false,
                       false);
}
pime_status respond(uint8_t* out, uint32_t cap, uint32_t* out_len,
                    const char* buffer, uint32_t len, uint32_t cursor,
                    const char* original, uint32_t original_len,
                    const Correction* correction, bool handled,
                    bool commit_phase) {
    Segment segments[kMaxSegments];
    bool complete = false;
    char lower_buf[kMaxBuffer];
    for (uint32_t i = 0; i < len; ++i) lower_buf[i] = lower_ascii(buffer[i]);
    uint32_t segment_count =
        segment(lower_buf, len, segments, kMaxSegments, &complete);
    /* v-mode (v123, v1+2) is not pinyin: show one plain segment instead of
     * pretending every digit is an incomplete syllable. */
    bool plain = true;
    for (uint32_t i = 0; i < len; ++i) {
        if (!ascii_alpha(buffer[i]) && buffer[i] != '\'') {
            plain = false;
            break;
        }
    }
    if (!plain) {
        segment_count = len > 0 ? 1 : 0;
        segments[0].start = 0;
        segments[0].end = len;
        segments[0].type = 0;
    }

    Writer w(out, cap);
    w.map(4);
    w.key("state");
    w.map(2);
    w.key("buf");
    /* State keeps exactly what was typed, not the corrected spelling, so the
     * next key is appended to the original and backspace stays predictable.
     * On a commit the composition is gone; workspace still carries the raw
     * text so translate and format can resolve the selection. */
    w.text(original, commit_phase ? 0 : original_len);
    w.key("cur");
    w.u64(commit_phase ? 0 : cursor);

    w.key("workspace");
    w.map(8);
    w.key("raw");
    w.text(buffer, len);
    w.key("input");
    w.text(original, original_len);
    /* The corrected spelling is offered to translate, never substituted into
     * the preedit: deleting letters under the user's eyes is surprising, and
     * the literal reading (xxie -> 谢谢) is often the intended one. */
    w.key("corrected");
    if (correction && correction->valid)
        w.text(correction->text, correction->len);
    else
        w.text("", 0);
    /* Every equally-ranked reading, for translate to score against its
     * dictionary ("wishi" ties "woshi"/"wushi"). `corrected` stays the search's
     * own pick so older consumers keep working. */
    w.key("corrections");
    if (correction && correction->valid && correction->alt_count > 0) {
        w.array(correction->alt_count);
        for (uint32_t i = 0; i < correction->alt_count; ++i)
            w.text(correction->alts[i], correction->alt_len[i]);
    } else {
        w.array(0);
    }
    w.key("syllables");
    w.array(len > 0 ? segment_count : 0);
    for (uint32_t i = 0; i < segment_count && len > 0; ++i)
        w.text(buffer + segments[i].start, segments[i].end - segments[i].start);
    w.key("marks");
    if (correction && correction->valid) {
        const uint32_t count = correction->edits_count < kMaxMarks
                                   ? correction->edits_count
                                   : kMaxMarks;
        w.array(count);
        for (uint32_t i = 0; i < count; ++i) {
            w.map(3);
            w.key("type");
            const char* name = nullptr;
            mark_type_name(correction->edits[i].type, &name);
            w.text(name);
            w.key("start");
            w.u64(correction->edits[i].start);
            w.key("end");
            w.u64(correction->edits[i].end);
        }
    } else {
        w.array(0);
    }
    /* True only when the raw letters split into complete syllables. Mixed
     * input uses this to tell "goo"/"hel" (English-looking) from "ni"/"nihao"
     * (real pinyin); v-mode digits and abbreviations are not pinyin either. */
    w.key("complete");
    w.boolean(plain && complete);

    /* The classic abbreviation: one complete syllable plus the next
     * syllable's initial (`benj`, `key`, `zhongg`). Longer inputs have
     * already spelled another complete syllable (`linux` = li+nu+x), so
     * they are not abbreviations. Mixed input keeps Chinese ahead of English
     * for this shape. */
    const bool abbreviation = plain && !complete && segment_count == 2 &&
                              segments[0].type == 0;
    w.key("abbreviation");
    w.boolean(abbreviation);

    w.key("handled");
    w.boolean(handled);

    w.key("commands");
    if (commit_phase) {
        w.array(0);
    } else if (len > 0) {
        w.array(1);
        w.map(4);
        w.key("type");
        w.text("set_composition");
        w.key("text");
        w.text(buffer, len);
        w.key("cursor");
        w.u64(cursor);
        w.key("segments");
        w.array(segment_count);
        for (uint32_t i = 0; i < segment_count; ++i) {
            w.map(3);
            w.key("start");
            w.u64(segments[i].start);
            w.key("end");
            w.u64(segments[i].end);
            w.key("type");
            w.u64(segments[i].type);
        }
    } else if (handled) {
        /* The composition is gone: finish it in the editor and drop the bar. */
        w.array(2);
        cmd_set_composition(w, "", 0, 0);
        cmd_hide_candidates(w);
    } else {
        w.array(0);
    }

    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

}  // namespace

extern "C" {

PIME_EXPORT pime_status pime_init(const uint8_t* config, uint32_t len) {
    build_syllable_index();
    g_auto_correct = true;
    g_tap_correct = true;
    if (!config || !len) return PIME_OK;
    MapView root = MapView::of(Span{config, config + len});
    MapView settings = MapView::of(root.get("settings"));
    if (!settings.valid) return PIME_OK;
    bool value = true;
    if (settings.boolean("auto_correct", &value)) g_auto_correct = value;
    if (settings.boolean("tap_correct", &value)) g_tap_correct = value;
    return PIME_OK;
}

PIME_EXPORT pime_status pime_process(const uint8_t* in, uint32_t in_len,
                                     uint8_t* out, uint32_t cap,
                                     uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;

    char url[kMaxUrl];
    uint32_t url_len = 0;
    bool url_active = false;
    if (load_url(frame, url, &url_len, &url_active))
        return process_url(frame, out, cap, out_len, url, url_len);

    char buffer[kMaxBuffer];
    uint32_t len = load_buffer(frame, buffer);
    uint32_t cursor = load_cursor(frame, len);
    bool handled = false;

    const char* type = nullptr;
    uint32_t type_len = 0;
    const bool has_type = frame.event.text("type", &type, &type_len);
    const bool is_key = has_type && text_is(type, type_len, "key");
    const bool is_text = has_type && text_is(type, type_len, "text");
    const bool is_candidate =
        has_type && text_is(type, type_len, "candidate");

    /* `reset` cancels the composition: drop the buffer and tell the host to
     * finish the preedit and close the candidate bar. */
    if (has_type && text_is(type, type_len, "reset"))
        return respond(out, cap, out_len, buffer, 0, 0, buffer, 0, nullptr,
                       true, false);

    const char* action = nullptr;
    uint32_t action_len = 0;
    span_text(frame.workspace_value("plugin/pime-keymap-default/action"),
              &action, &action_len);

    bool shuangpin_consumed = false;
    span_bool(frame.workspace_value("plugin/pime-shuangpin-standard/consumed"),
              &shuangpin_consumed);

    bool commit_phase = false;
    if (is_candidate) {
        commit_phase = true;
    } else if (is_key || is_text) {
        /* Explicit URL prefixes ("www.", "ftp.", ...) or scheme names followed
         * by ":" enter the URL strip; ordinary pinyin + "." precommits "。". */
        if (len > 0 && buffer[0] != 'v' && buffer[0] != 'V') {
            const char* typed = nullptr;
            uint32_t typed_len = 0;
            if (frame.event.text("text", &typed, &typed_len) &&
                typed_len == 1) {
                const char first = typed[0];
                if ((first == '.' && is_url_dot_prefix(buffer, len)) ||
                    (first == ':' && is_scheme_buffer(buffer, len))) {
                    uint32_t out_len_url = 0;
                    for (uint32_t i = 0; i < len && out_len_url < kMaxUrl; ++i)
                        url[out_len_url++] = buffer[i];
                    if (out_len_url < kMaxUrl) url[out_len_url++] = first;
                    return respond_url(out, cap, out_len, url, out_len_url,
                                       true, true, false, true, true);
                }
            }
        }
        if (text_is(action, action_len, "backspace")) {
            if (erase_at(buffer, &len, &cursor, true)) handled = true;
        } else if (text_is(action, action_len, "delete")) {
            if (len > 0) {
                erase_at(buffer, &len, &cursor, false);
                handled = true;
            }
        } else if (text_is(action, action_len, "left")) {
            if (len > 0) {
                if (cursor > 0) --cursor;
                handled = true;
            }
        } else if (text_is(action, action_len, "right")) {
            if (len > 0) {
                if (cursor < len) ++cursor;
                handled = true;
            }
        } else if (text_is(action, action_len, "home")) {
            if (len > 0) {
                cursor = 0;
                handled = true;
            }
        } else if (text_is(action, action_len, "end")) {
            if (len > 0) {
                cursor = len;
                handled = true;
            }
        } else if (text_is(action, action_len, "escape")) {
            len = 0;
            cursor = 0;
            handled = true;
        } else if (text_is(action, action_len, "space") ||
                   text_is(action, action_len, "enter")) {
            commit_phase = true;
        } else if (shuangpin_consumed) {
            handled = true;
            const char* syllable = nullptr;
            uint32_t syllable_len = 0;
            if (span_text(
                    frame.workspace_value("plugin/pime-shuangpin-standard/syllable"),
                    &syllable, &syllable_len))
                append(buffer, &len, &cursor, syllable, syllable_len);
        } else {
            const char* text = nullptr;
            uint32_t text_len = 0;
            if (frame.event_text(&text, &text_len))
                handled = append(buffer, &len, &cursor, text, text_len);
        }
    }

    /* Correction is only advertised through `corrected`/`marks`; the preedit
     * and `raw` keep exactly what was typed (state already does), so backspace
     * and the visible composition stay predictable. */
    Correction correction;
    const char* display = buffer;
    uint32_t display_len = len;
    const char* neighbour = nullptr;
    uint32_t neighbour_len = 0;
    frame.event.text("neighbour", &neighbour, &neighbour_len);

    /* When the core starts a composition it may pass the whole typed text
     * without state. Once state exists it is authoritative; otherwise a
     * multi-letter `text` event is the composition itself. */
    MapView state_view = MapView::of(frame.root.get("state"));
    const bool has_state_buf = state_view.valid && state_view.get("buf").valid();
    if (!has_state_buf && (is_text || is_key) && !commit_phase) {
        const char* incoming = nullptr;
        uint32_t incoming_len = 0;
        if (frame.event_text(&incoming, &incoming_len) && incoming_len > 0 &&
            incoming_len <= kMaxBuffer) {
            /* A whole composition may also be a v-mode number/expression
             * ("v123", "v1+2"), whose body is not made of letters. */
            bool pure = true;
            const bool v_body = lower_ascii(incoming[0]) == 'v';
            for (uint32_t i = 0; i < incoming_len; ++i) {
                const char c = lower_ascii(incoming[i]);
                const bool ok =
                    (ascii_alpha(c) || (i > 0 && c == '\'')) ||
                    (v_body && i > 0 &&
                     ((c >= '0' && c <= '9') || c == '+' || c == '-' ||
                      c == '*' || c == '/' || c == '%' || c == '^' ||
                      c == '(' || c == ')' || c == '.' || c == '='));
                if (!ok) {
                    pure = false;
                    break;
                }
            }
            if (pure && (action_len == 0 || shuangpin_consumed)) {
                Buffer b(buffer, kMaxBuffer);
                for (uint32_t i = 0; i < incoming_len; ++i)
                    b.append(incoming[i]);
                len = b.len;
                cursor = len;
            }
        }
    }

    /* u-mode ("umumu") and the glyph filter ("`mu") are component codes, not
     * pinyin; spelling correction would "fix" the leading u into ou. Skip
     * correction when uppercase letters are present ("Zhang", "nihaoABC"). */
    const bool shape_mode = len >= 2 && (buffer[0] == 'u' || buffer[0] == '`');
    bool has_upper = false;
    for (uint32_t i = 0; i < len; ++i) {
        if (buffer[i] >= 'A' && buffer[i] <= 'Z') {
            has_upper = true;
            break;
        }
    }
    if (g_auto_correct && len > 0 && !shape_mode && !has_upper)
        correct(buffer, len, neighbour, neighbour_len, &correction);

    (void)display;
    (void)display_len;
    return respond(out, cap, out_len, buffer, len, cursor, buffer, len,
                   correction.valid ? &correction : nullptr, handled,
                   commit_phase);
}

PIME_EXPORT pime_status pime_on_event(const uint8_t* in, uint32_t in_len,
                                      uint8_t* out, uint32_t cap,
                                      uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;
    char buffer[kMaxBuffer];
    const uint32_t len = load_buffer(frame, buffer);
    return respond(out, cap, out_len, buffer, len, load_cursor(frame, len),
                   buffer, len, nullptr, false, false);
}

PIME_EXPORT void pime_shutdown(void) {
    g_auto_correct = true;
    g_tap_correct = true;
}

PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"
