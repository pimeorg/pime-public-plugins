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

namespace {

constexpr uint32_t kScratchBytes = 32768;
constexpr uint32_t kMaxBuffer = 512;
constexpr uint32_t kMaxSegments = 160;
constexpr uint32_t kCorrectBuf = 64;
constexpr uint32_t kMaxMarks = 8;
/* How many equally-ranked corrected readings are handed to translate. Several
 * single-key readings can tie structurally ("wishi" -> "woshi"/"wushi"); only
 * the dictionary can pick between them, so the whole tier is passed along. */
constexpr uint32_t kMaxAlts = 8;
constexpr uint32_t kMaxSoftAlts = 48;
constexpr uint32_t kSoftMaxLen = 20;
constexpr uint32_t kCorrectLimit = 24;
constexpr uint32_t kMaxSyllable = 6;
constexpr uint32_t kMaxSearchNodes = 8000;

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

/* High-frequency Mandarin medial/rhyme transpositions from two-hand or
 * alternating-finger typing (gn/ng, ou/uo, ai/ia, au/ua, eu/ue, ui/iu, ie/ei,
 * ne/en, na/an, no/on, oa/ao, ni/in, nu/un, nv/vn). */
bool is_phonetic_swap(char a, char b) {
    if (a > b) {
        const char t = a;
        a = b;
        b = t;
    }
    return (a == 'g' && b == 'n') || (a == 'o' && b == 'u') ||
           (a == 'a' && b == 'i') || (a == 'a' && b == 'u') ||
           (a == 'e' && b == 'u') || (a == 'i' && b == 'u') ||
           (a == 'e' && b == 'i') || (a == 'e' && b == 'n') ||
           (a == 'a' && b == 'n') || (a == 'n' && b == 'o') ||
           (a == 'a' && b == 'o') || (a == 'i' && b == 'n') ||
           (a == 'n' && b == 'u') || (a == 'n' && b == 'v');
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
    char text[kCorrectBuf];
    uint32_t len = 0;
    uint32_t edits_count = 0;
    EditMark edits[kMaxMarks];
    bool valid = false;
    /* Top-ranked alternative spellings (primary structural tier first, followed
     * by same-edit-count runner-ups). translate scores each against its
     * dictionary instead of trusting a dictionary-blind tie-break. */
    uint8_t alt_count = 0;
    uint8_t primary_count = 0;
    char alts[kMaxAlts][kCorrectBuf];
    uint8_t alt_len[kMaxAlts] = {};
};

struct SoftAlt {
    char text[kSoftMaxLen + 4];
    uint8_t len;
    uint16_t cost;
};

struct SoftList {
    uint32_t count = 0;
    SoftAlt items[kMaxSoftAlts];
};

SoftList g_soft;

/* Minimum complete syllables needed to partition `buffer[0..len)`, or 0 when
 * no complete syllable partition exists. */
uint32_t min_syllable_count(const char* buffer, uint32_t len) {
    if (len == 0 || len > kMaxBuffer) return 0;
    uint8_t dp[kMaxBuffer + 1];
    dp[0] = 0;
    for (uint32_t i = 1; i <= len; ++i) dp[i] = 255;
    for (uint32_t i = 0; i < len; ++i) {
        if (dp[i] == 255) continue;
        if (buffer[i] == '\'') {
            if (dp[i] < dp[i + 1]) dp[i + 1] = dp[i];
            continue;
        }
        uint32_t limit = len - i;
        if (limit > kMaxSyllable) limit = kMaxSyllable;
        for (uint32_t n = 1; n <= limit; ++n) {
            if (is_syllable_fast(buffer + i, n) && dp[i] + 1 < dp[i + n])
                dp[i + n] = static_cast<uint8_t>(dp[i] + 1);
        }
    }
    return dp[len] == 255 ? 0 : dp[len];
}

uint32_t segment(const char* buffer, uint32_t len, Segment* out,
                 uint32_t max_segments, bool* complete) {
    bool complete_from[kMaxBuffer + 1] = {};
    complete_from[len] = true;
    for (uint32_t idx = len; idx > 0; --idx) {
        const uint32_t p = idx - 1;
        if (buffer[p] == '\'') {
            complete_from[p] = complete_from[p + 1];
            continue;
        }
        uint32_t limit = len - p;
        if (limit > kMaxSyllable) limit = kMaxSyllable;
        for (uint32_t n = 1; n <= limit; ++n) {
            if (is_syllable_fast(buffer + p, n) && complete_from[p + n]) {
                complete_from[p] = true;
                break;
            }
        }
    }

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
        if (limit > kMaxSyllable) limit = kMaxSyllable;
        /* When the suffix has a complete syllable split, avoid greedy traps
         * like "nanguo" -> "nang"+"u"+"o" or "yinguo" -> "ying"+"u"+"o". */
        if (complete_from[i]) {
            for (uint32_t n = limit; n >= 1; --n) {
                if (is_syllable_fast(buffer + i, n) && complete_from[i + n]) {
                    best = n;
                    break;
                }
            }
        }
        if (best == 0) {
            for (uint32_t n = limit; n >= 1; --n) {
                if (is_syllable_fast(buffer + i, n)) {
                    best = n;
                    break;
                }
            }
        }
        uint8_t type = 0;
        if (best == 0) {
            const uint32_t rest = len - i;
            best = (rest <= kMaxSyllable && is_syllable_prefix(buffer + i, rest))
                       ? rest
                       : 1;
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
    return min_syllable_count(buffer, len) > 0;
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
        if (limit > kMaxSyllable) limit = kMaxSyllable;
        for (uint32_t n = 1; n <= limit; ++n) {
            if (is_syllable_fast(buffer + i, n)) reachable[i + n] = true;
        }
    }
    if (reachable[len]) return true;
    for (uint32_t i = len; i > 0; --i) {
        if (!reachable[i - 1]) continue;
        const uint32_t rest = len - (i - 1);
        if (rest <= kMaxSyllable && is_syllable_prefix(buffer + (i - 1), rest))
            return true;
    }
    return false;
}

uint32_t common_prefix(const char* a, const char* b, uint32_t len) {
    uint32_t n = 0;
    while (n < len && a[n] == b[n]) ++n;
    return n;
}

/* Edit-mechanism confidence ranks (lower is stronger):
 *   0: doubled key deletion ("nihhao"->"nihao") or shared boundary letter
 *      ("zhonguo"->"zhongguo")
 *   1: phonetic medial/rhyme transposition ("zhogn"->"zhong", "saun"->"suan")
 *   2: general adjacent or cross-boundary swap ("zemne"->"zenme")
 *   3: physical neighbouring-key substitution ("zhonh"->"zhong", "nihap"->"nihao")
 *   4: non-doubled extra key deletion
 *   5: missing letter insertion ("nhao"->"nihao") */
uint8_t rank_of(uint8_t type) {
    switch (type) {
        case 1: return 2; /* swap */
        case 4: return 3; /* neighbouring key (substitution) */
        case 2: return 4; /* delete (extra key) */
        case 3: return 5; /* insert (missing letter) */
        default: return 5;
    }
}

/* Tap-neighbour only: the host says the finger landed on `alt`. Used even
 * when the plain reading is a valid abbreviation lattice, because there is
 * physical evidence; the neighbouring keys alone are not enough evidence. */
bool neighbour_correction(const char* buffer, uint32_t len, char alt,
                          Correction* out) {
    if (!ascii_alpha(alt) || len > kCorrectBuf) return false;
    bool found = false;
    uint32_t best_prefix = 0;
    for (uint32_t i = 0; i < len; ++i) {
        if (!ascii_alpha(buffer[i]) || buffer[i] == alt) continue;
        if (i > 0 && buffer[i - 1] == '\'') continue;
        char candidate[kCorrectBuf];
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
        out->primary_count = 1;
        for (uint32_t k = 0; k < len; ++k) out->alts[0][k] = candidate[k];
        out->alt_len[0] = static_cast<uint8_t>(len);
    }
    return found;
}

class CorrectionSearch {
  public:
    CorrectionSearch(const char* input, uint32_t len, uint32_t budget,
                     char neighbour, bool allow_neighbour,
                     bool tail_merge_only, uint32_t max_syls,
                     uint32_t min_edit_start, Correction* best)
        : orig_(input), len_(len), budget_(budget), neighbour_(neighbour),
          allow_neighbour_(allow_neighbour), tail_merge_only_(tail_merge_only),
          max_syls_(max_syls), min_edit_start_(min_edit_start), best_(best) {
        for (uint32_t i = 0; i < len && i < kCorrectBuf; ++i)
            input_[i] = lower_ascii(input[i]);
    }

    void run() {
        walk(0);
        best_->primary_count = best_->alt_count;
        for (uint32_t i = 0; i < runner_count_ && best_->alt_count < kMaxAlts;
             ++i) {
            push_alt(runner_alts_[i], runner_len_[i]);
        }
    }

  private:
    void walk(uint32_t pos);

    void emit(uint32_t pos, const char* syllable, uint32_t syl_len,
              uint8_t type, uint32_t mark_start, uint32_t mark_end,
              uint32_t consumed, uint8_t rank = 255) {
        if (out_len_ + syl_len > kCorrectBuf) return;
        if (type != 0 && edit_count_ >= budget_) return;
        if (type != 0 && mark_start < min_edit_start_) return;
        if (max_syls_ > 0 && syl_count_ + 1 > max_syls_) return;
        const uint8_t use_rank = rank == 255 ? rank_of(type) : rank;
        for (uint32_t k = 0; k < syl_len; ++k) out_[out_len_ + k] = syllable[k];
        out_len_ += syl_len;
        ++syl_count_;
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
        --syl_count_;
        out_len_ -= syl_len;
    }

    void record(uint32_t extra_syls = 0);

    void push_alt(const char* s, uint32_t n) {
        if (n == 0 || n > kCorrectBuf) return;
        for (uint32_t i = 0; i < best_->alt_count; ++i)
            if (best_->alt_len[i] == n &&
                Frame::equal(best_->alts[i], n, s, n))
                return;
        if (best_->alt_count >= kMaxAlts) return;
        for (uint32_t k = 0; k < n; ++k) best_->alts[best_->alt_count][k] = s[k];
        best_->alt_len[best_->alt_count] = static_cast<uint8_t>(n);
        ++best_->alt_count;
    }

    void push_runner(const char* s, uint32_t n, uint32_t rank) {
        if (n == 0 || n > kCorrectBuf) return;
        for (uint32_t i = 0; i < runner_count_; ++i) {
            if (runner_len_[i] == n && Frame::equal(runner_alts_[i], n, s, n)) {
                if (rank < runner_rank_[i]) runner_rank_[i] = rank;
                return;
            }
        }
        uint32_t slot = runner_count_;
        if (slot < kMaxAlts) {
            ++runner_count_;
        } else {
            uint32_t worst = 0;
            for (uint32_t i = 1; i < kMaxAlts; ++i)
                if (runner_rank_[i] >= runner_rank_[worst]) worst = i;
            if (rank >= runner_rank_[worst]) return;
            slot = worst;
        }
        for (uint32_t k = 0; k < n; ++k) runner_alts_[slot][k] = s[k];
        runner_len_[slot] = static_cast<uint8_t>(n);
        runner_rank_[slot] = rank;
    }

    bool trailing_initial(uint32_t pos) const {
        const uint32_t rest = len_ - pos;
        if (rest == 0 || rest > kMaxSyllable) return false;
        for (uint32_t k = 0; k < rest; ++k)
            if (!ascii_alpha(input_[pos + k])) return false;
        return is_syllable_prefix(input_ + pos, rest) &&
               !is_syllable_fast(input_ + pos, rest);
    }

    const char* orig_;
    char input_[kCorrectBuf + 1] = {};
    uint32_t len_;
    uint32_t budget_;
    char neighbour_;
    bool allow_neighbour_;
    bool tail_merge_only_;
    uint32_t max_syls_;
    uint32_t min_edit_start_;
    uint32_t boundary_lock_until_ = 0;
    Correction* best_;
    char out_[kCorrectBuf];
    uint32_t out_len_ = 0;
    uint32_t syl_count_ = 0;
    EditMark edits_[kMaxMarks];
    uint32_t edit_count_ = 0;
    uint32_t rank_sum_ = 0;
    uint32_t nodes_ = 0;
    bool found_ = false;
    uint32_t best_edits_ = 0;
    uint32_t best_syls_ = 0;
    uint32_t best_rank_ = 0;
    uint32_t best_prefix_ = 0;
    uint32_t best_len_ = 0;
    uint32_t runner_count_ = 0;
    char runner_alts_[kMaxAlts][kCorrectBuf];
    uint8_t runner_len_[kMaxAlts] = {};
    uint32_t runner_rank_[kMaxAlts] = {};
};

void CorrectionSearch::record(uint32_t extra_syls) {
    if (edit_count_ == 0 || out_len_ == 0) return;
    const uint32_t total_syls = syl_count_ + extra_syls;
    if (max_syls_ > 0 && total_syls > max_syls_) return;
    const uint32_t span = out_len_ < len_ ? out_len_ : len_;
    const uint32_t prefix = common_prefix(out_, orig_, span);

    bool better = false;
    bool tie = false;
    if (!found_) {
        better = true;
    } else if (edit_count_ != best_edits_) {
        better = edit_count_ < best_edits_;
    } else if (total_syls != best_syls_) {
        better = total_syls < best_syls_;
    } else if (rank_sum_ != best_rank_) {
        better = rank_sum_ < best_rank_;
    } else if (prefix != best_prefix_) {
        better = prefix > best_prefix_;
    } else if (out_len_ != best_len_) {
        better = out_len_ < best_len_;
    } else {
        tie = true;
    }

    if (better) {
        if (found_ && edit_count_ == best_edits_ &&
            total_syls <= best_syls_ + 1) {
            /* Demote the previous primary tier into runner-ups when only rank
             * or prefix differed ("dainao" vs "diannao"), so translate can
             * still consult the dictionary on both. */
            for (uint32_t i = 0; i < best_->alt_count; ++i)
                push_runner(best_->alts[i], best_->alt_len[i], best_rank_);
        } else if (found_ && edit_count_ < best_edits_) {
            runner_count_ = 0;
        }
        found_ = true;
        best_edits_ = edit_count_;
        best_syls_ = total_syls;
        best_rank_ = rank_sum_;
        best_prefix_ = prefix;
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
    } else if (found_ && edit_count_ == best_edits_ &&
               ((total_syls <= best_syls_ && rank_sum_ <= best_rank_ + 2) ||
                (total_syls == best_syls_ + 1 && rank_sum_ < best_rank_))) {
        push_runner(out_, out_len_, rank_sum_);
    }
}

void CorrectionSearch::walk(uint32_t pos) {
    if (++nodes_ > kMaxSearchNodes) return;

    const uint32_t limit = found_ ? best_edits_ : budget_;

    if (pos < len_ && input_[pos] == '\'') {
        walk(pos + 1);
        return;
    }
    if (pos >= len_ || !ascii_alpha(input_[pos])) {
        if (pos >= len_ && edit_count_ > 0 && out_len_ > 0) record(0);
        return;
    }

    if (!tail_merge_only_ && pos > 0 && out_len_ > 0 && edit_count_ > 0 &&
        trailing_initial(pos)) {
        const uint32_t rest = len_ - pos;
        for (uint32_t k = 0; k < rest; ++k)
            out_[out_len_ + k] = input_[pos + k];
        out_len_ += rest;
        record(1);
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
     * tap neighbour). Only syllables of two letters or more are targets. */
    if (allow_neighbour_) {
        for (uint32_t c = 2; c <= avail && c <= kMaxSyllable; ++c) {
            for (uint32_t p = 0; p < c; ++p) {
                if (pos + p < boundary_lock_until_) continue;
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
    }

    /* Two adjacent letters typed in the wrong order inside this syllable. */
    for (uint32_t c = 2; c <= avail && c <= kMaxSyllable; ++c) {
        for (uint32_t p = 0; p + 1 < c; ++p) {
            if (pos + p < boundary_lock_until_) continue;
            const char a = input_[pos + p];
            const char b = input_[pos + p + 1];
            if (a == b) continue;
            char candidate[kMaxSyllable];
            for (uint32_t k = 0; k < c; ++k) candidate[k] = input_[pos + k];
            candidate[p] = b;
            candidate[p + 1] = a;
            if (is_syllable_fast(candidate, c))
                emit(pos, candidate, c, 1, pos + p, pos + p + 2, c,
                     is_phonetic_swap(a, b) ? 1 : 2);
        }
    }

    /* Cross-syllable boundary swap ("zemneyang" -> "zen"+"meyang",
     * "mintgian" -> "ming"+"tian"): the end of this syllable and the initial
     * of the next syllable arrived in reversed order. */
    for (uint32_t c = 2; c <= kMaxSyllable && pos + c < len_; ++c) {
        const uint32_t b = pos + c - 1;
        if (b < boundary_lock_until_ || !ascii_alpha(input_[pos + c])) continue;
        if (input_[b] == input_[b + 1]) continue;
        const char left = input_[b];
        const char right = input_[b + 1];
        input_[b] = right;
        input_[b + 1] = left;
        if (is_syllable_fast(input_ + pos, c)) {
            bool next_ok = false;
            const uint32_t rem = len_ - (pos + c);
            const uint32_t max2 = rem < kMaxSyllable ? rem : kMaxSyllable;
            for (uint32_t c2 = 1; c2 <= max2; ++c2) {
                if (is_syllable_fast(input_ + pos + c, c2)) {
                    next_ok = true;
                    break;
                }
            }
            if (next_ok) {
                const uint32_t prev_lock = boundary_lock_until_;
                boundary_lock_until_ = pos + c + 1;
                emit(pos, input_ + pos, c, 1, b, b + 2, c, 2);
                boundary_lock_until_ = prev_lock;
            }
        }
        input_[b] = left;
        input_[b + 1] = right;
    }

    if (tail_merge_only_) return;

    /* One extra key. It must look like a slip (doubled, or next to a
     * neighbouring key) and, unless it is the trailing key, the letters after
     * it must still line up with the corrected syllable. */
    for (uint32_t c = 3; c <= avail && c <= kMaxSyllable + 1; ++c) {
        for (uint32_t p = 0; p < c; ++p) {
            if (pos + p < boundary_lock_until_) continue;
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
            if (pos + p < boundary_lock_until_) continue;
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
                if (p == 0 && (c == 0 || candidate[1] != input_[pos])) continue;
                emit(pos, candidate, n, 3, pos + p, pos + p, c,
                     p == 0 ? 0 : 255);
            }
        }
    }
}

void push_soft(const char* lower_orig, uint32_t orig_len, const char* cand,
               uint32_t cand_len, uint16_t cost) {
    if (cand_len == 0 || cand_len > kSoftMaxLen + 2) return;
    if (cand_len == orig_len && Frame::equal(cand, cand_len, lower_orig, orig_len))
        return;
    for (uint32_t i = 0; i < g_soft.count; ++i) {
        if (g_soft.items[i].len == cand_len &&
            Frame::equal(g_soft.items[i].text, cand_len, cand, cand_len)) {
            if (cost < g_soft.items[i].cost) g_soft.items[i].cost = cost;
            return;
        }
    }
    if (g_soft.count >= kMaxSoftAlts) return;
    SoftAlt& slot = g_soft.items[g_soft.count++];
    for (uint32_t i = 0; i < cand_len; ++i) slot.text[i] = cand[i];
    slot.text[cand_len] = '\0';
    slot.len = static_cast<uint8_t>(cand_len);
    slot.cost = cost;
}

/* Soft typo candidates for inputs that accidentally split into valid syllables
 * ("zhonggou" -> "zhongguo", "pengyuo" -> "pengyou", "biejing" -> "beijing",
 * "nihaoo" -> "nihao", "shuruga" -> "shurufa", "bihao" -> "buhao"). Translate
 * only accepts one when the literal input has no strong exact whole-word hit
 * and the soft candidate hits a common whole word in the dictionary. */
void collect_soft_corrections(const char* buffer, uint32_t len, char alt) {
    g_soft.count = 0;
    if (!g_auto_correct || len < 4 || len > kSoftMaxLen) return;
    char lower[kSoftMaxLen + 4];
    for (uint32_t i = 0; i < len; ++i) {
        if (!ascii_alpha(buffer[i])) return;
        lower[i] = lower_ascii(buffer[i]);
    }
    const uint32_t raw_syls = min_syllable_count(lower, len);
    if (raw_syls == 0) return;

    char cand[kSoftMaxLen + 4];
    /* 1. Tap-hint replacement when supplied by a touch host. */
    if (g_tap_correct && alt && ascii_alpha(alt)) {
        for (uint32_t i = 0; i < len; ++i) {
            if (lower[i] == alt) continue;
            for (uint32_t k = 0; k < len; ++k) cand[k] = lower[k];
            cand[i] = alt;
            const uint32_t syls = min_syllable_count(cand, len);
            if (syls > 0 && syls <= raw_syls)
                push_soft(lower, len, cand, len, 1800);
        }
    }
    /* 2. Adjacent swaps ("zhonggou" -> "zhongguo", "xianzia" -> "xianzai"). */
    for (uint32_t i = 0; i + 1 < len; ++i) {
        if (lower[i] == lower[i + 1]) continue;
        for (uint32_t k = 0; k < len; ++k) cand[k] = lower[k];
        cand[i] = lower[i + 1];
        cand[i + 1] = lower[i];
        const uint32_t syls = min_syllable_count(cand, len);
        if (syls > 0 && syls <= raw_syls) {
            const uint16_t cost =
                is_phonetic_swap(lower[i], lower[i + 1]) ? 2200 : 2800;
            push_soft(lower, len, cand, len, cost);
        }
    }
    /* 3. Doubled-letter deletion ("nihaoo" -> "nihao", "shurufaa" -> "shurufa"):
     * must strictly collapse an extra syllable spawned by the stray vowel. */
    for (uint32_t i = 1; i < len; ++i) {
        if (lower[i] != lower[i - 1]) continue;
        uint32_t n = 0;
        for (uint32_t k = 0; k < len; ++k)
            if (k != i) cand[n++] = lower[k];
        const uint32_t syls = min_syllable_count(cand, n);
        if (syls > 0 && syls < raw_syls)
            push_soft(lower, len, cand, n, 1200);
    }
    /* 4. Shared boundary n/g ("dianao" -> "diannao", "chengong" -> "chenggong"). */
    for (uint32_t i = 1; i + 1 < len; ++i) {
        if (lower[i] != 'g' && lower[i] != 'n') continue;
        uint32_t n = 0;
        for (uint32_t k = 0; k < len; ++k) {
            cand[n++] = lower[k];
            if (k == i) cand[n++] = lower[k];
        }
        const uint32_t syls = min_syllable_count(cand, n);
        if (syls > 0 && syls <= raw_syls)
            push_soft(lower, len, cand, n, 2200);
    }
    /* 5. QWERTY neighbour replacement ("bihao" -> "buhao", "shuruga" -> "shurufa"). */
    if (g_tap_correct) {
        for (uint32_t i = 0; i < len; ++i) {
            const char orig_c = lower[i];
            const char* list = keyboard_neighbours(orig_c);
            for (uint32_t k = 0; k < len; ++k) cand[k] = lower[k];
            for (uint32_t j = 0; list[j]; ++j) {
                cand[i] = list[j];
                const uint32_t syls = min_syllable_count(cand, len);
                if (syls > 0 && syls <= raw_syls)
                    push_soft(lower, len, cand, len, 3400);
            }
        }
    }
    /* 6. Missing medial vowel inside an existing syllable ("xinzai" -> "xianzai",
     * "shujiao" -> "shuijiao"): must keep the exact same syllable count. */
    static const char kMedials[] = {'a', 'e', 'i', 'o', 'u'};
    for (uint32_t i = 1; i < len; ++i) {
        for (uint32_t m = 0; m < sizeof(kMedials); ++m) {
            uint32_t n = 0;
            for (uint32_t k = 0; k < len; ++k) {
                if (k == i) cand[n++] = kMedials[m];
                cand[n++] = lower[k];
            }
            const uint32_t syls = min_syllable_count(cand, n);
            if (syls > 0 && syls == raw_syls)
                push_soft(lower, len, cand, n, 4200);
        }
    }
}

bool correct(const char* buffer, uint32_t len, const char* neighbour,
             uint32_t neighbour_len, Correction* out) {
    g_soft.count = 0;
    if (!g_auto_correct) return false;
    if (len < 3 || len > kCorrectLimit) return false;
    if (count_letters(buffer, len) < 3) return false;

    const char alt = (neighbour && neighbour_len == 1)
                         ? lower_ascii(neighbour[0])
                         : 0;

    char lower_buf[kMaxBuffer];
    for (uint32_t i = 0; i < len; ++i) lower_buf[i] = lower_ascii(buffer[i]);

    if (fully_segmented(lower_buf, len)) {
        collect_soft_corrections(lower_buf, len, alt);
        return false;
    }

    /* A physical tap next to the intended key is evidence on its own; use it
     * even when the typed string is a readable abbreviation lattice. */
    if (g_tap_correct && alt &&
        neighbour_correction(lower_buf, len, alt, out))
        return true;

    /* Vowel-less strings are pure abbreviations ("zsh", "hbg", "dhrs"), not
     * typos. */
    bool has_vowel = false;
    for (uint32_t i = 0; i < len; ++i)
        if (is_vowel(lower_buf[i])) has_vowel = true;
    if (!has_vowel) return false;

    /* Strings with a trailing initial ("shangh", "benj") are normally partial
     * inputs in flight. However, a mistyped final key often disguises itself
     * as an open syllable plus a trailing consonant ("nihap" -> ni+ha+p,
     * "mingtiam" -> ming+ti+a+m, "shenem" -> she+ne+m). Allow a single tail
     * swap or neighbour replacement only when `tap_correct` is enabled, there
     * are at least 3 raw segments, and the edit merges the broken tail into
     * strictly fewer complete syllables. */
    if (acceptable(lower_buf, len)) {
        if (!g_tap_correct) return false;
        Segment parts[kMaxSegments];
        bool comp = false;
        const uint32_t seg_count =
            segment(lower_buf, len, parts, kMaxSegments, &comp);
        if (comp || seg_count < 2) return false;
        if (seg_count == 2) {
            /* Keep consonant-initial abbreviations ("shangh", "benj", "key")
             * untouched; only rescue 2-segment inputs whose broken tail
             * already carries a vowel ("niaho" -> nia+ho -> nihao). */
            bool tail_vowel = false;
            for (uint32_t i = parts[1].start; i < parts[1].end; ++i)
                if (is_vowel(lower_buf[i])) tail_vowel = true;
            if (!tail_vowel) return false;
            CorrectionSearch tail2(lower_buf, len, 1, alt, false, true, 2, 0,
                                   out);
            tail2.run();
            return out->valid;
        }
        const uint32_t min_start = parts[seg_count - 2].start;
        CorrectionSearch tail_search(lower_buf, len, 1, alt, true, true,
                                     seg_count - 1, min_start, out);
        tail_search.run();
        return out->valid;
    }

    uint32_t letters = count_letters(lower_buf, len);
    uint32_t budget = letters / 3;
    if (budget < 1) budget = 1;
    if (budget > 3) budget = 3;
    /* Note: `026-keyboard-neighbour` expects QWERTY neighbour replacement on
     * non-pinyin strings when auto_correct is on; tap_correct gates physical
     * tap `alt` and acceptable-tail rescue (`029-tap-correct-off`). */
    CorrectionSearch search(lower_buf, len, budget, g_tap_correct ? alt : 0,
                            true, false, 0, 0, out);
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

bool insert_bytes_at_cursor(char* buffer, uint32_t* len, uint32_t* cursor,
                            const char* ins, uint32_t ins_len) {
    if (!ins || ins_len == 0 || *len + ins_len > kMaxBuffer) return false;
    uint32_t at = *cursor <= *len ? *cursor : *len;
    for (uint32_t j = *len; j > at; --j)
        buffer[j + ins_len - 1] = buffer[j - 1];
    for (uint32_t i = 0; i < ins_len; ++i) buffer[at + i] = ins[i];
    *len += ins_len;
    *cursor = at + ins_len;
    return true;
}

bool append(char* buffer, uint32_t* len, uint32_t* cursor, const char* text,
            uint32_t text_len, bool allow_inline_digit = false) {
    bool changed = false;
    for (uint32_t i = 0; i < text_len && *len < kMaxBuffer; ++i) {
        char c = text[i];
        const char lc = lower_ascii(c);
        /* An apostrophe separates syllables inside an active pinyin buffer
         * ("xi'an"); a leading "'" when idle is a quotation mark, not pinyin. */
        const bool letter = (lc >= 'a' && lc <= 'z') || (*len > 0 && c == '\'');
        /* v-mode: after a leading `v` (not an English v-word like "vip"/"vue")
         * the composition is a number or arithmetic expression. */
        const bool v_body = *len > 0 && lower_ascii(buffer[0]) == 'v' &&
                            (*len == 1 || !ascii_alpha(buffer[1])) &&
                            ((lc >= '0' && lc <= '9') ||
                             (c == '+' || c == '-' || c == '*' || c == '/' ||
                              c == '(' || c == ')' || c == '%' || c == '^' ||
                              c == '.' || c == '='));
        const bool inline_digit =
            allow_inline_digit && (lc >= '0' && lc <= '9');
        if (letter || v_body || inline_digit) {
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

uint32_t prev_utf8_offset(const char* buffer, uint32_t cursor) {
    if (cursor == 0) return 0;
    uint32_t pos = cursor - 1;
    while (pos > 0 && (static_cast<uint8_t>(buffer[pos]) & 0xC0) == 0x80) --pos;
    return pos;
}

uint32_t next_utf8_offset(const char* buffer, uint32_t len, uint32_t cursor) {
    if (cursor >= len) return len;
    uint32_t pos = cursor + 1;
    while (pos < len && (static_cast<uint8_t>(buffer[pos]) & 0xC0) == 0x80)
        ++pos;
    return pos;
}

/* Deletes the UTF-8 codepoint before the caret (backspace) or at it (delete). */
bool erase_at(char* buffer, uint32_t* len, uint32_t* cursor, bool before) {
    if (before) {
        if (*cursor == 0) return false;
        const uint32_t start = prev_utf8_offset(buffer, *cursor);
        const uint32_t span = *cursor - start;
        for (uint32_t j = start; j + span < *len; ++j)
            buffer[j] = buffer[j + span];
        *len -= span;
        *cursor = start;
        return true;
    }
    if (*cursor >= *len) return false;
    const uint32_t end = next_utf8_offset(buffer, *len, *cursor);
    const uint32_t span = end - *cursor;
    for (uint32_t j = *cursor; j + span < *len; ++j)
        buffer[j] = buffer[j + span];
    *len -= span;
    return true;
}

/* Collect sorted syllable & inline-token cut offsets in `buffer[0..len)` so
 * Ctrl+Left/Right and Tab/Shift+Tab jump cleanly across syllables & symbols! */
uint32_t collect_syllable_cuts(const char* buffer, uint32_t len,
                               uint32_t* cuts, uint32_t max_cuts) {
    uint32_t n_cuts = 0;
    if (max_cuts == 0) return 0;
    cuts[n_cuts++] = 0;
    uint32_t i = 0;
    while (i < len && n_cuts < max_cuts) {
        if (buffer[i] == '\'') {
            ++i;
            if (i <= len && cuts[n_cuts - 1] != i && n_cuts < max_cuts)
                cuts[n_cuts++] = i;
            continue;
        }
        if (ascii_alpha(buffer[i])) {
            const uint32_t run_start = i;
            static char low_run[kMaxBuffer];
            uint32_t run_len = 0;
            while (i < len && ascii_alpha(buffer[i]) && run_len < kMaxBuffer) {
                low_run[run_len++] = lower_ascii(buffer[i++]);
            }
            static Segment segs[kMaxSegments];
            bool comp = false;
            const uint32_t sc =
                segment(low_run, run_len, segs, kMaxSegments, &comp);
            for (uint32_t s = 0; s < sc && n_cuts < max_cuts; ++s) {
                const uint32_t cut = run_start + segs[s].end;
                if (cuts[n_cuts - 1] != cut) cuts[n_cuts++] = cut;
            }
            if (cuts[n_cuts - 1] != i && n_cuts < max_cuts) cuts[n_cuts++] = i;
        } else if (buffer[i] >= '0' && buffer[i] <= '9') {
            while (i < len && ((buffer[i] >= '0' && buffer[i] <= '9') ||
                               buffer[i] == '.'))
                ++i;
            if (cuts[n_cuts - 1] != i && n_cuts < max_cuts) cuts[n_cuts++] = i;
        } else {
            i = next_utf8_offset(buffer, len, i);
            if (cuts[n_cuts - 1] != i && n_cuts < max_cuts) cuts[n_cuts++] = i;
        }
    }
    if (cuts[n_cuts - 1] != len && n_cuts < max_cuts) cuts[n_cuts++] = len;
    return n_cuts;
}

uint32_t prev_syllable_offset(const char* buffer, uint32_t len,
                              uint32_t cursor) {
    if (cursor == 0 || len == 0) return 0;
    static uint32_t cuts[kMaxSegments * 2];
    const uint32_t nc =
        collect_syllable_cuts(buffer, len, cuts, kMaxSegments * 2);
    uint32_t best = 0;
    for (uint32_t i = 0; i < nc; ++i) {
        if (cuts[i] < cursor) best = cuts[i];
        else break;
    }
    return best;
}

uint32_t next_syllable_offset(const char* buffer, uint32_t len,
                              uint32_t cursor) {
    if (cursor >= len) return len;
    static uint32_t cuts[kMaxSegments * 2];
    const uint32_t nc =
        collect_syllable_cuts(buffer, len, cuts, kMaxSegments * 2);
    for (uint32_t i = 0; i < nc; ++i) {
        if (cuts[i] > cursor) return cuts[i];
    }
    return len;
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
constexpr uint32_t kMaxLockedText = 1024;
constexpr uint32_t kMaxLockedRaw = kMaxBuffer;
constexpr uint32_t kMaxLockedSegs = 64;

constexpr uint32_t kMaxSpUnits = 192;

struct SpUnits {
    char typed[kMaxBuffer];
    uint32_t typed_len = 0;
    uint8_t plen[kMaxSpUnits];
    uint8_t klen[kMaxSpUnits];
    uint32_t count = 0;
};

struct LockedPrefix {
    char text[kMaxLockedText];
    uint32_t text_len = 0;
    char raw[kMaxLockedRaw];
    uint32_t raw_len = 0;
    uint16_t tlen[kMaxLockedSegs];
    uint16_t rlen[kMaxLockedSegs];
    uint32_t count = 0;
    char typed[kMaxLockedRaw];
    uint32_t typed_len = 0;
    uint16_t klen[kMaxLockedSegs];
    uint8_t ucnt[kMaxLockedSegs];
    uint8_t uplen[kMaxSpUnits];
    uint8_t uklen[kMaxSpUnits];
    uint32_t utotal = 0;
};

char g_url_buf[kMaxUrl];
char g_main_buf[kMaxBuffer];
char g_sp_url_probe[kMaxBuffer];
LockedPrefix g_lp;
SpUnits g_sp_units;
Correction g_correction;

void load_sp_units(const Frame& frame, SpUnits* sp) {
    sp->typed_len = 0;
    sp->count = 0;
    MapView state = MapView::of(frame.root.get("state"));
    if (!state.valid) return;
    const char* kt = nullptr;
    uint32_t kl = 0;
    if (!state.text("typed", &kt, &kl) || kl > kMaxBuffer) return;
    ArrayView pa = ArrayView::of(state.get("sp_plen"));
    ArrayView ka = ArrayView::of(state.get("sp_klen"));
    if (!pa.valid || !ka.valid || pa.count != ka.count ||
        pa.count > kMaxSpUnits)
        return;
    for (uint32_t i = 0; i < kl; ++i) sp->typed[i] = kt[i];
    sp->typed_len = kl;
    auto pc = pa.cursor();
    auto kc = ka.cursor();
    uint32_t ksum = 0;
    for (uint64_t i = 0; i < pa.count; ++i) {
        uint64_t pv = 0, kv = 0;
        Span ps, ks;
        if (!pc.next(&ps) || !kc.next(&ks) || !span_uint(ps, &pv) ||
            !span_uint(ks, &kv)) {
            sp->typed_len = 0;
            sp->count = 0;
            return;
        }
        sp->plen[i] = static_cast<uint8_t>(pv);
        sp->klen[i] = static_cast<uint8_t>(kv);
        ksum += sp->klen[i];
    }
    if (ksum != sp->typed_len) {
        sp->typed_len = 0;
        sp->count = 0;
        return;
    }
    sp->count = static_cast<uint32_t>(pa.count);
}

void load_locked(const Frame& frame, LockedPrefix* lp) {
    lp->text_len = 0;
    lp->raw_len = 0;
    lp->count = 0;
    lp->typed_len = 0;
    lp->utotal = 0;
    MapView state = MapView::of(frame.root.get("state"));
    if (!state.valid) return;
    const char* t = nullptr;
    uint32_t tl = 0;
    const char* r = nullptr;
    uint32_t rl = 0;
    if (!state.text("locked", &t, &tl) || tl == 0 || tl > kMaxLockedText) return;
    if (!state.text("locked_raw", &r, &rl) || rl > kMaxLockedRaw) return;
    ArrayView ta = ArrayView::of(state.get("locked_tlen"));
    ArrayView ra = ArrayView::of(state.get("locked_rlen"));
    if (!ta.valid || !ra.valid || ta.count == 0 || ta.count != ra.count ||
        ta.count > kMaxLockedSegs)
        return;
    for (uint32_t i = 0; i < tl; ++i) lp->text[i] = t[i];
    lp->text_len = tl;
    for (uint32_t i = 0; i < rl; ++i) lp->raw[i] = r[i];
    lp->raw_len = rl;
    auto tc = ta.cursor();
    auto rc = ra.cursor();
    uint32_t tsum = 0;
    uint32_t rsum = 0;
    for (uint64_t i = 0; i < ta.count; ++i) {
        uint64_t tv = 0, rv = 0;
        Span ts, rs;
        if (!tc.next(&ts) || !rc.next(&rs) || !span_uint(ts, &tv) || !span_uint(rs, &rv)) {
            lp->text_len = 0;
            lp->raw_len = 0;
            lp->count = 0;
            return;
        }
        lp->tlen[i] = static_cast<uint16_t>(tv);
        lp->rlen[i] = static_cast<uint16_t>(rv);
        lp->klen[i] = 0;
        lp->ucnt[i] = 0;
        tsum += lp->tlen[i];
        rsum += lp->rlen[i];
    }
    if (tsum != lp->text_len || rsum != lp->raw_len) {
        lp->text_len = 0;
        lp->raw_len = 0;
        lp->count = 0;
        return;
    }
    lp->count = static_cast<uint32_t>(ta.count);

    const char* kt = nullptr;
    uint32_t kl = 0;
    ArrayView ka = ArrayView::of(state.get("locked_klen"));
    ArrayView ua = ArrayView::of(state.get("locked_ucnt"));
    ArrayView upa = ArrayView::of(state.get("locked_uplen"));
    ArrayView uka = ArrayView::of(state.get("locked_uklen"));
    if (state.text("locked_typed", &kt, &kl) && kl > 0 && kl <= kMaxLockedRaw &&
        ka.valid && ua.valid && ka.count == lp->count && ua.count == lp->count &&
        upa.valid && uka.valid && upa.count == uka.count &&
        upa.count <= kMaxSpUnits) {
        for (uint32_t i = 0; i < kl; ++i) lp->typed[i] = kt[i];
        auto kc = ka.cursor();
        auto uc = ua.cursor();
        uint32_t ksum = 0, usum = 0;
        bool ok = true;
        for (uint32_t i = 0; i < lp->count; ++i) {
            uint64_t kv = 0, uv = 0;
            Span ks, us;
            if (!kc.next(&ks) || !uc.next(&us) || !span_uint(ks, &kv) ||
                !span_uint(us, &uv)) {
                ok = false;
                break;
            }
            lp->klen[i] = static_cast<uint16_t>(kv);
            lp->ucnt[i] = static_cast<uint8_t>(uv);
            ksum += lp->klen[i];
            usum += lp->ucnt[i];
        }
        if (ok && ksum == kl && usum == upa.count) {
            auto upc = upa.cursor();
            auto ukc = uka.cursor();
            for (uint64_t i = 0; i < upa.count; ++i) {
                uint64_t pv = 0, kv = 0;
                Span ps, ks;
                if (!upc.next(&ps) || !ukc.next(&ks) || !span_uint(ps, &pv) ||
                    !span_uint(ks, &kv)) {
                    ok = false;
                    break;
                }
                lp->uplen[i] = static_cast<uint8_t>(pv);
                lp->uklen[i] = static_cast<uint8_t>(kv);
            }
            if (ok) {
                lp->typed_len = kl;
                lp->utotal = static_cast<uint32_t>(upa.count);
            }
        }
    }
}

bool g_segment_preedit = false;

/* Reverse-map converted Chinese full-width marks in `src` back to their raw
 * ASCII keyboard characters so pressing Enter ("上屏编码") commits exact raw
 * ASCII (e.g. "nihao,shijie!") even after arbitrary mid-preedit cursor edits! */
uint32_t reverse_fullwidth_to_ascii(const char* src, uint32_t src_len,
                                    char* dst, uint32_t cap,
                                    bool* out_had_non_ascii) {
    uint32_t n = 0;
    bool had_non_ascii = false;
    static const struct { const char* utf8; uint8_t ulen; char ascii; } kRev[] = {
        {"……", 6, '^'}, {"——", 6, '_'},
        {"，", 3, ','},  {"。", 3, '.'},  {"？", 3, '?'},  {"！", 3, '!'},
        {"：", 3, ':'},  {"；", 3, ';'},  {"“", 3, '"'},  {"”", 3, '"'},
        {"‘", 3, '\''}, {"’", 3, '\''}, {"（", 3, '('},  {"）", 3, ')'},
        {"【", 3, '['},  {"】", 3, ']'},  {"《", 3, '<'},  {"》", 3, '>'},
        {"、", 3, '\\'}, {"～", 3, '~'},  {"￥", 3, '$'},  {"·", 2, '`'},
        {"「", 3, '{'},  {"」", 3, '}'},  {"｛", 3, '{'},  {"｝", 3, '}'},
        {"＠", 3, '@'},  {"＃", 3, '#'},  {"％", 3, '%'},  {"＾", 3, '^'},
        {"＆", 3, '&'},  {"＊", 3, '*'},  {"－", 3, '-'},  {"＿", 3, '_'},
        {"＋", 3, '+'},  {"＝", 3, '='},  {"｜", 3, '|'},  {"／", 3, '/'},
    };
    uint32_t i = 0;
    while (i < src_len && n < cap) {
        const uint8_t b = static_cast<uint8_t>(src[i]);
        if (b < 0x80) {
            dst[n++] = src[i++];
            continue;
        }
        had_non_ascii = true;
        bool matched = false;
        for (const auto& r : kRev) {
            if (i + r.ulen <= src_len &&
                Frame::equal(src + i, r.ulen, r.utf8, r.ulen)) {
                dst[n++] = r.ascii;
                i += r.ulen;
                matched = true;
                break;
            }
        }
        if (!matched) {
            const uint32_t next = next_utf8_offset(src, src_len, i);
            for (uint32_t k = i; k < next && n < cap; ++k) dst[n++] = src[k];
            i = next;
        }
    }
    if (out_had_non_ascii) *out_had_non_ascii = had_non_ascii;
    return n;
}

uint32_t unlock_last_segment(LockedPrefix* lp, char* buffer, uint32_t* len,
                             bool sp_active, SpUnits* sp_units) {
    if (!lp || lp->count == 0) return 0;
    --lp->count;
    const uint32_t tl = lp->tlen[lp->count];
    const uint32_t rl = lp->rlen[lp->count];
    lp->text_len -= tl;
    lp->raw_len -= rl;
    const uint32_t keep =
        rl + *len <= kMaxBuffer ? *len : (kMaxBuffer > rl ? kMaxBuffer - rl : 0);
    for (uint32_t i = keep; i > 0; --i)
        buffer[i - 1 + rl] = buffer[i - 1];
    for (uint32_t i = 0; i < rl && i < kMaxBuffer; ++i)
        buffer[i] = lp->raw[lp->raw_len + i];
    *len = rl + keep;

    if (sp_active && sp_units && lp->typed_len > 0 && lp->ucnt[lp->count] > 0) {
        const uint32_t kl = lp->klen[lp->count];
        const uint32_t uc = lp->ucnt[lp->count];
        lp->typed_len = lp->typed_len >= kl ? (lp->typed_len - kl) : 0;
        lp->utotal = lp->utotal >= uc ? (lp->utotal - uc) : 0;
        const uint32_t k_keep =
            kl + sp_units->typed_len <= kMaxBuffer
                ? sp_units->typed_len
                : (kMaxBuffer > kl ? kMaxBuffer - kl : 0);
        for (uint32_t i = k_keep; i > 0; --i)
            sp_units->typed[i - 1 + kl] = sp_units->typed[i - 1];
        for (uint32_t i = 0; i < kl && i < kMaxBuffer; ++i)
            sp_units->typed[i] = lp->typed[lp->typed_len + i];
        sp_units->typed_len = kl + k_keep;
        const uint32_t u_keep =
            uc + sp_units->count <= kMaxSpUnits
                ? sp_units->count
                : (kMaxSpUnits > uc ? kMaxSpUnits - uc : 0);
        for (uint32_t i = u_keep; i > 0; --i) {
            sp_units->plen[i - 1 + uc] = sp_units->plen[i - 1];
            sp_units->klen[i - 1 + uc] = sp_units->klen[i - 1];
        }
        for (uint32_t i = 0; i < uc && i < kMaxSpUnits; ++i) {
            sp_units->plen[i] = lp->uplen[lp->utotal + i];
            sp_units->klen[i] = lp->uklen[lp->utotal + i];
        }
        sp_units->count = uc + u_keep;
    }
    return rl;
}

pime_status respond(uint8_t* out, uint32_t cap, uint32_t* out_len,
                    const char* buffer, uint32_t len, uint32_t cursor,
                    const char* original, uint32_t original_len,
                    const Correction* correction, bool handled,
                    bool commit_phase, const LockedPrefix* lp = nullptr,
                    const char* sp_half_py = nullptr,
                    uint32_t sp_half_py_len = 0,
                    bool sp_active = false,
                    const SpUnits* sp_units = nullptr,
                    const char* sp_half_raw = nullptr,
                    uint32_t sp_half_raw_len = 0,
                    bool paging_blocked = false) {
    const bool has_sp_pending =
        !commit_phase && sp_half_py && sp_half_py_len > 0 &&
        (len + sp_half_py_len <= kMaxBuffer);
    static char eff_buf[kMaxBuffer];
    uint32_t eff_len = 0;
    for (uint32_t i = 0; i < len && eff_len < kMaxBuffer; ++i)
        eff_buf[eff_len++] = buffer[i];
    if (has_sp_pending) {
        for (uint32_t i = 0; i < sp_half_py_len && eff_len < kMaxBuffer; ++i)
            eff_buf[eff_len++] = sp_half_py[i];
    }

    static char eff_orig[kMaxBuffer];
    uint32_t eff_orig_len = 0;
    for (uint32_t i = 0; i < original_len && eff_orig_len < kMaxBuffer; ++i)
        eff_orig[eff_orig_len++] = original[i];
    if (has_sp_pending) {
        for (uint32_t i = 0; i < sp_half_py_len && eff_orig_len < kMaxBuffer; ++i)
            eff_orig[eff_orig_len++] = sp_half_py[i];
    }

    static char eff_typed[kMaxBuffer];
    uint32_t eff_typed_len = 0;
    bool had_non_ascii_punct = false;
    if (sp_active) {
        if (sp_units && sp_units->typed_len > 0) {
            eff_typed_len = reverse_fullwidth_to_ascii(
                sp_units->typed, sp_units->typed_len, eff_typed, kMaxBuffer,
                nullptr);
        } else {
            eff_typed_len = reverse_fullwidth_to_ascii(
                buffer, len, eff_typed, kMaxBuffer, nullptr);
        }
        if (!commit_phase && sp_half_raw && sp_half_raw_len > 0) {
            for (uint32_t i = 0;
                 i < sp_half_raw_len && eff_typed_len < kMaxBuffer; ++i)
                eff_typed[eff_typed_len++] = sp_half_raw[i];
        } else if (has_sp_pending) {
            for (uint32_t i = 0;
                 i < sp_half_py_len && eff_typed_len < kMaxBuffer; ++i)
                eff_typed[eff_typed_len++] = sp_half_py[i];
        }
    } else if (eff_len > 0) {
        eff_typed_len = reverse_fullwidth_to_ascii(
            eff_buf, eff_len, eff_typed, kMaxBuffer, &had_non_ascii_punct);
    }

    static Segment segments[kMaxSegments];
    bool complete = false;
    static char lower_buf[kMaxBuffer];
    for (uint32_t i = 0; i < eff_len; ++i) lower_buf[i] = lower_ascii(eff_buf[i]);
    uint32_t segment_count =
        segment(lower_buf, eff_len, segments, kMaxSegments, &complete);
    /* v-mode (v123, v1+2) or inline punct/digits: show one plain segment. */
    bool plain = true;
    bool has_upper = false;
    for (uint32_t i = 0; i < eff_len; ++i) {
        if (eff_buf[i] >= 'A' && eff_buf[i] <= 'Z') has_upper = true;
        if (!ascii_alpha(eff_buf[i]) && eff_buf[i] != '\'') {
            plain = false;
            break;
        }
    }
    if (!plain) {
        segment_count = eff_len > 0 ? 1 : 0;
        segments[0].start = 0;
        segments[0].end = eff_len;
        segments[0].type = 0;
    }

    const bool has_locked = lp && lp->count > 0 && lp->text_len > 0;
    const bool has_sp_state =
        !commit_phase && sp_active && sp_units && sp_units->count > 0;
    const bool has_locked_sp =
        !commit_phase && has_locked && lp->typed_len > 0;
    Writer w(out, cap);
    w.map(4);
    w.key("state");
    w.map(2u + ((!commit_phase && has_locked) ? 4u : 0u) +
          (has_sp_state ? 3u : 0u) + (has_locked_sp ? 5u : 0u));
    w.key("buf");
    w.text(original, commit_phase ? 0 : original_len);
    w.key("cur");
    w.u64(commit_phase ? 0 : cursor);
    if (!commit_phase && has_locked) {
        w.key("locked");
        w.text(lp->text, lp->text_len);
        w.key("locked_raw");
        w.text(lp->raw, lp->raw_len);
        w.key("locked_tlen");
        w.array(lp->count);
        for (uint32_t i = 0; i < lp->count; ++i) w.u64(lp->tlen[i]);
        w.key("locked_rlen");
        w.array(lp->count);
        for (uint32_t i = 0; i < lp->count; ++i) w.u64(lp->rlen[i]);
    }
    if (has_sp_state) {
        w.key("typed");
        w.text(sp_units->typed, sp_units->typed_len);
        w.key("sp_plen");
        w.array(sp_units->count);
        for (uint32_t i = 0; i < sp_units->count; ++i) w.u64(sp_units->plen[i]);
        w.key("sp_klen");
        w.array(sp_units->count);
        for (uint32_t i = 0; i < sp_units->count; ++i) w.u64(sp_units->klen[i]);
    }
    if (has_locked_sp) {
        w.key("locked_typed");
        w.text(lp->typed, lp->typed_len);
        w.key("locked_klen");
        w.array(lp->count);
        for (uint32_t i = 0; i < lp->count; ++i) w.u64(lp->klen[i]);
        w.key("locked_ucnt");
        w.array(lp->count);
        for (uint32_t i = 0; i < lp->count; ++i) w.u64(lp->ucnt[i]);
        w.key("locked_uplen");
        w.array(lp->utotal);
        for (uint32_t i = 0; i < lp->utotal; ++i) w.u64(lp->uplen[i]);
        w.key("locked_uklen");
        w.array(lp->utotal);
        for (uint32_t i = 0; i < lp->utotal; ++i) w.u64(lp->uklen[i]);
    }

    const uint32_t eff_cursor = has_sp_pending ? eff_len : cursor;
    const bool emit_typed =
        (sp_active || had_non_ascii_punct) && eff_typed_len > 0;
    w.key("workspace");
    w.map(12 + (has_locked ? 2 : 0) + (has_sp_pending ? 2 : 0) +
          (emit_typed ? 1 : 0) + (paging_blocked ? 1 : 0));
    w.key("raw");
    w.text(eff_buf, eff_len);
    w.key("input");
    w.text(eff_orig, eff_orig_len);
    if (emit_typed) {
        w.key("typed");
        w.text(eff_typed, eff_typed_len);
    }
    if (paging_blocked) {
        w.key("paging_blocked");
        w.boolean(true);
    }
    w.key("cursor");
    w.u64(eff_cursor);
    w.key("segment_preedit");
    w.boolean(g_segment_preedit);
    w.key("corrected");
    if (correction && correction->valid)
        w.text(correction->text, correction->len);
    else
        w.text("", 0);
    w.key("corrections");
    if (correction && correction->valid && correction->alt_count > 0) {
        w.array(correction->alt_count);
        for (uint32_t i = 0; i < correction->alt_count; ++i)
            w.text(correction->alts[i], correction->alt_len[i]);
    } else {
        w.array(0);
    }
    w.key("primary_corrections");
    w.u64((correction && correction->valid) ? correction->primary_count : 0);
    w.key("soft_corrections");
    if (eff_len > 0 && g_soft.count > 0) {
        w.array(g_soft.count);
        for (uint32_t i = 0; i < g_soft.count; ++i) {
            w.map(2);
            w.key("text");
            w.text(g_soft.items[i].text, g_soft.items[i].len);
            w.key("cost");
            w.u64(g_soft.items[i].cost);
        }
    } else {
        w.array(0);
    }
    w.key("syllables");
    w.array(eff_len > 0 ? segment_count : 0);
    for (uint32_t i = 0; i < segment_count && eff_len > 0; ++i)
        w.text(eff_buf + segments[i].start, segments[i].end - segments[i].start);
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
    w.key("complete");
    w.boolean(plain && complete && !has_sp_pending);

    const bool abbreviation = plain && !complete && segment_count == 2 &&
                              segments[0].type == 0;
    w.key("abbreviation");
    w.boolean(abbreviation);
    if (has_locked) {
        w.key("locked");
        w.text(lp->text, lp->text_len);
        w.key("locked_raw");
        w.text(lp->raw, lp->raw_len);
    }
    if (has_sp_pending) {
        w.key("shuangpin_pending");
        w.boolean(true);
        w.key("shuangpin_base_len");
        w.u64(len);
    }

    w.key("handled");
    w.boolean(handled);

    w.key("commands");
    if (commit_phase) {
        w.array(0);
    } else if (eff_len > 0 || has_locked) {
        static char comp[kMaxLockedText + kMaxBuffer * 2];
        uint32_t comp_len = 0;
        const uint32_t lock_bytes = has_locked ? lp->text_len : 0;
        for (uint32_t i = 0; i < lock_bytes; ++i) comp[comp_len++] = lp->text[i];

        const bool is_shape_like =
            !sp_active && eff_len >= 2 &&
            (eff_buf[0] == 'u' || eff_buf[0] == '`');
        const bool use_spaced =
            g_segment_preedit && plain && !has_upper && !is_shape_like &&
            (segment_count >= 2 || (lock_bytes > 0 && eff_len > 0));

        uint32_t disp_cursor = lock_bytes + eff_cursor;
        static Segment disp_segs[kMaxSegments];
        if (!use_spaced || eff_len == 0) {
            for (uint32_t i = 0; i < eff_len; ++i) comp[comp_len++] = eff_buf[i];
            disp_cursor = lock_bytes + eff_cursor;
            for (uint32_t i = 0; i < segment_count; ++i) {
                disp_segs[i].start = lock_bytes + segments[i].start;
                disp_segs[i].end = lock_bytes + segments[i].end;
                disp_segs[i].type = segments[i].type;
            }
        } else {
            bool cursor_mapped = false;
            if (eff_cursor == 0) {
                disp_cursor = comp_len;
                cursor_mapped = true;
            }
            uint32_t raw_pos = 0;
            for (uint32_t i = 0; i < segment_count; ++i) {
                /* Copy any explicit apostrophe separators before segments[i]. */
                bool had_apostrophe = false;
                while (raw_pos < segments[i].start && comp_len < sizeof(comp)) {
                    if (!cursor_mapped && raw_pos == eff_cursor) {
                        disp_cursor = comp_len;
                        cursor_mapped = true;
                    }
                    if (eff_buf[raw_pos] == '\'') had_apostrophe = true;
                    comp[comp_len++] = eff_buf[raw_pos++];
                }
                if (i > 0 && !had_apostrophe && comp_len < sizeof(comp)) {
                    /* Keep zh/ch/sh digraph initials intact instead of z'h / c'h / s'h */
                    const bool is_digraph_pair =
                        segments[i - 1].type == 2 && segments[i].type == 2 &&
                        (segments[i - 1].end - segments[i - 1].start) == 1 &&
                        (segments[i].end - segments[i].start) == 1 &&
                        segments[i - 1].end == segments[i].start &&
                        lower_buf[segments[i].start] == 'h' &&
                        (lower_buf[segments[i - 1].start] == 'z' ||
                         lower_buf[segments[i - 1].start] == 'c' ||
                         lower_buf[segments[i - 1].start] == 's');
                    if (!is_digraph_pair) {
                        comp[comp_len++] = '\'';
                    }
                }
                disp_segs[i].start = comp_len;
                disp_segs[i].type = segments[i].type;
                while (raw_pos < segments[i].end && comp_len < sizeof(comp)) {
                    if (!cursor_mapped && raw_pos == eff_cursor) {
                        disp_cursor = comp_len;
                        cursor_mapped = true;
                    }
                    comp[comp_len++] = eff_buf[raw_pos++];
                }
                disp_segs[i].end = comp_len;
            }
            while (raw_pos < eff_len && comp_len < sizeof(comp)) {
                if (!cursor_mapped && raw_pos == eff_cursor) {
                    disp_cursor = comp_len;
                    cursor_mapped = true;
                }
                comp[comp_len++] = eff_buf[raw_pos++];
            }
            if (!cursor_mapped) disp_cursor = comp_len;
        }

        const uint32_t total_segs =
            (lock_bytes > 0 ? 1u : 0u) + (eff_len > 0 ? segment_count : 0u);
        w.array(1);
        w.map(4);
        w.key("type");
        w.text("set_composition");
        w.key("text");
        w.text(comp, comp_len);
        w.key("cursor");
        w.u64(disp_cursor);
        w.key("segments");
        w.array(total_segs);
        if (lock_bytes > 0) {
            w.map(3);
            w.key("start");
            w.u64(0);
            w.key("end");
            w.u64(lock_bytes);
        }
        if (lock_bytes > 0) {
            w.key("type");
            w.u64(1);
        }
        for (uint32_t i = 0; i < segment_count && eff_len > 0; ++i) {
            w.map(3);
            w.key("start");
            w.u64(disp_segs[i].start);
            w.key("end");
            w.u64(disp_segs[i].end);
            w.key("type");
            w.u64(disp_segs[i].type);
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
    g_segment_preedit = false;
    if (!config || !len) return PIME_OK;
    MapView root = MapView::of(Span{config, config + len});
    MapView settings = MapView::of(root.get("settings"));
    if (!settings.valid) return PIME_OK;
    bool value = true;
    if (settings.boolean("auto_correct", &value)) g_auto_correct = value;
    if (settings.boolean("tap_correct", &value)) g_tap_correct = value;
    if (settings.boolean("segment_preedit", &value)) g_segment_preedit = value;
    return PIME_OK;
}

PIME_EXPORT pime_status pime_process(const uint8_t* in, uint32_t in_len,
                                     uint8_t* out, uint32_t cap,
                                     uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    g_soft.count = 0;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;

    char* url = g_url_buf;
    uint32_t url_len = 0;
    bool url_active = false;
    if (load_url(frame, url, &url_len, &url_active))
        return process_url(frame, out, cap, out_len, url, url_len);

    char* buffer = g_main_buf;
    uint32_t len = load_buffer(frame, buffer);
    uint32_t cursor = load_cursor(frame, len);
    LockedPrefix& lp = g_lp;
    load_locked(frame, &lp);
    SpUnits& sp_units = g_sp_units;
    load_sp_units(frame, &sp_units);
    bool handled = false;

    const char* type = nullptr;
    uint32_t type_len = 0;
    const bool has_type = frame.event.text("type", &type, &type_len);
    const bool is_key = has_type && text_is(type, type_len, "key");
    const bool is_text = has_type && text_is(type, type_len, "text");
    const bool is_candidate =
        has_type && text_is(type, type_len, "candidate");
    const bool is_partial_select =
        has_type && text_is(type, type_len, "partial_select");

    if (has_type && text_is(type, type_len, "reset"))
        return respond(out, cap, out_len, buffer, 0, 0, buffer, 0, nullptr,
                       true, false, nullptr);

    const char* action = nullptr;
    uint32_t action_len = 0;
    span_text(frame.workspace_value("plugin/pime-keymap-default/action"),
              &action, &action_len);

    bool sp_active = false;
    span_bool(frame.workspace_value("plugin/pime-shuangpin-standard/active"),
              &sp_active);
    bool shuangpin_consumed = false;
    span_bool(frame.workspace_value("plugin/pime-shuangpin-standard/consumed"),
              &shuangpin_consumed);
    const char* sp_half_py = nullptr;
    uint32_t sp_half_py_len = 0;
    span_text(frame.workspace_value("plugin/pime-shuangpin-standard/half_pinyin"),
              &sp_half_py, &sp_half_py_len);
    const char* sp_half_raw = nullptr;
    uint32_t sp_half_raw_len = 0;
    span_text(frame.workspace_value("plugin/pime-shuangpin-standard/half"),
              &sp_half_raw, &sp_half_raw_len);

    auto append_sp_syllable = [&]() {
        if (!shuangpin_consumed) return;
        const char* syllable = nullptr;
        uint32_t syllable_len = 0;
        if (!span_text(
                frame.workspace_value("plugin/pime-shuangpin-standard/syllable"),
                &syllable, &syllable_len) ||
            syllable_len == 0) {
            return;
        }
        const uint32_t prev_len = len;
        if (!append(buffer, &len, &cursor, syllable, syllable_len)) return;
        const uint32_t added_plen = len - prev_len;
        const char* pair = nullptr;
        uint32_t pair_len = 0;
        if (!span_text(
                frame.workspace_value("plugin/pime-shuangpin-standard/raw_pair"),
                &pair, &pair_len) ||
            pair_len == 0) {
            pair = syllable;
            pair_len = syllable_len;
        }
        if (sp_active && sp_units.count < kMaxSpUnits &&
            sp_units.typed_len + pair_len <= kMaxBuffer && added_plen > 0) {
            for (uint32_t i = 0; i < pair_len; ++i)
                sp_units.typed[sp_units.typed_len++] = pair[i];
            sp_units.plen[sp_units.count] = static_cast<uint8_t>(added_plen);
            sp_units.klen[sp_units.count] = static_cast<uint8_t>(pair_len);
            ++sp_units.count;
        }
    };

    bool paging_blocked = false;
    bool commit_phase = false;

    auto consume_flushed_sp = [&]() {
        const char* fl_syl = nullptr;
        uint32_t fl_syl_len = 0;
        if (!span_text(frame.workspace_value(
                           "plugin/pime-shuangpin-standard/flushed_syllable"),
                       &fl_syl, &fl_syl_len) ||
            fl_syl_len == 0) {
            return;
        }
        const uint32_t prev_len = len;
        if (!append(buffer, &len, &cursor, fl_syl, fl_syl_len)) return;
        const uint32_t added_plen = len - prev_len;
        const char* fl_raw = nullptr;
        uint32_t fl_raw_len = 0;
        if (!span_text(frame.workspace_value(
                           "plugin/pime-shuangpin-standard/flushed_raw"),
                       &fl_raw, &fl_raw_len) ||
            fl_raw_len == 0) {
            fl_raw = fl_syl;
            fl_raw_len = fl_syl_len;
        }
        if (sp_active && sp_units.count < kMaxSpUnits &&
            sp_units.typed_len + fl_raw_len <= kMaxBuffer && added_plen > 0) {
            for (uint32_t i = 0; i < fl_raw_len; ++i)
                sp_units.typed[sp_units.typed_len++] = fl_raw[i];
            sp_units.plen[sp_units.count] = static_cast<uint8_t>(added_plen);
            sp_units.klen[sp_units.count] = static_cast<uint8_t>(fl_raw_len);
            ++sp_units.count;
        }
    };

    if (is_partial_select) {
        const char* sel_text = nullptr;
        uint32_t sel_len = 0;
        uint64_t sel_consumed = 0;
        if (frame.event.text("text", &sel_text, &sel_len) && sel_len > 0 &&
            frame.event.uint("consumed", &sel_consumed) && sel_consumed > 0) {
            uint32_t take = sel_consumed > len ? len : static_cast<uint32_t>(sel_consumed);
            if (take < len && buffer[take] == '\'') ++take;
            if (lp.count < kMaxLockedSegs &&
                lp.text_len + sel_len <= kMaxLockedText &&
                lp.raw_len + take <= kMaxLockedRaw) {
                for (uint32_t i = 0; i < sel_len; ++i)
                    lp.text[lp.text_len++] = sel_text[i];
                for (uint32_t i = 0; i < take; ++i)
                    lp.raw[lp.raw_len++] = buffer[i];
                lp.tlen[lp.count] = static_cast<uint16_t>(sel_len);
                lp.rlen[lp.count] = static_cast<uint16_t>(take);

                if (sp_active && sp_units.count > 0) {
                    uint32_t p_acc = 0, k_acc = 0, u_take = 0;
                    while (u_take < sp_units.count &&
                           p_acc + sp_units.plen[u_take] <= take) {
                        p_acc += sp_units.plen[u_take];
                        k_acc += sp_units.klen[u_take];
                        ++u_take;
                    }
                    if (u_take > 0 &&
                        lp.typed_len + k_acc <= kMaxLockedRaw &&
                        lp.utotal + u_take <= kMaxSpUnits) {
                        for (uint32_t i = 0; i < k_acc; ++i)
                            lp.typed[lp.typed_len++] = sp_units.typed[i];
                        for (uint32_t i = 0; i < u_take; ++i) {
                            lp.uplen[lp.utotal + i] = sp_units.plen[i];
                            lp.uklen[lp.utotal + i] = sp_units.klen[i];
                        }
                        lp.klen[lp.count] = static_cast<uint16_t>(k_acc);
                        lp.ucnt[lp.count] = static_cast<uint8_t>(u_take);
                        lp.utotal += u_take;
                        for (uint32_t i = k_acc; i < sp_units.typed_len; ++i)
                            sp_units.typed[i - k_acc] = sp_units.typed[i];
                        sp_units.typed_len -= k_acc;
                        for (uint32_t i = u_take; i < sp_units.count; ++i) {
                            sp_units.plen[i - u_take] = sp_units.plen[i];
                            sp_units.klen[i - u_take] = sp_units.klen[i];
                        }
                        sp_units.count -= u_take;
                    } else {
                        sp_units.count = 0;
                        sp_units.typed_len = 0;
                    }
                }
                ++lp.count;
                for (uint32_t i = take; i < len; ++i)
                    buffer[i - take] = buffer[i];
                len -= take;
                cursor = len;
                handled = true;
            }
        }
    } else if (is_candidate) {
        consume_flushed_sp();
        append_sp_syllable();
        commit_phase = true;
    } else if (is_key || is_text) {
        consume_flushed_sp();
        const bool is_v_calc_buf =
            !sp_active && len > 0 && (buffer[0] == 'v' || buffer[0] == 'V') &&
            (len == 1 || !ascii_alpha(buffer[1]));
        char* sp_url_probe = g_sp_url_probe;
        uint32_t sp_url_len = 0;
        if (sp_active && lp.count == 0) {
            for (uint32_t i = 0;
                 i < sp_units.typed_len && sp_url_len < kMaxBuffer; ++i)
                sp_url_probe[sp_url_len++] = sp_units.typed[i];
            for (uint32_t i = 0;
                 i < sp_half_raw_len && sp_url_len < kMaxBuffer; ++i)
                sp_url_probe[sp_url_len++] = sp_half_raw[i];
        }
        const char* url_probe =
            (sp_active && sp_url_len > 0) ? sp_url_probe : buffer;
        const uint32_t url_probe_len =
            (sp_active && sp_url_len > 0) ? sp_url_len : len;
        if (url_probe_len > 0 && lp.count == 0 && !is_v_calc_buf) {
            const char* typed_ev = nullptr;
            uint32_t typed_ev_len = 0;
            if (frame.event.text("text", &typed_ev, &typed_ev_len) &&
                typed_ev_len == 1) {
                const char first = typed_ev[0];
                if ((first == '.' && is_url_dot_prefix(url_probe, url_probe_len)) ||
                    (first == ':' && is_scheme_buffer(url_probe, url_probe_len))) {
                    uint32_t out_len_url = 0;
                    for (uint32_t i = 0;
                         i < url_probe_len && out_len_url < kMaxUrl; ++i)
                        url[out_len_url++] = url_probe[i];
                    if (out_len_url < kMaxUrl) url[out_len_url++] = first;
                    return respond_url(out, cap, out_len, url, out_len_url,
                                       true, true, false, true, true);
                }
            }
        }

        uint64_t digit_val = 0;
        const bool valid_digit =
            text_is(action, action_len, "digit") &&
            span_uint(frame.workspace_value("plugin/pime-keymap-default/digit"),
                      &digit_val) &&
            digit_val >= 1 && digit_val <= 9;

        const char* inline_digit_txt = nullptr;
        uint32_t inline_digit_len = 0;
        const bool has_inline_digit =
            span_text(frame.workspace_value("plugin/pime-keymap-default/inline_digit"),
                      &inline_digit_txt, &inline_digit_len) &&
            inline_digit_len == 1 && inline_digit_txt[0] >= '0' &&
            inline_digit_txt[0] <= '9';

        const char* inline_punct = nullptr;
        uint32_t inline_punct_len = 0;
        const bool has_inline_punct =
            span_text(frame.workspace_value("plugin/pime-punctuation-zh/inline_text"),
                      &inline_punct, &inline_punct_len) &&
            inline_punct_len > 0;
        const char* inline_punct_raw = nullptr;
        uint32_t inline_punct_raw_len = 0;
        if (!span_text(frame.workspace_value("plugin/pime-punctuation-zh/inline_raw"),
                       &inline_punct_raw, &inline_punct_raw_len) ||
            inline_punct_raw_len == 0) {
            inline_punct_raw = inline_punct;
            inline_punct_raw_len = inline_punct_len;
        }

        const char* ev_txt = nullptr;
        uint32_t ev_txt_len = 0;
        const bool has_ev_txt =
            frame.event_text(&ev_txt, &ev_txt_len) && ev_txt_len == 1;
        uint64_t ev_keycode = 0;
        frame.event.uint("keycode", &ev_keycode);
        const bool digit_before_cursor =
            cursor > 0 && cursor <= len &&
            buffer[cursor - 1] >= '0' && buffer[cursor - 1] <= '9';
        const bool literal_minus_equal =
            !is_v_calc_buf && digit_before_cursor && has_ev_txt &&
            (ev_txt[0] == '-' || ev_txt[0] == '=') &&
            (text_is(action, action_len, "pageup") ||
             text_is(action, action_len, "pagedown"));
        const bool numpad_decimal =
            !is_v_calc_buf && digit_before_cursor && ev_keycode == 110;

        if (literal_minus_equal || numpad_decimal) {
            const char ch_ins = numpad_decimal ? '.' : ev_txt[0];
            if (insert_bytes_at_cursor(buffer, &len, &cursor, &ch_ins, 1)) {
                if (sp_active) {
                    if (cursor == len && sp_units.count < kMaxSpUnits &&
                        sp_units.typed_len + 1 <= kMaxBuffer) {
                        sp_units.typed[sp_units.typed_len++] = ch_ins;
                        sp_units.plen[sp_units.count] = 1;
                        sp_units.klen[sp_units.count] = 1;
                        ++sp_units.count;
                    } else {
                        sp_units.count = 0;
                        sp_units.typed_len = 0;
                    }
                }
            }
            handled = true;
            paging_blocked = true;
        } else if (!is_v_calc_buf && has_inline_digit &&
                   (len > 0 || lp.count > 0)) {
            const bool at_end = (cursor == len);
            if (insert_bytes_at_cursor(buffer, &len, &cursor, inline_digit_txt,
                                       1)) {
                if (sp_active) {
                    if (at_end && sp_units.count < kMaxSpUnits &&
                        sp_units.typed_len + 1 <= kMaxBuffer) {
                        sp_units.typed[sp_units.typed_len++] =
                            inline_digit_txt[0];
                        sp_units.plen[sp_units.count] = 1;
                        sp_units.klen[sp_units.count] = 1;
                        ++sp_units.count;
                    } else {
                        sp_units.count = 0;
                        sp_units.typed_len = 0;
                    }
                }
            }
            handled = true;
        } else if (text_is(action, action_len, "backspace")) {
            if (shuangpin_consumed) {
                handled = true;
            } else if (sp_active && sp_units.count > 0 && cursor == len) {
                --sp_units.count;
                const uint32_t drop_p = sp_units.plen[sp_units.count];
                const uint32_t drop_k = sp_units.klen[sp_units.count];
                len = len > drop_p ? (len - drop_p) : 0;
                cursor = len;
                sp_units.typed_len =
                    sp_units.typed_len > drop_k ? (sp_units.typed_len - drop_k) : 0;
                handled = true;
            } else if (cursor > 0 && erase_at(buffer, &len, &cursor, true)) {
                sp_units.count = 0;
                sp_units.typed_len = 0;
                handled = true;
            } else if (lp.count > 0) {
                const uint32_t rl =
                    unlock_last_segment(&lp, buffer, &len, sp_active, &sp_units);
                cursor = rl;
                handled = true;
            }
        } else if (text_is(action, action_len, "delete")) {
            if (len > 0) {
                erase_at(buffer, &len, &cursor, false);
                sp_units.count = 0;
                sp_units.typed_len = 0;
                handled = true;
            }
        } else if (text_is(action, action_len, "left")) {
            if (len > 0 || lp.count > 0) {
                if (cursor > 0) {
                    cursor = prev_utf8_offset(buffer, cursor);
                } else if (lp.count > 0) {
                    const uint32_t rl = unlock_last_segment(
                        &lp, buffer, &len, sp_active, &sp_units);
                    cursor = rl > 0 ? prev_utf8_offset(buffer, rl) : 0;
                }
                handled = true;
            }
        } else if (text_is(action, action_len, "right")) {
            if (len > 0 || lp.count > 0) {
                if (cursor < len) cursor = next_utf8_offset(buffer, len, cursor);
                handled = true;
            }
        } else if (text_is(action, action_len, "prev_syllable")) {
            if (len > 0 || lp.count > 0) {
                if (cursor > 0) {
                    cursor = prev_syllable_offset(buffer, len, cursor);
                } else if (lp.count > 0) {
                    unlock_last_segment(&lp, buffer, &len, sp_active, &sp_units);
                    cursor = 0;
                }
                handled = true;
            }
        } else if (text_is(action, action_len, "next_syllable") ||
                   text_is(action, action_len, "tab")) {
            if (len > 0 || lp.count > 0) {
                if (cursor < len) {
                    cursor = next_syllable_offset(buffer, len, cursor);
                } else if (text_is(action, action_len, "tab") && len > 0) {
                    /* Single-hand Tab cycles cleanly back to syllable 0 at end! */
                    while (lp.count > 0) {
                        unlock_last_segment(&lp, buffer, &len, sp_active,
                                            &sp_units);
                    }
                    cursor = 0;
                }
                handled = true;
            }
        } else if (text_is(action, action_len, "home")) {
            if (len > 0 || lp.count > 0) {
                while (lp.count > 0) {
                    unlock_last_segment(&lp, buffer, &len, sp_active, &sp_units);
                }
                cursor = 0;
                handled = true;
                paging_blocked = true;
            }
        } else if (text_is(action, action_len, "end")) {
            if (len > 0 || lp.count > 0) {
                cursor = len;
                handled = true;
                paging_blocked = true;
            }
        } else if (text_is(action, action_len, "pageup") ||
                   text_is(action, action_len, "pagedown") ||
                   text_is(action, action_len, "up") ||
                   text_is(action, action_len, "down")) {
            if (len > 0 || lp.count > 0 || sp_half_py_len > 0) handled = true;
        } else if (text_is(action, action_len, "escape")) {
            len = 0;
            cursor = 0;
            lp.count = 0;
            lp.text_len = 0;
            lp.raw_len = 0;
            lp.typed_len = 0;
            lp.utotal = 0;
            sp_units.count = 0;
            sp_units.typed_len = 0;
            sp_half_py = nullptr;
            sp_half_py_len = 0;
            sp_half_raw = nullptr;
            sp_half_raw_len = 0;
            handled = true;
        } else if (text_is(action, action_len, "space") ||
                   text_is(action, action_len, "enter") ||
                   text_is(action, action_len, "shift") ||
                   (valid_digit && !is_v_calc_buf &&
                    (len > 0 || lp.count > 0 || sp_half_py_len > 0))) {
            append_sp_syllable();
            commit_phase = true;
        } else if (shuangpin_consumed) {
            handled = true;
            append_sp_syllable();
        } else if (has_inline_punct && (len > 0 || lp.count > 0)) {
            const bool at_end = (cursor == len);
            if (insert_bytes_at_cursor(buffer, &len, &cursor, inline_punct,
                                       inline_punct_len)) {
                if (sp_active) {
                    if (at_end && sp_units.count < kMaxSpUnits &&
                        sp_units.typed_len + inline_punct_raw_len <=
                            kMaxBuffer) {
                        for (uint32_t i = 0; i < inline_punct_raw_len; ++i)
                            sp_units.typed[sp_units.typed_len++] =
                                inline_punct_raw[i];
                        sp_units.plen[sp_units.count] =
                            static_cast<uint8_t>(inline_punct_len);
                        sp_units.klen[sp_units.count] =
                            static_cast<uint8_t>(inline_punct_raw_len);
                        ++sp_units.count;
                    } else {
                        sp_units.count = 0;
                        sp_units.typed_len = 0;
                    }
                }
            }
            handled = true;
        } else {
            const char* text = nullptr;
            uint32_t text_len = 0;
            if (frame.event_text(&text, &text_len)) {
                const bool at_end = (cursor == len);
                const bool allow_inline_digit = (len > 0 || lp.count > 0);
                handled = append(buffer, &len, &cursor, text, text_len,
                                 allow_inline_digit);
                if (handled && sp_active) {
                    if (at_end && sp_units.count < kMaxSpUnits &&
                        sp_units.typed_len + text_len <= kMaxBuffer) {
                        for (uint32_t i = 0; i < text_len; ++i)
                            sp_units.typed[sp_units.typed_len++] = text[i];
                        sp_units.plen[sp_units.count] =
                            static_cast<uint8_t>(text_len);
                        sp_units.klen[sp_units.count] =
                            static_cast<uint8_t>(text_len);
                        ++sp_units.count;
                    } else {
                        sp_units.count = 0;
                        sp_units.typed_len = 0;
                    }
                } else if (!handled && (len >= kMaxBuffer) && text_len > 0 &&
                           (ascii_alpha(text[0]) || text[0] == '\'' ||
                            (allow_inline_digit && text[0] >= '0' &&
                             text[0] <= '9'))) {
                    /* Clamp cleanly at buffer ceiling instead of leaking raw ASCII into host app */
                    handled = true;
                }
            }
        }
    }

    Correction& correction = g_correction;
    correction = Correction{};
    const char* neighbour = nullptr;
    uint32_t neighbour_len = 0;
    frame.event.text("neighbour", &neighbour, &neighbour_len);

    MapView state_view = MapView::of(frame.root.get("state"));
    const bool has_state_buf = state_view.valid && state_view.get("buf").valid();
    if (!has_state_buf && (is_text || is_key) && !commit_phase &&
        !shuangpin_consumed && !sp_active) {
        const char* incoming = nullptr;
        uint32_t incoming_len = 0;
        if (frame.event_text(&incoming, &incoming_len) && incoming_len > 0 &&
            incoming_len <= kMaxBuffer) {
            bool pure = true;
            const bool v_body =
                lower_ascii(incoming[0]) == 'v' &&
                (incoming_len == 1 || !ascii_alpha(incoming[1]));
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
            if (pure && action_len == 0) {
                Buffer b(buffer, kMaxBuffer);
                for (uint32_t i = 0; i < incoming_len; ++i)
                    b.append(incoming[i]);
                len = b.len;
                cursor = len;
            }
        }
    }

    const bool shape_mode =
        !sp_active && len >= 2 && (buffer[0] == 'u' || buffer[0] == '`');
    bool has_upper_or_non_alpha = false;
    for (uint32_t i = 0; i < len; ++i) {
        if ((buffer[i] >= 'A' && buffer[i] <= 'Z') ||
            (!ascii_alpha(buffer[i]) && buffer[i] != '\'')) {
            has_upper_or_non_alpha = true;
            break;
        }
    }
    if (g_auto_correct && len > 0 && !shape_mode && !has_upper_or_non_alpha &&
        sp_half_py_len == 0)
        correct(buffer, len, neighbour, neighbour_len, &correction);

    return respond(out, cap, out_len, buffer, len, cursor, buffer, len,
                   correction.valid ? &correction : nullptr, handled,
                   commit_phase, &lp, sp_half_py, sp_half_py_len, sp_active,
                   &sp_units, sp_half_raw, sp_half_raw_len, paging_blocked);
}

PIME_EXPORT pime_status pime_on_event(const uint8_t* in, uint32_t in_len,
                                      uint8_t* out, uint32_t cap,
                                      uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    g_soft.count = 0;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;
    char* buffer = g_main_buf;
    const uint32_t len = load_buffer(frame, buffer);
    return respond(out, cap, out_len, buffer, len, load_cursor(frame, len),
                   buffer, len, nullptr, false, false);
}

PIME_EXPORT void pime_shutdown(void) {
    g_auto_correct = true;
    g_tap_correct = true;
    g_segment_preedit = false;
}

PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"
