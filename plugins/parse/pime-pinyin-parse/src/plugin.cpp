/*
 * pime-pinyin-parse: full-pinyin segmentation with typo correction.
 *
 * State: { buf: text, cur: uint } — the letters typed so far (unbounded dynamic
 * buffer) and the caret offset inside them. The caret is moved with left/right
 * and letters/backspace edit at it, so the preedit is an ordinary editable
 * field of arbitrary length.
 *
 * Workspace out:
 *   raw        corrected letter stream consumed by translate
 *   input      original letter stream (what the user typed)
 *   syllables  display segmentation of `raw`
 *   marks      correction marks [{type, start, end}] (offsets into `input`)
 *
 * All buffers (main composition, URL strip, Shuangpin unit vectors, locked
 * partial-selection prefix, syllable DP/segmentation, display preedit) are
 * 100% dynamically heap-allocated via `DynBuf<T>` with zero hardcoded caps.
 */
#include <pime/plugin_api.h>

#include <pimeplug/memory.hpp>

#include <pimeplug/cbor.hpp>
#include <pimeplug/commands.hpp>
#include <pimeplug/pinyin.hpp>
#include <pimeplug/text.hpp>

using namespace pimeplug;

namespace {

constexpr uint32_t kScratchBytes = 32768;
constexpr uint32_t kCorrectBuf = 64;
constexpr uint32_t kMaxMarks = 8;
constexpr uint32_t kMaxAlts = 8;
constexpr uint32_t kMaxSoftAlts = 48;
constexpr uint32_t kSoftMaxLen = 20;
constexpr uint32_t kCorrectLimit = 24;
constexpr uint32_t kMaxSyllable = 6;
constexpr uint32_t kMaxSearchNodes = 8000;

alignas(8) uint8_t g_scratch[kScratchBytes];

bool g_auto_correct = true;
bool g_tap_correct = true;
bool g_segment_preedit = false;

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
DynBuf<uint32_t> g_dp_buf;
DynBuf<uint8_t> g_complete_buf;
DynBuf<uint8_t> g_reach_buf;
DynBuf<char> g_corr_lower;
DynBuf<Segment> g_corr_segs;
DynBuf<char> g_cut_low_run;
DynBuf<Segment> g_cut_segs;
DynBuf<uint32_t> g_cuts_buf;
DynBuf<char> g_eff_buf;
DynBuf<char> g_eff_orig;
DynBuf<char> g_eff_typed;
DynBuf<char> g_lower_buf;
DynBuf<Segment> g_segments;
DynBuf<Segment> g_disp_segs;
DynBuf<char> g_comp_buf;

/* Minimum complete syllables needed to partition `buffer[0..len)`, or 0 when
 * no complete syllable partition exists. Uses dynamic 32-bit DP so syllable
 * count never overflows at 255 or truncates at 512 bytes. */
uint32_t min_syllable_count(const char* buffer, uint32_t len) {
    if (len == 0) return 0;
    constexpr uint32_t kInf = 0xffffffffu;
    if (!g_dp_buf.resize(len + 1u)) return 0;
    uint32_t* dp = g_dp_buf.data;
    dp[0] = 0;
    for (uint32_t i = 1; i <= len; ++i) dp[i] = kInf;
    for (uint32_t i = 0; i < len; ++i) {
        if (dp[i] == kInf) continue;
        if (buffer[i] == '\'') {
            if (dp[i] < dp[i + 1]) dp[i + 1] = dp[i];
            continue;
        }
        uint32_t limit = len - i;
        if (limit > kMaxSyllable) limit = kMaxSyllable;
        for (uint32_t n = 1; n <= limit; ++n) {
            if (is_syllable_fast(buffer + i, n) && dp[i] + 1u < dp[i + n])
                dp[i + n] = dp[i] + 1u;
        }
    }
    return dp[len] == kInf ? 0 : dp[len];
}

uint32_t segment(const char* buffer, uint32_t len, DynBuf<Segment>* out,
                 bool* complete) {
    out->clear();
    if (len == 0) {
        if (complete) *complete = false;
        return 0;
    }
    if (!g_complete_buf.resize_zero(len + 1u)) {
        if (complete) *complete = false;
        return 0;
    }
    uint8_t* complete_from = g_complete_buf.data;
    complete_from[len] = 1;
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
                complete_from[p] = 1;
                break;
            }
        }
    }

    uint32_t i = 0;
    bool all = true;
    while (i < len) {
        if (buffer[i] == '\'') {
            ++i;
            continue;
        }
        uint32_t best = 0;
        uint32_t limit = len - i;
        if (limit > kMaxSyllable) limit = kMaxSyllable;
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
        out->push(Segment{i, i + best, type});
        i += best;
    }
    if (complete) *complete = all && i >= len;
    return out->len;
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

bool acceptable(const char* buffer, uint32_t len) {
    if (!g_reach_buf.resize_zero(len + 1u)) return false;
    uint8_t* reachable = g_reach_buf.data;
    reachable[0] = 1;
    for (uint32_t i = 0; i <= len; ++i) {
        if (!reachable[i]) continue;
        uint32_t limit = len - i;
        if (limit > kMaxSyllable) limit = kMaxSyllable;
        for (uint32_t n = 1; n <= limit; ++n) {
            if (is_syllable_fast(buffer + i, n)) reachable[i + n] = 1;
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

uint8_t rank_of(uint8_t type) {
    switch (type) {
        case 1: return 2;
        case 4: return 3;
        case 2: return 4;
        case 3: return 5;
        default: return 5;
    }
}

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

    for (uint32_t c = 1; c <= avail && c <= kMaxSyllable; ++c)
        if (is_syllable_fast(input_ + pos, c))
            emit(pos, input_ + pos, c, 0, 0, 0, c);

    if (edit_count_ >= limit) return;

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
    for (uint32_t i = 1; i < len; ++i) {
        if (lower[i] != lower[i - 1]) continue;
        uint32_t n = 0;
        for (uint32_t k = 0; k < len; ++k)
            if (k != i) cand[n++] = lower[k];
        const uint32_t syls = min_syllable_count(cand, n);
        if (syls > 0 && syls < raw_syls)
            push_soft(lower, len, cand, n, 1200);
    }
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

    if (!g_corr_lower.resize(len)) return false;
    char* lower_buf = g_corr_lower.data;
    for (uint32_t i = 0; i < len; ++i) lower_buf[i] = lower_ascii(buffer[i]);

    if (fully_segmented(lower_buf, len)) {
        collect_soft_corrections(lower_buf, len, alt);
        return false;
    }

    if (g_tap_correct && alt &&
        neighbour_correction(lower_buf, len, alt, out))
        return true;

    bool has_vowel = false;
    for (uint32_t i = 0; i < len; ++i)
        if (is_vowel(lower_buf[i])) has_vowel = true;
    if (!has_vowel) return false;

    if (acceptable(lower_buf, len)) {
        if (!g_tap_correct) return false;
        bool comp = false;
        const uint32_t seg_count =
            segment(lower_buf, len, &g_corr_segs, &comp);
        if (comp || seg_count < 2) return false;
        if (seg_count == 2) {
            bool tail_vowel = false;
            for (uint32_t i = g_corr_segs[1].start; i < g_corr_segs[1].end; ++i)
                if (is_vowel(lower_buf[i])) tail_vowel = true;
            if (!tail_vowel) return false;
            CorrectionSearch tail2(lower_buf, len, 1, alt, false, true, 2, 0,
                                   out);
            tail2.run();
            return out->valid;
        }
        const uint32_t min_start = g_corr_segs[seg_count - 2].start;
        CorrectionSearch tail_search(lower_buf, len, 1, alt, true, true,
                                     seg_count - 1, min_start, out);
        tail_search.run();
        return out->valid;
    }

    uint32_t letters = count_letters(lower_buf, len);
    uint32_t budget = letters / 3;
    if (budget < 1) budget = 1;
    if (budget > 3) budget = 3;
    CorrectionSearch search(lower_buf, len, budget, g_tap_correct ? alt : 0,
                            true, false, 0, 0, out);
    search.run();
    return out->valid;
}

uint32_t load_buffer(const Frame& frame, DynBuf<char>* buffer) {
    buffer->clear();
    MapView state = MapView::of(frame.root.get("state"));
    const char* text = nullptr;
    uint32_t len = 0;
    if (!state.valid || !state.text("buf", &text, &len) || len == 0) {
        buffer->reserve(1);
        return 0;
    }
    if (!buffer->assign(text, len)) return 0;
    return buffer->len;
}

uint32_t load_cursor(const Frame& frame, uint32_t len) {
    MapView state = MapView::of(frame.root.get("state"));
    uint64_t value = 0;
    if (state.valid && state.uint("cur", &value) && value <= len)
        return static_cast<uint32_t>(value);
    return len;
}

bool insert_bytes_at_cursor(DynBuf<char>* buf, uint32_t* cursor,
                            const char* ins, uint32_t ins_len) {
    if (!ins || ins_len == 0) return false;
    if (!buf->reserve(buf->len + ins_len)) return false;
    const uint32_t at = *cursor <= buf->len ? *cursor : buf->len;
    if (at < buf->len) {
        memmove(buf->data + at + ins_len, buf->data + at, buf->len - at);
    }
    memcpy(buf->data + at, ins, ins_len);
    buf->len += ins_len;
    *cursor = at + ins_len;
    return true;
}

bool append(DynBuf<char>* buf, uint32_t* cursor, const char* text,
            uint32_t text_len, bool allow_inline_digit = false) {
    bool changed = false;
    for (uint32_t i = 0; i < text_len; ++i) {
        const char c = text[i];
        const char lc = lower_ascii(c);
        const bool letter = (lc >= 'a' && lc <= 'z') || (buf->len > 0 && c == '\'');
        const bool v_body =
            buf->len > 0 && lower_ascii(buf->data[0]) == 'v' &&
            (buf->len == 1 || !ascii_alpha(buf->data[1])) &&
            ((lc >= '0' && lc <= '9') ||
             (c == '+' || c == '-' || c == '*' || c == '/' ||
              c == '(' || c == ')' || c == '%' || c == '^' ||
              c == '.' || c == '='));
        const bool inline_digit =
            allow_inline_digit && (lc >= '0' && lc <= '9');
        if (letter || v_body || inline_digit) {
            if (insert_bytes_at_cursor(buf, cursor, &c, 1)) {
                changed = true;
            }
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

bool erase_at(DynBuf<char>* buf, uint32_t* cursor, bool before) {
    if (before) {
        if (*cursor == 0 || buf->len == 0) return false;
        const uint32_t start = prev_utf8_offset(buf->data, *cursor);
        const uint32_t span = *cursor - start;
        if (start + span < buf->len) {
            memmove(buf->data + start, buf->data + start + span,
                    buf->len - (start + span));
        }
        buf->len -= span;
        *cursor = start;
        return true;
    }
    if (*cursor >= buf->len) return false;
    const uint32_t end = next_utf8_offset(buf->data, buf->len, *cursor);
    const uint32_t span = end - *cursor;
    if (*cursor + span < buf->len) {
        memmove(buf->data + *cursor, buf->data + *cursor + span,
                buf->len - (*cursor + span));
    }
    buf->len -= span;
    return true;
}

uint32_t collect_syllable_cuts(const char* buffer, uint32_t len,
                               DynBuf<uint32_t>* cuts) {
    cuts->clear();
    cuts->push(0);
    uint32_t i = 0;
    while (i < len) {
        if (buffer[i] == '\'') {
            ++i;
            if (i <= len && cuts->data[cuts->len - 1] != i) cuts->push(i);
            continue;
        }
        if (ascii_alpha(buffer[i])) {
            const uint32_t run_start = i;
            g_cut_low_run.clear();
            while (i < len && ascii_alpha(buffer[i])) {
                g_cut_low_run.push(lower_ascii(buffer[i++]));
            }
            bool comp = false;
            const uint32_t sc = segment(g_cut_low_run.data, g_cut_low_run.len,
                                        &g_cut_segs, &comp);
            for (uint32_t s = 0; s < sc; ++s) {
                const uint32_t cut = run_start + g_cut_segs[s].end;
                if (cuts->data[cuts->len - 1] != cut) cuts->push(cut);
            }
            if (cuts->data[cuts->len - 1] != i) cuts->push(i);
        } else if (buffer[i] >= '0' && buffer[i] <= '9') {
            while (i < len && ((buffer[i] >= '0' && buffer[i] <= '9') ||
                               buffer[i] == '.'))
                ++i;
            if (cuts->data[cuts->len - 1] != i) cuts->push(i);
        } else {
            i = next_utf8_offset(buffer, len, i);
            if (cuts->data[cuts->len - 1] != i) cuts->push(i);
        }
    }
    if (cuts->data[cuts->len - 1] != len) cuts->push(len);
    return cuts->len;
}

uint32_t prev_syllable_offset(const char* buffer, uint32_t len,
                              uint32_t cursor) {
    if (cursor == 0 || len == 0) return 0;
    const uint32_t nc = collect_syllable_cuts(buffer, len, &g_cuts_buf);
    uint32_t best = 0;
    for (uint32_t i = 0; i < nc; ++i) {
        if (g_cuts_buf[i] < cursor) best = g_cuts_buf[i];
        else break;
    }
    return best;
}

uint32_t next_syllable_offset(const char* buffer, uint32_t len,
                              uint32_t cursor) {
    if (cursor >= len) return len;
    const uint32_t nc = collect_syllable_cuts(buffer, len, &g_cuts_buf);
    for (uint32_t i = 0; i < nc; ++i) {
        if (g_cuts_buf[i] > cursor) return g_cuts_buf[i];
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

bool load_url(const Frame& frame, DynBuf<char>* url, bool* active) {
    url->clear();
    *active = false;
    MapView state = MapView::of(frame.root.get("state"));
    if (!state.valid) return false;
    bool flag = false;
    if (!state.boolean("uact", &flag) || !flag) return false;
    const char* text = nullptr;
    uint32_t n = 0;
    if (state.text("url", &text, &n) && text && n > 0) {
        url->assign(text, n);
    } else {
        url->reserve(1);
    }
    *active = true;
    return true;
}

void pop_utf8(DynBuf<char>* url) {
    if (url->len == 0) return;
    uint32_t i = url->len - 1;
    while (i > 0 && (static_cast<unsigned char>(url->data[i]) & 0xC0) == 0x80)
        --i;
    url->len = i;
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
    const char* safe_url = url ? url : "";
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
    w.text(safe_url, active ? len : 0);
    w.key("workspace");
    w.map(0);
    w.key("handled");
    w.boolean(handled);
    w.key("commands");
    w.array(cmd_count);
    if (commit) cmd_commit(w, safe_url, len);
    if (strip) cmd_strip(w, active ? safe_url : "", active ? len : 0);
    if (clear_composition) cmd_set_composition(w, "", 0, 0);
    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

pime_status process_url(const Frame& frame, uint8_t* out, uint32_t cap,
                        uint32_t* out_len, DynBuf<char>* url, bool sp_active,
                        bool* exit_to_pinyin) {
    if (exit_to_pinyin) *exit_to_pinyin = false;
    const char* type = nullptr;
    uint32_t type_len = 0;
    const bool has_type = frame.event.text("type", &type, &type_len);
    if (has_type && text_is(type, type_len, "reset")) {
        return respond_url(out, cap, out_len, url->data, 0, false, true, false,
                           true, true);
    }
    if (has_type && text_is(type, type_len, "focus")) {
        bool focused = true;
        frame.event.boolean("focused", &focused);
        if (!focused) {
            return respond_url(out, cap, out_len, url->data, url->len, false,
                               false, true, true, false);
        }
        return respond_url(out, cap, out_len, url->data, url->len, true, false,
                           false, false, false);
    }
    const bool is_key = has_type && text_is(type, type_len, "key");
    const bool is_text = has_type && text_is(type, type_len, "text");
    if (!is_key && !is_text)
        return respond_url(out, cap, out_len, url->data, url->len, true, false,
                           false, false, false);

    const char* action = nullptr;
    uint32_t action_len = 0;
    span_text(frame.workspace_value("plugin/pime-keymap-default/action"),
              &action, &action_len);
    if (text_is(action, action_len, "escape")) {
        return respond_url(out, cap, out_len, url->data, 0, false, true, false,
                           true, false);
    }
    if (text_is(action, action_len, "backspace")) {
        pop_utf8(url);
        if (!sp_active && url->len > 0 && exit_to_pinyin) {
            bool still_url = false;
            for (uint32_t i = 0; i < url->len; ++i) {
                if (url->data[i] == '.' || url->data[i] == ':') {
                    still_url = true;
                    break;
                }
            }
            if (!still_url) {
                *exit_to_pinyin = true;
                return PIME_OK;
            }
        }
        return respond_url(out, cap, out_len, url->data, url->len, url->len > 0,
                           true, false, true, false);
    }
    const char* text = nullptr;
    uint32_t text_len = 0;
    if (frame.event.text("text", &text, &text_len) && text_len > 0 &&
        static_cast<unsigned char>(text[0]) > 0x20 &&
        static_cast<unsigned char>(text[0]) != 0x7F) {
        url->append(text, text_len);
        return respond_url(out, cap, out_len, url->data, url->len, true, true,
                           false, true, false);
    }
    if (url_terminator(action, action_len)) {
        return respond_url(out, cap, out_len, url->data, url->len, false, false,
                           true, true, false);
    }
    return respond_url(out, cap, out_len, url->data, url->len, true, false,
                       false, false, false);
}

struct SpUnits {
    DynBuf<char> typed;
    DynBuf<uint32_t> plen;
    DynBuf<uint32_t> klen;

    uint32_t count() const { return plen.len; }
    void clear() {
        typed.clear();
        plen.clear();
        klen.clear();
    }
    void release() {
        typed.release();
        plen.release();
        klen.release();
    }
};

struct LockedPrefix {
    DynBuf<char> text;
    DynBuf<char> raw;
    DynBuf<uint32_t> tlen;
    DynBuf<uint32_t> rlen;
    DynBuf<char> typed;
    DynBuf<uint32_t> klen;
    DynBuf<uint32_t> ucnt;
    DynBuf<uint32_t> uplen;
    DynBuf<uint32_t> uklen;

    uint32_t count() const { return tlen.len; }
    uint32_t utotal() const { return uplen.len; }
    void clear() {
        text.clear();
        raw.clear();
        tlen.clear();
        rlen.clear();
        typed.clear();
        klen.clear();
        ucnt.clear();
        uplen.clear();
        uklen.clear();
    }
    void release() {
        text.release();
        raw.release();
        tlen.release();
        rlen.release();
        typed.release();
        klen.release();
        ucnt.release();
        uplen.release();
        uklen.release();
    }
};

DynBuf<char> g_url_buf;
DynBuf<char> g_main_buf;
DynBuf<char> g_sp_url_probe;
LockedPrefix g_lp;
SpUnits g_sp_units;
Correction g_correction;

void load_sp_units(const Frame& frame, SpUnits* sp) {
    sp->clear();
    MapView state = MapView::of(frame.root.get("state"));
    if (!state.valid) return;
    const char* kt = nullptr;
    uint32_t kl = 0;
    if (!state.text("typed", &kt, &kl)) return;
    ArrayView pa = ArrayView::of(state.get("sp_plen"));
    ArrayView ka = ArrayView::of(state.get("sp_klen"));
    if (!pa.valid || !ka.valid || pa.count != ka.count) return;
    if (!sp->typed.assign(kt, kl)) return;
    const uint32_t n_units = static_cast<uint32_t>(pa.count);
    if (!sp->plen.resize(n_units) || !sp->klen.resize(n_units)) {
        sp->clear();
        return;
    }
    auto pc = pa.cursor();
    auto kc = ka.cursor();
    uint32_t ksum = 0;
    for (uint32_t i = 0; i < n_units; ++i) {
        uint64_t pv = 0, kv = 0;
        Span ps, ks;
        if (!pc.next(&ps) || !kc.next(&ks) || !span_uint(ps, &pv) ||
            !span_uint(ks, &kv)) {
            sp->clear();
            return;
        }
        sp->plen[i] = static_cast<uint32_t>(pv);
        sp->klen[i] = static_cast<uint32_t>(kv);
        ksum += sp->klen[i];
    }
    if (ksum != sp->typed.len) {
        sp->clear();
    }
}

void load_locked(const Frame& frame, LockedPrefix* lp) {
    lp->clear();
    MapView state = MapView::of(frame.root.get("state"));
    if (!state.valid) return;
    const char* t = nullptr;
    uint32_t tl = 0;
    const char* r = nullptr;
    uint32_t rl = 0;
    if (!state.text("locked", &t, &tl) || tl == 0) return;
    if (!state.text("locked_raw", &r, &rl)) return;
    ArrayView ta = ArrayView::of(state.get("locked_tlen"));
    ArrayView ra = ArrayView::of(state.get("locked_rlen"));
    if (!ta.valid || !ra.valid || ta.count == 0 || ta.count != ra.count) return;
    const uint32_t n_segs = static_cast<uint32_t>(ta.count);
    if (!lp->text.assign(t, tl) || !lp->raw.assign(r, rl) ||
        !lp->tlen.resize(n_segs) || !lp->rlen.resize(n_segs) ||
        !lp->klen.resize_zero(n_segs) || !lp->ucnt.resize_zero(n_segs)) {
        lp->clear();
        return;
    }
    auto tc = ta.cursor();
    auto rc = ra.cursor();
    uint32_t tsum = 0;
    uint32_t rsum = 0;
    for (uint32_t i = 0; i < n_segs; ++i) {
        uint64_t tv = 0, rv = 0;
        Span ts, rs;
        if (!tc.next(&ts) || !rc.next(&rs) || !span_uint(ts, &tv) ||
            !span_uint(rs, &rv)) {
            lp->clear();
            return;
        }
        lp->tlen[i] = static_cast<uint32_t>(tv);
        lp->rlen[i] = static_cast<uint32_t>(rv);
        tsum += lp->tlen[i];
        rsum += lp->rlen[i];
    }
    if (tsum != lp->text.len || rsum != lp->raw.len) {
        lp->clear();
        return;
    }

    const char* kt = nullptr;
    uint32_t kl = 0;
    ArrayView ka = ArrayView::of(state.get("locked_klen"));
    ArrayView ua = ArrayView::of(state.get("locked_ucnt"));
    ArrayView upa = ArrayView::of(state.get("locked_uplen"));
    ArrayView uka = ArrayView::of(state.get("locked_uklen"));
    if (state.text("locked_typed", &kt, &kl) && kl > 0 &&
        ka.valid && ua.valid && ka.count == n_segs && ua.count == n_segs &&
        upa.valid && uka.valid && upa.count == uka.count) {
        const uint32_t n_up = static_cast<uint32_t>(upa.count);
        auto kc = ka.cursor();
        auto uc = ua.cursor();
        uint32_t ksum = 0, usum = 0;
        bool ok = lp->typed.assign(kt, kl) &&
                  lp->uplen.resize(n_up) &&
                  lp->uklen.resize(n_up);
        for (uint32_t i = 0; ok && i < n_segs; ++i) {
            uint64_t kv = 0, uv = 0;
            Span ks, us;
            if (!kc.next(&ks) || !uc.next(&us) || !span_uint(ks, &kv) ||
                !span_uint(us, &uv)) {
                ok = false;
                break;
            }
            lp->klen[i] = static_cast<uint32_t>(kv);
            lp->ucnt[i] = static_cast<uint32_t>(uv);
            ksum += lp->klen[i];
            usum += lp->ucnt[i];
        }
        if (ok && ksum == kl && usum == n_up) {
            auto upc = upa.cursor();
            auto ukc = uka.cursor();
            for (uint32_t i = 0; i < n_up; ++i) {
                uint64_t pv = 0, kv = 0;
                Span ps, ks;
                if (!upc.next(&ps) || !ukc.next(&ks) || !span_uint(ps, &pv) ||
                    !span_uint(ks, &kv)) {
                    ok = false;
                    break;
                }
                lp->uplen[i] = static_cast<uint32_t>(pv);
                lp->uklen[i] = static_cast<uint32_t>(kv);
            }
        } else {
            ok = false;
        }
        if (!ok) {
            lp->typed.clear();
            lp->uplen.clear();
            lp->uklen.clear();
        }
    }
}

uint32_t reverse_fullwidth_to_ascii(const char* src, uint32_t src_len,
                                    DynBuf<char>* dst,
                                    bool* out_had_non_ascii) {
    dst->clear();
    if (!src || src_len == 0) {
        if (out_had_non_ascii) *out_had_non_ascii = false;
        return 0;
    }
    dst->reserve(src_len);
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
    while (i < src_len) {
        const uint8_t b = static_cast<uint8_t>(src[i]);
        if (b < 0x80) {
            dst->push(src[i++]);
            continue;
        }
        had_non_ascii = true;
        bool matched = false;
        for (const auto& r : kRev) {
            if (i + r.ulen <= src_len &&
                Frame::equal(src + i, r.ulen, r.utf8, r.ulen)) {
                dst->push(r.ascii);
                i += r.ulen;
                matched = true;
                break;
            }
        }
        if (!matched) {
            const uint32_t next = next_utf8_offset(src, src_len, i);
            dst->append(src + i, next - i);
            i = next;
        }
    }
    if (out_had_non_ascii) *out_had_non_ascii = had_non_ascii;
    return dst->len;
}

uint32_t unlock_last_segment(LockedPrefix* lp, DynBuf<char>* buf,
                             bool sp_active, SpUnits* sp_units) {
    if (!lp || lp->count() == 0) return 0;
    const uint32_t last = lp->count() - 1u;
    const uint32_t tl = lp->tlen[last];
    const uint32_t rl = lp->rlen[last];
    lp->tlen.len = last;
    lp->rlen.len = last;
    lp->text.len = lp->text.len >= tl ? (lp->text.len - tl) : 0;
    lp->raw.len = lp->raw.len >= rl ? (lp->raw.len - rl) : 0;

    if (rl > 0 && buf->reserve(buf->len + rl)) {
        if (buf->len > 0) {
            memmove(buf->data + rl, buf->data, buf->len);
        }
        memcpy(buf->data, lp->raw.data + lp->raw.len, rl);
        buf->len += rl;
    }

    if (sp_active && sp_units && lp->typed.len > 0 && last < lp->ucnt.len &&
        lp->ucnt[last] > 0) {
        const uint32_t kl = lp->klen[last];
        const uint32_t uc = lp->ucnt[last];
        lp->klen.len = last;
        lp->ucnt.len = last;
        lp->typed.len = lp->typed.len >= kl ? (lp->typed.len - kl) : 0;
        const uint32_t new_utotal =
            lp->uplen.len >= uc ? (lp->uplen.len - uc) : 0;
        if (kl > 0 && sp_units->typed.reserve(sp_units->typed.len + kl)) {
            if (sp_units->typed.len > 0) {
                memmove(sp_units->typed.data + kl, sp_units->typed.data,
                        sp_units->typed.len);
            }
            memcpy(sp_units->typed.data, lp->typed.data + lp->typed.len, kl);
            sp_units->typed.len += kl;
        }
        const uint32_t prev_ucnt = sp_units->count();
        if (uc > 0 && sp_units->plen.reserve(prev_ucnt + uc) &&
            sp_units->klen.reserve(prev_ucnt + uc)) {
            if (prev_ucnt > 0) {
                memmove(sp_units->plen.data + uc, sp_units->plen.data,
                        prev_ucnt * sizeof(uint32_t));
                memmove(sp_units->klen.data + uc, sp_units->klen.data,
                        prev_ucnt * sizeof(uint32_t));
            }
            memcpy(sp_units->plen.data, lp->uplen.data + new_utotal,
                   uc * sizeof(uint32_t));
            memcpy(sp_units->klen.data, lp->uklen.data + new_utotal,
                   uc * sizeof(uint32_t));
            sp_units->plen.len = prev_ucnt + uc;
            sp_units->klen.len = prev_ucnt + uc;
        }
        lp->uplen.len = new_utotal;
        lp->uklen.len = new_utotal;
    } else if (last < lp->klen.len) {
        lp->klen.len = last;
        lp->ucnt.len = last;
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
                    bool paging_blocked = false,
                    bool clear_strip = false) {
    const char* safe_buf = buffer ? buffer : "";
    const char* safe_orig = original ? original : "";
    const bool has_sp_pending =
        !commit_phase && sp_half_py && sp_half_py_len > 0;

    g_eff_buf.assign(safe_buf, len);
    if (has_sp_pending) g_eff_buf.append(sp_half_py, sp_half_py_len);
    const char* eff_buf = g_eff_buf.data ? g_eff_buf.data : "";
    const uint32_t eff_len = g_eff_buf.len;

    g_eff_orig.assign(safe_orig, original_len);
    if (has_sp_pending) g_eff_orig.append(sp_half_py, sp_half_py_len);
    const char* eff_orig = g_eff_orig.data ? g_eff_orig.data : "";
    const uint32_t eff_orig_len = g_eff_orig.len;

    g_eff_typed.clear();
    bool had_non_ascii_punct = false;
    if (sp_active) {
        if (sp_units && sp_units->typed.len > 0) {
            reverse_fullwidth_to_ascii(sp_units->typed.data,
                                       sp_units->typed.len, &g_eff_typed,
                                       nullptr);
        } else {
            reverse_fullwidth_to_ascii(safe_buf, len, &g_eff_typed, nullptr);
        }
        if (!commit_phase && sp_half_raw && sp_half_raw_len > 0) {
            g_eff_typed.append(sp_half_raw, sp_half_raw_len);
        } else if (has_sp_pending) {
            g_eff_typed.append(sp_half_py, sp_half_py_len);
        }
    } else if (eff_len > 0) {
        reverse_fullwidth_to_ascii(eff_buf, eff_len, &g_eff_typed,
                                   &had_non_ascii_punct);
    }
    const char* eff_typed = g_eff_typed.data ? g_eff_typed.data : "";
    const uint32_t eff_typed_len = g_eff_typed.len;

    bool complete = false;
    g_lower_buf.resize(eff_len);
    for (uint32_t i = 0; i < eff_len; ++i)
        g_lower_buf[i] = lower_ascii(eff_buf[i]);
    uint32_t segment_count =
        segment(g_lower_buf.data, eff_len, &g_segments, &complete);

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
        g_segments.clear();
        if (eff_len > 0) {
            g_segments.push(Segment{0, eff_len, 0});
        }
        segment_count = g_segments.len;
    }

    const bool has_locked = lp && lp->count() > 0 && lp->text.len > 0;
    const bool has_sp_state =
        !commit_phase && sp_active && sp_units && sp_units->count() > 0;
    const bool has_locked_sp =
        !commit_phase && has_locked && lp->typed.len > 0;
    Writer w(out, cap);
    w.map(4);
    w.key("state");
    w.map(2u + ((!commit_phase && has_locked) ? 4u : 0u) +
          (has_sp_state ? 3u : 0u) + (has_locked_sp ? 5u : 0u));
    w.key("buf");
    w.text(safe_orig, commit_phase ? 0 : original_len);
    w.key("cur");
    w.u64(commit_phase ? 0 : cursor);
    if (!commit_phase && has_locked) {
        w.key("locked");
        w.text(lp->text.data, lp->text.len);
        w.key("locked_raw");
        w.text(lp->raw.data ? lp->raw.data : "", lp->raw.len);
        w.key("locked_tlen");
        w.array(lp->count());
        for (uint32_t i = 0; i < lp->count(); ++i) w.u64(lp->tlen[i]);
        w.key("locked_rlen");
        w.array(lp->count());
        for (uint32_t i = 0; i < lp->count(); ++i) w.u64(lp->rlen[i]);
    }
    if (has_sp_state) {
        w.key("typed");
        w.text(sp_units->typed.data, sp_units->typed.len);
        w.key("sp_plen");
        w.array(sp_units->count());
        for (uint32_t i = 0; i < sp_units->count(); ++i) w.u64(sp_units->plen[i]);
        w.key("sp_klen");
        w.array(sp_units->count());
        for (uint32_t i = 0; i < sp_units->count(); ++i) w.u64(sp_units->klen[i]);
    }
    if (has_locked_sp) {
        w.key("locked_typed");
        w.text(lp->typed.data, lp->typed.len);
        w.key("locked_klen");
        w.array(lp->count());
        for (uint32_t i = 0; i < lp->count(); ++i) w.u64(lp->klen[i]);
        w.key("locked_ucnt");
        w.array(lp->count());
        for (uint32_t i = 0; i < lp->count(); ++i) w.u64(lp->ucnt[i]);
        w.key("locked_uplen");
        w.array(lp->utotal());
        for (uint32_t i = 0; i < lp->utotal(); ++i) w.u64(lp->uplen[i]);
        w.key("locked_uklen");
        w.array(lp->utotal());
        for (uint32_t i = 0; i < lp->utotal(); ++i) w.u64(lp->uklen[i]);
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
        w.text(eff_buf + g_segments[i].start,
               g_segments[i].end - g_segments[i].start);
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
                              g_segments[0].type == 0;
    w.key("abbreviation");
    w.boolean(abbreviation);
    if (has_locked) {
        w.key("locked");
        w.text(lp->text.data, lp->text.len);
        w.key("locked_raw");
        w.text(lp->raw.data ? lp->raw.data : "", lp->raw.len);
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
        g_comp_buf.clear();
        const uint32_t lock_bytes = has_locked ? lp->text.len : 0;
        g_comp_buf.reserve(lock_bytes + eff_len * 2u + 8u);
        if (lock_bytes > 0) g_comp_buf.append(lp->text.data, lock_bytes);

        const bool is_shape_like =
            !sp_active && eff_len >= 2 &&
            (eff_buf[0] == 'u' || eff_buf[0] == '`');
        const bool use_spaced =
            g_segment_preedit && plain && !has_upper && !is_shape_like &&
            (segment_count >= 2 || (lock_bytes > 0 && eff_len > 0));

        uint32_t disp_cursor = lock_bytes + eff_cursor;
        g_disp_segs.resize(segment_count);
        if (!use_spaced || eff_len == 0) {
            g_comp_buf.append(eff_buf, eff_len);
            disp_cursor = lock_bytes + eff_cursor;
            for (uint32_t i = 0; i < segment_count; ++i) {
                g_disp_segs[i].start = lock_bytes + g_segments[i].start;
                g_disp_segs[i].end = lock_bytes + g_segments[i].end;
                g_disp_segs[i].type = g_segments[i].type;
            }
        } else {
            bool cursor_mapped = false;
            if (eff_cursor == 0) {
                disp_cursor = g_comp_buf.len;
                cursor_mapped = true;
            }
            uint32_t raw_pos = 0;
            for (uint32_t i = 0; i < segment_count; ++i) {
                bool had_apostrophe = false;
                while (raw_pos < g_segments[i].start) {
                    if (!cursor_mapped && raw_pos == eff_cursor) {
                        disp_cursor = g_comp_buf.len;
                        cursor_mapped = true;
                    }
                    if (eff_buf[raw_pos] == '\'') had_apostrophe = true;
                    g_comp_buf.push(eff_buf[raw_pos++]);
                }
                if (i > 0 && !had_apostrophe) {
                    const bool is_digraph_pair =
                        g_segments[i - 1].type == 2 && g_segments[i].type == 2 &&
                        (g_segments[i - 1].end - g_segments[i - 1].start) == 1 &&
                        (g_segments[i].end - g_segments[i].start) == 1 &&
                        g_segments[i - 1].end == g_segments[i].start &&
                        g_lower_buf[g_segments[i].start] == 'h' &&
                        (g_lower_buf[g_segments[i - 1].start] == 'z' ||
                         g_lower_buf[g_segments[i - 1].start] == 'c' ||
                         g_lower_buf[g_segments[i - 1].start] == 's');
                    if (!is_digraph_pair) {
                        g_comp_buf.push('\'');
                    }
                }
                g_disp_segs[i].start = g_comp_buf.len;
                g_disp_segs[i].type = g_segments[i].type;
                while (raw_pos < g_segments[i].end) {
                    if (!cursor_mapped && raw_pos == eff_cursor) {
                        disp_cursor = g_comp_buf.len;
                        cursor_mapped = true;
                    }
                    g_comp_buf.push(eff_buf[raw_pos++]);
                }
                g_disp_segs[i].end = g_comp_buf.len;
            }
            while (raw_pos < eff_len) {
                if (!cursor_mapped && raw_pos == eff_cursor) {
                    disp_cursor = g_comp_buf.len;
                    cursor_mapped = true;
                }
                g_comp_buf.push(eff_buf[raw_pos++]);
            }
            if (!cursor_mapped) disp_cursor = g_comp_buf.len;
        }

        const uint32_t total_segs =
            (lock_bytes > 0 ? 1u : 0u) + (eff_len > 0 ? segment_count : 0u);
        w.array(1u + (clear_strip ? 1u : 0u));
        if (clear_strip) cmd_strip(w, "", 0);
        w.map(4);
        w.key("type");
        w.text("set_composition");
        w.key("text");
        w.text(g_comp_buf.data ? g_comp_buf.data : "", g_comp_buf.len);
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
            w.key("type");
            w.u64(1);
        }
        for (uint32_t i = 0; i < segment_count && eff_len > 0; ++i) {
            w.map(3);
            w.key("start");
            w.u64(g_disp_segs[i].start);
            w.key("end");
            w.u64(g_disp_segs[i].end);
            w.key("type");
            w.u64(g_disp_segs[i].type);
        }
    } else if (handled) {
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

    bool sp_active = false;
    span_bool(frame.workspace_value("plugin/pime-shuangpin-standard/active"),
              &sp_active);

    bool url_active = false;
    bool exit_url_to_pinyin = false;
    if (load_url(frame, &g_url_buf, &url_active)) {
        const pime_status us = process_url(
            frame, out, cap, out_len, &g_url_buf, sp_active,
            &exit_url_to_pinyin);
        if (!exit_url_to_pinyin) return us;
    }

    uint32_t len = load_buffer(frame, &g_main_buf);
    uint32_t cursor = load_cursor(frame, len);
    LockedPrefix& lp = g_lp;
    load_locked(frame, &lp);
    SpUnits& sp_units = g_sp_units;
    load_sp_units(frame, &sp_units);
    bool handled = false;
    if (exit_url_to_pinyin) {
        g_main_buf.assign(g_url_buf.data, g_url_buf.len);
        len = g_main_buf.len;
        cursor = len;
        lp.clear();
        sp_units.clear();
        handled = true;
    }

    const char* type = nullptr;
    uint32_t type_len = 0;
    const bool has_type = frame.event.text("type", &type, &type_len);
    const bool is_key = has_type && text_is(type, type_len, "key");
    const bool is_text = has_type && text_is(type, type_len, "text");
    const bool is_candidate =
        has_type && text_is(type, type_len, "candidate");
    const bool is_partial_select =
        has_type && text_is(type, type_len, "partial_select");
    const bool is_inline_append =
        has_type && text_is(type, type_len, "inline_append");
    const bool is_replace_raw =
        has_type && text_is(type, type_len, "replace_raw");

    if (has_type && text_is(type, type_len, "reset"))
        return respond(out, cap, out_len, "", 0, 0, "", 0, nullptr, true, false,
                       nullptr);

    const char* action = nullptr;
    uint32_t action_len = 0;
    span_text(frame.workspace_value("plugin/pime-keymap-default/action"),
              &action, &action_len);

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
        const uint32_t prev_len = g_main_buf.len;
        if (!append(&g_main_buf, &cursor, syllable, syllable_len)) return;
        const uint32_t added_plen = g_main_buf.len - prev_len;
        const char* pair = nullptr;
        uint32_t pair_len = 0;
        if (!span_text(
                frame.workspace_value("plugin/pime-shuangpin-standard/raw_pair"),
                &pair, &pair_len) ||
            pair_len == 0) {
            pair = syllable;
            pair_len = syllable_len;
        }
        if (sp_active && added_plen > 0) {
            sp_units.typed.append(pair, pair_len);
            sp_units.plen.push(added_plen);
            sp_units.klen.push(pair_len);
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
        const uint32_t prev_len = g_main_buf.len;
        if (!append(&g_main_buf, &cursor, fl_syl, fl_syl_len)) return;
        const uint32_t added_plen = g_main_buf.len - prev_len;
        const char* fl_raw = nullptr;
        uint32_t fl_raw_len = 0;
        if (!span_text(frame.workspace_value(
                           "plugin/pime-shuangpin-standard/flushed_raw"),
                       &fl_raw, &fl_raw_len) ||
            fl_raw_len == 0) {
            fl_raw = fl_syl;
            fl_raw_len = fl_syl_len;
        }
        if (sp_active && added_plen > 0) {
            sp_units.typed.append(fl_raw, fl_raw_len);
            sp_units.plen.push(added_plen);
            sp_units.klen.push(fl_raw_len);
        }
    };

    if (exit_url_to_pinyin) {
        /* Already restored g_main_buf from URL strip above. */
    } else if (is_replace_raw) {
        const char* rep_txt = nullptr;
        uint32_t rep_len = 0;
        if (frame.event_text(&rep_txt, &rep_len) && rep_len > 0) {
            g_main_buf.assign(rep_txt, rep_len);
            uint64_t rep_cur = rep_len;
            if (frame.event.uint("cursor", &rep_cur) && rep_cur <= rep_len) {
                cursor = static_cast<uint32_t>(rep_cur);
            } else {
                cursor = rep_len;
            }
            sp_units.clear();
            if (sp_active) {
                sp_units.typed.assign(rep_txt, rep_len);
                sp_units.plen.push(rep_len);
                sp_units.klen.push(rep_len);
            }
            sp_half_py = nullptr;
            sp_half_py_len = 0;
            sp_half_raw = nullptr;
            sp_half_raw_len = 0;
            handled = true;
            paging_blocked = true;
        }
    } else if (is_inline_append) {
        consume_flushed_sp();
        const char* app_txt = nullptr;
        uint32_t app_len = 0;
        if (frame.event_text(&app_txt, &app_len) && app_len > 0) {
            const bool at_end = (cursor == g_main_buf.len);
            if (insert_bytes_at_cursor(&g_main_buf, &cursor, app_txt, app_len)) {
                if (sp_active) {
                    if (at_end) {
                        sp_units.typed.append(app_txt, app_len);
                        sp_units.plen.push(app_len);
                        sp_units.klen.push(app_len);
                    } else {
                        sp_units.clear();
                    }
                }
                handled = true;
                paging_blocked = true;
            }
        }
    } else if (is_partial_select) {
        const char* sel_text = nullptr;
        uint32_t sel_len = 0;
        uint64_t sel_consumed = 0;
        if (frame.event.text("text", &sel_text, &sel_len) && sel_len > 0 &&
            frame.event.uint("consumed", &sel_consumed) && sel_consumed > 0) {
            uint32_t take = sel_consumed > g_main_buf.len
                                ? g_main_buf.len
                                : static_cast<uint32_t>(sel_consumed);
            if (take < g_main_buf.len && g_main_buf[take] == '\'') ++take;
            lp.text.append(sel_text, sel_len);
            lp.raw.append(g_main_buf.data, take);
            lp.tlen.push(sel_len);
            lp.rlen.push(take);

            if (sp_active && sp_units.count() > 0) {
                uint32_t p_acc = 0, k_acc = 0, u_take = 0;
                while (u_take < sp_units.count() &&
                       p_acc + sp_units.plen[u_take] <= take) {
                    p_acc += sp_units.plen[u_take];
                    k_acc += sp_units.klen[u_take];
                    ++u_take;
                }
                if (u_take > 0) {
                    lp.typed.append(sp_units.typed.data, k_acc);
                    lp.uplen.append(sp_units.plen.data, u_take);
                    lp.uklen.append(sp_units.klen.data, u_take);
                    lp.klen.push(k_acc);
                    lp.ucnt.push(u_take);
                    if (k_acc < sp_units.typed.len) {
                        memmove(sp_units.typed.data,
                                sp_units.typed.data + k_acc,
                                sp_units.typed.len - k_acc);
                    }
                    sp_units.typed.len -= k_acc;
                    const uint32_t u_rem = sp_units.count() - u_take;
                    if (u_rem > 0) {
                        memmove(sp_units.plen.data,
                                sp_units.plen.data + u_take,
                                u_rem * sizeof(uint32_t));
                        memmove(sp_units.klen.data,
                                sp_units.klen.data + u_take,
                                u_rem * sizeof(uint32_t));
                    }
                    sp_units.plen.len = u_rem;
                    sp_units.klen.len = u_rem;
                } else {
                    lp.klen.push(0);
                    lp.ucnt.push(0);
                    sp_units.clear();
                }
            } else {
                lp.klen.push(0);
                lp.ucnt.push(0);
            }

            if (take < g_main_buf.len) {
                memmove(g_main_buf.data, g_main_buf.data + take,
                        g_main_buf.len - take);
            }
            g_main_buf.len -= take;
            cursor = g_main_buf.len;
            handled = true;
        }
    } else if (is_candidate) {
        consume_flushed_sp();
        append_sp_syllable();
        commit_phase = true;
    } else if (is_key || is_text) {
        consume_flushed_sp();
        const bool is_v_calc_buf =
            !sp_active && g_main_buf.len > 0 &&
            (g_main_buf[0] == 'v' || g_main_buf[0] == 'V') &&
            (g_main_buf.len == 1 || !ascii_alpha(g_main_buf[1]));

        const char* inline_key_txt = nullptr;
        uint32_t inline_key_len = 0;
        const bool has_inline_key_txt =
            span_text(frame.workspace_value("plugin/pime-keymap-default/inline_text"),
                      &inline_key_txt, &inline_key_len) &&
            inline_key_len > 0;

        g_sp_url_probe.clear();
        if (sp_active && lp.count() == 0) {
            if (sp_units.typed.len > 0)
                g_sp_url_probe.append(sp_units.typed.data, sp_units.typed.len);
            if (sp_half_raw && sp_half_raw_len > 0)
                g_sp_url_probe.append(sp_half_raw, sp_half_raw_len);
        }
        const char* url_probe =
            (sp_active && g_sp_url_probe.len > 0)
                ? g_sp_url_probe.data
                : (g_main_buf.data ? g_main_buf.data : "");
        const uint32_t url_probe_len =
            (sp_active && g_sp_url_probe.len > 0) ? g_sp_url_probe.len
                                                  : g_main_buf.len;
        if (!has_inline_key_txt && url_probe_len > 0 && lp.count() == 0 &&
            !is_v_calc_buf) {
            const char* typed_ev = nullptr;
            uint32_t typed_ev_len = 0;
            if (frame.event.text("text", &typed_ev, &typed_ev_len) &&
                typed_ev_len == 1) {
                const char first = typed_ev[0];
                if ((first == '.' && is_url_dot_prefix(url_probe, url_probe_len)) ||
                    (first == ':' && is_scheme_buffer(url_probe, url_probe_len))) {
                    g_url_buf.assign(url_probe, url_probe_len);
                    g_url_buf.push(first);
                    return respond_url(out, cap, out_len, g_url_buf.data,
                                       g_url_buf.len, true, true, false, true,
                                       true);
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
            cursor > 0 && cursor <= g_main_buf.len &&
            g_main_buf[cursor - 1] >= '0' && g_main_buf[cursor - 1] <= '9';
        const bool literal_minus_equal =
            !is_v_calc_buf && digit_before_cursor && has_ev_txt &&
            (ev_txt[0] == '-' || ev_txt[0] == '=') &&
            (text_is(action, action_len, "pageup") ||
             text_is(action, action_len, "pagedown"));
        const bool numpad_decimal =
            !is_v_calc_buf && digit_before_cursor && ev_keycode == 110;

        if (has_inline_key_txt && (g_main_buf.len > 0 || lp.count() > 0)) {
            const bool at_end = (cursor == g_main_buf.len);
            if (insert_bytes_at_cursor(&g_main_buf, &cursor, inline_key_txt,
                                       inline_key_len)) {
                if (sp_active) {
                    if (at_end) {
                        sp_units.typed.append(inline_key_txt, inline_key_len);
                        sp_units.plen.push(inline_key_len);
                        sp_units.klen.push(inline_key_len);
                    } else {
                        sp_units.clear();
                    }
                }
            }
            handled = true;
            paging_blocked = true;
        } else if (literal_minus_equal || numpad_decimal) {
            const char ch_ins = numpad_decimal ? '.' : ev_txt[0];
            const bool at_end = (cursor == g_main_buf.len);
            if (insert_bytes_at_cursor(&g_main_buf, &cursor, &ch_ins, 1)) {
                if (sp_active) {
                    if (at_end) {
                        sp_units.typed.push(ch_ins);
                        sp_units.plen.push(1);
                        sp_units.klen.push(1);
                    } else {
                        sp_units.clear();
                    }
                }
            }
            handled = true;
            paging_blocked = true;
        } else if (!is_v_calc_buf && has_inline_digit &&
                   (g_main_buf.len > 0 || lp.count() > 0)) {
            const bool at_end = (cursor == g_main_buf.len);
            if (insert_bytes_at_cursor(&g_main_buf, &cursor, inline_digit_txt,
                                       1)) {
                if (sp_active) {
                    if (at_end) {
                        sp_units.typed.push(inline_digit_txt[0]);
                        sp_units.plen.push(1);
                        sp_units.klen.push(1);
                    } else {
                        sp_units.clear();
                    }
                }
            }
            handled = true;
        } else if (text_is(action, action_len, "backspace")) {
            if (shuangpin_consumed) {
                handled = true;
            } else if (sp_active && sp_units.count() > 0 &&
                       cursor == g_main_buf.len) {
                const uint32_t last_u = sp_units.count() - 1u;
                const uint32_t drop_p = sp_units.plen[last_u];
                const uint32_t drop_k = sp_units.klen[last_u];
                sp_units.plen.len = last_u;
                sp_units.klen.len = last_u;
                g_main_buf.len =
                    g_main_buf.len > drop_p ? (g_main_buf.len - drop_p) : 0;
                cursor = g_main_buf.len;
                sp_units.typed.len = sp_units.typed.len > drop_k
                                         ? (sp_units.typed.len - drop_k)
                                         : 0;
                handled = true;
            } else if (cursor > 0 && erase_at(&g_main_buf, &cursor, true)) {
                sp_units.clear();
                handled = true;
            } else if (lp.count() > 0) {
                const uint32_t rl =
                    unlock_last_segment(&lp, &g_main_buf, sp_active, &sp_units);
                cursor = rl;
                handled = true;
            }
        } else if (text_is(action, action_len, "delete")) {
            if (g_main_buf.len > 0) {
                erase_at(&g_main_buf, &cursor, false);
                sp_units.clear();
                handled = true;
            }
        } else if (text_is(action, action_len, "left")) {
            if (g_main_buf.len > 0 || lp.count() > 0) {
                if (cursor > 0) {
                    cursor = prev_utf8_offset(g_main_buf.data, cursor);
                } else if (lp.count() > 0) {
                    const uint32_t rl = unlock_last_segment(
                        &lp, &g_main_buf, sp_active, &sp_units);
                    cursor =
                        rl > 0 ? prev_utf8_offset(g_main_buf.data, rl) : 0;
                }
                handled = true;
            }
        } else if (text_is(action, action_len, "right")) {
            if (g_main_buf.len > 0 || lp.count() > 0) {
                if (cursor < g_main_buf.len)
                    cursor = next_utf8_offset(g_main_buf.data, g_main_buf.len,
                                              cursor);
                handled = true;
            }
        } else if (text_is(action, action_len, "prev_syllable")) {
            if (g_main_buf.len > 0 || lp.count() > 0) {
                if (cursor > 0) {
                    cursor = prev_syllable_offset(g_main_buf.data,
                                                  g_main_buf.len, cursor);
                } else if (lp.count() > 0) {
                    unlock_last_segment(&lp, &g_main_buf, sp_active, &sp_units);
                    cursor = 0;
                }
                handled = true;
            }
        } else if (text_is(action, action_len, "next_syllable") ||
                   text_is(action, action_len, "tab")) {
            if (g_main_buf.len > 0 || lp.count() > 0 || sp_half_py_len > 0) {
                if (cursor < g_main_buf.len) {
                    cursor = next_syllable_offset(g_main_buf.data,
                                                  g_main_buf.len, cursor);
                } else if (text_is(action, action_len, "tab") &&
                           g_main_buf.len > 0) {
                    while (lp.count() > 0) {
                        unlock_last_segment(&lp, &g_main_buf, sp_active,
                                            &sp_units);
                    }
                    cursor = 0;
                }
                handled = true;
            }
        } else if (text_is(action, action_len, "home")) {
            if (g_main_buf.len > 0 || lp.count() > 0) {
                while (lp.count() > 0) {
                    unlock_last_segment(&lp, &g_main_buf, sp_active, &sp_units);
                }
                cursor = 0;
                handled = true;
                paging_blocked = true;
            }
        } else if (text_is(action, action_len, "end")) {
            if (g_main_buf.len > 0 || lp.count() > 0) {
                cursor = g_main_buf.len;
                handled = true;
                paging_blocked = true;
            }
        } else if (text_is(action, action_len, "pageup") ||
                   text_is(action, action_len, "pagedown") ||
                   text_is(action, action_len, "up") ||
                   text_is(action, action_len, "down")) {
            if (g_main_buf.len > 0 || lp.count() > 0 || sp_half_py_len > 0)
                handled = true;
        } else if (text_is(action, action_len, "escape")) {
            g_main_buf.clear();
            cursor = 0;
            lp.clear();
            sp_units.clear();
            sp_half_py = nullptr;
            sp_half_py_len = 0;
            sp_half_raw = nullptr;
            sp_half_raw_len = 0;
            handled = true;
        } else if (text_is(action, action_len, "space") ||
                   text_is(action, action_len, "enter") ||
                   text_is(action, action_len, "shift") ||
                   (valid_digit && !is_v_calc_buf &&
                    (g_main_buf.len > 0 || lp.count() > 0 ||
                     sp_half_py_len > 0))) {
            append_sp_syllable();
            commit_phase = true;
        } else if (shuangpin_consumed) {
            handled = true;
            append_sp_syllable();
        } else if (has_inline_punct &&
                   (g_main_buf.len > 0 || lp.count() > 0)) {
            const bool at_end = (cursor == g_main_buf.len);
            if (insert_bytes_at_cursor(&g_main_buf, &cursor, inline_punct,
                                       inline_punct_len)) {
                if (sp_active) {
                    if (at_end) {
                        sp_units.typed.append(inline_punct_raw,
                                              inline_punct_raw_len);
                        sp_units.plen.push(inline_punct_len);
                        sp_units.klen.push(inline_punct_raw_len);
                    } else {
                        sp_units.clear();
                    }
                }
            }
            handled = true;
        } else {
            const char* text = nullptr;
            uint32_t text_len = 0;
            if (frame.event_text(&text, &text_len)) {
                const bool at_end = (cursor == g_main_buf.len);
                const bool allow_inline_digit =
                    (g_main_buf.len > 0 || lp.count() > 0);
                handled = append(&g_main_buf, &cursor, text, text_len,
                                 allow_inline_digit);
                if (handled && sp_active) {
                    if (at_end) {
                        sp_units.typed.append(text, text_len);
                        sp_units.plen.push(text_len);
                        sp_units.klen.push(text_len);
                    } else {
                        sp_units.clear();
                    }
                }
            }
        }
    }

    len = g_main_buf.len;

    Correction& correction = g_correction;
    correction = Correction{};
    const char* neighbour = nullptr;
    uint32_t neighbour_len = 0;
    frame.event.text("neighbour", &neighbour, &neighbour_len);

    MapView state_view = MapView::of(frame.root.get("state"));
    const bool has_state_buf = state_view.valid && state_view.get("buf").valid();
    if (!exit_url_to_pinyin && !has_state_buf && (is_text || is_key) &&
        !commit_phase && !shuangpin_consumed && !sp_active) {
        const char* incoming = nullptr;
        uint32_t incoming_len = 0;
        if (frame.event_text(&incoming, &incoming_len) && incoming_len > 0) {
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
                g_main_buf.assign(incoming, incoming_len);
                len = g_main_buf.len;
                cursor = len;
            }
        }
    }

    const char* cur_buf = g_main_buf.data ? g_main_buf.data : "";
    const bool shape_mode =
        !sp_active && len >= 2 && (cur_buf[0] == 'u' || cur_buf[0] == '`');
    bool has_upper_or_non_alpha = false;
    for (uint32_t i = 0; i < len; ++i) {
        if ((cur_buf[i] >= 'A' && cur_buf[i] <= 'Z') ||
            (!ascii_alpha(cur_buf[i]) && cur_buf[i] != '\'')) {
            has_upper_or_non_alpha = true;
            break;
        }
    }
    if (g_auto_correct && len > 0 && !shape_mode && !has_upper_or_non_alpha &&
        sp_half_py_len == 0)
        correct(cur_buf, len, neighbour, neighbour_len, &correction);

    return respond(out, cap, out_len, cur_buf, len, cursor, cur_buf, len,
                   correction.valid ? &correction : nullptr, handled,
                   commit_phase, &lp, sp_half_py, sp_half_py_len, sp_active,
                   &sp_units, sp_half_raw, sp_half_raw_len, paging_blocked,
                   exit_url_to_pinyin);
}

PIME_EXPORT pime_status pime_on_event(const uint8_t* in, uint32_t in_len,
                                      uint8_t* out, uint32_t cap,
                                      uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    g_soft.count = 0;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;
    const uint32_t len = load_buffer(frame, &g_main_buf);
    const char* cur_buf = g_main_buf.data ? g_main_buf.data : "";
    return respond(out, cap, out_len, cur_buf, len, load_cursor(frame, len),
                   cur_buf, len, nullptr, false, false);
}

PIME_EXPORT void pime_shutdown(void) {
    g_dp_buf.release();
    g_complete_buf.release();
    g_reach_buf.release();
    g_corr_lower.release();
    g_corr_segs.release();
    g_cut_low_run.release();
    g_cut_segs.release();
    g_cuts_buf.release();
    g_eff_buf.release();
    g_eff_orig.release();
    g_eff_typed.release();
    g_lower_buf.release();
    g_segments.release();
    g_disp_segs.release();
    g_comp_buf.release();
    g_url_buf.release();
    g_main_buf.release();
    g_sp_url_probe.release();
    g_lp.release();
    g_sp_units.release();
    g_auto_correct = true;
    g_tap_correct = true;
    g_segment_preedit = false;
}

PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"
