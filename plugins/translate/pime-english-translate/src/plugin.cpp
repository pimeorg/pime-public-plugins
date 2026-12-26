/*
 * pime-english-translate: English fragment -> scored candidates.
 *
 * Reads plugin/pime-english-parse/raw and writes
 * plugin/pime-english-translate/candidates.
 *
 * The typed text keeps its own case and always comes first, so space, enter or
 * punctuation never silently replaces it with a dictionary word. Completion and
 * spelling suggestions follow, transformed to the case the user is typing:
 * all capitals stay all capitals, a leading capital keeps capitalising.
 */
#include <pime/plugin_api.h>

#include <pimeplug/memory.hpp>

#include <pimeplug/asset.hpp>
#include <pimeplug/candidates.hpp>
#include <pimeplug/cbor.hpp>
#include <pimeplug/dict.hpp>
#include <pimeplug/workspace.hpp>

using namespace pimeplug;

namespace {

constexpr uint32_t kScratchBytes = 16384;
constexpr uint32_t kMaxTyped = 64;
constexpr uint32_t kMaxCandidates = 32;
constexpr uint32_t kExactBoost = 10000;
constexpr uint32_t kLetterCost = 350;
constexpr uint32_t kSuggestionCost = 4000;
constexpr uint32_t kMaxDictBytes = 1024 * 1024;
constexpr uint32_t kMaxDictEntries = 48000;
constexpr uint32_t kMaxUpstream = 16;
constexpr uint32_t kMaxMerged = 32;
/* English items shown before the Chinese list in a mixed view. The raw text
 * and its two best completions answer "this is English"; more would push every
 * Chinese candidate off the first chain page. */
constexpr uint32_t kMixedEnglishHead = 3;
/* Shortest raw text that may bring English into a Chinese view. Two letters
 * are still ambiguous between a pinyin abbreviation and a short English word
 * (`go`, `ok`, `hi`), so they stay Chinese-only; from three letters on
 * (`goo`, `hel`, `dont`) the input reads as a word worth completing. */
constexpr uint32_t kMixedMinLength = 3;
/* English must earn the head of a Chinese view. A lone rare proper noun
 * (`tij` -> Tijuana, freq 7) is not evidence the user meant English, so it
 * follows the Chinese candidates instead of pushing the raw text ahead of
 * them. 50 is the dictionary's own floor for lowercase words, i.e. the line
 * between "a word people type" and "a name that shares a prefix". */
constexpr uint32_t kMixedMinWordFrequency = 50;

const char kParseId[] = "pime-english-parse";
const char kPinyinParseId[] = "pime-pinyin-parse";

/* Chinese candidate arrays in format's preference order. The merged view must
 * start from exactly the list format would otherwise show. */
const char* const kChineseSources[] = {
    "pime-shape-translate", "pime-shortcuts",        "pime-hans-hant",
    "pime-special-candidates", "pime-pinyin-rank",   "pime-pinyin-translate",
};

struct EngEntry {
    uint32_t key_off;
    uint32_t text_off;
    uint32_t freq;
    uint16_t key_len;
    uint16_t text_len;
};

alignas(8) uint8_t g_scratch[kScratchBytes];
alignas(8) uint8_t g_dict[kMaxDictBytes];
uint32_t g_dict_len = 0;
bool g_dict_loaded = false;
EngEntry g_entries[kMaxDictEntries];
uint32_t g_entry_count = 0;
bool g_entries_sorted = false;

uint32_t g_max_candidates = 8;
uint32_t g_completion_limit = 24;
bool g_completion = true;
bool g_corrections = true;

Candidate g_candidates[kMaxCandidates];
uint32_t g_count = 0;
/* Evidence gathered by lookup() for the mixed view: the typed text itself
 * being a dictionary word, or the most frequent completion it prefixes. */
bool g_exact_hit = false;
uint32_t g_best_completion_freq = 0;

int32_t cmp_keys(const char* a, uint32_t alen, const char* b, uint32_t blen) {
    const uint32_t n = alen < blen ? alen : blen;
    const int r = n ? __builtin_memcmp(a, b, n) : 0;
    if (r != 0) return r < 0 ? -1 : 1;
    if (alen == blen) return 0;
    return alen < blen ? -1 : 1;
}

bool load_dict() {
    if (g_dict_loaded) return g_dict_len > 0;
    g_dict_loaded = true;
    g_entry_count = 0;
    g_entries_sorted = true;
    AssetHandle handle;
    if (!asset_open("english.dict", &handle)) return false;
    uint32_t size = 0;
    bool ok = asset_size(handle, &size) && size > 0 && size + 64 <= sizeof(g_dict);
    if (ok) {
        uint32_t got = 0;
        ok = asset_read(handle, 0, size, g_dict, sizeof(g_dict), &got) && got > 0;
        if (ok) g_dict_len = got;
    }
    asset_close(handle);
    if (!ok) return false;

    const char* base = reinterpret_cast<const char*>(g_dict);
    Dict dict;
    dict.load(base, g_dict_len);
    const char* prev_key = nullptr;
    uint32_t prev_len = 0;
    dict.each([&](const DictEntry& e) {
        if (g_entry_count >= kMaxDictEntries) return;
        if (e.key_len > 0xffffu || e.text_len > 0xffffu) return;
        if (g_entries_sorted && prev_key &&
            (prev_len == 0 || e.key_len == 0 ||
             static_cast<uint8_t>(prev_key[0]) > static_cast<uint8_t>(e.key[0]) ||
             (prev_key[0] == e.key[0] &&
              cmp_keys(prev_key, prev_len, e.key, e.key_len) > 0))) {
            g_entries_sorted = false;
        }
        prev_key = e.key;
        prev_len = e.key_len;
        EngEntry& dst = g_entries[g_entry_count++];
        dst.key_off = static_cast<uint32_t>(e.key - base);
        dst.text_off = static_cast<uint32_t>(e.text - base);
        dst.freq = e.freq;
        dst.key_len = static_cast<uint16_t>(e.key_len);
        dst.text_len = static_cast<uint16_t>(e.text_len);
    });
    return g_entry_count > 0;
}

char lower_ascii(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

/* In the English chain english-parse supplies the fragment; in the Chinese
 * chain the same plugin mirrors the pinyin raw text so a clearly English
 * fragment (`goo`, `hel`) can be completed without switching modes. */
uint32_t read_typed(const Frame& frame, char* out) {
    uint32_t len = 0;
    const char* text = nullptr;
    uint32_t text_len = 0;
    WorkspaceKey raw = full_key(kParseId, "raw");
    if (!span_text(frame.workspace_value(raw.text), &text, &text_len)) {
        WorkspaceKey pinyin = full_key(kPinyinParseId, "raw");
        if (!span_text(frame.workspace_value(pinyin.text), &text, &text_len))
            return 0;
    }
    if (text_len > kMaxTyped) text_len = kMaxTyped;
    for (uint32_t i = 0; i < text_len; ++i) out[len++] = text[i];
    return len;
}

/* True when the chain has a pinyin parser in it (the Chinese generation). */
bool has_pinyin_context(const Frame& frame) {
    WorkspaceKey raw = full_key(kPinyinParseId, "raw");
    const char* text = nullptr;
    uint32_t len = 0;
    return span_text(frame.workspace_value(raw.text), &text, &len);
}

/* Matching key: lowercase with apostrophes removed (`dont` finds `don't`). */
uint32_t match_key(const char* typed, uint32_t len, char* out) {
    uint32_t out_len = 0;
    for (uint32_t i = 0; i < len; ++i) {
        const char c = lower_ascii(typed[i]);
        if (c != '\'') out[out_len++] = c;
    }
    return out_len;
}

uint32_t append_utf8(uint32_t cp, char* out) {
    if (cp < 0x80) {
        out[0] = static_cast<char>(cp);
        return 1;
    }
    if (cp < 0x800) {
        out[0] = static_cast<char>(0xc0 | (cp >> 6));
        out[1] = static_cast<char>(0x80 | (cp & 0x3f));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = static_cast<char>(0xe0 | (cp >> 12));
        out[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
        out[2] = static_cast<char>(0x80 | (cp & 0x3f));
        return 3;
    }
    out[0] = static_cast<char>(0xf0 | (cp >> 18));
    out[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
    out[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
    out[3] = static_cast<char>(0x80 | (cp & 0x3f));
    return 4;
}

uint32_t decode_utf8(const char* text, uint32_t len, uint32_t* index) {
    const uint8_t b0 = static_cast<uint8_t>(text[*index]);
    uint32_t width = 1;
    uint32_t cp = b0;
    if (b0 >= 0xf0) {
        width = 4;
        cp = b0 & 0x07;
    } else if (b0 >= 0xe0) {
        width = 3;
        cp = b0 & 0x0f;
    } else if (b0 >= 0xc0) {
        width = 2;
        cp = b0 & 0x1f;
    }
    if (*index + width > len) width = 1;
    for (uint32_t i = 1; i < width; ++i)
        cp = (cp << 6) | (static_cast<uint8_t>(text[*index + i]) & 0x3f);
    *index += width;
    return cp;
}

/* Applies the typed capitalisation to a dictionary word. */
void copy_with_case(const char* word, uint32_t len, bool all_caps, bool cap,
                    char* out, uint32_t* out_len) {
    uint32_t written = 0;
    uint32_t index = 0;
    bool first = true;
    while (index < len) {
        uint32_t cp = decode_utf8(word, len, &index);
        if (first && !all_caps && cap && cp >= 'a' && cp <= 'z')
            cp = static_cast<uint32_t>(cp - 'a' + 'A');
        if (all_caps && cp >= 'a' && cp <= 'z')
            cp = static_cast<uint32_t>(cp - 'a' + 'A');
        first = false;
        written += append_utf8(cp, out + written);
    }
    *out_len = written;
}

/* Keeps the highest-scoring candidates. The dictionary is sorted, so cutting
 * the scan at the first N would keep whichever words happen to start earliest
 * (`hel` filled its slots with `held`/`helen`/... and dropped `hello`) and
 * made a frequency ranking pointless. */
void push_candidate(const char* text, uint32_t text_len, int32_t score,
                    const char* source, const char* comment,
                    uint32_t comment_len) {
    Candidate* slot = nullptr;
    if (g_count < kMaxCandidates) {
        slot = &g_candidates[g_count++];
    } else {
        uint32_t worst = 0;
        for (uint32_t i = 1; i < g_count; ++i) {
            if (g_candidates[i].score < g_candidates[worst].score) worst = i;
        }
        if (score <= g_candidates[worst].score) return;
        slot = &g_candidates[worst];
    }
    slot->set_text(text, text_len);
    slot->score = score;
    slot->set_source(source);
    slot->comment_len = 0;
    if (comment && comment_len) slot->set_comment(comment, comment_len);
}

bool key_starts_with(const char* key, uint32_t key_len, const char* typed,
                     uint32_t typed_len) {
    if (key_len < typed_len) return false;
    for (uint32_t i = 0; i < typed_len; ++i)
        if (key[i] != typed[i]) return false;
    return true;
}

/* Bounded Damerau-Levenshtein distance (transposition counts as one edit). */
uint32_t edit_distance(const char* a, uint32_t a_len, const char* b,
                       uint32_t b_len) {
    if (a_len > b_len + 2 || b_len > a_len + 2) return 3;
    uint32_t prev2[66];
    uint32_t prev[66];
    uint32_t row[66];
    for (uint32_t j = 0; j <= b_len; ++j) prev[j] = j;
    for (uint32_t i = 1; i <= a_len; ++i) {
        row[0] = i;
        for (uint32_t j = 1; j <= b_len; ++j) {
            const uint32_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
            uint32_t value = prev[j - 1] + cost;
            if (prev[j] + 1 < value) value = prev[j] + 1;
            if (row[j - 1] + 1 < value) value = row[j - 1] + 1;
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] &&
                a[i - 2] == b[j - 1] && prev2[j - 2] + 1 < value)
                value = prev2[j - 2] + 1;
            row[j] = value;
        }
        for (uint32_t j = 0; j <= b_len; ++j) {
            prev2[j] = prev[j];
            prev[j] = row[j];
        }
    }
    return prev[b_len];
}

void lookup(const char* key, uint32_t key_len, bool all_caps, bool cap,
            bool suggestions) {
    const char* base = reinterpret_cast<const char*>(g_dict);

    g_exact_hit = false;
    g_best_completion_freq = 0;
    char formed[128];
    uint32_t formed_len = 0;
    bool matched = false;

    auto visit = [&](const EngEntry& entry) {
        const char* et = base + entry.text_off;
        matched = true;
        if (entry.key_len > key_len && !g_completion) return;
        const bool exact = entry.key_len == key_len;
        if (exact)
            g_exact_hit = true;
        else if (entry.freq > g_best_completion_freq)
            g_best_completion_freq = entry.freq;
        copy_with_case(et, entry.text_len, all_caps, cap, formed, &formed_len);
        const uint32_t extra = entry.key_len - key_len;
        const int32_t score =
            static_cast<int32_t>(entry.freq) +
            static_cast<int32_t>(exact ? kExactBoost : 0) -
            static_cast<int32_t>(kLetterCost * extra);
        push_candidate(formed, formed_len, score,
                       exact ? "dict" : "completion", nullptr, 0);
    };

    if (g_entries_sorted) {
        uint32_t lo = 0;
        uint32_t hi = g_entry_count;
        while (lo < hi) {
            const uint32_t mid = lo + (hi - lo) / 2;
            const EngEntry& e = g_entries[mid];
            if (cmp_keys(base + e.key_off, e.key_len, key, key_len) < 0)
                lo = mid + 1;
            else
                hi = mid;
        }
        for (uint32_t i = lo; i < g_entry_count; ++i) {
            const EngEntry& e = g_entries[i];
            if (!key_starts_with(base + e.key_off, e.key_len, key, key_len))
                break;
            visit(e);
        }
    } else {
        for (uint32_t i = 0; i < g_entry_count; ++i) {
            const EngEntry& e = g_entries[i];
            if (!key_starts_with(base + e.key_off, e.key_len, key, key_len))
                continue;
            visit(e);
        }
    }

    /* In a pinyin chain a spelling suggestion is worse than useless: `nih`
     * is on its way to `nihao`, and edit-distance matches turn it into
     * `big`/`air`. Mixed mode therefore only supplements real prefix hits. */
    if (matched || !g_corrections || !suggestions) return;

    uint32_t found = 0;
    for (uint32_t i = 0; i < g_entry_count && found < g_max_candidates; ++i) {
        const EngEntry& e = g_entries[i];
        if (key_len > static_cast<uint32_t>(e.key_len) + 2 ||
            static_cast<uint32_t>(e.key_len) > key_len + 2)
            continue;
        const uint32_t distance =
            edit_distance(key, key_len, base + e.key_off, e.key_len);
        if (distance > 2) continue;
        copy_with_case(base + e.text_off, e.text_len, all_caps, cap, formed,
                       &formed_len);
        const int32_t score = static_cast<int32_t>(e.freq) -
                              static_cast<int32_t>(kSuggestionCost * distance);
        push_candidate(formed, formed_len, score, "suggestion", "拼写建议",
                       cstr_len("拼写建议"));
        ++found;
    }
}

bool source_is(const Candidate& c, const char* expected) {
    const uint32_t len = cstr_len(expected);
    return c.source_len == len &&
           Frame::equal(c.source, c.source_len, expected, len);
}

/* Sorts and dedupes the English candidates in place; returns the count. */
uint32_t collect_sorted() {
    sort_candidates(g_candidates, g_count);
    uint32_t written = 0;
    uint32_t completions = 0;
    for (uint32_t i = 0; i < g_count; ++i) {
        if (written >= g_max_candidates) break;
        bool duplicate = false;
        for (uint32_t j = 0; j < written; ++j) {
            if (g_candidates[j].text_len == g_candidates[i].text_len &&
                Frame::equal(g_candidates[j].text, g_candidates[j].text_len,
                             g_candidates[i].text, g_candidates[i].text_len)) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;
        /* The limit applies after ranking, to completions only: the typed
         * text and exact dictionary hits are always kept. */
        if (source_is(g_candidates[i], "completion")) {
            if (completions >= g_completion_limit) continue;
            ++completions;
        }
        g_candidates[written++] = g_candidates[i];
    }
    return written;
}

/* True when the pinyin parser says the raw letters form complete syllables.
 * `goo`/`hel`/`nh` are not; `ni`/`nihao`/`xian` are. */
bool pinyin_complete(const Frame& frame) {
    WorkspaceKey key = full_key(kPinyinParseId, "complete");
    bool complete = false;
    if (span_bool(frame.workspace_value(key.text), &complete)) return complete;
    /* Older pinyin-parse without the flag: translate adds the raw candidate
     * only when the letters are not a complete pinyin reading. */
    Candidate list[kMaxCandidates] = {};
    bool ok = false;
    const uint32_t count =
        read_candidates(frame, "pime-pinyin-translate", "candidates", list,
                        kMaxCandidates, &ok);
    if (!ok) return false;
    for (uint32_t i = 0; i < count; ++i)
        if (source_is(list[i], "raw")) return false;
    return true;
}

/* True when the pinyin parser reports the two-segment abbreviation shape
 * (`benj`, `key`, `wom`): a complete syllable plus the next initial. Such
 * input is on its way to a Chinese word, so English must not outrank it even
 * when the typed text is an English word itself (`key`, `went`, `rug`). */
bool pinyin_abbreviation(const Frame& frame) {
    WorkspaceKey key = full_key(kPinyinParseId, "abbreviation");
    bool value = false;
    return span_bool(frame.workspace_value(key.text), &value) && value;
}

/* True when pime-pinyin-translate resolved the raw input to a corrected Pinyin
 * reading ("wishi" -> "woshi", "saun" -> "suan"). Prefix-only English matches
 * ("wishing", "Saunders") must then stay behind the corrected Chinese list,
 * whereas an exact English dictionary word ("linux", "hello", "goo") still
 * keeps the English head. */
bool has_pinyin_correction(const Frame& frame) {
    WorkspaceKey key = full_key("pime-pinyin-translate", "corrected_raw");
    const char* text = nullptr;
    uint32_t len = 0;
    return span_text(frame.workspace_value(key.text), &text, &len) && len > 0;
}

bool ascii_word(const char* text, uint32_t len) {
    for (uint32_t i = 0; i < len; ++i) {
        const char c = text[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '\''))
            return false;
    }
    return true;
}

bool has_vowel(const char* text, uint32_t len) {
    for (uint32_t i = 0; i < len; ++i) {
        const char c = lower_ascii(text[i]);
        if (c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u' ||
            c == 'y')
            return true;
    }
    return false;
}

/* A Chinese chain only offers English candidates for input that is at least
 * kMixedMinLength letters, cannot be read as complete pinyin and looks like a
 * word (letters plus a vowel). Pure abbreviations such as `nh`/`zsh` stay
 * Chinese-only. */
bool mixed_eligible(const Frame& frame, const char* typed, uint32_t len) {
    if (len > 0 && typed[0] >= 'A' && typed[0] <= 'Z' &&
        ascii_word(typed, len))
        return true;
    if (len < kMixedMinLength || !ascii_word(typed, len) ||
        !has_vowel(typed, len))
        return false;
    return !pinyin_complete(frame);
}

/* The first non-empty Chinese array, in candidates-format's preference order. */
uint32_t read_chinese(const Frame& frame, Candidate* out, uint32_t max) {
    for (const char* id : kChineseSources) {
        bool ok = false;
        const uint32_t count =
            read_candidates(frame, id, "candidates", out, max, &ok);
        if (ok && count > 0) return count;
    }
    return 0;
}

bool same_text(const Candidate& c, const char* text, uint32_t len) {
    return c.text_len == len && Frame::equal(c.text, c.text_len, text, len);
}

/* The raw text and its best completions come first (the input is clearly
 * English), then the Chinese list so nothing is lost, then any remaining
 * English completions so they stay reachable by paging. `head` is 0 when the
 * English evidence is too weak to outrank Chinese. Duplicates are dropped
 * wherever they appear. */
uint32_t merge_english(const Candidate* chinese, uint32_t chinese_count,
                       const Candidate* english, uint32_t english_count,
                       uint32_t head, Candidate* out) {
    uint32_t written = 0;
    if (head > english_count) head = english_count;
    for (uint32_t i = 0; i < head && written < kMaxMerged; ++i)
        out[written++] = english[i];
    for (uint32_t i = 0; i < chinese_count && written < kMaxMerged; ++i) {
        bool duplicate = false;
        for (uint32_t j = 0; j < written; ++j) {
            if (same_text(out[j], chinese[i].text, chinese[i].text_len)) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) out[written++] = chinese[i];
    }
    for (uint32_t i = head; i < english_count && written < kMaxMerged; ++i) {
        bool duplicate = false;
        for (uint32_t j = 0; j < written; ++j) {
            if (same_text(out[j], english[i].text, english[i].text_len)) {
                duplicate = true;
                break;
            }
        }
        if (!duplicate) out[written++] = english[i];
    }
    return written;
}

}  // namespace

extern "C" {

PIME_EXPORT pime_status pime_init(const uint8_t* config, uint32_t len) {
    g_dict_loaded = false;
    g_dict_len = 0;
    g_entry_count = 0;
    g_entries_sorted = false;
    g_max_candidates = 8;
    g_completion_limit = 24;
    g_completion = true;
    g_corrections = true;
    g_count = 0;
    if (!config || !len) return PIME_OK;
    MapView root = MapView::of(Span{config, config + len});
    MapView settings = MapView::of(root.get("settings"));
    if (!settings.valid) return PIME_OK;
    uint64_t value = 0;
    if (settings.uint("max_candidates", &value) && value >= 1 && value <= 32)
        g_max_candidates = static_cast<uint32_t>(value);
    if (settings.uint("completion_limit", &value) && value >= 0 && value <= 32)
        g_completion_limit = static_cast<uint32_t>(value);
    bool flag = true;
    if (settings.boolean("completion", &flag)) g_completion = flag;
    if (settings.boolean("corrections", &flag)) g_corrections = flag;
    return PIME_OK;
}

PIME_EXPORT pime_status pime_process(const uint8_t* in, uint32_t in_len,
                                     uint8_t* out, uint32_t cap,
                                     uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;

    const bool chinese = has_pinyin_context(frame);

    char typed[kMaxTyped];
    const uint32_t typed_len = read_typed(frame, typed);

    /* In a pinyin chain English is only a supplement for clearly English
     * fragments; complete pinyin must not pay for a dictionary scan. */
    const bool eligible = !chinese || mixed_eligible(frame, typed, typed_len);

    uint32_t english_count = 0;
    if (eligible) {
        if (!load_dict()) return PIME_NOT_FOUND;
        g_count = 0;
        if (typed_len > 0) {
            /* The typed text is never replaced without the user asking. */
            push_candidate(typed, typed_len, 0x7ffffff, "raw", nullptr, 0);

            char key[kMaxTyped];
            const uint32_t key_len = match_key(typed, typed_len, key);

            bool all_caps = typed_len > 1;
            for (uint32_t i = 0; i < typed_len; ++i) {
                if (typed[i] >= 'a' && typed[i] <= 'z') {
                    all_caps = false;
                    break;
                }
            }
            const bool capitalized = typed[0] >= 'A' && typed[0] <= 'Z';
            lookup(key, key_len, all_caps, capitalized, !chinese);
        }
        english_count = collect_sorted();
    }
    bool any = english_count > 0;

    Candidate upstream[kMaxUpstream] = {};
    Candidate merged[kMaxMerged] = {};
    uint32_t merged_count = 0;
    if (chinese && english_count > 0) {
        const bool leading_upper =
            typed_len > 0 && typed[0] >= 'A' && typed[0] <= 'Z';
        bool english_added = false;
        for (uint32_t i = 0; i < english_count; ++i)
            if (!same_text(g_candidates[i], typed, typed_len))
                english_added = true;
        /* Only the raw duplicate: leave the Chinese view untouched so format
         * keeps its usual list and rank's index mapping stays valid. Nothing
         * was supplemented, so the event is not handled either. */
        if (english_added || g_exact_hit || leading_upper) {
            const uint32_t chinese_count =
                read_chinese(frame, upstream, kMaxUpstream);
            const bool chinese_corrected =
                (chinese_count > 0 && source_is(upstream[0], "corrected")) ||
                has_pinyin_correction(frame);
            /* A pinyin abbreviation (`benj`, `key`, `wom`) always keeps the
             * Chinese head, and a corrected pinyin typo (`wishi` -> 我是,
             * `saun` -> 算) is not displaced by mere prefix completions
             * (`wishing`, `Saunders`). Otherwise English wins with an exact
             * dictionary word or a completion people type; a lone rare proper
             * noun does not (`tij` -> Tijuana stays behind the Chinese list). */
            const bool strong =
                leading_upper ||
                (!pinyin_abbreviation(frame) &&
                 (g_exact_hit ||
                  (!chinese_corrected &&
                   g_best_completion_freq >= kMixedMinWordFrequency)));
            const uint32_t head = strong ? kMixedEnglishHead : 0;
            merged_count = merge_english(upstream, chinese_count, g_candidates,
                                         english_count, head, merged);
        } else {
            any = false;
        }
    }
    g_count = 0;

    Writer w(out, cap);
    w.map(4);
    w.key("state");
    w.map(0);
    w.key("workspace");
    w.map(1);
    if (chinese)
        write_candidates(w, merged, merged_count);
    else
        write_candidates(w, g_candidates, english_count);
    w.key("handled");
    w.boolean(any);
    w.key("commands");
    w.array(0);

    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

PIME_EXPORT pime_status pime_on_event(const uint8_t*, uint32_t, uint8_t* out,
                                      uint32_t cap, uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Writer w(out, cap);
    w.map(4);
    w.key("state");
    w.map(0);
    w.key("workspace");
    w.map(0);
    w.key("handled");
    w.boolean(false);
    w.key("commands");
    w.array(0);
    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

PIME_EXPORT void pime_shutdown(void) {
    g_dict_loaded = false;
    g_dict_len = 0;
    g_entry_count = 0;
    g_entries_sorted = false;
    g_count = 0;
}

PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"