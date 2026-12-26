/*
 * pime-pinyin-rank: personalises translated candidates.
 *
 * Re-scores the translate candidate array with:
 *   - short-word boost (1-2 characters),
 *   - long-word cohesion (single dictionary word of 3+ characters),
 *   - learned choice for the current reading ("pick/<raw>" in the KV store),
 *   - the abbreviation of a reading learned at full spelling ("pick/<initials>"),
 *   - recency of the user's last use of the exact text ("last/<text>"),
 *   - a small per-domain term list selected by settings.profile.
 *
 * Learning happens on `candidate` events: the selected text is stored for the
 * composition and stamped with the wall clock. A backspace shortly after a
 * selection undoes that entry, which is the WeaveText "backspace undo" rule.
 *
 * State: { last_raw, last_text, last_ms } - the last learned selection, kept
 * only so the next backspace can revert it.
 * Workspace in: translate candidates, parse raw. Out: re-ranked candidates.
 */
#include <pime/plugin_api.h>

#include <pimeplug/memory.hpp>

#include <pimeplug/cbor.hpp>
#include <pimeplug/host.hpp>
#include <pimeplug/pinyin.hpp>
#include <pimeplug/text.hpp>
#include <pimeplug/utf8.hpp>
#include <pimeplug/workspace.hpp>

using namespace pimeplug;

namespace {

constexpr uint32_t kScratchBytes = 16384;
/* "全部" may hand this plugin a few hundred candidates; the translate plugin
 * produces up to 200, so keep the same technical ceiling here instead of
 * cutting the tail back to 32. */
constexpr uint32_t kMaxCandidates = 4096;
constexpr uint32_t kMaxRaw = 64;
constexpr uint32_t kMaxKey = 128;
constexpr uint64_t kUndoWindowMs = 5000;
constexpr uint64_t kRecentWindowMs = 7ull * 24 * 3600 * 1000;
/* Paging keys that also carry text: in a v-mode expression they are
 * operators, not paging. */
constexpr uint64_t kKeyAdd = 107;
constexpr uint64_t kKeySubtract = 109;
constexpr uint64_t kKeyOemPlus = 187;
constexpr uint64_t kKeyOemMinus = 189;

alignas(8) uint8_t g_scratch[kScratchBytes];

uint32_t g_short_boost = 100;
uint32_t g_cohesion_boost = 1500;
uint32_t g_learn_boost = 20000;
uint32_t g_recent_boost = 4000;
uint32_t g_profile_boost = 3000;
uint32_t g_max_candidates = 4096;
uint32_t g_profile = 0; /* 0 general, 1 chat, 2 code, 3 formal */
uint32_t g_page_size = 5;
uint32_t g_user_boost = 8000;
uint32_t g_hotword_boost = 12000;
uint32_t g_word_boost = 6000;
uint32_t g_decay_days = 30;

/* Owned text for user words injected from the KV store (candidate.text is
 * otherwise borrowed from the frame). */
char g_user_texts[kMaxCandidates][kMaxKey];

const char* const kChatTerms[] = {
    "哈哈", "嗯嗯", "好的", "谢谢", "在吗", "拜拜",
    "晚安", "早安", "收到", "没事", "可以", nullptr,
};
const char* const kCodeTerms[] = {
    "函数", "变量", "接口", "编译", "提交", "分支",
    "合并", "回滚", "部署", "日志", "参数", "返回值",
    "数组", "对象", nullptr,
};
const char* const kFormalTerms[] = {
    "因此", "但是", "此外", "综上", "建议", "感谢",
    "尊敬", "通知", "会议", "报告", "请问", "贵司", nullptr,
};

struct Candidate {
    const char* text;
    uint32_t len;
    uint32_t score;
    /* Translate score before any boost; user words are injected with the base
     * they were learned at so a small prefetch batch ranks them the same as
     * the full batch does. */
    uint32_t base_score;
    const char* source;
    uint32_t source_len;
    uint32_t words;
    const char* comment;
    bool from_corrected;
    uint32_t consumed;
};

struct LastPick {
    char raw[kMaxRaw];
    uint32_t raw_len;
    char text[kMaxKey];
    uint32_t text_len;
    uint64_t ms;
    bool valid;
    /* Selection mapping: the page shown when the user pressed space/digit. */
    uint32_t page;
    /* Continuous word creation: consecutive single-character commits. */
    char chain[kMaxKey];
    uint32_t chain_len;
    char chain_raw[kMaxRaw];
    uint32_t chain_raw_len;
};

bool text_is(const char* text, uint32_t len, const char* expected) {
    return text && len == cstr_len(expected) &&
           Frame::equal(text, len, expected, len);
}

uint32_t read_candidates(const Frame& frame, Candidate* out) {
    WorkspaceKey key = full_key("pime-pinyin-translate", "candidates");
    ArrayView array = ArrayView::of(frame.workspace_value(key.text, key.len));
    if (!array.valid) return 0;
    uint32_t count = 0;
    auto cursor = array.cursor();
    for (uint64_t i = 0; i < array.count && count < kMaxCandidates; ++i) {
        MapView item = cursor.map();
        if (!item.valid) continue;
        Candidate candidate{};
        bool has_text = false;
        uint64_t score = 0;
        uint64_t words = 0;
        uint64_t consumed = 0;
        auto mc = item.cursor();
        const char* k = nullptr;
        uint32_t klen = 0;
        Span v;
        while (mc.next(&k, &klen, &v)) {
            if (klen == 4 && k[0] == 't' && Frame::equal(k, 4, "text", 4)) {
                has_text = span_text(v, &candidate.text, &candidate.len);
            } else if (klen == 5 && k[0] == 's' && Frame::equal(k, 5, "score", 5)) {
                span_uint(v, &score);
            } else if (klen == 6 && k[0] == 's' && Frame::equal(k, 6, "source", 6)) {
                span_text(v, &candidate.source, &candidate.source_len);
            } else if (klen == 5 && k[0] == 'w' && Frame::equal(k, 5, "words", 5)) {
                span_uint(v, &words);
            } else if (klen == 8 && k[0] == 'c' && Frame::equal(k, 8, "consumed", 8)) {
                span_uint(v, &consumed);
            }
        }
        if (!has_text) continue;
        candidate.words = static_cast<uint32_t>(words);
        candidate.score = static_cast<uint32_t>(score);
        candidate.base_score = candidate.score;
        candidate.comment = nullptr;
        candidate.from_corrected =
            text_is(candidate.source, candidate.source_len, "corrected");
        candidate.consumed = static_cast<uint32_t>(consumed);
        out[count++] = candidate;
    }
    return count;
}

uint32_t read_raw(const Frame& frame, char* out, uint32_t cap) {
    WorkspaceKey raw = full_key("pime-pinyin-parse", "raw");
    const char* text = nullptr;
    uint32_t len = 0;
    if (!span_text(frame.workspace_value(raw.text), &text, &len)) {
        WorkspaceKey input = full_key("pime-pinyin-parse", "input");
        if (!span_text(frame.workspace_value(input.text), &text, &len))
            return 0;
    }
    if (len > cap) len = cap;
    for (uint32_t i = 0; i < len; ++i) out[i] = text[i];
    return len;
}

uint32_t read_corrected_raw(const Frame& frame, char* out, uint32_t cap) {
    WorkspaceKey key = full_key("pime-pinyin-translate", "corrected_raw");
    const char* text = nullptr;
    uint32_t len = 0;
    if (!span_text(frame.workspace_value(key.text), &text, &len) || len == 0)
        return 0;
    if (len > cap) len = cap;
    for (uint32_t i = 0; i < len; ++i) out[i] = text[i];
    return len;
}

void load_state(const Frame& frame, LastPick* pick) {
    *pick = LastPick{};
    MapView state = MapView::of(frame.root.get("state"));
    if (!state.valid) return;
    uint64_t page = 0;
    if (state.uint("page", &page)) pick->page = static_cast<uint32_t>(page);
    {
        const char* chain = nullptr;
        uint32_t chain_len = 0;
        if (state.text("chain", &chain, &chain_len) && chain_len <= kMaxKey) {
            for (uint32_t i = 0; i < chain_len; ++i) pick->chain[i] = chain[i];
            pick->chain_len = chain_len;
        }
        const char* chain_raw = nullptr;
        uint32_t chain_raw_len = 0;
        if (state.text("chain_raw", &chain_raw, &chain_raw_len) &&
            chain_raw_len <= kMaxRaw) {
            for (uint32_t i = 0; i < chain_raw_len; ++i)
                pick->chain_raw[i] = chain_raw[i];
            pick->chain_raw_len = chain_raw_len;
        }
    }
    const char* raw = nullptr;
    uint32_t raw_len = 0;
    const char* text = nullptr;
    uint32_t text_len = 0;
    uint64_t ms = 0;
    if (!state.text("last_raw", &raw, &raw_len) ||
        !state.text("last_text", &text, &text_len) ||
        !state.uint("last_ms", &ms))
        return;
    if (raw_len > kMaxRaw || text_len > kMaxKey) return;
    for (uint32_t i = 0; i < raw_len; ++i) pick->raw[i] = raw[i];
    for (uint32_t i = 0; i < text_len; ++i) pick->text[i] = text[i];
    pick->raw_len = raw_len;
    pick->text_len = text_len;
    pick->ms = ms;
    pick->valid = true;
}

void make_key(const char* prefix, const char* text, uint32_t len, char* out,
              uint32_t* out_len) {
    uint32_t n = 0;
    while (prefix[n] && n < kMaxKey) {
        out[n] = prefix[n];
        ++n;
    }
    for (uint32_t i = 0; i < len && n < kMaxKey; ++i) out[n++] = text[i];
    *out_len = n;
}

/* Initials of a letter-only reading, split the way the parser displays it
 * (greedy longest syllable): "tijiao" -> "tj", "zhongguo" -> "zg". Returns the
 * number of syllables so callers can skip single-syllable readings, whose
 * one-letter key is too broad to learn from. */
uint32_t initial_key(const char* raw, uint32_t raw_len, char* out,
                     uint32_t* out_len) {
    uint32_t n = 0;
    uint32_t syllables = 0;
    uint32_t i = 0;
    while (i < raw_len) {
        if (raw[i] == '\'') {
            ++i;
            continue;
        }
        /* v-mode and mixed input are not pinyin. */
        if (!((raw[i] >= 'a' && raw[i] <= 'z') ||
              (raw[i] >= 'A' && raw[i] <= 'Z')))
            return 0;
        uint32_t best = 0;
        uint32_t limit = raw_len - i;
        if (limit > 6) limit = 6;
        for (uint32_t len = limit; len >= 1; --len) {
            if (is_syllable(raw + i, len)) {
                best = len;
                break;
            }
        }
        if (best == 0) {
            const uint32_t rest = raw_len - i;
            best = (rest <= 6 && is_syllable_prefix(raw + i, rest)) ? rest : 1;
        }
        /* zh/ch/sh already type as one letter, so the first byte is the
         * initial of any syllable. */
        out[n++] = raw[i];
        ++syllables;
        i += best;
    }
    *out_len = n;
    return syllables;
}

bool term_in(const char* const* terms, const char* text, uint32_t len) {
    for (uint32_t i = 0; terms[i]; ++i) {
        if (text_is(text, len, terms[i])) return true;
    }
    return false;
}

const char* const* profile_terms() {
    switch (g_profile) {
        case 1: return kChatTerms;
        case 2: return kCodeTerms;
        case 3: return kFormalTerms;
        default: return nullptr;
    }
}

bool comment_is(const char* comment, const char* expected) {
    return comment && Frame::equal(comment, cstr_len(comment), expected,
                                   cstr_len(expected));
}

/* In-memory write-through caches for the plugin's private KV namespace.
 * Reset in pime_init() and pime_shutdown(); invalidated whenever this plugin
 * writes or deletes keys under the corresponding prefix. */
int8_t g_usr_state = 0;   /* 0 = unknown, 1 = empty, 2 = non-empty */
int8_t g_pick_state = 0;  /* 0 = unknown, 1 = empty, 2 = non-empty */
bool g_hot_loaded = false;
bool g_hot_overflow = false;
bool g_last_loaded = false;
bool g_last_overflow = false;
bool g_wf_loaded = false;
bool g_wf_overflow = false;

void reset_store_caches() {
    g_usr_state = 0;
    g_pick_state = 0;
    g_hot_loaded = false;
    g_hot_overflow = false;
    g_last_loaded = false;
    g_last_overflow = false;
    g_wf_loaded = false;
    g_wf_overflow = false;
}

bool usr_may_exist() {
    if (g_usr_state == 0) {
        bool any = false;
        store_scan("usr/", 4, 1, [&](const char*, uint32_t, const char*, uint32_t) {
            any = true;
            return false;
        });
        g_usr_state = any ? 2 : 1;
    }
    return g_usr_state == 2;
}

bool pick_may_exist() {
    if (g_pick_state == 0) {
        bool any = false;
        store_scan("pick/", 5, 1, [&](const char*, uint32_t, const char*, uint32_t) {
            any = true;
            return false;
        });
        g_pick_state = any ? 2 : 1;
    }
    return g_pick_state == 2;
}

/* Forward declarations: these counter/key helpers are defined further down
 * (user-dict section), after this function. */
void parse_counter(const char* value, uint32_t len, uint32_t* count,
                   uint32_t* day, uint32_t* base);
uint32_t decayed(uint32_t count, uint32_t day);
uint32_t decayed_on(uint32_t count, uint32_t day, uint32_t now_day);
uint32_t make_pair_key(const char* prefix, const char* raw, uint32_t raw_len,
                       const char* text, uint32_t text_len, char* out);

/* Learned choice: entries under "pick/<raw>" whose key starts with the current
 * raw. An exact key is the strongest signal; a longer stored reading only
 * means the user typed a prefix of something they chose before.
 *
 * The exact-reading boost is scaled by how often that word was actually chosen
 * relative to the most-chosen word for the same reading (usr/ counters), so a
 * single stray last pick cannot outweigh a word the user picks repeatedly.
 * A thin history (this pick == max) still gets the full boost, preserving
 * "last pick wins next time". */
bool has_exact_pick(const char* raw, uint32_t raw_len) {
    if (raw_len == 0 || !pick_may_exist()) return false;
    char key[kMaxKey];
    uint32_t key_len = 0;
    make_key("pick/", raw, raw_len, key, &key_len);
    char val[kMaxKey];
    uint32_t val_len = 0;
    bool found = false;
    return store_get(key, key_len, val, sizeof(val), &val_len, &found) && found;
}

void apply_learning(const char* raw, uint32_t raw_len, Candidate* list,
                    uint32_t count, uint32_t max_usr_count,
                    uint32_t now_day, bool only_corrected = false) {
    if (raw_len == 0 || count == 0 || !pick_may_exist()) return;
    char prefix[kMaxKey];
    uint32_t prefix_len = 0;
    make_key("pick/", raw, raw_len, prefix, &prefix_len);
    store_scan(prefix, prefix_len, 8, [&](const char* /*key*/, uint32_t key_len,
                              const char* value, uint32_t value_len) {
        uint32_t boost;
        if (key_len == prefix_len) {
            /* How many times this exact word was chosen at this reading. */
            uint32_t picked_count = 0;
            char ukey[kMaxKey];
            const uint32_t ukey_len =
                make_pair_key("usr/", raw, raw_len, value, value_len, ukey);
            char uval[32];
            uint32_t uval_len = 0;
            bool found = false;
            if (ukey_len > 0 && usr_may_exist() &&
                store_get(ukey, ukey_len, uval, sizeof(uval), &uval_len,
                          &found) &&
                found) {
                uint32_t c = 0;
                uint32_t d = 0;
                parse_counter(uval, uval_len, &c, &d, nullptr);
                picked_count = decayed_on(c, d, now_day);
            }
            uint32_t scale = 1000;
            if (max_usr_count > 0)
                scale = picked_count * 1000u / max_usr_count;
            if (scale < 100u) scale = 100u;
            boost = g_learn_boost * scale / 1000u;
        } else {
            boost = g_learn_boost / 2;
        }
        for (uint32_t i = 0; i < count; ++i) {
            if (only_corrected && !list[i].from_corrected) continue;
            if (list[i].len != value_len) continue;
            if (!Frame::equal(list[i].text, list[i].len, value, value_len))
                continue;
            list[i].score += boost;
            if (!list[i].comment || comment_is(list[i].comment, "自造"))
                list[i].comment = "常用";
        }
        return true;
    });
}

void apply_recency_batch(Candidate* list, uint32_t count, uint64_t now);

void apply_recency(Candidate* list, uint32_t count, uint64_t now) {
    if (count == 0 || now == 0 || g_recent_boost == 0) return;
    apply_recency_batch(list, count, now);
}

void apply_profile(Candidate* list, uint32_t count) {
    const char* const* terms = profile_terms();
    if (!terms) return;
    for (uint32_t i = 0; i < count; ++i) {
        if (!term_in(terms, list[i].text, list[i].len)) continue;
        list[i].score += g_profile_boost;
        if (!list[i].comment) list[i].comment = "领域";
    }
}

bool utf8_at_most_2(const char* text, uint32_t len) {
    uint32_t chars = 0;
    for (uint32_t i = 0; i < len; ++i) {
        if ((static_cast<uint8_t>(text[i]) & 0xc0u) != 0x80u) {
            if (++chars > 2) return false;
        }
    }
    return true;
}

void apply_base_boosts(Candidate* list, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (list[i].consumed) continue;
        if (utf8_at_most_2(list[i].text, list[i].len))
            list[i].score += g_short_boost;
        else if (list[i].words == 1)
            list[i].score += g_cohesion_boost;
    }
}

/* Stable merge sort, score descending. The old insertion sort was O(n^2) and
 * dominated the keystroke once the candidate list reached the thousands. */
Candidate g_sort_scratch[kMaxCandidates];

bool candidate_better(const Candidate& a, const Candidate& b) {
    const bool a_full = a.consumed == 0;
    const bool b_full = b.consumed == 0;
    if (a_full != b_full) return a_full;
    return a.score > b.score;
}

void sort_candidates(Candidate* list, uint32_t count) {
    if (count < 2) return;
    bool sorted = true;
    for (uint32_t i = 1; i < count; ++i) {
        if (candidate_better(list[i], list[i - 1])) {
            sorted = false;
            break;
        }
    }
    if (sorted) return;
    if (count <= 24) { /* insertion sort wins on tiny lists */
        for (uint32_t i = 1; i < count; ++i) {
            const Candidate value = list[i];
            uint32_t j = i;
            while (j > 0 && candidate_better(value, list[j - 1])) {
                list[j] = list[j - 1];
                --j;
            }
            list[j] = value;
        }
        return;
    }
    Candidate* src = list;
    Candidate* dst = g_sort_scratch;
    for (uint32_t width = 1; width < count; width <<= 1) {
        for (uint32_t lo = 0; lo < count; lo += width << 1) {
            uint32_t mid = lo + width;
            if (mid > count) mid = count;
            uint32_t hi = lo + (width << 1);
            if (hi > count) hi = count;
            uint32_t a = lo, b = mid, out = lo;
            while (a < mid && b < hi)
                dst[out++] =
                    candidate_better(src[b], src[a]) ? src[b++] : src[a++];
            while (a < mid) dst[out++] = src[a++];
            while (b < hi) dst[out++] = src[b++];
        }
        Candidate* tmp = src;
        src = dst;
        dst = tmp;
    }
    if (src != list) {
        for (uint32_t i = 0; i < count; ++i) list[i] = src[i];
    }
}

void learn_selection(Candidate* list, uint32_t count, uint64_t index,
                     const char* raw, uint32_t raw_len, uint64_t now,
                     LastPick* pick) {
    if (index >= count || list[index].len == 0 || list[index].len > kMaxKey ||
        list[index].consumed > 0)
        return;
    char key[kMaxKey];
    uint32_t key_len = 0;
    if (raw_len > 0) {
        make_key("pick/", raw, raw_len, key, &key_len);
        store_set(key, key_len, list[index].text, list[index].len);
        g_pick_state = 2;

        /* The full spelling also teaches its abbreviation, so committing
         * 提交 at "tijiao" makes "tj" prefer it too. One-syllable readings
         * would produce a single-letter key that says nothing useful. */
        char initials[kMaxRaw];
        uint32_t initials_len = 0;
        if (initial_key(raw, raw_len, initials, &initials_len) >= 2 &&
            !(initials_len == raw_len &&
              Frame::equal(initials, initials_len, raw, raw_len))) {
            make_key("pick/", initials, initials_len, key, &key_len);
            store_set(key, key_len, list[index].text, list[index].len);
        }
    }
    make_key("last/", list[index].text, list[index].len, key, &key_len);
    char stamp[24];
    const uint32_t stamp_len = format_uint(now, stamp, sizeof(stamp));
    store_set(key, key_len, stamp, stamp_len);
    g_last_loaded = false;

    for (uint32_t i = 0; i < raw_len; ++i) pick->raw[i] = raw[i];
    for (uint32_t i = 0; i < list[index].len; ++i) pick->text[i] = list[index].text[i];
    pick->raw_len = raw_len;
    pick->text_len = list[index].len;
    pick->ms = now;
    pick->valid = true;
}

/* Backspace right after a selection removes the learned entry. */
void undo_selection(const LastPick& pick, uint64_t now, LastPick* cleared) {
    if (!pick.valid || now < pick.ms || now - pick.ms > kUndoWindowMs) return;
    char key[kMaxKey];
    uint32_t key_len = 0;
    make_key("pick/", pick.raw, pick.raw_len, key, &key_len);
    char value[kMaxKey];
    uint32_t value_len = 0;
    bool found = false;
    if (!store_get(key, key_len, value, sizeof(value), &value_len, &found) ||
            !found)
        return;
    if (value_len != pick.text_len ||
        !Frame::equal(value, value_len, pick.text, pick.text_len))
        return;
    store_del(key, key_len);

    /* The abbreviation written alongside a full-spelling pick is this
     * commit's work too; remove it only while it still names the same word. */
    char initials[kMaxRaw];
    uint32_t initials_len = 0;
    if (pick.raw_len > 0 &&
        initial_key(pick.raw, pick.raw_len, initials, &initials_len) >= 2 &&
        !(initials_len == pick.raw_len &&
          Frame::equal(initials, initials_len, pick.raw, pick.raw_len))) {
        make_key("pick/", initials, initials_len, key, &key_len);
        value_len = 0;
        found = false;
        if (store_get(key, key_len, value, sizeof(value), &value_len, &found) &&
            found && value_len == pick.text_len &&
            Frame::equal(value, value_len, pick.text, pick.text_len))
            store_del(key, key_len);
    }

    make_key("last/", pick.text, pick.text_len, key, &key_len);
    store_del(key, key_len);
    g_last_loaded = false;
    *cleared = LastPick{};
}


/* ---------------------------------------------------------- user dictionary */

uint32_t today() {
    return static_cast<uint32_t>((host_time(1) / 86400000ull) & 0xffffffffu);
}

void parse_counter(const char* value, uint32_t len, uint32_t* count,
                   uint32_t* day, uint32_t* base = nullptr) {
    uint64_t c = 0;
    uint32_t i = 0;
    while (i < len && ascii_digit(value[i])) {
        c = c * 10 + static_cast<uint64_t>(value[i] - '0');
        ++i;
    }
    uint64_t d = 0;
    if (i < len && value[i] == ':') {
        ++i;
        while (i < len && ascii_digit(value[i])) {
            d = d * 10 + static_cast<uint64_t>(value[i] - '0');
            ++i;
        }
    }
    uint64_t b = 0;
    if (i < len && value[i] == ':') {
        ++i;
        while (i < len && ascii_digit(value[i])) {
            b = b * 10 + static_cast<uint64_t>(value[i] - '0');
            ++i;
        }
    }
    *count = c > 1000000 ? 1000000 : static_cast<uint32_t>(c);
    *day = static_cast<uint32_t>(d);
    if (base) *base = b > 1000000 ? 1000000 : static_cast<uint32_t>(b);
}

uint32_t decayed_on(uint32_t count, uint32_t day, uint32_t now_day) {
    if (g_decay_days == 0 || count <= 1) return count;
    if (now_day <= day) return count;
    uint32_t periods = (now_day - day) / g_decay_days;
    while (periods > 0 && count > 1) {
        count = (count + 1) / 2;
        --periods;
    }
    return count;
}

uint32_t decayed(uint32_t count, uint32_t day) {
    if (g_decay_days == 0 || count <= 1) return count;
    return decayed_on(count, day, today());
}

uint32_t make_pair_key(const char* prefix, const char* raw, uint32_t raw_len,
                       const char* text, uint32_t text_len, char* out) {
    uint32_t n = 0;
    for (const char* p = prefix; *p && n < kMaxKey - 2; ++p) out[n++] = *p;
    for (uint32_t i = 0; i < raw_len && n < kMaxKey - 2; ++i) out[n++] = raw[i];
    if (text) {
        if (n < kMaxKey - 2) out[n++] = '\x1f';
        for (uint32_t i = 0; i < text_len && n < kMaxKey - 1; ++i)
            out[n++] = text[i];
    }
    out[n] = '\0';
    return n;
}

void decrement_counter(const char* key, uint32_t key_len) {
    char value[32];
    uint32_t value_len = 0;
    bool found = false;
    if (!store_get(key, key_len, value, sizeof(value), &value_len, &found) ||
        !found)
        return;
    uint32_t count = 0;
    uint32_t day = 0;
    uint32_t base = 0;
    parse_counter(value, value_len, &count, &day, &base);
    count = decayed(count, day);
    if (count > 0) --count;
    char out[32];
    uint32_t n = format_uint(count, out, sizeof(out));
    out[n++] = ':';
    n += format_uint(today(), out + n, sizeof(out) - n);
    out[n++] = ':';
    n += format_uint(base, out + n, sizeof(out) - n);
    store_set(key, key_len, out, n);
}

void bump_counter(const char* key, uint32_t key_len, uint32_t add,
                  uint32_t base) {
    char value[32];
    uint32_t value_len = 0;
    bool found = false;
    uint32_t count = 0;
    uint32_t day = 0;
    uint32_t old_base = 0;
    if (store_get(key, key_len, value, sizeof(value), &value_len, &found) &&
        found)
        parse_counter(value, value_len, &count, &day, &old_base);
    if (base == 0) base = old_base;
    count = (found ? decayed(count, day) : 0) + add;
    if (count > 1000000) count = 1000000;
    char out[32];
    uint32_t n = format_uint(count, out, sizeof(out));
    out[n++] = ':';
    n += format_uint(today(), out + n, sizeof(out) - n);
    out[n++] = ':';
    n += format_uint(base, out + n, sizeof(out) - n);
    store_set(key, key_len, out, n);
}

/* Backfills the base for entries learned before the value carried one, so a
 * later small batch injects them with the same score as the full batch. */
void set_counter_base(const char* key, uint32_t key_len, uint32_t base) {
    char value[32];
    uint32_t value_len = 0;
    bool found = false;
    if (!store_get(key, key_len, value, sizeof(value), &value_len, &found) ||
        !found)
        return;
    uint32_t count = 0;
    uint32_t day = 0;
    uint32_t old_base = 0;
    parse_counter(value, value_len, &count, &day, &old_base);
    if (old_base == base) return;
    char out[32];
    uint32_t n = format_uint(count, out, sizeof(out));
    out[n++] = ':';
    n += format_uint(day, out + n, sizeof(out) - n);
    out[n++] = ':';
    n += format_uint(base, out + n, sizeof(out) - n);
    store_set(key, key_len, out, n);
}

bool single_han(const char* text, uint32_t len) {
    return utf8_count(text, len) == 1 &&
           static_cast<uint8_t>(text[0]) >= 0xe0;
}

bool ascii_letters(const char* text, uint32_t len) {
    if (len == 0) return false;
    for (uint32_t i = 0; i < len; ++i) {
        const char c = text[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) return false;
    }
    return true;
}

/* Records a commit: the (raw -> text) pair, plus the continuous word made of
 * consecutive single-character commits. */
void user_learn(const char* raw, uint32_t raw_len, const char* text,
                uint32_t text_len, uint32_t base_score, LastPick* state) {
    if (text_len == 0 || text_len >= kMaxKey - 3) return;
    char key[kMaxKey];
    uint32_t key_len = 0;
    make_key("wf/", text, text_len, key, &key_len);
    bump_counter(key, key_len, 1, 0);
    g_wf_loaded = false;

    if (raw_len == 0 || raw_len >= kMaxRaw) return;
    key_len = make_pair_key("usr/", raw, raw_len, text, text_len, key);
    bump_counter(key, key_len, 1, base_score);
    g_usr_state = 2;

    if (single_han(text, text_len) && ascii_letters(raw, raw_len) &&
        state->chain_len + text_len < kMaxKey &&
        state->chain_raw_len + raw_len < kMaxRaw) {
        for (uint32_t i = 0; i < text_len; ++i)
            state->chain[state->chain_len + i] = text[i];
        state->chain_len += text_len;
        for (uint32_t i = 0; i < raw_len; ++i)
            state->chain_raw[state->chain_raw_len + i] = raw[i];
        state->chain_raw_len += raw_len;
        if (utf8_count(state->chain, state->chain_len) >= 2) {
            key_len = make_pair_key("usr/", state->chain_raw,
                                    state->chain_raw_len, state->chain,
                                    state->chain_len, key);
            bump_counter(key, key_len, 1, 0);
        }
    } else {
        state->chain_len = 0;
        state->chain_raw_len = 0;
    }
}

/* Injects learned words for this reading and boosts ones already present.
 * The scan prefix ends at the key's separator so a word learned at a longer
 * reading ("ling") is not recalled while typing its prefix ("lin"). */
uint32_t apply_user_words(const char* raw, uint32_t raw_len, Candidate* list,
                          uint32_t* count, uint32_t max,
                          uint32_t* out_max_count, bool for_corrected,
                          uint32_t* io_injected, uint32_t now_day) {
    if (out_max_count) *out_max_count = 0;
    if (raw_len == 0 || !usr_may_exist()) return 0;
    char prefix[kMaxKey];
    uint32_t prefix_len =
        make_pair_key("usr/", raw, raw_len, nullptr, 0, prefix);
    if (prefix_len + 1 >= kMaxKey) return 0;
    prefix[prefix_len++] = '\x1f';
    uint32_t top_base = 0;
    for (uint32_t i = 0; i < *count; ++i) {
        if (list[i].base_score > top_base) top_base = list[i].base_score;
    }
    uint32_t& injected = *io_injected;
    uint32_t hits = 0;
    uint32_t max_count = 0;
    store_scan(prefix, prefix_len, kMaxCandidates,
               [&](const char* key, uint32_t key_len, const char* value,
                   uint32_t value_len) {
                   if (key_len <= prefix_len) return true;
                   const char* word = key + prefix_len;
                   const uint32_t word_len = key_len - prefix_len;
                   if (word_len >= kMaxKey) return true;
                   uint32_t c = 0;
                   uint32_t d = 0;
                   uint32_t base = 0;
                   parse_counter(value, value_len, &c, &d, &base);
                   c = decayed_on(c, d, now_day);
                   if (c == 0) return true;
                   if (c > max_count) max_count = c;
                   const uint32_t boost = g_user_boost + c * 500;
                   for (uint32_t i = 0; i < *count; ++i) {
                       if (list[i].len != word_len ||
                           !Frame::equal(list[i].text, list[i].len, word,
                                         word_len))
                           continue;
                       if (for_corrected && !list[i].from_corrected)
                           return true;
                       list[i].score += boost;
                       if (base == 0)
                           set_counter_base(key, key_len, list[i].base_score);
                       if (!list[i].comment) list[i].comment = "自造";
                       ++hits;
                       return true;
                   }
                   if (*count >= max || injected >= kMaxCandidates) return false;
                   char* slot = g_user_texts[injected];
                   for (uint32_t i = 0; i < word_len; ++i) slot[i] = word[i];
                   const uint32_t use_base =
                       base > top_base ? base : top_base;
                   Candidate& candidate = list[(*count)++];
                   candidate.text = slot;
                   candidate.len = word_len;
                   candidate.score = use_base + boost;
                   candidate.base_score = use_base;
                   candidate.source = "user";
                   candidate.source_len = 4;
                   candidate.words = 1;
                   candidate.comment = "自造";
                   candidate.from_corrected = for_corrected;
                   ++injected;
                   ++hits;
                   return true;
               });
    if (out_max_count) *out_max_count = max_count;
    return hits;
}

/* Global word frequency: a count per committed text, independent of how it was
 * spelled. The exact-reading pick stays stronger (learn_boost); this weaker
 * signal carries a word the user actually uses into other readings. */
struct BoostHashTable {
    static constexpr uint32_t kMaxEntries = 512;
    static constexpr uint32_t kSlots = 1024;
    static constexpr uint32_t kArenaCap = 32768;

    uint16_t slot_idx[kSlots];
    uint16_t entry_off[kMaxEntries];
    uint8_t entry_len[kMaxEntries];
    uint64_t entry_val[kMaxEntries];
    uint32_t entry_aux[kMaxEntries];
    char arena[kArenaCap];
    uint32_t entry_count = 0;
    uint32_t arena_len = 0;

    static uint32_t hash_bytes(const char* s, uint32_t n) {
        uint32_t h = 2166136261u;
        for (uint32_t i = 0; i < n; ++i) {
            h ^= static_cast<uint8_t>(s[i]);
            h *= 16777619u;
        }
        return h;
    }

    void clear() {
        for (uint32_t i = 0; i < kSlots; ++i) slot_idx[i] = 0;
        entry_count = 0;
        arena_len = 0;
    }

    bool insert(const char* word, uint32_t len, uint64_t val,
                uint32_t aux = 0) {
        if (len == 0 || len > 255 || entry_count >= kMaxEntries ||
            arena_len + len > kArenaCap)
            return false;
        uint32_t slot = hash_bytes(word, len) & (kSlots - 1);
        for (uint32_t p = 0; p < kSlots; ++p) {
            const uint16_t ref = slot_idx[slot];
            if (ref == 0) {
                const uint32_t idx = entry_count++;
                entry_off[idx] = static_cast<uint16_t>(arena_len);
                entry_len[idx] = static_cast<uint8_t>(len);
                entry_val[idx] = val;
                entry_aux[idx] = aux;
                __builtin_memcpy(arena + arena_len, word, len);
                arena_len += len;
                slot_idx[slot] = static_cast<uint16_t>(idx + 1);
                return true;
            }
            const uint32_t idx = ref - 1u;
            if (entry_len[idx] == len &&
                Frame::equal(arena + entry_off[idx], len, word, len)) {
                entry_val[idx] = val;
                entry_aux[idx] = aux;
                return true;
            }
            slot = (slot + 1) & (kSlots - 1);
        }
        return false;
    }

    bool find(const char* word, uint32_t len, uint64_t* out_val,
              uint32_t* out_aux = nullptr) const {
        if (entry_count == 0 || len == 0 || len > 255) return false;
        uint32_t slot = hash_bytes(word, len) & (kSlots - 1);
        for (uint32_t p = 0; p < kSlots; ++p) {
            const uint16_t ref = slot_idx[slot];
            if (ref == 0) return false;
            const uint32_t idx = ref - 1u;
            if (entry_len[idx] == len &&
                Frame::equal(arena + entry_off[idx], len, word, len)) {
                *out_val = entry_val[idx];
                if (out_aux) *out_aux = entry_aux[idx];
                return true;
            }
            slot = (slot + 1) & (kSlots - 1);
        }
        return false;
    }
};

BoostHashTable g_last_map;
BoostHashTable g_wf_map;
BoostHashTable g_hot_map;

void apply_recency_batch(Candidate* list, uint32_t count, uint64_t now) {
    if (!g_last_loaded) {
        g_last_map.clear();
        g_last_overflow = false;
        uint32_t scanned = 0;
        store_scan("last/", 5, BoostHashTable::kMaxEntries + 1,
                   [&](const char* key, uint32_t key_len, const char* value,
                       uint32_t value_len) {
                       ++scanned;
                       if (scanned > BoostHashTable::kMaxEntries) {
                           g_last_overflow = true;
                           return false;
                       }
                       if (key_len <= 5) return true;
                       uint64_t stamp = 0;
                       if (!parse_uint(value, value_len, &stamp)) return true;
                       if (!g_last_map.insert(key + 5, key_len - 5, stamp)) {
                           g_last_overflow = true;
                           return false;
                       }
                       return true;
                   });
        g_last_loaded = true;
    }
    if (!g_last_overflow) {
        if (g_last_map.entry_count == 0) return;
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t stamp = 0;
            if (!g_last_map.find(list[i].text, list[i].len, &stamp)) continue;
            if (stamp > now) continue;
            const uint64_t age = (now - stamp) / 3600000ull * 3600000ull;
            if (age >= kRecentWindowMs) continue;
            const uint32_t boost = static_cast<uint32_t>(
                static_cast<uint64_t>(g_recent_boost) *
                (kRecentWindowMs - age) / kRecentWindowMs);
            list[i].score += boost;
            if (!list[i].comment) list[i].comment = "最近";
        }
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        char key[kMaxKey];
        uint32_t key_len = 0;
        make_key("last/", list[i].text, list[i].len, key, &key_len);
        char value[32];
        uint32_t value_len = 0;
        bool found = false;
        if (!store_get(key, key_len, value, sizeof(value), &value_len, &found) ||
            !found)
            continue;
        uint64_t stamp = 0;
        if (!parse_uint(value, value_len, &stamp) || stamp > now) continue;
        const uint64_t age = (now - stamp) / 3600000ull * 3600000ull;
        if (age >= kRecentWindowMs) continue;
        const uint32_t boost = static_cast<uint32_t>(
            static_cast<uint64_t>(g_recent_boost) *
            (kRecentWindowMs - age) / kRecentWindowMs);
        list[i].score += boost;
        if (!list[i].comment) list[i].comment = "最近";
    }
}

uint32_t apply_word_frequency(Candidate* list, uint32_t count,
                              uint32_t now_day) {
    if (count == 0 || g_word_boost == 0) return 0;
    if (!g_wf_loaded) {
        g_wf_map.clear();
        g_wf_overflow = false;
        uint32_t scanned = 0;
        store_scan("wf/", 3, BoostHashTable::kMaxEntries + 1,
                   [&](const char* key, uint32_t key_len, const char* value,
                       uint32_t value_len) {
                       ++scanned;
                       if (scanned > BoostHashTable::kMaxEntries) {
                           g_wf_overflow = true;
                           return false;
                       }
                       if (key_len <= 3) return true;
                       uint32_t c = 0, d = 0;
                       parse_counter(value, value_len, &c, &d);
                       if (c == 0) return true;
                       if (!g_wf_map.insert(key + 3, key_len - 3, c, d)) {
                           g_wf_overflow = true;
                           return false;
                       }
                       return true;
                   });
        g_wf_loaded = true;
    }
    if (!g_wf_overflow) {
        if (g_wf_map.entry_count == 0) return 0;
        uint32_t hits = 0;
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t raw_c = 0;
            uint32_t d = 0;
            if (!g_wf_map.find(list[i].text, list[i].len, &raw_c, &d))
                continue;
            const uint32_t c =
                decayed_on(static_cast<uint32_t>(raw_c), d, now_day);
            if (c == 0) continue;
            list[i].score += g_word_boost + c * 1000;
            if (!list[i].comment) list[i].comment = "常用";
            ++hits;
        }
        return hits;
    }
    uint32_t hits = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (list[i].len == 0 || list[i].len >= kMaxKey - 3) continue;
        char key[kMaxKey];
        uint32_t key_len = 0;
        make_key("wf/", list[i].text, list[i].len, key, &key_len);
        char value[32];
        uint32_t value_len = 0;
        bool found = false;
        if (!store_get(key, key_len, value, sizeof(value), &value_len, &found) ||
            !found)
            continue;
        uint32_t c = 0;
        uint32_t d = 0;
        parse_counter(value, value_len, &c, &d);
        c = decayed_on(c, d, now_day);
        if (c == 0) continue;
        list[i].score += g_word_boost + c * 1000;
        if (!list[i].comment) list[i].comment = "常用";
        ++hits;
    }
    return hits;
}

uint32_t apply_hotwords(Candidate* list, uint32_t count) {
    if (count == 0) return 0;
    if (!g_hot_loaded) {
        g_hot_map.clear();
        g_hot_overflow = false;
        uint32_t scanned = 0;
        store_scan("hot/", 4, BoostHashTable::kMaxEntries + 1,
                   [&](const char* key, uint32_t key_len, const char* value,
                       uint32_t value_len) {
                       ++scanned;
                       if (scanned > BoostHashTable::kMaxEntries) {
                           g_hot_overflow = true;
                           return false;
                       }
                       if (key_len <= 4) return true;
                       uint64_t weight = 0;
                       if (!parse_uint(value, value_len, &weight)) return true;
                       const uint32_t clamped = static_cast<uint32_t>(
                           weight > 1000000 ? 1000000 : weight);
                       if (!g_hot_map.insert(key + 4, key_len - 4, clamped)) {
                           g_hot_overflow = true;
                           return false;
                       }
                       return true;
                   });
        g_hot_loaded = true;
    }
    if (!g_hot_overflow) {
        if (g_hot_map.entry_count == 0) return 0;
        uint32_t hits = 0;
        for (uint32_t i = 0; i < count; ++i) {
            uint64_t weight = 0;
            if (!g_hot_map.find(list[i].text, list[i].len, &weight)) continue;
            list[i].score += g_hotword_boost + static_cast<uint32_t>(weight);
            if (!list[i].comment) list[i].comment = "热词";
            ++hits;
        }
        return hits;
    }
    uint32_t hits = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (list[i].len == 0 || list[i].len >= kMaxKey) continue;
        char key[kMaxKey];
        uint32_t key_len = 0;
        const char prefix[] = "hot/";
        for (const char* p = prefix; *p; ++p) key[key_len++] = *p;
        for (uint32_t k = 0; k < list[i].len; ++k)
            key[key_len++] = list[i].text[k];
        char value[24];
        uint32_t value_len = 0;
        bool found = false;
        if (!store_get(key, key_len, value, sizeof(value), &value_len, &found) ||
            !found)
            continue;
        uint64_t weight = 0;
        if (!parse_uint(value, value_len, &weight)) continue;
        list[i].score +=
            g_hotword_boost +
            static_cast<uint32_t>(weight > 1000000 ? 1000000 : weight);
        if (!list[i].comment) list[i].comment = "热词";
        ++hits;
    }
    return hits;
}

/* Format prefers merged views (shape/shortcuts/hans-hant/special) over this
 * plugin's array; when one is present the displayed index no longer addresses
 * this list, so learning must stay silent. */
bool has_preferred_candidates(const Frame& frame) {
    static const char* const kIds[] = {
        "pime-shape-translate", "pime-shortcuts", "pime-hans-hant",
        "pime-special-candidates",
    };
    for (const char* id : kIds) {
        WorkspaceKey key = full_key(id, "candidates");
        ArrayView array = ArrayView::of(frame.workspace_value(key.text));
        if (array.valid && array.count > 0) return true;
    }
    return false;
}

/* English-looking input (`goo`, `hel`, `want`) gets mixed English candidates
 * from pime-english-translate, which runs after this plugin. The displayed
 * index then addresses that merged view, not this array, so learning must stay
 * silent. Complete pinyin and vowel-less abbreviations (`nh`, `zsh`) still
 * learn normally. */
bool looks_english(const Frame& frame, const char* raw, uint32_t raw_len) {
    WorkspaceKey key = full_key("pime-pinyin-parse", "complete");
    bool complete = false;
    if (!span_bool(frame.workspace_value(key.text), &complete)) return false;
    if (complete || raw_len < 2) return false;
    WorkspaceKey abbr_key = full_key("pime-pinyin-parse", "abbreviation");
    bool abbr = false;
    if (span_bool(frame.workspace_value(abbr_key.text), &abbr) && abbr &&
        !(raw[0] >= 'A' && raw[0] <= 'Z'))
        return false;
    bool vowel = false;
    for (uint32_t i = 0; i < raw_len; ++i) {
        char c = raw[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c >= 'a' && c <= 'z') {
            if (c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' ||
                c == 'y')
                vowel = true;
        } else if (c != '\'') {
            return false;
        }
    }
    return vowel;
}

bool is_arrow_action(const char* action, uint32_t len) {
    return text_is(action, len, "left") || text_is(action, len, "right");
}

/* Mirrors pime-candidates-format's paging rules so space/digit commits address
 * the same slot the user saw. */
/* Returns the page that addresses the *displayed* list for this call (the
 * value space/digit must use), then applies format's reset rule so the next
 * composition starts on page 0. `v_operator_key` mirrors format: '-' and '+'
 * are v-mode operators and must not page. */
uint32_t update_page(LastPick* state, const char* action, uint32_t action_len,
                     bool is_key, bool is_text, uint32_t total,
                     bool v_operator_key) {
    const uint32_t page_size = g_page_size == 0 ? 1 : g_page_size;
    const uint32_t last = total == 0 ? 0 : (total - 1) / page_size;
    if (state->page > last) state->page = last;
    bool paging = false;
    if (is_key && !v_operator_key) {
        if (text_is(action, action_len, "pagedown") ||
            text_is(action, action_len, "down")) {
            if (state->page < last) ++state->page;
            paging = true;
        } else if (text_is(action, action_len, "pageup") ||
                   text_is(action, action_len, "up")) {
            if (state->page > 0) --state->page;
            paging = true;
        } else if (text_is(action, action_len, "home")) {
            state->page = 0;
            paging = true;
        } else if (text_is(action, action_len, "end")) {
            state->page = last;
            paging = true;
        }
    }
    const uint32_t effective = state->page;
    if ((is_key && !paging && !is_arrow_action(action, action_len)) || is_text)
        state->page = 0;
    return effective;
}


/* --------------------------------------------------------------- hotwords */

/* Payload format: one "<word>\t<weight>" per line. Only the words are stored;
 * the cloud signature was already verified by pime-cloud-hotwords. */
uint32_t load_hotwords(const char* payload, uint32_t len) {
    uint32_t loaded = 0;
    uint32_t i = 0;
    while (i < len && loaded < 512) {
        const char* line = payload + i;
        uint32_t n = 0;
        while (i + n < len && payload[i + n] != '\n' && payload[i + n] != '\r')
            ++n;
        i += n;
        while (i < len && (payload[i] == '\n' || payload[i] == '\r')) ++i;
        if (n == 0 || line[0] == '#') continue;
        uint32_t tab = 0;
        while (tab < n && line[tab] != '\t') ++tab;
        if (tab == 0 || tab >= n || tab >= kMaxKey) continue;
        char key[kMaxKey];
        uint32_t key_len = 0;
        const char prefix[] = "hot/";
        for (const char* p = prefix; *p; ++p) key[key_len++] = *p;
        for (uint32_t k = 0; k < tab; ++k) key[key_len++] = line[k];
        const char* weight_text = line + tab + 1;
        const uint32_t weight_len = n - tab - 1;
        uint64_t weight = 0;
        if (!parse_uint(weight_text, weight_len, &weight)) continue;
        if (weight > 1000000) weight = 1000000;
        char value[24];
        const uint32_t value_len = format_uint(weight, value, sizeof(value));
        store_set(key, key_len, value, value_len);
        ++loaded;
    }
    return loaded;
}

void clear_hotwords() {
    char keys[128][kMaxKey];
    uint32_t lengths[128];
    uint32_t count = 0;
    store_scan("hot/", 128, [&](const char* key, uint32_t key_len, const char*,
                                uint32_t) {
        if (count >= 128 || key_len >= kMaxKey) return false;
        for (uint32_t i = 0; i < key_len; ++i) keys[count][i] = key[i];
        lengths[count] = key_len;
        ++count;
        return true;
    });
    for (uint32_t i = 0; i < count; ++i) store_del(keys[i], lengths[i]);
}

pime_status respond(uint8_t* out, uint32_t cap, uint32_t* out_len,
                    const Candidate* list, uint32_t count,
                    const LastPick* pick, uint32_t learned,
                    uint32_t hotwords) {
    Writer w(out, cap);
    w.map(4);
    w.key("state");
    {
        uint32_t fields = 0;
        if (pick && pick->valid) fields += 3;
        if (pick && pick->page) ++fields;
        if (pick && pick->chain_len) ++fields;
        if (pick && pick->chain_raw_len) ++fields;
        w.map(fields);
        if (pick && pick->valid) {
            w.key("last_raw");
            w.text(pick->raw, pick->raw_len);
            w.key("last_text");
            w.text(pick->text, pick->text_len);
            w.key("last_ms");
            w.u64(pick->ms);
        }
        if (pick && pick->page) {
            w.key("page");
            w.u64(pick->page);
        }
        if (pick && pick->chain_len) {
            w.key("chain");
            w.text(pick->chain, pick->chain_len);
        }
        if (pick && pick->chain_raw_len) {
            w.key("chain_raw");
            w.text(pick->chain_raw, pick->chain_raw_len);
        }
    }
    w.key("workspace");
    w.map(3);
    w.key("candidates");
    w.array(count);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t fields = 2;
        if (list[i].source) ++fields;
        if (list[i].words) ++fields;
        if (list[i].comment) ++fields;
        if (list[i].consumed) ++fields;
        w.map(fields);
        w.key("text");
        w.text(list[i].text, list[i].len);
        w.key("score");
        w.u64(list[i].score);
        if (list[i].source) {
            w.key("source");
            w.text(list[i].source, list[i].source_len);
        }
        if (list[i].words) {
            w.key("words");
            w.u64(list[i].words);
        }
        if (list[i].comment) {
            w.key("comment");
            w.text(list[i].comment);
        }
        if (list[i].consumed) {
            w.key("consumed");
            w.u64(list[i].consumed);
        }
    }
    w.key("learned");
    w.u64(learned);
    w.key("hotwords");
    w.u64(hotwords);
    w.key("handled");
    w.boolean(false);
    w.key("commands");
    w.array(0);
    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

}  // namespace

extern "C" {

PIME_EXPORT pime_status pime_init(const uint8_t* config, uint32_t len) {
    g_short_boost = 100;
    g_cohesion_boost = 1500;
    g_learn_boost = 20000;
    g_recent_boost = 4000;
    g_profile_boost = 3000;
    g_max_candidates = 4096;
    g_profile = 0;
    g_page_size = 5;
    g_user_boost = 8000;
    g_hotword_boost = 12000;
    g_word_boost = 6000;
    g_decay_days = 30;
    reset_store_caches();
    if (!config || !len) return PIME_OK;
    MapView root = MapView::of(Span{config, config + len});
    MapView settings = MapView::of(root.get("settings"));
    if (!settings.valid) return PIME_OK;
    uint64_t value = 0;
    if (settings.uint("short_boost", &value) && value <= 100000)
        g_short_boost = static_cast<uint32_t>(value);
    if (settings.uint("cohesion_boost", &value) && value <= 100000)
        g_cohesion_boost = static_cast<uint32_t>(value);
    if (settings.uint("learn_boost", &value) && value <= 1000000)
        g_learn_boost = static_cast<uint32_t>(value);
    if (settings.uint("recent_boost", &value) && value <= 1000000)
        g_recent_boost = static_cast<uint32_t>(value);
    if (settings.uint("profile_boost", &value) && value <= 1000000)
        g_profile_boost = static_cast<uint32_t>(value);
    if (settings.uint("max_candidates", &value) && value >= 1 &&
        value <= kMaxCandidates)
        g_max_candidates = static_cast<uint32_t>(value);
    if (settings.uint("page_size", &value) && value >= 1 &&
        value <= kMaxCandidates)
        g_page_size = static_cast<uint32_t>(value);
    if (settings.uint("user_boost", &value) && value <= 1000000)
        g_user_boost = static_cast<uint32_t>(value);
    if (settings.uint("hotword_boost", &value) && value <= 1000000)
        g_hotword_boost = static_cast<uint32_t>(value);
    if (settings.uint("word_boost", &value) && value <= 1000000)
        g_word_boost = static_cast<uint32_t>(value);
    if (settings.uint("decay_days", &value) && value <= 3650)
        g_decay_days = static_cast<uint32_t>(value);
    const char* profile = nullptr;
    uint32_t profile_len = 0;
    if (settings.text("profile", &profile, &profile_len)) {
        if (text_is(profile, profile_len, "chat"))
            g_profile = 1;
        else if (text_is(profile, profile_len, "code"))
            g_profile = 2;
        else if (text_is(profile, profile_len, "formal"))
            g_profile = 3;
        else
            g_profile = 0;
    }
    return PIME_OK;
}

PIME_EXPORT pime_status pime_process(const uint8_t* in, uint32_t in_len,
                                     uint8_t* out, uint32_t cap,
                                     uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;

    LastPick pick;
    load_state(frame, &pick);

    char raw[kMaxRaw];
    const uint32_t raw_len = read_raw(frame, raw, sizeof(raw));
    char corr_raw[kMaxRaw];
    const uint32_t corr_raw_len =
        read_corrected_raw(frame, corr_raw, sizeof(corr_raw));
    const bool has_corr_raw =
        corr_raw_len > 0 &&
        !(corr_raw_len == raw_len &&
          Frame::equal(corr_raw, corr_raw_len, raw, raw_len));
    const uint64_t now = host_time(1);
    const uint32_t now_day =
        static_cast<uint32_t>((now / 86400000ull) & 0xffffffffu);

    const char* type = nullptr;
    uint32_t type_len = 0;
    const bool has_type = frame.event.text("type", &type, &type_len);
    const bool is_candidate =
        has_type && text_is(type, type_len, "candidate");

    const char* action = nullptr;
    uint32_t action_len = 0;
    span_text(frame.workspace_value("plugin/pime-keymap-default/action"), &action,
              &action_len);

    static Candidate candidates[kMaxCandidates];
    uint32_t count = read_candidates(frame, candidates);

    if (!is_candidate && text_is(action, action_len, "backspace")) {
        /* Backspace undo covers both the per-reading pick and the user
         * dictionary entry written by the same commit. */
        if (pick.valid && now >= pick.ms && now - pick.ms <= kUndoWindowMs &&
            pick.raw_len > 0 && pick.text_len > 0) {
            char key[kMaxKey];
            const uint32_t key_len =
                make_pair_key("usr/", pick.raw, pick.raw_len, pick.text,
                              pick.text_len, key);
            decrement_counter(key, key_len);
            if (pick.text_len < kMaxKey - 3) {
                uint32_t wf_len = 0;
                make_key("wf/", pick.text, pick.text_len, key, &wf_len);
                decrement_counter(key, wf_len);
                g_wf_loaded = false;
            }
        }
        undo_selection(pick, now, &pick);
    }

    const bool is_text = has_type && text_is(type, type_len, "text");
    const bool is_key = has_type && text_is(type, type_len, "key");

    /* Hotword payloads arrive from the host/cloud service (pime-cloud-hotwords
     * verifies the signature; the host forwards the payload here). */
    if (has_type && text_is(type, type_len, "hotword.update")) {
        const char* payload = nullptr;
        uint32_t payload_len = 0;
        if (frame.event.text("payload", &payload, &payload_len)) {
            (void)load_hotwords(payload, payload_len);
            g_hot_loaded = false;
        }
    } else if (has_type && text_is(type, type_len, "hotword.clear")) {
        clear_hotwords();
        g_hot_loaded = false;
    }

    if (count == 0 && raw_len == 0 && !is_candidate && !is_key && !is_text) {
        return respond(out, cap, out_len, candidates, 0, &pick, 0, 0);
    }

    /* The displayed list may be a merged view from an earlier plugin; then the
     * index/space mapping below does not address this array. */
    const bool preferred =
        has_preferred_candidates(frame) || looks_english(frame, raw, raw_len);
    uint64_t keycode = 0;
    frame.event.uint("keycode", &keycode);
    const bool v_mode = raw_len > 0 && (raw[0] == 'v' || raw[0] == 'V');
    const bool v_operator_key =
        v_mode && (keycode == kKeyOemMinus || keycode == kKeyOemPlus ||
                   keycode == kKeySubtract || keycode == kKeyAdd);
    const uint32_t effective_page = update_page(
        &pick, action, action_len, is_key, is_text, count, v_operator_key);

    bool commit = false;
    uint64_t index = 0;
    if (!preferred) {
        if (is_key && text_is(action, action_len, "space")) {
            commit = count > 0;
            index = static_cast<uint64_t>(effective_page) * g_page_size;
        } else if (is_key && text_is(action, action_len, "digit")) {
            uint64_t digit = 0;
            if (span_uint(frame.workspace_value("plugin/pime-keymap-default/digit"),
                          &digit) &&
                digit >= 1 && digit <= 9) {
                index =
                    static_cast<uint64_t>(effective_page) * g_page_size + digit - 1;
                commit = true;
            }
        } else if (is_candidate && frame.event.uint("index", &index)) {
            commit = true;
        }
    }

    /* Rank first, learn second (the index addresses the list displayed by the
     * previous call, so the order must survive until learning runs). */
    /* Inject user words first so the boosts below (learning, base, hotwords,
     * recency, word frequency) treat an injected word exactly like the same
     * word when it is present in a larger candidate batch. */
    uint32_t injected = 0;
    uint32_t max_usr_count = 0;
    uint32_t learned = apply_user_words(raw, raw_len, candidates, &count,
                                        g_max_candidates, &max_usr_count, false,
                                        &injected, now_day);
    apply_learning(raw, raw_len, candidates, count, max_usr_count, now_day,
                   false);
    if (has_corr_raw && !has_exact_pick(raw, raw_len)) {
        uint32_t corr_max_usr = 0;
        learned += apply_user_words(corr_raw, corr_raw_len, candidates, &count,
                                    g_max_candidates, &corr_max_usr, true,
                                    &injected, now_day);
        apply_learning(corr_raw, corr_raw_len, candidates, count, corr_max_usr,
                       now_day, true);
    }
    apply_base_boosts(candidates, count);
    const uint32_t hotword_hits = apply_hotwords(candidates, count);
    apply_recency(candidates, count, now);
    apply_word_frequency(candidates, count, now_day);
    apply_profile(candidates, count);
    sort_candidates(candidates, count);
    if (count > g_max_candidates) count = g_max_candidates;

    if (count > 0 &&
        text_is(candidates[0].source, candidates[0].source_len, "corrected") &&
        !candidates[0].comment) {
        candidates[0].comment = "纠错";
    }

    if (commit && index < count) {
        const bool use_corr = has_corr_raw && candidates[index].from_corrected;
        const char* learn_key = use_corr ? corr_raw : raw;
        const uint32_t learn_key_len = use_corr ? corr_raw_len : raw_len;
        learn_selection(candidates, count, index, learn_key, learn_key_len, now,
                        &pick);
        user_learn(learn_key, learn_key_len, candidates[index].text,
                   candidates[index].len, candidates[index].base_score, &pick);
        pick.page = 0;
    }
    return respond(out, cap, out_len, candidates, count, &pick, learned,
                   hotword_hits);
}

PIME_EXPORT pime_status pime_on_event(const uint8_t*, uint32_t, uint8_t* out,
                                      uint32_t cap, uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    return respond(out, cap, out_len, nullptr, 0, nullptr, 0, 0);
}

PIME_EXPORT void pime_shutdown(void) {
    g_short_boost = 100;
    g_cohesion_boost = 1500;
    g_learn_boost = 20000;
    g_recent_boost = 4000;
    g_profile_boost = 3000;
    g_max_candidates = 4096;
    g_profile = 0;
    g_page_size = 5;
    g_user_boost = 8000;
    g_hotword_boost = 12000;
    g_word_boost = 6000;
    g_decay_days = 30;
    reset_store_caches();
}

PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"
