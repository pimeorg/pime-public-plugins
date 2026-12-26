/*
 * pime-pinyin-translate: raw-letter lattice -> scored candidates.
 *
 * The parser still publishes a display segmentation, but translation does not
 * trust it: every position of the raw letters is a node, and a dictionary
 * entry may cover a run of letters if each of its syllables is a prefix of
 * the chunk taken from that run. This handles all three input styles without
 * having to commit to one segmentation first:
 *
 *   wo shi   -> 我是      (full syllables)
 *   w s      -> 我是      (initials)
 *   w sh     -> 我是      (mixed partial syllables)
 *   hai bu gou -> 还不够  (or h b g)
 *
 * It also keeps valid alternative segmentations alive: "xian" can reach 先
 * (xian) and 西安 (xi an), "ysh" can reach 也是 (y/s/h or y/sh) and 有时候.
 *
 * Matching accepts fuzzy spellings (zh/z, ch/c, sh/s, n/l, an/ang, en/eng,
 * in/ing, ian/iang, uan/uang, ü/u) when settings.fuzzy is on. Candidates are
 * produced by a bounded beam search over the lattice, so combinations of one-
 * and multi-syllable words compose into sentences ("w s m" -> 我是吗).
 *
 * State: none. Output: plugin/pime-pinyin-translate/candidates.
 */
#include <pime/plugin_api.h>

#include <pimeplug/asset.hpp>
#include <pimeplug/cbor.hpp>
#include <pimeplug/dict.hpp>
#include <pimeplug/memory.hpp>
#include <pimeplug/pdict.hpp>
#include <pimeplug/pinyin.hpp>
#include <pimeplug/utf8.hpp>
#include <pimeplug/workspace.hpp>

using namespace pimeplug;

namespace {

constexpr uint32_t kScratchBytes = 16384;
constexpr uint32_t kMaxInputBytes = 64;
constexpr uint32_t kMaxSyllables = 8;
constexpr uint32_t kMaxEntries = 196608;
constexpr uint32_t kMaxSyllableTypes = 512;
constexpr uint32_t kSyllableHashSlots = 1024;
constexpr uint32_t kMatchLengths = 7;
constexpr uint32_t kDictBytes = 6 * 1024 * 1024;
/* Paged binary dictionaries (PDICT v1) and word-level bigram LM (PLM1) share
 * one 512 KB LRU page cache (128 * 4 KB). Neither the 1.61M full dictionary
 * nor any mounted external/domain .pdict files enter static linear memory. */
constexpr uint32_t kPageCacheSlots = 1024;
constexpr uint32_t kMaxExtDicts = 16;
constexpr uint32_t kMaxActivePacks = 16;
constexpr uint32_t kMaxCandidates = 4096;
constexpr uint32_t kMaxDirect = 4096;
constexpr uint32_t kBeam = 16;
constexpr uint32_t kEdgesPerSpan = 24;
constexpr uint32_t kPathBytes = 96;
/* Upper bound on equally-ranked corrected readings parsed out of the
 * workspace; each gets a full lattice, so keep it small. */
constexpr uint32_t kMaxCorrections = 8;
/* Sized to the shipped assets (532,417 B and 1,193,571 B) with a small
 * margin; both are loaded whole into static buffers. */
constexpr uint32_t kCollocationBytes = 560 * 1024;
constexpr uint32_t kCollocationSlots = 65536;

/* Scoring is a small unigram model over the dictionary. Frequencies are
 * counts, so each word contributes log2(freq); subtracting a corpus-scale
 * constant per word turns that into a log probability, which makes comparing
 * "one compound word" against "two single characters" meaningful. Cohesion
 * grows with the number of raw letters a word consumes: an abbreviation like
 * "dd" must reach 等等 rather than the two very frequent characters 的+的. */
constexpr int32_t kContextLog = 26500;
constexpr int32_t kAbbrevCost = 300;   /* per omitted letter */
constexpr int32_t kFuzzyCost = 2000;   /* per fuzzy initial/final */
constexpr int32_t kWordBonus = 9000;   /* compound-word cohesion per extra letter */
/* The raw input is itself a complete syllable, so any reading that leaves part
 * of a syllable untyped is a guess: it either splits the letters into several
 * syllables ("lin" -> "li" + "n" -> 理论) or stretches them over a longer one
 * ("lin" -> 领, "xian" -> 想). Frequencies are big enough that such frequent
 * words otherwise outrank 林, which spells "lin" on its own; charge them so the
 * reading that uses every letter as typed wins. Inputs that are not a single
 * syllable ("ws", "hbg", "deg", "nihao") are unaffected. */
constexpr int32_t kSplitGuessCost = 4000;
constexpr int32_t kScoreBase = 500000;
constexpr int32_t kCollocationFloor = 14000; /* ignore rare pairs */
constexpr int32_t kCollocationCap = 9000;   /* never outweigh word cohesion */

const char kParseId[] = "pime-pinyin-parse";

alignas(8) uint8_t g_scratch[kScratchBytes];
alignas(8) uint8_t g_dict[kDictBytes];
uint32_t g_dict_len = 0;
bool g_dict_loaded = false;

PageCache<kPageCacheSlots> g_page_cache;
PDict g_main_pdict;
PDictTopIndex g_main_pdict_idx;
bool g_main_pdict_loaded = false;
int8_t g_syl_has_pdict_child[kMaxSyllableTypes];

struct ExtDictSlot {
    PDict dict;
    char path[96];
    uint32_t path_len = 0;
    bool is_pack = false;
    char pack_id[32];
    uint32_t pack_id_len = 0;
};

ExtDictSlot g_ext_dicts[kMaxExtDicts];
uint32_t g_ext_dict_count = 0;
bool g_ext_dicts_loaded = false;
bool g_external_dicts_enabled = true;
bool g_has_delta_dict = false;

char g_active_packs[kMaxActivePacks][32];
uint32_t g_active_pack_lens[kMaxActivePacks];
uint32_t g_active_pack_count = 0;

WordLm g_word_lm;
bool g_word_lm_loaded = false;
uint32_t g_word_lm_weight = 800;
char g_context_word[16];
uint32_t g_context_word_len = 0;

bool g_fuzzy = true;
bool g_english_passthrough = true;
uint32_t g_max_candidates = 4096;
/* Host context override for this call only. The folded candidate strip only
 * needs a screenful; asking the whole chain for 640 candidates on every key
 * was most of the typing cost. Unset (0) keeps the configured limit. */
uint32_t g_context_candidates = 0;
uint32_t g_collocation_weight = 500;

/* Character collocations: adjacent-character log weight, hashed by
 * (left << 32) | right. Key 0 marks an empty slot; codepoint 0 is never
 * stored, so no separate occupancy array is needed. */
struct CollocationSlot {
    uint64_t key;
    int32_t score;
};

alignas(8) uint8_t g_collocation_buf[kCollocationBytes];
CollocationSlot g_collocations[kCollocationSlots];
uint32_t g_collocation_count = 0;
bool g_collocations_loaded = false;

/* Character bigram+trigram language model for context-aware ranking. The table
 * is generated from the dictionary (tools/lm/build.py) and only used when the
 * host supplies the text before the caret: it breaks homophone ties by
 * P(first char | preceding chars). Without context it is a strict no-op, so
 * the dictionary/beam order is byte-identical to the text-only behaviour. */
constexpr uint32_t kLmBytes = 1200 * 1024;
constexpr uint32_t kLmSlots = 65536;
constexpr int32_t kLmQ8PerBit = 256;    /* table stores log2 prob in 1/256 bit */
constexpr int32_t kLmScorePerBit = 1000; /* millibit, same scale as log2_score */
constexpr int32_t kLmOovQ8 = -1536;      /* unseen transition: -6 bits */
constexpr int32_t kLmBackoffQ8 = -338;   /* log2(0.4) when only bigram fits */
constexpr int32_t kLmMaxPenalty = 9000;  /* never outweigh word cohesion */

struct LmSlot {
    uint64_t key;
    int32_t score;
};

alignas(8) uint8_t g_lm_buf[kLmBytes];
LmSlot g_lm_bigram[kLmSlots];
LmSlot g_lm_trigram[kLmSlots];
bool g_lm_loaded = false;
uint32_t g_context_lm_weight = 1000;
uint32_t g_context_len = 0;
uint32_t g_context_prev = 0;
uint32_t g_context_last = 0;

struct Entry {
    const char* key;
    const char* text;
    uint32_t key_len;
    uint32_t text_len;
    uint32_t score;
    /* First and last codepoint, decoded once at load. add_edge and the
     * direct-match duplicate check run for every candidate dictionary entry
     * on every keystroke; decoding UTF-8 there was a measurable slice of the
     * wasm interpreter's time. */
    uint32_t first_cp;
    uint32_t last_cp;
    uint8_t syllables;
    uint8_t bucket;
    uint16_t syllable_id[kMaxSyllables];
};

struct Syllable {
    const char* text;
    uint8_t len;
    uint32_t hash;
};

Syllable g_syllable_types[kMaxSyllableTypes];
uint16_t g_syllable_hash_table[kSyllableHashSlots];
uint32_t g_syllable_type_count = 0;

uint32_t syllable_hash(const char* text, uint32_t len) {
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < len; ++i) {
        hash ^= static_cast<uint8_t>(text[i]);
        hash *= 16777619u;
    }
    hash ^= len;
    hash *= 16777619u;
    return hash;
}

uint16_t intern_syllable(const char* text, uint32_t len) {
    const uint32_t hash = syllable_hash(text, len);
    uint32_t slot = hash & (kSyllableHashSlots - 1);
    for (uint32_t probe = 0; probe < kSyllableHashSlots; ++probe) {
        const uint16_t ref = g_syllable_hash_table[slot];
        if (ref == 0) {
            if (g_syllable_type_count == kMaxSyllableTypes) return UINT16_MAX;
            const uint16_t id = static_cast<uint16_t>(g_syllable_type_count++);
            g_syllable_types[id] = {text, static_cast<uint8_t>(len), hash};
            g_syllable_hash_table[slot] = static_cast<uint16_t>(id + 1);
            return id;
        }
        const uint16_t id = static_cast<uint16_t>(ref - 1);
        const Syllable& existing = g_syllable_types[id];
        if (existing.hash == hash && existing.len == len &&
            Frame::equal(existing.text, existing.len, text, len)) {
            return id;
        }
        slot = (slot + 1) & (kSyllableHashSlots - 1);
    }
    return UINT16_MAX;
}

uint16_t find_syllable_id(const char* text, uint32_t len) {
    const uint32_t hash = syllable_hash(text, len);
    uint32_t slot = hash & (kSyllableHashSlots - 1);
    for (uint32_t probe = 0; probe < kSyllableHashSlots; ++probe) {
        const uint16_t ref = g_syllable_hash_table[slot];
        if (ref == 0) return UINT16_MAX;
        const uint16_t id = static_cast<uint16_t>(ref - 1);
        const Syllable& existing = g_syllable_types[id];
        if (existing.hash == hash && existing.len == len &&
            Frame::equal(existing.text, existing.len, text, len)) {
            return id;
        }
        slot = (slot + 1) & (kSyllableHashSlots - 1);
    }
    return UINT16_MAX;
}

uint32_t canon_letter_idx(char c) {
    if (c == 'l') c = 'n';
    else if (c == 'v') c = 'u';
    if (c >= 'a' && c <= 'z') return static_cast<uint32_t>(c - 'a');
    return 26;
}

Entry g_entries[kMaxEntries];
uint32_t g_entry_count = 0;
uint32_t g_bucket_begin[28];

constexpr uint32_t kPair2Slots = 131072; /* 2^17; ~39.5k pairs -> 30% load */
constexpr uint32_t kMaxPosSyls = 80;

uint8_t g_syl_canon0[kMaxSyllableTypes];
uint16_t g_bucket_syls[27][kMaxSyllableTypes];
uint16_t g_bucket_syl_count[27];
uint16_t g_canon_syls[27][kMaxSyllableTypes];
uint16_t g_canon_syl_count[27];
uint32_t g_syl1_begin[kMaxSyllableTypes + 1];
uint32_t g_syl1_idx[65536];

struct Pair2Slot {
    uint32_t key;   /* 0 = empty; otherwise 0x80000000u | (syl0 << 16) | syl1 */
    uint32_t begin; /* first entry index in g_entries */
    uint32_t mid2;  /* exclusive end of 2-syllable entries (begin <= mid2 <= end) */
    uint32_t end;   /* exclusive end of all (syl0, syl1) entries */
};
Pair2Slot g_pair2_hash[kPair2Slots];
bool g_subindex_ready = false;
bool g_pair2_ready = false;
bool g_pair2_score_desc = false;

struct PosSylMatch {
    uint16_t syl_id;
    uint8_t kn;
    uint8_t ks[6];
    int16_t k_costs[6];
};
PosSylMatch g_pos_matches[kMaxInputBytes][kMaxPosSyls];
uint8_t g_pos_match_count[kMaxInputBytes];
uint8_t g_pos_match_horizon[kMaxInputBytes];
uint16_t g_pos_match_epoch[kMaxInputBytes] = {};

uint8_t bucket_of(char c);

inline uint32_t pair2_hash_slot(uint16_t syl0, uint16_t syl1) {
    const uint32_t x = (static_cast<uint32_t>(syl0) << 10) | syl1;
    return (((x ^ (x >> 9)) * 0x45d9f3bu) >> 15) & (kPair2Slots - 1u);
}

inline const Pair2Slot* find_pair2(uint16_t syl0, uint16_t syl1) {
    const uint32_t want =
        0x80000000u | (static_cast<uint32_t>(syl0) << 16) | syl1;
    uint32_t slot = pair2_hash_slot(syl0, syl1);
    for (uint32_t probe = 0; probe < kPair2Slots; ++probe) {
        const Pair2Slot& sl = g_pair2_hash[slot];
        if (sl.key == 0) return nullptr;
        if (sl.key == want) return &sl;
        slot = (slot + 1u) & (kPair2Slots - 1u);
    }
    return nullptr;
}

bool syl_text_less(uint16_t a_id, uint16_t b_id) {
    const Syllable& a = g_syllable_types[a_id];
    const Syllable& b = g_syllable_types[b_id];
    const uint32_t n = a.len < b.len ? a.len : b.len;
    for (uint32_t i = 0; i < n; ++i) {
        if (a.text[i] != b.text[i])
            return static_cast<uint8_t>(a.text[i]) <
                   static_cast<uint8_t>(b.text[i]);
    }
    return a.len < b.len;
}

void sort_syl_list(uint16_t* arr, uint32_t n) {
    for (uint32_t i = 1; i < n; ++i) {
        const uint16_t v = arr[i];
        uint32_t j = i;
        while (j > 0 && syl_text_less(v, arr[j - 1])) {
            arr[j] = arr[j - 1];
            --j;
        }
        arr[j] = v;
    }
}

void build_subindices() {
    g_subindex_ready = false;
    g_pair2_ready = false;
    g_pair2_score_desc = false;
    for (uint32_t b = 0; b < 27; ++b) {
        g_bucket_syl_count[b] = 0;
        g_canon_syl_count[b] = 0;
    }
    for (uint32_t s = 0; s < g_syllable_type_count; ++s) {
        if (g_syllable_types[s].len == 0) {
            g_syl_canon0[s] = 26;
            continue;
        }
        const char ch = g_syllable_types[s].text[0];
        const uint8_t b = bucket_of(ch);
        const uint8_t c = static_cast<uint8_t>(canon_letter_idx(ch));
        g_syl_canon0[s] = c;
        if (b < 27) {
            g_bucket_syls[b][g_bucket_syl_count[b]++] = static_cast<uint16_t>(s);
        }
        if (c < 27) {
            g_canon_syls[c][g_canon_syl_count[c]++] = static_cast<uint16_t>(s);
        }
    }
    for (uint32_t b = 0; b < 27; ++b) {
        sort_syl_list(g_canon_syls[b], g_canon_syl_count[b]);
    }

    uint32_t s1_counts[kMaxSyllableTypes] = {};
    uint32_t s1_total = 0;
    for (uint32_t i = 0; i < g_entry_count; ++i) {
        const Entry& e = g_entries[i];
        const uint16_t syl0 = e.syllable_id[0];
        if (syl0 >= g_syllable_type_count) return;
        if (e.syllables == 1) {
            ++s1_counts[syl0];
            ++s1_total;
        } else {
            const uint16_t syl1 = e.syllable_id[1];
            if (syl1 >= g_syllable_type_count || g_syllable_types[syl1].len == 0)
                return;
        }
    }
    if (s1_total > 65536) return;

    uint32_t acc = 0;
    for (uint32_t s = 0; s < kMaxSyllableTypes; ++s) {
        g_syl1_begin[s] = acc;
        acc += s1_counts[s];
        s1_counts[s] = g_syl1_begin[s];
    }
    g_syl1_begin[kMaxSyllableTypes] = acc;

    for (uint32_t i = 0; i < g_entry_count; ++i) {
        const Entry& e = g_entries[i];
        if (e.syllables == 1) {
            g_syl1_idx[s1_counts[e.syllable_id[0]]++] = i;
        }
    }

    /* Sort each 1-syllable bucket by descending score, preserving original
     * dictionary index order on ties. */
    for (uint32_t s = 0; s < g_syllable_type_count; ++s) {
        const uint32_t begin = g_syl1_begin[s];
        const uint32_t end = g_syl1_begin[s + 1];
        for (uint32_t i = begin + 1; i < end; ++i) {
            const uint32_t idx = g_syl1_idx[i];
            const uint32_t sc = g_entries[idx].score;
            uint32_t slot = i;
            while (slot > begin && g_entries[g_syl1_idx[slot - 1]].score < sc) {
                g_syl1_idx[slot] = g_syl1_idx[slot - 1];
                --slot;
            }
            g_syl1_idx[slot] = idx;
        }
    }

    /* Single-pass O(N) hash index of contiguous (syl0, syl1) entry ranges
     * directly inside g_entries[]. Shipped pinyin.dict is lexicographically
     * sorted by key and descending by frequency within every key, so every
     * (syl0, syl1) pair occupies one contiguous range [begin, mid2) of
     * 2-syllable entries followed immediately by [mid2, end) of 3+-syllable
     * entries — zero sorting and exact dictionary order preserved. */
    for (uint32_t i = 0; i < kPair2Slots; ++i) g_pair2_hash[i].key = 0;
    bool pair2_ok = true;
    bool score_desc = true;
    uint32_t active_key = 0;
    uint32_t active_slot = 0;
    for (uint32_t i = 0; i < g_entry_count; ++i) {
        const Entry& e = g_entries[i];
        if (e.syllables < 2) {
            active_key = 0;
            continue;
        }
        const uint16_t syl0 = e.syllable_id[0];
        const uint16_t syl1 = e.syllable_id[1];
        const uint32_t pkey =
            0x80000000u | (static_cast<uint32_t>(syl0) << 16) | syl1;
        if (pkey == active_key) {
            Pair2Slot& sl = g_pair2_hash[active_slot];
            if (e.syllables == 2) {
                if (sl.end > sl.mid2) {
                    pair2_ok = false;
                    break;
                }
                if (i > sl.begin && e.score > g_entries[i - 1].score)
                    score_desc = false;
                sl.mid2 = i + 1;
                sl.end = i + 1;
            } else {
                const Entry& prev = g_entries[i - 1];
                if (prev.syllables == e.syllables &&
                    prev.key_len == e.key_len &&
                    Frame::equal(prev.key, e.key_len, e.key, e.key_len) &&
                    e.score > prev.score) {
                    score_desc = false;
                }
                sl.end = i + 1;
            }
        } else {
            uint32_t slot = pair2_hash_slot(syl0, syl1);
            bool inserted = false;
            for (uint32_t probe = 0; probe < kPair2Slots; ++probe) {
                Pair2Slot& sl = g_pair2_hash[slot];
                if (sl.key == 0) {
                    sl.key = pkey;
                    sl.begin = i;
                    sl.mid2 = e.syllables == 2 ? i + 1 : i;
                    sl.end = i + 1;
                    active_key = pkey;
                    active_slot = slot;
                    inserted = true;
                    break;
                }
                if (sl.key == pkey) {
                    /* Non-contiguous (syl0, syl1) run: fall back safely. */
                    break;
                }
                slot = (slot + 1u) & (kPair2Slots - 1u);
            }
            if (!inserted) {
                pair2_ok = false;
                break;
            }
        }
    }
    g_pair2_ready = pair2_ok;
    g_pair2_score_desc = pair2_ok && score_desc;
    g_subindex_ready = pair2_ok;
}

/* Dominance memo for align(): at a fixed entry, syllable index and raw input
 * position, all suffix paths are identical. A state reached with no lower
 * accumulated cost is dominated; skipping it preserves the best edge and its
 * first-arrival tie order. Generation stamps avoid clearing this table for
 * every dictionary entry. */
uint32_t g_align_generation = 0;
uint32_t g_align_stamp[kMaxSyllables + 1][kMaxInputBytes + 1] = {};
int32_t g_align_best_cost[kMaxSyllables + 1][kMaxInputBytes + 1];

uint32_t next_align_generation() {
    if (++g_align_generation == 0) {
        for (uint32_t syllable = 0; syllable <= kMaxSyllables; ++syllable) {
            for (uint32_t position = 0; position <= kMaxInputBytes; ++position) {
                g_align_stamp[syllable][position] = 0;
            }
        }
        g_align_generation = 1;
    }
    return g_align_generation;
}


/* One-syllable entries per bucket, by descending score, built once at load.
 * A single-letter input matches every one-syllable entry in its bucket (~2k
 * for "s", ~3k for "y") at zero cost, so the fast path visits this index
 * instead of walking the multi-syllable majority of the bucket. Descending
 * score also keeps the collected pool in roughly sorted order. */
constexpr uint32_t kMaxSingle = 32768;
uint32_t g_single_idx[kMaxSingle];
uint32_t g_single_begin[28];
bool g_single_ready = false;

/* Dictionary entries whose reading covers the whole raw input. The beam's
 * `kBeam` paths are the same kind of result for the best few; this list keeps
 * going so the host's "全部" is more than sixteen candidates.
 *
 * Matches arrive out of order (the dictionary is grouped by syllable reading,
 * not by frequency), so they are collected into a pool and sorted once at the
 * end of compose. Inserting each one into a sorted 640-slot list shifted
 * hundreds of entries per keystroke for two-letter inputs. `seq` records
 * insertion order so equal scores keep exactly the order the sorted insert
 * gave them. */
struct DirectMatch {
    const Entry* entry;
    int32_t score;
    uint32_t seq;
};
constexpr uint32_t kDirectPool = 16384;
DirectMatch g_direct[kDirectPool];      /* pool during compose, best first after */
DirectMatch g_direct_merge[kDirectPool]; /* merge-sort scratch */
uint32_t g_direct_count = 0;      /* usable prefix once compose finishes */
uint32_t g_direct_pool = 0;
uint32_t g_direct_seq = 0;
DirectMatch* g_direct_results = g_direct;
bool g_direct_full_sorted = false;
int32_t g_direct_best = 0;
/* g_direct keeps pointers into Entry storage, so whole-input matches from the
 * full list get their own stable slots here for the rest of the call. */
Entry g_exact_direct[kDirectPool];
uint32_t g_exact_direct_count = 0;
/* The full-list window is reused by the next lookup, so a matched line's key
 * and text are copied here before the edge/direct tables keep the pointer.
 * Max line length in the shipped list is 67 bytes, well under kPathBytes. */
char g_exact_text[kDirectPool][kPathBytes];
uint32_t g_exact_text_count = 0;

char g_input[kMaxInputBytes];
uint32_t g_input_len = 0;
/* True when the whole raw input is one complete syllable ("lin", not "lini").
 * Only then can a multi-syllable reading be a split of something already
 * spelled out, and only then does kSplitGuessCost apply. */
bool g_input_syllable = false;

/* cover[i] is true when g_input[i..] can be split into one or more syllable
 * prefixes. A complete lattice path must end at g_input_len, so every branch
 * that would leave a suffix no syllable can start is dead on arrival. This is
 * a necessary condition: it never removes a reachable candidate, but for
 * inputs like "ni" it turns the whole first-letter bucket into a handful of
 * entries instead of walking every 1-letter abbreviation path. */
bool g_cover[kMaxInputBytes + 1];
/* Explicit apostrophe syllable boundaries (e.g. "xi'an" -> break at index 2).
 * No single syllable may span across a marked boundary. */
bool g_breaks[kMaxInputBytes + 1];
bool g_has_breaks = false;

void clear_breaks() {
    for (uint32_t i = 0; i <= kMaxInputBytes; ++i) g_breaks[i] = false;
    g_has_breaks = false;
}

bool crosses_break(uint32_t pos, uint32_t len) {
    for (uint32_t j = 1; j < len; ++j)
        if (g_breaks[pos + j]) return true;
    return false;
}

/* Mixed input: a trailing run of uppercase letters is kept verbatim and
 * appended to every pinyin candidate ("nihaoABC" -> 你好ABC). */
char g_tail[32];
uint32_t g_tail_len = 0;
char g_mixed_raw[kMaxInputBytes + 32];
uint32_t g_mixed_raw_len = 0;
bool g_mixed_uppercase = true;

/* Edges are bucketed by the number of syllables they cover. Keeping a
 * separate bucket per span length stops a crowd of high-frequency single
 * characters from pruning longer phrases (hbg -> hai bu gou) before the beam
 * ever sees them. */
struct Edge {
    char text[kPathBytes];
    uint32_t text_len;
    int32_t score;
    uint32_t first_cp;
    uint32_t last_cp;
    uint8_t next;
};

uint32_t g_build_horizon = 0;
char g_cache_input[kMaxInputBytes];
uint32_t g_cache_input_len = 0;
bool g_cache_fuzzy = true;
bool g_cache_ext_enabled = true;
uint32_t g_cache_packs_hash = 0;
uint8_t g_edge_cache_state[kMaxInputBytes]; /* 0=invalid, 1=edges, 2=empty beam */
uint8_t g_edge_cache_horizon[kMaxInputBytes];
uint64_t g_edge_cache_cover[kMaxInputBytes];
uint64_t g_edge_cache_breaks[kMaxInputBytes];

Edge g_edges[kMaxInputBytes][kMaxSyllables + 1][kEdgesPerSpan];
uint32_t g_edge_count[kMaxInputBytes][kMaxSyllables + 1];

struct Path {
    char text[kPathBytes];
    uint32_t len;
    int32_t score;
    uint32_t last_cp;
    uint8_t words;
    uint8_t last_word_off;
    uint8_t last_word_len;
};

Path g_beam[kMaxInputBytes + 1][kBeam];
uint32_t g_beam_count[kMaxInputBytes + 1];

uint32_t g_beam_ckpt_i = 0;
uint32_t g_beam_ckpt_max_pos = 0;
uint32_t g_beam_ckpt_colloc_w = 0;
uint32_t g_beam_ckpt_wlm_w = 0;
Path g_beam_ckpt[kMaxInputBytes + 1][kBeam];
uint32_t g_beam_ckpt_count[kMaxInputBytes + 1];

void invalidate_edge_cache() {
    g_cache_input_len = 0;
    g_beam_ckpt_i = 0;
    g_beam_ckpt_max_pos = 0;
    for (uint32_t i = 0; i < kMaxInputBytes; ++i) g_edge_cache_state[i] = 0;
}

struct Candidate {
    char text[kPathBytes];
    uint32_t len;
    uint32_t score;
    const char* source;
    uint8_t words;
    uint16_t consumed;
};

/* Merge-sort scratch for the context-LM re-rank (kept off the wasm stack). */
Candidate g_lm_scratch[kMaxCandidates];

uint32_t log2_score(uint32_t value) {
    if (value == 0) return 0;
    const uint32_t bits = 31u - static_cast<uint32_t>(__builtin_clz(value));
    if (bits == 0) return 0;
    const uint32_t base = 1u << bits;
    const uint32_t fraction = static_cast<uint32_t>(
        (static_cast<uint64_t>(value - base) * 1000u) >> bits);
    return bits * 1000u + fraction;
}

uint8_t bucket_of(char c) {
    if (c >= 'a' && c <= 'z') return static_cast<uint8_t>(c - 'a');
    return 26;
}

uint32_t first_codepoint(const char* text, uint32_t len) {
    uint32_t used = 0;
    return utf8_decode(text, len, &used);
}

uint32_t last_codepoint(const char* text, uint32_t len) {
    if (len == 0) return 0;
    uint32_t start = len - 1;
    while (start > 0 && (static_cast<uint8_t>(text[start]) & 0xc0u) == 0x80u)
        --start;
    uint32_t used = 0;
    return utf8_decode(text + start, len - start, &used);
}

uint32_t collocation_slot(uint64_t key) {
    return static_cast<uint32_t>((key * 0x9E3779B97F4A7C15ull) >> 33) &
           (kCollocationSlots - 1);
}

void collocation_insert(uint64_t key, int32_t score) {
    uint32_t slot = collocation_slot(key);
    for (uint32_t probes = 0; probes < kCollocationSlots; ++probes) {
        CollocationSlot& entry = g_collocations[slot];
        if (entry.key == key) {
            if (score > entry.score) entry.score = score;
            return;
        }
        if (entry.key == 0) {
            entry.key = key;
            entry.score = score;
            ++g_collocation_count;
            return;
        }
        slot = (slot + 1) & (kCollocationSlots - 1);
    }
}

int32_t collocation_score(uint32_t left, uint32_t right) {
    if (left == 0 || right == 0 || g_collocation_weight == 0) return 0;
    const uint64_t key = (static_cast<uint64_t>(left) << 32) | right;
    uint32_t slot = collocation_slot(key);
    for (uint32_t probes = 0; probes < kCollocationSlots; ++probes) {
        const CollocationSlot& entry = g_collocations[slot];
        if (entry.key == key) {
            int32_t bonus = static_cast<int32_t>(
                static_cast<int64_t>(entry.score) * g_collocation_weight / 1000);
            return bonus > kCollocationCap ? kCollocationCap : bonus;
        }
        if (entry.key == 0) return 0;
        slot = (slot + 1) & (kCollocationSlots - 1);
    }
    return 0;
}

/* Loads the character bigram table once. A weight of 0 disables the model and
 * skips the asset; any other weight requires the asset to be present because
 * the manifest declares it (a missing asset is a broken package, not a reason
 * to silently rank without the model). */
bool load_collocations() {
    if (g_collocations_loaded) return true;
    g_collocations_loaded = true;
    if (g_collocation_weight == 0) return true;

    AssetHandle handle;
    if (!asset_open("pinyin.collocations", &handle)) return false;
    uint32_t size = 0;
    bool ok = asset_size(handle, &size) && size > 0 &&
              size + 64 <= sizeof(g_collocation_buf);
    uint32_t got = 0;
    if (ok)
        ok = asset_read(handle, 0, size, g_collocation_buf,
                        sizeof(g_collocation_buf), &got) &&
             got > 0;
    asset_close(handle);
    if (!ok) return false;

    const char* data = reinterpret_cast<const char*>(g_collocation_buf);
    const uint32_t len = got;
    uint32_t i = 0;
    while (i < len) {
        const char* line = data + i;
        uint32_t n = 0;
        while (i + n < len && data[i + n] != '\n' && data[i + n] != '\r') ++n;
        i += n;
        while (i < len && (data[i] == '\n' || data[i] == '\r')) ++i;
        if (n == 0 || line[0] == '#') continue;

        uint32_t used = 0;
        const uint32_t left = utf8_decode(line, n, &used);
        if (used == 0 || used >= n) continue;
        uint32_t used2 = 0;
        const uint32_t right = utf8_decode(line + used, n - used, &used2);
        if (used2 == 0) continue;
        const uint32_t pos = used + used2;
        if (pos >= n || line[pos] != '\t') continue;
        uint32_t weight = 0;
        if (!dict_parse_freq(line + pos + 1, n - pos - 1, &weight)) continue;
        const int32_t score =
            static_cast<int32_t>(log2_score(weight)) - kCollocationFloor;
        if (score <= 0) continue;
        collocation_insert((static_cast<uint64_t>(left) << 32) | right, score);
    }
    return g_collocation_count > 0;
}

/* ------------------------------------------------------ context n-gram LM */

bool is_han(uint32_t cp) {
    return (cp >= 0x3400 && cp <= 0x9fff) || (cp >= 0xf900 && cp <= 0xfaff) ||
           (cp >= 0x20000 && cp <= 0x2fa1f);
}

uint32_t lm_slot(uint64_t key) {
    return static_cast<uint32_t>((key * 0x9E3779B97F4A7C15ull) >> 33) &
           (kLmSlots - 1);
}

void lm_insert(LmSlot* table, uint64_t key, int32_t score) {
    if (key == 0) return;
    uint32_t slot = lm_slot(key);
    for (uint32_t probes = 0; probes < kLmSlots; ++probes) {
        LmSlot& entry = table[slot];
        if (entry.key == key) return;
        if (entry.key == 0) {
            entry.key = key;
            entry.score = score;
            return;
        }
        slot = (slot + 1) & (kLmSlots - 1);
    }
}

bool lm_lookup(const LmSlot* table, uint64_t key, int32_t* score) {
    if (key == 0) return false;
    uint32_t slot = lm_slot(key);
    for (uint32_t probes = 0; probes < kLmSlots; ++probes) {
        const LmSlot& entry = table[slot];
        if (entry.key == key) {
            *score = entry.score;
            return true;
        }
        if (entry.key == 0) return false;
        slot = (slot + 1) & (kLmSlots - 1);
    }
    return false;
}

bool lm_parse_i32(const char* s, uint32_t n, int32_t* out) {
    uint32_t i = 0;
    bool neg = false;
    if (i < n && s[i] == '-') {
        neg = true;
        ++i;
    }
    if (i >= n) return false;
    int64_t v = 0;
    bool any = false;
    while (i < n && s[i] >= '0' && s[i] <= '9') {
        v = v * 10 + (s[i] - '0');
        ++i;
        any = true;
    }
    if (!any) return false;
    *out = static_cast<int32_t>(neg ? -v : v);
    return true;
}

/* Loads the character bigram+trigram LM once. Weight 0 disables it and skips
 * the asset (same convention as the collocation table). */
bool load_lm() {
    if (g_lm_loaded) return true;
    g_lm_loaded = true;
    if (g_context_lm_weight == 0) return true;

    AssetHandle handle;
    if (!asset_open("pinyin.lm", &handle)) return false;
    uint32_t size = 0;
    bool ok =
        asset_size(handle, &size) && size > 0 && size + 64 <= sizeof(g_lm_buf);
    uint32_t got = 0;
    if (ok)
        ok = asset_read(handle, 0, size, g_lm_buf, sizeof(g_lm_buf), &got) &&
             got > 0;
    asset_close(handle);
    if (!ok) return false;

    const char* data = reinterpret_cast<const char*>(g_lm_buf);
    const uint32_t len = got;
    uint32_t section = 0; /* 1 = bigram rows, 2 = trigram rows */
    uint32_t i = 0;
    while (i < len) {
        const char* line = data + i;
        uint32_t n = 0;
        while (i + n < len && data[i + n] != '\n' && data[i + n] != '\r') ++n;
        i += n;
        while (i < len && (data[i] == '\n' || data[i] == '\r')) ++i;
        if (n == 0 || line[0] == '#') continue;
        if (n == 1 && line[0] == 'B') {
            section = 1;
            continue;
        }
        if (n == 1 && line[0] == 'T') {
            section = 2;
            continue;
        }
        if (section == 0) continue;
        const uint32_t want = section == 1 ? 2 : 3;
        uint32_t cps[3] = {0, 0, 0};
        uint32_t pos = 0;
        bool good = true;
        for (uint32_t k = 0; k < want; ++k) {
            uint32_t used = 0;
            cps[k] = utf8_decode(line + pos, n - pos, &used);
            if (used == 0) {
                good = false;
                break;
            }
            pos += used;
        }
        if (!good || pos >= n || line[pos] != '\t') continue;
        int32_t score = 0;
        if (!lm_parse_i32(line + pos + 1, n - pos - 1, &score)) continue;
        if (score < -32768) score = -32768;
        if (section == 1) {
            lm_insert(g_lm_bigram,
                      (static_cast<uint64_t>(cps[0]) << 32) | cps[1], score);
        } else {
            const uint64_t key = (static_cast<uint64_t>(cps[0]) << 42) |
                                 (static_cast<uint64_t>(cps[1]) << 21) | cps[2];
            lm_insert(g_lm_trigram, key, score);
        }
    }
    return true;
}

int32_t context_lead_score(uint32_t cur) {
    if (g_context_len == 0 || g_context_lm_weight == 0 || cur == 0) return 0;
    int32_t q8 = kLmOovQ8;
    if (g_context_len >= 2) {
        int32_t t = 0;
        const uint64_t key = (static_cast<uint64_t>(g_context_prev) << 42) |
                             (static_cast<uint64_t>(g_context_last) << 21) | cur;
        if (lm_lookup(g_lm_trigram, key, &t)) {
            q8 = t;
        } else {
            int32_t b = 0;
            if (lm_lookup(g_lm_bigram,
                          (static_cast<uint64_t>(g_context_last) << 32) | cur,
                          &b))
                q8 = b + kLmBackoffQ8;
        }
    } else {
        int32_t b = 0;
        if (lm_lookup(g_lm_bigram,
                      (static_cast<uint64_t>(g_context_last) << 32) | cur, &b))
            q8 = b;
    }
    int64_t delta = static_cast<int64_t>(q8) * kLmScorePerBit / kLmQ8PerBit;
    delta = delta * g_context_lm_weight / 1000;
    if (delta < -kLmMaxPenalty) delta = -kLmMaxPenalty;
    return static_cast<int32_t>(delta);
}

/* Stable merge sort by descending score; equal scores keep input order. */
void lm_sort(Candidate* a, uint32_t n) {
    if (n < 2) return;
    Candidate* src = a;
    Candidate* dst = g_lm_scratch;
    for (uint32_t width = 1; width < n; width *= 2) {
        for (uint32_t i = 0; i < n; i += 2 * width) {
            const uint32_t mid = i + width < n ? i + width : n;
            const uint32_t end = i + 2 * width < n ? i + 2 * width : n;
            uint32_t l = i, r = mid, k = i;
            while (l < mid && r < end) {
                if (src[l].score >= src[r].score)
                    dst[k++] = src[l++];
                else
                    dst[k++] = src[r++];
            }
            while (l < mid) dst[k++] = src[l++];
            while (r < end) dst[k++] = src[r++];
        }
        Candidate* t = src;
        src = dst;
        dst = t;
    }
    if (src != a)
        for (uint32_t i = 0; i < n; ++i) a[i] = src[i];
}

/* Applies the leading-context LM term to each candidate and re-ranks stably.
 * Only the first character is conditioned on the context; the internal word
 * score already comes from the dictionary/beam. */
int32_t word_lm_join_score(const char* w1, uint32_t len1,
                           const char* w2, uint32_t len2) {
    if (g_word_lm_weight == 0 || !g_word_lm.valid() || len1 == 0 || len2 == 0)
        return 0;
    int16_t q8 = 0;
    if (!g_word_lm.lookup(g_page_cache, w1, len1, w2, len2, &q8)) return 0;
    /* q8 is log2 P(w2|w1) * 256 (<= 0). Convert relative to a -10 bit floor
     * into a smooth positive cohesion bonus clamped to [0, 7000] so unseen
     * pairs remain neutral while genuine word transitions win beam search. */
    int32_t delta = static_cast<int32_t>(q8) + 2560;
    if (delta <= 0) return 0;
    int32_t bonus = (delta * static_cast<int32_t>(g_word_lm_weight)) / 256;
    if (bonus > 7000) bonus = 7000;
    return bonus;
}

/* Applies the leading-context LM term (char n-gram + word bigram) to each
 * candidate and re-ranks stably. */
void apply_context_lm(Candidate* list, uint32_t count) {
    if (g_context_len == 0 && g_context_word_len == 0) return;
    for (uint32_t i = 0; i < count; ++i) {
        int32_t delta = 0;
        if (g_context_len > 0) {
            const uint32_t cp = first_codepoint(list[i].text, list[i].len);
            delta += context_lead_score(cp);
        }
        if (g_context_word_len > 0 && list[i].len > 0) {
            delta += word_lm_join_score(g_context_word, g_context_word_len,
                                        list[i].text, list[i].len);
        }
        if (delta == 0) continue;
        const int64_t s = static_cast<int64_t>(list[i].score) + delta;
        list[i].score = s < 0 ? 0 : static_cast<uint32_t>(s);
    }
    lm_sort(list, count);
}

/* ------------------------------------------- paged binary dicts & overlay */

bool is_pack_active(const char* id, uint32_t id_len) {
    for (uint32_t i = 0; i < g_active_pack_count; ++i) {
        if (g_active_pack_lens[i] == id_len &&
            Frame::equal(g_active_packs[i], id_len, id, id_len))
            return true;
    }
    return false;
}

bool is_ext_active(const ExtDictSlot& slot) {
    if (!g_external_dicts_enabled || !slot.dict.valid()) return false;
    if (!slot.is_pack) return true;
    return is_pack_active(slot.pack_id, slot.pack_id_len);
}

bool is_delta_suppressed(const char* key, uint32_t key_len,
                         const char* text, uint32_t text_len) {
    if (!g_has_delta_dict || !g_external_dicts_enabled) return false;
    for (uint32_t d = 0; d < g_ext_dict_count; ++d) {
        const ExtDictSlot& slot = g_ext_dicts[d];
        if (!slot.dict.valid() || !slot.dict.is_delta()) continue;
        if (slot.is_pack && !is_pack_active(slot.pack_id, slot.pack_id_len))
            continue;
        bool blocked = false;
        slot.dict.lookup_exact(
            g_page_cache, key, key_len,
            [&](const char*, uint32_t, const char* et, uint32_t et_len,
                int32_t freq) {
                if (freq < 0 && et_len == text_len &&
                    Frame::equal(et, et_len, text, text_len)) {
                    blocked = true;
                }
            });
        if (blocked) return true;
    }
    return false;
}

void record_direct(const Entry& entry, int32_t score);
void insert_edge(uint32_t position, uint32_t syllables, const Entry& entry,
                 uint32_t next, int32_t score, uint32_t first_cp,
                 uint32_t last_cp);

void add_exact_edge(const char* key, uint32_t key_len, const char* text,
                    uint32_t text_len, uint32_t freq, uint32_t syllables,
                    uint32_t start, uint32_t next, int32_t extra_bias = 0,
                    int32_t penalty = 0) {
    if (text_len == 0 || syllables == 0 || syllables > kMaxSyllables ||
        key_len == 0 || key_len + text_len + 2 > kPathBytes ||
        g_exact_text_count == kDirectPool)
        return;
    char* stable = g_exact_text[g_exact_text_count++];
    for (uint32_t i = 0; i < key_len; ++i) stable[i] = key[i];
    stable[key_len] = '\0';
    char* stable_text = stable + key_len + 1;
    for (uint32_t i = 0; i < text_len; ++i) stable_text[i] = text[i];
    stable_text[text_len] = '\0';

    Entry entry;
    entry.key = stable;
    entry.key_len = key_len;
    entry.text = stable_text;
    entry.text_len = text_len;
    entry.score = log2_score(freq);
    entry.first_cp = first_codepoint(text, text_len);
    entry.last_cp = last_codepoint(text, text_len);
    entry.syllables = static_cast<uint8_t>(syllables);
    entry.bucket = bucket_of(key[0]);

    int32_t score = static_cast<int32_t>(entry.score) - kContextLog;
    score += kWordBonus * static_cast<int32_t>(next - start - 1);
    score += extra_bias - penalty;
    const bool whole = start == 0 && next == g_input_len;
    if (whole && g_exact_direct_count < kDirectPool) {
        g_exact_direct[g_exact_direct_count] = entry;
        record_direct(g_exact_direct[g_exact_direct_count], score);
        ++g_exact_direct_count;
    }
    insert_edge(start, entry.syllables, entry, next, score, entry.first_cp,
                entry.last_cp);
}

struct StdSyl {
    const char* ptr;
    uint8_t len;
};
StdSyl g_std_syls[26][48];
uint8_t g_std_syl_count[26];
bool g_std_syls_ready = false;

void ensure_std_syls() {
    if (g_std_syls_ready) return;
    for (uint32_t b = 0; b < 26; ++b) g_std_syl_count[b] = 0;
    const char* list = syllable_list();
    uint32_t i = 0;
    while (list[i]) {
        while (list[i] == ' ') ++i;
        if (!list[i]) break;
        const uint32_t s = i;
        while (list[i] && list[i] != ' ') ++i;
        const uint32_t len = i - s;
        if (len > 0 && list[s] >= 'a' && list[s] <= 'z') {
            const uint32_t b = static_cast<uint32_t>(list[s] - 'a');
            if (g_std_syl_count[b] < 48) {
                g_std_syls[b][g_std_syl_count[b]++] =
                    StdSyl{list + s, static_cast<uint8_t>(len)};
            }
        }
    }
    g_std_syls_ready = true;
}

/* Walks complete-syllable readings from `start` against g_main_pdict and all
 * active external/pack/delta .pdict overlays, pruning dead prefixes in a single
 * O(log B) block index lookup per node. */
void exact_walk(uint32_t start, uint32_t pos, uint32_t syllables, char* key,
                uint32_t key_len) {
    if (syllables > 0) {
        bool has_child = false;
        if (g_main_pdict.valid()) {
            if (syllables >= 2) {
                if (g_main_pdict.lookup_exact_and_child(
                        g_page_cache, key, key_len,
                        [&](const char* ek, uint32_t ek_len, const char* et,
                            uint32_t et_len, int32_t freq) {
                            if (freq <= 0) return;
                            if (is_delta_suppressed(ek, ek_len, et, et_len))
                                return;
                            add_exact_edge(ek, ek_len, et, et_len,
                                           static_cast<uint32_t>(freq),
                                           syllables, start, pos,
                                           g_main_pdict.weight_bias(), 0);
                        })) {
                    has_child = true;
                }
            } else if (key_len + 1 < 64) {
                const uint16_t sid = find_syllable_id(key, key_len);
                if (sid != UINT16_MAX) {
                    int8_t cached = g_syl_has_pdict_child[sid];
                    if (cached == 0) {
                        key[key_len] = ' ';
                        cached = g_main_pdict.has_prefix(g_page_cache, key,
                                                         key_len + 1)
                                     ? 2
                                     : 1;
                        g_syl_has_pdict_child[sid] = cached;
                    }
                    if (cached == 2) has_child = true;
                } else {
                    key[key_len] = ' ';
                    if (g_main_pdict.has_prefix(g_page_cache, key,
                                                key_len + 1)) {
                        has_child = true;
                    }
                }
            }
        }
        if (g_external_dicts_enabled && g_ext_dict_count > 0) {
            for (uint32_t d = 0; d < g_ext_dict_count; ++d) {
                const ExtDictSlot& slot = g_ext_dicts[d];
                if (!is_ext_active(slot)) continue;
                if (slot.dict.lookup_exact_and_child(
                        g_page_cache, key, key_len,
                        [&](const char* ek, uint32_t ek_len, const char* et,
                            uint32_t et_len, int32_t freq) {
                            if (freq <= 0) return;
                            if (!slot.dict.is_delta() &&
                                is_delta_suppressed(ek, ek_len, et, et_len))
                                return;
                            add_exact_edge(ek, ek_len, et, et_len,
                                           static_cast<uint32_t>(freq),
                                           syllables, start, pos,
                                           slot.dict.weight_bias(), 0);
                        })) {
                    has_child = true;
                }
            }
        }
        if (!has_child || syllables == kMaxSyllables) return;
    }

    if (pos >= g_input_len) return;
    if (pos + 6 > g_build_horizon) g_build_horizon = pos + 6;
    const char c0 = g_input[pos];
    if (c0 < 'a' || c0 > 'z') return;
    ensure_std_syls();
    const uint32_t b = static_cast<uint32_t>(c0 - 'a');
    const uint32_t count = g_std_syl_count[b];
    const uint32_t remaining = g_input_len - pos;
    const uint32_t base_len = key_len;
    for (uint32_t idx = 0; idx < count; ++idx) {
        const StdSyl& syl = g_std_syls[b][idx];
        const uint32_t len = syl.len;
        if (len > remaining) continue;
        if (g_has_breaks && crosses_break(pos, len)) continue;
        if (!Frame::equal(syl.ptr, len, g_input + pos, len)) continue;
        if (base_len + 1 + len >= 64) continue;
        if (syllables > 0) key[base_len] = ' ';
        const uint32_t at = base_len + (syllables > 0 ? 1 : 0);
        __builtin_memcpy(key + at, syl.ptr, len);
        exact_walk(start, pos + len, syllables + 1, key, at + len);
    }
}

/* Exact full-list and external-dict edges for every complete-syllable span. */
void exact_edges(uint32_t position) {
    char key[64];
    exact_walk(position, position, 0, key, 0);
}

/* O(log B) initials (简拼) lookup across the full 1.61M PDict and all active
 * external/domain .pdict overlays. Unlocks abbreviations for rare idioms and
 * imported domain dictionaries without scanning linear memory. */
void initials_edges(uint32_t position) {
    const uint32_t remaining = g_input_len - position;
    if (remaining < 2) {
        if (position + 2 > g_build_horizon) g_build_horizon = position + 2;
        return;
    }
    const char c0 = g_input[position];
    if (c0 == 'i' || c0 == 'u' || c0 == 'v') return;
    const uint32_t max_len = remaining < kMaxSyllables ? remaining : kMaxSyllables;
    bool broke_early = false;
    for (uint32_t len = 2; len <= max_len; ++len) {
        if (position + len > g_build_horizon) g_build_horizon = position + len;
        const char cl = g_input[position + len - 1];
        if (cl == 'i' || cl == 'u' || cl == 'v') {
            broke_early = true;
            break;
        }
        if (g_has_breaks && crosses_break(position, len)) {
            broke_early = true;
            break;
        }
        const char* init = g_input + position;
        const bool is_whole_syllable_guess =
            g_input_syllable && position == 0 && len == g_input_len;
        const int32_t split_pen = is_whole_syllable_guess ? kSplitGuessCost : 0;

        auto emit_init = [&](const char* ek, uint32_t ek_len, const char* et,
                             uint32_t et_len, int32_t freq, int32_t bias,
                             bool skip_suppress) {
            if (freq <= 0) return;
            if (!skip_suppress && is_delta_suppressed(ek, ek_len, et, et_len))
                return;
            const uint32_t non_space = ek_len >= (len - 1) ? ek_len - (len - 1) : len;
            const uint32_t omitted = non_space > len ? non_space - len : 0;
            const int32_t penalty =
                static_cast<int32_t>(omitted) * kAbbrevCost + split_pen;
            add_exact_edge(ek, ek_len, et, et_len,
                           static_cast<uint32_t>(freq), len, position,
                           position + len, bias, penalty);
        };

        bool any_child = false;
        if (g_main_pdict.valid()) {
            if (g_main_pdict.lookup_initials_and_child(
                    g_page_cache, init, len, 16,
                    [&](const char* ek, uint32_t ek_len, const char* et,
                        uint32_t et_len, int32_t freq) {
                        emit_init(ek, ek_len, et, et_len, freq,
                                  g_main_pdict.weight_bias(), false);
                    })) {
                any_child = true;
            }
        }
        if (g_external_dicts_enabled && g_ext_dict_count > 0) {
            for (uint32_t d = 0; d < g_ext_dict_count; ++d) {
                const ExtDictSlot& slot = g_ext_dicts[d];
                if (!is_ext_active(slot)) continue;
                if (slot.dict.lookup_initials_and_child(
                        g_page_cache, init, len, 16,
                        [&](const char* ek, uint32_t ek_len, const char* et,
                            uint32_t et_len, int32_t freq) {
                            emit_init(ek, ek_len, et, et_len, freq,
                                      slot.dict.weight_bias(),
                                      slot.dict.is_delta());
                        })) {
                    any_child = true;
                }
            }
        }
        if (!any_child) {
            broke_early = true;
            break;
        }
    }
    if (!broke_early && remaining < kMaxSyllables) {
        if (position + kMaxSyllables > g_build_horizon)
            g_build_horizon = position + kMaxSyllables;
    }
}

bool ends_with(const char* s, uint32_t slen, const char* suf, uint32_t suflen) {
    if (slen < suflen) return false;
    return Frame::equal(s + slen - suflen, suflen, suf, suflen);
}

void load_external_dicts() {
    if (g_ext_dicts_loaded) return;
    g_ext_dicts_loaded = true;
    g_ext_dict_count = 0;
    g_has_delta_dict = false;
    asset_list("@dicts", [&](const char* path, uint32_t len) {
        if (g_ext_dict_count >= kMaxExtDicts) return;
        if (len >= 96 || !ends_with(path, len, ".pdict", 6)) return;
        char zpath[96];
        for (uint32_t i = 0; i < len; ++i) zpath[i] = path[i];
        zpath[len] = '\0';
        ExtDictSlot& slot = g_ext_dicts[g_ext_dict_count];
        if (!slot.dict.open(zpath)) return;
        if (slot.dict.is_delta()) g_has_delta_dict = true;
        for (uint32_t i = 0; i < len; ++i) slot.path[i] = path[i];
        slot.path[len] = '\0';
        slot.path_len = len;
        slot.is_pack = false;
        slot.pack_id_len = 0;
        const char kPackPrefix[] = "@dicts/packs/";
        constexpr uint32_t kPackPrefixLen = 13;
        if (len > kPackPrefixLen + 6 &&
            Frame::equal(path, kPackPrefixLen, kPackPrefix, kPackPrefixLen)) {
            const uint32_t id_len = len - kPackPrefixLen - 6;
            if (id_len > 0 && id_len < sizeof(slot.pack_id)) {
                slot.is_pack = true;
                for (uint32_t i = 0; i < id_len; ++i)
                    slot.pack_id[i] = path[kPackPrefixLen + i];
                slot.pack_id[id_len] = '\0';
                slot.pack_id_len = id_len;
            }
        }
        ++g_ext_dict_count;
    });
}

void load_word_lm() {
    if (g_word_lm_loaded) return;
    g_word_lm_loaded = true;
    if (g_external_dicts_enabled && g_word_lm.open("@dicts/word.lm")) return;
    g_word_lm.open("pinyin.word.lm");
}

bool load_full() {
    if (!g_main_pdict_loaded) {
        g_main_pdict_loaded = true;
        g_main_pdict.attach_top_index(&g_main_pdict_idx);
        g_main_pdict.open("pinyin.pdict");
    }
    load_external_dicts();
    load_word_lm();
    return g_main_pdict.valid();
}

/* O(1) exact whole-word index over the compact dictionary, keyed by spaceless
 * lowercase Pinyin ("zhong guo" -> "zhongguo"). Used to probe soft correction
 * candidates without running a full lattice per candidate, and to recognise
 * high-confidence single-word targets on single-key deletions. Each slot
 * holds `entry_index + 1` (0 = empty) for the highest-scoring Entry with that
 * spaceless reading. */
constexpr uint32_t kExactWordSlots = 262144;
uint32_t g_exact_word_hash[kExactWordSlots];

uint32_t spaceless_hash(const char* text, uint32_t len) {
    uint32_t h = 2166136261u;
    uint32_t count = 0;
    for (uint32_t i = 0; i < len; ++i) {
        const char c = text[i];
        if (c == ' ') continue;
        h ^= static_cast<uint8_t>(lower_ascii(c));
        h *= 16777619u;
        ++count;
    }
    h ^= count;
    h *= 16777619u;
    return h;
}

bool key_matches_spaceless(const char* key, uint32_t key_len,
                           const char* plain, uint32_t plain_len) {
    uint32_t pi = 0;
    for (uint32_t ki = 0; ki < key_len; ++ki) {
        const char kc = key[ki];
        if (kc == ' ') continue;
        while (pi < plain_len && plain[pi] == ' ') ++pi;
        if (pi >= plain_len || lower_ascii(kc) != lower_ascii(plain[pi]))
            return false;
        ++pi;
    }
    while (pi < plain_len && plain[pi] == ' ') ++pi;
    return pi == plain_len;
}

void build_exact_word_index() {
    for (uint32_t i = 0; i < kExactWordSlots; ++i) g_exact_word_hash[i] = 0;
    for (uint32_t i = 0; i < g_entry_count; ++i) {
        const Entry& e = g_entries[i];
        uint32_t slot =
            spaceless_hash(e.key, e.key_len) & (kExactWordSlots - 1);
        for (uint32_t probe = 0; probe < kExactWordSlots; ++probe) {
            const uint32_t cur = g_exact_word_hash[slot];
            if (cur == 0) {
                g_exact_word_hash[slot] = i + 1;
                break;
            }
            const Entry& existing = g_entries[cur - 1];
            if (key_matches_spaceless(existing.key, existing.key_len, e.key,
                                      e.key_len)) {
                if (e.score > existing.score) g_exact_word_hash[slot] = i + 1;
                break;
            }
            slot = (slot + 1) & (kExactWordSlots - 1);
        }
    }
}

const Entry* lookup_exact_word(const char* plain, uint32_t plain_len) {
    if (plain_len == 0 || g_entry_count == 0) return nullptr;
    uint32_t slot = spaceless_hash(plain, plain_len) & (kExactWordSlots - 1);
    for (uint32_t probe = 0; probe < kExactWordSlots; ++probe) {
        const uint32_t cur = g_exact_word_hash[slot];
        if (cur == 0) return nullptr;
        const Entry& e = g_entries[cur - 1];
        if (key_matches_spaceless(e.key, e.key_len, plain, plain_len))
            return &e;
        slot = (slot + 1) & (kExactWordSlots - 1);
    }
    return nullptr;
}

bool load_dict() {
    if (g_dict_loaded) return g_dict_len > 0;
    g_dict_loaded = true;
    if (!load_full()) return false;
    AssetHandle handle;
    if (!asset_open("pinyin.dict", &handle)) return false;
    uint32_t size = 0;
    bool ok = asset_size(handle, &size) && size > 0 &&
              size + 64 <= sizeof(g_dict);
    /* The core caps one asset.read at 4 MB, while the expanded dictionary is
     * larger than that. Read it in chunks into the same static buffer. */
    constexpr uint32_t kAssetChunk = 1024 * 1024;
    uint32_t offset = 0;
    while (ok && offset < size) {
        uint32_t chunk = size - offset;
        if (chunk > kAssetChunk) chunk = kAssetChunk;
        uint32_t got = 0;
        ok = asset_read(handle, offset, chunk, g_dict + offset,
                        sizeof(g_dict) - offset, &got) &&
             got == chunk;
        if (ok) offset += got;
    }
    asset_close(handle);
    if (!ok) return false;
    g_dict_len = size;

    Dict dict;
    dict.load(reinterpret_cast<const char*>(g_dict), g_dict_len);

    auto fill_entry = [&](Entry& slot, const DictEntry& e, uint8_t syllables,
                          uint8_t bucket, bool* syl_ok) {
        slot.key = e.key;
        slot.key_len = e.key_len;
        slot.text = e.text;
        slot.text_len = e.text_len;
        slot.score = log2_score(e.freq);
        slot.first_cp = first_codepoint(e.text, e.text_len);
        slot.last_cp = last_codepoint(e.text, e.text_len);
        slot.syllables = syllables;
        slot.bucket = bucket;
        uint32_t key_start = 0;
        uint32_t syllable_index = 0;
        for (uint32_t i = 0; i <= e.key_len; ++i) {
            if (i != e.key_len && e.key[i] != ' ') continue;
            const uint32_t syllable_len = i - key_start;
            if (syllable_index >= syllables || syllable_len > UINT8_MAX) {
                *syl_ok = false;
                return;
            }
            const uint16_t id = intern_syllable(e.key + key_start, syllable_len);
            if (id == UINT16_MAX) {
                *syl_ok = false;
                return;
            }
            slot.syllable_id[syllable_index++] = id;
            key_start = i + 1;
        }
        if (syllable_index != syllables) *syl_ok = false;
    };

    /* Fast single-pass load when the dictionary is ordered by bucket (as the
     * shipped pinyin.dict is). Falls back to 2-pass bucket counting only if
     * an unsorted test dictionary has an out-of-order first letter. */
    uint32_t total = 0;
    uint32_t counts[27] = {};
    uint8_t prev_bucket = 0;
    bool monotonic = true;
    bool syllable_index_ok = true;
    dict.each([&](const DictEntry& e) {
        if (e.key_len == 0 || e.text_len == 0 || e.text_len + 1 > kPathBytes)
            return;
        uint8_t syllables = 1;
        for (uint32_t i = 0; i < e.key_len; ++i) {
            if (e.key[i] == ' ') ++syllables;
        }
        if (syllables == 0 || syllables > kMaxSyllables) return;
        const uint8_t bucket = bucket_of(e.key[0]);
        ++counts[bucket];
        if (monotonic) {
            if (bucket < prev_bucket) {
                monotonic = false;
            } else {
                prev_bucket = bucket;
                if (total < kMaxEntries) {
                    fill_entry(g_entries[total], e, syllables, bucket,
                               &syllable_index_ok);
                }
            }
        }
        ++total;
    });
    uint32_t b_acc = 0;
    for (uint32_t c = 0; c < 27; ++c) {
        g_bucket_begin[c] = b_acc;
        b_acc += counts[c];
    }
    g_bucket_begin[27] = b_acc;
    if (total == 0 || total > kMaxEntries) return false;

    if (!monotonic) {
        g_syllable_type_count = 0;
        for (uint32_t i = 0; i < kSyllableHashSlots; ++i)
            g_syllable_hash_table[i] = 0;
        syllable_index_ok = true;
        uint32_t cursor[27];
        for (uint32_t c = 0; c < 27; ++c) cursor[c] = g_bucket_begin[c];
        dict.each([&](const DictEntry& e) {
            if (e.key_len == 0 || e.text_len == 0 || e.text_len + 1 > kPathBytes)
                return;
            uint8_t syllables = 1;
            for (uint32_t i = 0; i < e.key_len; ++i) {
                if (e.key[i] == ' ') ++syllables;
            }
            if (syllables == 0 || syllables > kMaxSyllables) return;
            const uint8_t bucket = bucket_of(e.key[0]);
            if (cursor[bucket] >= g_bucket_begin[bucket + 1]) return;
            fill_entry(g_entries[cursor[bucket]++], e, syllables, bucket,
                       &syllable_index_ok);
        });
    }
    if (!syllable_index_ok) return false;
    g_entry_count = total;

    /* Collect the one-syllable entries and order each bucket by score. The
     * dictionary is frequency-ordered, so this is a near-linear insertion
     * sort; it is stable, which keeps tie order identical to the scan over
     * dictionary order that it replaces. */
    g_single_ready = false;
    uint32_t single_total = 0;
    uint32_t single_counts[27] = {};
    for (uint32_t i = 0; i < g_entry_count; ++i)
        if (g_entries[i].syllables == 1) ++single_counts[g_entries[i].bucket];
    for (uint32_t c = 0; c < 27; ++c) single_total += single_counts[c];
    if (single_total > kMaxSingle) return g_entry_count > 0;
    uint32_t single_at = 0;
    for (uint32_t c = 0; c < 27; ++c) {
        g_single_begin[c] = single_at;
        single_at += single_counts[c];
    }
    g_single_begin[27] = single_at;
    uint32_t single_cursor[27];
    for (uint32_t c = 0; c < 27; ++c) single_cursor[c] = g_single_begin[c];
    for (uint32_t i = 0; i < g_entry_count; ++i) {
        const Entry& entry = g_entries[i];
        if (entry.syllables == 1)
            g_single_idx[single_cursor[entry.bucket]++] = i;
    }
    for (uint32_t c = 0; c < 27; ++c) {
        const uint32_t begin = g_single_begin[c];
        const uint32_t end = g_single_begin[c + 1];
        for (uint32_t i = begin + 1; i < end; ++i) {
            const uint32_t index = g_single_idx[i];
            const uint32_t score = g_entries[index].score;
            uint32_t slot = i;
            while (slot > begin && g_entries[g_single_idx[slot - 1]].score < score) {
                g_single_idx[slot] = g_single_idx[slot - 1];
                --slot;
            }
            g_single_idx[slot] = index;
        }
    }
    g_single_ready = true;
    build_exact_word_index();
    build_subindices();
    return g_entry_count > 0;
}

uint32_t canonical(const char* text, uint32_t len, char* out) {
    uint32_t i = 0;
    uint32_t o = 0;
    if (len >= 2 && text[0] == 'z' && text[1] == 'h') {
        out[o++] = 'z';
        i = 2;
    } else if (len >= 2 && text[0] == 'c' && text[1] == 'h') {
        out[o++] = 'c';
        i = 2;
    } else if (len >= 2 && text[0] == 's' && text[1] == 'h') {
        out[o++] = 's';
        i = 2;
    } else if (text[0] == 'l') {
        out[o++] = 'n';
        i = 1;
    } else {
        out[o++] = text[0];
        i = 1;
    }
    while (i < len) {
        if (i + 4 <= len && text[i] == 'i' && text[i + 1] == 'a' &&
            text[i + 2] == 'n' && text[i + 3] == 'g') {
            out[o++] = 'i';
            out[o++] = 'a';
            out[o++] = 'n';
            i += 4;
        } else if (i + 4 <= len && text[i] == 'u' && text[i + 1] == 'a' &&
                   text[i + 2] == 'n' && text[i + 3] == 'g') {
            out[o++] = 'u';
            out[o++] = 'a';
            out[o++] = 'n';
            i += 4;
        } else if (i + 3 <= len && text[i] == 'a' && text[i + 1] == 'n' &&
                   text[i + 2] == 'g') {
            out[o++] = 'a';
            out[o++] = 'n';
            i += 3;
        } else if (i + 3 <= len && text[i] == 'e' && text[i + 1] == 'n' &&
                   text[i + 2] == 'g') {
            out[o++] = 'e';
            out[o++] = 'n';
            i += 3;
        } else if (i + 3 <= len && text[i] == 'i' && text[i + 1] == 'n' &&
                   text[i + 2] == 'g') {
            out[o++] = 'i';
            out[o++] = 'n';
            i += 3;
        } else {
            char c = text[i++];
            if (c == 'v') c = 'u';
            out[o++] = c;
        }
    }
    return o;
}

/* Canonical initial of a syllable, matching what canonical() writes first:
 * zh/ch/sh collapse to z/c/s, l becomes n. */
char syllable_initial(const char* syllable, uint32_t len) {
    if (len >= 2 && syllable[1] == 'h') {
        if (syllable[0] == 'z') return 'z';
        if (syllable[0] == 'c') return 'c';
        if (syllable[0] == 's') return 's';
    }
    return syllable[0] == 'l' ? 'n' : syllable[0];
}

/* Length of canonical(text, len) without materializing it. */
uint32_t canonical_len(const char* text, uint32_t len) {
    uint32_t i = 0;
    uint32_t out = 0;
    if (len >= 2 && text[0] == 'z' && text[1] == 'h') {
        out = 1; i = 2;
    } else if (len >= 2 && text[0] == 'c' && text[1] == 'h') {
        out = 1; i = 2;
    } else if (len >= 2 && text[0] == 's' && text[1] == 'h') {
        out = 1; i = 2;
    } else {
        out = 1; i = 1;
    }
    while (i < len) {
        if (i + 4 <= len && text[i] == 'i' && text[i + 1] == 'a' &&
            text[i + 2] == 'n' && text[i + 3] == 'g') {
            out += 3; i += 4;
        } else if (i + 4 <= len && text[i] == 'u' && text[i + 1] == 'a' &&
                   text[i + 2] == 'n' && text[i + 3] == 'g') {
            out += 3; i += 4;
        } else if (i + 3 <= len && text[i] == 'a' && text[i + 1] == 'n' &&
                   text[i + 2] == 'g') {
            out += 2; i += 3;
        } else if (i + 3 <= len && text[i] == 'e' && text[i + 1] == 'n' &&
                   text[i + 2] == 'g') {
            out += 2; i += 3;
        } else if (i + 3 <= len && text[i] == 'i' && text[i + 1] == 'n' &&
                   text[i + 2] == 'g') {
            out += 2; i += 3;
        } else {
            out += 1; i += 1;
        }
    }
    return out;
}

bool match_chunk(const char* chunk, uint32_t chunk_len,
                 const char* syllable, uint32_t syllable_len,
                 int32_t* cost) {
    if (chunk_len == 0 || chunk_len > syllable_len) return false;
    if (Frame::equal(chunk, chunk_len, syllable, chunk_len)) {
        *cost = static_cast<int32_t>(syllable_len - chunk_len) * kAbbrevCost;
        return true;
    }
    if (!g_fuzzy) return false;
    /* One-letter chunks are by far the most common (initials and every
     * letter of a full reading). Fuzzy equivalence for a single letter is
     * exactly canonical initial equality, so this avoids building two
     * canonical strings for every mismatching entry in the bucket. */
    if (chunk_len == 1) {
        char want = chunk[0] == 'l' ? 'n' : chunk[0];
        if (want != syllable_initial(syllable, syllable_len)) return false;
        *cost = kFuzzyCost +
                static_cast<int32_t>(canonical_len(syllable, syllable_len) - 1) *
                    kAbbrevCost;
        return true;
    }
    char left[16];
    char right[16];
    const uint32_t left_len = canonical(chunk, chunk_len, left);
    const uint32_t right_len = canonical(syllable, syllable_len, right);
    if (left_len == 0 || left_len > right_len) return false;
    if (!Frame::equal(left, left_len, right, left_len)) return false;
    *cost = kFuzzyCost +
            static_cast<int32_t>(right_len - left_len) * kAbbrevCost;
    return true;
}

/* Memoizing a match for (input position, syllable id, consumed letters) avoids
 * repeating fuzzy canonicalization and prefix comparisons for every word that
 * shares a syllable. Epoch stamps make per-compose invalidation O(1). */
struct MatchCacheCell {
    uint16_t epoch;
    int16_t cost;  // -1 = no match
};

MatchCacheCell g_match_cache[kMaxInputBytes + 1][kMaxSyllableTypes]
                            [kMatchLengths] = {};
uint16_t g_match_epoch = 0;

void next_match_epoch() {
    if (++g_match_epoch == 0) {
        for (uint32_t position = 0; position <= kMaxInputBytes; ++position) {
            for (uint32_t syllable = 0; syllable < kMaxSyllableTypes; ++syllable) {
                for (uint32_t length = 0; length < kMatchLengths; ++length) {
                    g_match_cache[position][syllable][length].epoch = 0;
                }
            }
        }
        for (uint32_t position = 0; position < kMaxInputBytes; ++position) {
            g_pos_match_epoch[position] = 0;
        }
        g_match_epoch = 1;
    }
}

bool match_chunk_cached(uint32_t position, uint32_t syllable_id,
                        uint32_t chunk_len, int32_t* cost) {
    const Syllable& syllable = g_syllable_types[syllable_id];
    if (chunk_len >= kMatchLengths) {
        return match_chunk(g_input + position, chunk_len, syllable.text,
                           syllable.len, cost);
    }
    MatchCacheCell& cell =
        g_match_cache[position][syllable_id][chunk_len];
    if (cell.epoch == g_match_epoch) {
        if (cell.cost < 0) return false;
        *cost = cell.cost;
        return true;
    }

    int32_t computed = 0;
    const bool matched =
        match_chunk(g_input + position, chunk_len, syllable.text, syllable.len,
                    &computed);
    cell.epoch = g_match_epoch;
    cell.cost = matched ? static_cast<int16_t>(computed) : -1;
    if (matched) *cost = computed;
    return matched;
}

/* Lazily computes the sorted list of syllables (and their matched lengths &
 * costs) that can start at `pos` under the current fuzzy/cover/breaks state.
 * Cached once per compose() epoch so every preceding syl0 shares it. */
void ensure_pos_matches(uint32_t pos) {
    if (g_pos_match_epoch[pos] == g_match_epoch) return;
    const uint32_t rem = g_input_len - pos;
    uint32_t horizon = pos + 1;
    uint32_t count = 0;
    const uint16_t* syl_list = nullptr;
    uint32_t syl_n = 0;
    if (g_fuzzy) {
        const uint32_t c = canon_letter_idx(g_input[pos]);
        if (c < 27) {
            syl_list = g_canon_syls[c];
            syl_n = g_canon_syl_count[c];
        }
    } else {
        const uint8_t b = bucket_of(g_input[pos]);
        if (b < 27) {
            syl_list = g_bucket_syls[b];
            syl_n = g_bucket_syl_count[b];
        }
    }
    for (uint32_t si = 0; si < syl_n && count < kMaxPosSyls; ++si) {
        const uint16_t sid = syl_list[si];
        const uint32_t slen = g_syllable_types[sid].len;
        if (slen == 0) continue;
        if (pos + slen > horizon) horizon = pos + slen;
        const uint32_t max_k = slen < rem ? slen : rem;
        PosSylMatch& dst = g_pos_matches[pos][count];
        uint32_t kn = 0;
        for (uint32_t k = 1; k <= max_k && kn < 6; ++k) {
            if (k > 1 && g_breaks[pos + k - 1]) break;
            int32_t chunk_cost = 0;
            if (!match_chunk_cached(pos, sid, k, &chunk_cost)) continue;
            if (!g_cover[pos + k]) continue;
            int32_t edge_cost = chunk_cost;
            if (g_input_syllable && k < slen) edge_cost += kSplitGuessCost;
            dst.ks[kn] = static_cast<uint8_t>(k);
            dst.k_costs[kn] = static_cast<int16_t>(edge_cost);
            ++kn;
        }
        if (kn > 0) {
            dst.syl_id = sid;
            dst.kn = static_cast<uint8_t>(kn);
            ++count;
        }
    }
    g_pos_match_count[pos] = static_cast<uint8_t>(count);
    g_pos_match_horizon[pos] =
        static_cast<uint8_t>(horizon > 255u ? 255u : horizon);
    g_pos_match_epoch[pos] = g_match_epoch;
}

void insert_edge(uint32_t position, uint32_t syllables, const Entry& entry,
                 uint32_t next, int32_t score, uint32_t first_cp,
                 uint32_t last_cp) {
    if (entry.text_len >= kPathBytes) return;
    Edge* edges = g_edges[position][syllables];
    uint32_t& count = g_edge_count[position][syllables];
    if (count == kEdgesPerSpan && score <= edges[count - 1].score) return;
    for (uint32_t i = 0; i < count; ++i) {
        if (edges[i].next == next && edges[i].text_len == entry.text_len &&
            Frame::equal(edges[i].text, edges[i].text_len, entry.text,
                         entry.text_len)) {
            if (score <= edges[i].score) return;
            edges[i].score = score;
            while (i > 0 && edges[i - 1].score < edges[i].score) {
                Edge swap = edges[i - 1];
                edges[i - 1] = edges[i];
                edges[i] = swap;
                --i;
            }
            return;
        }
    }
    uint32_t slot = count;
    while (slot > 0 && edges[slot - 1].score < score) --slot;
    if (count == kEdgesPerSpan && slot >= kEdgesPerSpan) return;
    const uint32_t last = count < kEdgesPerSpan ? count : kEdgesPerSpan - 1;
    for (uint32_t i = last; i > slot; --i) edges[i] = edges[i - 1];
    if (entry.text_len > 0)
        __builtin_memcpy(edges[slot].text, entry.text, entry.text_len);
    edges[slot].text[entry.text_len] = '\0';
    edges[slot].text_len = entry.text_len;
    edges[slot].score = score;
    edges[slot].first_cp = first_cp;
    edges[slot].last_cp = last_cp;
    edges[slot].next = static_cast<uint8_t>(next);
    if (count < kEdgesPerSpan) ++count;
}

/* Text -> pool slot, so the duplicate check does not walk the whole list.
 * The single-letter input "s" matches every one of the ~2000 one-syllable
 * entries in its bucket, and a linear scan cost O(entries * list) inside the
 * wasm interpreter. Slots name pool entries by index, so collection never
 * moves anything. */
constexpr uint32_t kDirectHash = 32768;
uint16_t g_direct_hash[kDirectHash];

uint32_t text_hash(const char* text, uint32_t len) {
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < len; ++i) {
        hash ^= static_cast<uint8_t>(text[i]);
        hash *= 16777619u;
    }
    return hash;
}

/* Dedup table for build_candidates: maps a candidate text hash to the index
 * (+1) of the accepted candidate in the output list; 0 marks an empty slot.
 * Open addressing, reset per build. Replaces the old linear scan that made
 * the direct-match fill O(n^2) once the candidate list reached thousands. */
constexpr uint32_t kDedupSlots = 1u << 14; /* 16384, comfortably > kMaxCandidates */
constexpr uint32_t kNoSlot = 0xFFFFFFFFu;
uint32_t g_dedup[kDedupSlots];      /* index+1 of the accepted candidate */
uint32_t g_dedup_gen[kDedupSlots];  /* generation that wrote the slot */
uint32_t g_dedup_cur = 0;           /* current generation; ++ = O(1) clear */

void reset_dedup() {
    if (++g_dedup_cur == 0) { /* wrapped: wipe stamps once */
        for (uint32_t i = 0; i < kDedupSlots; ++i) g_dedup_gen[i] = 0;
        g_dedup_cur = 1;
    }
}

/* Slot to record a new accepted index in, or kNoSlot if `text` already occurs
 * in list[0..count). Generation stamps make reset O(1). */
uint32_t dedup_slot(const Candidate* list, uint32_t /*count*/, const char* text,
                    uint32_t len) {
    uint32_t slot = text_hash(text, len) & (kDedupSlots - 1);
    for (uint32_t probe = 0; probe < kDedupSlots; ++probe) {
        if (g_dedup_gen[slot] != g_dedup_cur) return slot;
        const Candidate& c = list[g_dedup[slot] - 1];
        if (c.len == len && Frame::equal(c.text, c.len, text, len))
            return kNoSlot;
        slot = (slot + 1) & (kDedupSlots - 1);
    }
    return kNoSlot;
}

void reset_direct_hash() {
    for (uint32_t i = 0; i < kDirectHash; ++i) g_direct_hash[i] = 0;
}

uint32_t entry_order_seq(const Entry& entry) {
    if (&entry >= g_entries && &entry < g_entries + g_entry_count) {
        return static_cast<uint32_t>(&entry - g_entries) + 1u;
    }
    return g_entry_count + 1u + (++g_direct_seq);
}

/* Collects a full-input match. Different readings of the same word collapse
 * to one entry with the better score; ordering happens in finish_direct. */
void record_direct(const Entry& entry, int32_t score) {
    const uint32_t hash = text_hash(entry.text, entry.text_len);
    uint32_t hole = hash & (kDirectHash - 1);
    for (uint32_t probe = 0; probe < kDirectHash; ++probe) {
        const uint32_t ref = g_direct_hash[hole];
        if (!ref) break;
        DirectMatch& match = g_direct[ref - 1];
        if (match.entry->text_len == entry.text_len &&
            match.entry->first_cp == entry.first_cp &&
            Frame::equal(match.entry->text, match.entry->text_len, entry.text,
                         entry.text_len)) {
            if (score <= match.score) return;
            match.entry = &entry;
            match.score = score;
            if (score > g_direct_best) g_direct_best = score;
            match.seq = entry_order_seq(entry);
            return;
        }
        hole = (hole + 1) & (kDirectHash - 1);
    }
    if (g_direct_pool == kDirectPool) return;
    DirectMatch& match = g_direct[g_direct_pool];
    match.entry = &entry;
    match.score = score;
    if (score > g_direct_best) g_direct_best = score;
    match.seq = entry_order_seq(entry);
    g_direct_hash[hole] = static_cast<uint16_t>(g_direct_pool + 1);
    ++g_direct_pool;
}

/* Score descending, insertion order for equal scores. */
bool direct_before(const DirectMatch& a, const DirectMatch& b) {
    if (a.score != b.score) return a.score > b.score;
    return a.seq < b.seq;
}

/* A worst-first heap uses the same total ordering as the full merge sort. */
void sift_direct(DirectMatch* heap, uint32_t count, uint32_t root) {
    const DirectMatch value = heap[root];
    for (uint32_t child = root * 2 + 1; child < count; child = root * 2 + 1) {
        if (child + 1 < count && direct_before(heap[child], heap[child + 1]))
            ++child;
        if (!direct_before(value, heap[child])) break;
        heap[root] = heap[child];
        root = child;
    }
    heap[root] = value;
}

/* Keep collection order untouched for small budgets: correction protection
 * still needs to know whether a beam word belonged to the old top 4096. */
void finish_direct(bool ranked) {
    const uint32_t n = g_direct_pool;
    g_direct_results = g_direct;
    g_direct_full_sorted = false;
    g_direct_count = n < kMaxDirect ? n : kMaxDirect;
    if (!ranked) return;
    const uint32_t wanted =
        g_context_candidates ? g_context_candidates : g_max_candidates;
    const uint32_t keep =
        wanted + kBeam < kMaxDirect ? wanted + kBeam : kMaxDirect;
    if (keep < n / 4) {
        DirectMatch* heap = g_direct_merge;
        for (uint32_t i = 0; i < keep; ++i) heap[i] = g_direct[i];
        for (uint32_t i = keep / 2; i > 0; --i)
            sift_direct(heap, keep, i - 1);
        for (uint32_t i = keep; i < n; ++i) {
            if (!direct_before(g_direct[i], heap[0])) continue;
            heap[0] = g_direct[i];
            sift_direct(heap, keep, 0);
        }
        for (uint32_t count = keep; count > 1; --count) {
            const DirectMatch worst = heap[0];
            heap[0] = heap[count - 1];
            heap[count - 1] = worst;
            sift_direct(heap, count - 1, 0);
        }
        g_direct_results = heap;
        g_direct_count = keep;
        return;
    }
    g_direct_full_sorted = true;
    if (n == 0) {
        g_direct_count = 0;
        return;
    }
    DirectMatch* src = g_direct;
    DirectMatch* dst = g_direct_merge;
    for (uint32_t width = 1; width < n; width <<= 1) {
        for (uint32_t lo = 0; lo < n; lo += width << 1) {
            uint32_t mid = lo + width;
            if (mid > n) mid = n;
            uint32_t hi = lo + (width << 1);
            if (hi > n) hi = n;
            uint32_t a = lo;
            uint32_t b = mid;
            uint32_t out = lo;
            while (a < mid && b < hi)
                dst[out++] =
                    direct_before(src[b], src[a]) ? src[b++] : src[a++];
            while (a < mid) dst[out++] = src[a++];
            while (b < hi) dst[out++] = src[b++];
        }
        DirectMatch* swap = src;
        src = dst;
        dst = swap;
    }
    if (src != g_direct) {
        for (uint32_t i = 0; i < n; ++i) g_direct[i] = src[i];
    }
    g_direct_count = n < kMaxDirect ? n : kMaxDirect;
}

void add_edge(uint32_t position, const Entry& entry, uint32_t next,
              int32_t cost) {
    int32_t score = static_cast<int32_t>(entry.score) - kContextLog - cost;
    /* Cohesion grows with the number of raw letters a word covers. A word
     * that consumes "zh" as one partial syllable is preferred over two words
     * that split it into z+h, while a three-syllable phrase still beats three
     * single characters. */
    score += kWordBonus * static_cast<int32_t>(next - position - 1);
    if (position == 0 && next == g_input_len)
        record_direct(entry, score);
    insert_edge(position, entry.syllables, entry, next, score,
                entry.first_cp, entry.last_cp);
}

/* Try every way this entry can cover the raw letters from `start`: each
 * syllable consumes between one letter (initial) and its full spelling. */
void align(const Entry& entry, uint32_t start, uint32_t syllable,
           uint32_t pos, int32_t cost) {
    if (entry.syllables > 1) {
        const uint32_t generation = g_align_generation;
        if (g_align_stamp[syllable][pos] == generation &&
            cost >= g_align_best_cost[syllable][pos]) {
            return;
        }
        g_align_stamp[syllable][pos] = generation;
        g_align_best_cost[syllable][pos] = cost;
    }

    if (syllable == entry.syllables) {
        add_edge(start, entry, pos, cost);
        return;
    }
    const uint32_t remaining = g_input_len - pos;
    if (remaining < entry.syllables - syllable) return;

    const uint16_t syllable_id = entry.syllable_id[syllable];
    const uint32_t syllable_len = g_syllable_types[syllable_id].len;
    if (syllable_len == 0) return;
    if (pos + syllable_len > g_build_horizon)
        g_build_horizon = pos + syllable_len;
    const uint32_t max_k = syllable_len < remaining ? syllable_len : remaining;
    for (uint32_t k = 1; k <= max_k; ++k) {
        if (k > 1 && g_breaks[pos + k - 1]) break;
        int32_t chunk_cost = 0;
        if (!match_chunk_cached(pos, syllable_id, k, &chunk_cost)) continue;
        if (!g_cover[pos + k]) continue;
        int32_t edge_cost = cost + chunk_cost;
        if (g_input_syllable && k < syllable_len)
            edge_cost += kSplitGuessCost;
        align(entry, start, syllable + 1, pos + k, edge_cost);
    }
}

/* Start a memo generation for one dictionary entry at this input position. */
void align_entry(const Entry& entry, uint32_t start) {
    if (entry.syllables > 1) next_align_generation();
    align(entry, start, 0, start, 0);
}

/* Shared alignment result buffers for align_reading(): collects the minimum
 * cost for each reached end position `pos` across a ReadingGroup so align()
 * executes once per unique syllable sequence instead of once per homophone. */
uint32_t g_r_stamp[kMaxInputBytes + 1] = {};
int32_t g_r_best_cost[kMaxInputBytes + 1];
uint8_t g_r_nexts[kMaxInputBytes + 1];
uint32_t g_r_next_count = 0;

void align_reading(const Entry& rep, uint32_t syllable, uint32_t pos,
                   int32_t cost) {
    const uint32_t generation = g_align_generation;
    if (g_align_stamp[syllable][pos] == generation &&
        cost >= g_align_best_cost[syllable][pos]) {
        return;
    }
    g_align_stamp[syllable][pos] = generation;
    g_align_best_cost[syllable][pos] = cost;

    if (syllable == rep.syllables) {
        if (g_r_stamp[pos] != generation) {
            g_r_stamp[pos] = generation;
            g_r_best_cost[pos] = cost;
            g_r_nexts[g_r_next_count++] = static_cast<uint8_t>(pos);
        } else if (cost < g_r_best_cost[pos]) {
            g_r_best_cost[pos] = cost;
        }
        return;
    }
    const uint32_t remaining = g_input_len - pos;
    if (remaining < static_cast<uint32_t>(rep.syllables - syllable)) return;

    const uint16_t syllable_id = rep.syllable_id[syllable];
    const uint32_t syllable_len = g_syllable_types[syllable_id].len;
    if (syllable_len == 0) return;
    if (pos + syllable_len > g_build_horizon)
        g_build_horizon = pos + syllable_len;
    const uint32_t max_k = syllable_len < remaining ? syllable_len : remaining;
    for (uint32_t k = 1; k <= max_k; ++k) {
        if (k > 1 && g_breaks[pos + k - 1]) break;
        int32_t chunk_cost = 0;
        if (!match_chunk_cached(pos, syllable_id, k, &chunk_cost)) continue;
        if (!g_cover[pos + k]) continue;
        int32_t edge_cost = cost + chunk_cost;
        if (g_input_syllable && k < syllable_len)
            edge_cost += kSplitGuessCost;
        align_reading(rep, syllable + 1, pos + k, edge_cost);
    }
}

/* O(1) canonical fuzzy prefix table: stores (packed canonical prefix, max
 * original syllable length that shares that canonical prefix). */
constexpr uint32_t kFuzzyPrefixSlots = 2048;
struct FuzzyPrefixSlot {
    uint32_t code;
    uint8_t max_syl_len;
};
FuzzyPrefixSlot g_fuzzy_prefix_table[kFuzzyPrefixSlots] = {};
bool g_fuzzy_prefix_ready = false;

void ensure_fuzzy_prefix_table() {
    if (g_fuzzy_prefix_ready) return;
    for (uint32_t i = 0; i < kFuzzyPrefixSlots; ++i) {
        g_fuzzy_prefix_table[i].code = 0;
        g_fuzzy_prefix_table[i].max_syl_len = 0;
    }
    const char* list = syllable_list();
    uint32_t i = 0;
    while (list[i]) {
        while (list[i] == ' ') ++i;
        if (!list[i]) break;
        const uint32_t start = i;
        while (list[i] && list[i] != ' ') ++i;
        const uint32_t syl_len = i - start;
        char right[16];
        const uint32_t right_len = canonical(list + start, syl_len, right);
        uint32_t code = 0;
        for (uint32_t p = 0; p < right_len; ++p) {
            code = (code << 5) | static_cast<uint32_t>(right[p] - 'a' + 1);
            uint32_t slot =
                ((code * 2654435761u) >> 21) & (kFuzzyPrefixSlots - 1u);
            for (uint32_t probe = 0; probe < kFuzzyPrefixSlots; ++probe) {
                if (g_fuzzy_prefix_table[slot].code == 0) {
                    g_fuzzy_prefix_table[slot].code = code;
                    g_fuzzy_prefix_table[slot].max_syl_len =
                        static_cast<uint8_t>(syl_len);
                    break;
                }
                if (g_fuzzy_prefix_table[slot].code == code) {
                    if (syl_len > g_fuzzy_prefix_table[slot].max_syl_len)
                        g_fuzzy_prefix_table[slot].max_syl_len =
                            static_cast<uint8_t>(syl_len);
                    break;
                }
                slot = (slot + 1u) & (kFuzzyPrefixSlots - 1u);
            }
        }
    }
    g_fuzzy_prefix_ready = true;
}

/* True when text[0..len) is a prefix of some syllable, honoring the same
 * fuzzy equivalences match_chunk accepts. */
bool fuzzy_syllable_prefix(const char* text, uint32_t len) {
    if (is_syllable_prefix(text, len)) return true;
    if (!g_fuzzy || len == 0 || len > 6) return false;
    ensure_fuzzy_prefix_table();
    char want[16];
    const uint32_t want_len = canonical(text, len, want);
    if (want_len == 0) return false;
    const uint32_t code = pinyin_detail::pack(want, want_len);
    if (code == 0) return false;
    uint32_t slot = ((code * 2654435761u) >> 21) & (kFuzzyPrefixSlots - 1u);
    for (uint32_t probe = 0; probe < kFuzzyPrefixSlots; ++probe) {
        const FuzzyPrefixSlot& s = g_fuzzy_prefix_table[slot];
        if (s.code == 0) return false;
        if (s.code == code) return len <= s.max_syl_len;
        slot = (slot + 1u) & (kFuzzyPrefixSlots - 1u);
    }
    return false;
}

/* Suffix reachability for the current input. Cheap (input <= 64 letters) and
 * computed once per compose; see the g_cover comment above. */
void compute_cover() {
    g_cover[g_input_len] = true;
    for (int32_t i = static_cast<int32_t>(g_input_len) - 1; i >= 0; --i) {
        bool ok = false;
        uint32_t limit = g_input_len - static_cast<uint32_t>(i);
        if (limit > 6) limit = 6;
        for (uint32_t n = 1; n <= limit; ++n) {
            if (n > 1 && g_breaks[static_cast<uint32_t>(i) + n - 1]) break;
            if (!fuzzy_syllable_prefix(g_input + i, n)) continue;
            const uint32_t next = static_cast<uint32_t>(i) + n;
            if (next == g_input_len || g_cover[next]) {
                ok = true;
                break;
            }
        }
        g_cover[i] = ok;
    }
}

uint64_t horizon_range_mask(uint32_t lo, uint32_t hi) {
    if (hi >= 63) {
        return (~0ULL) << lo;
    }
    return (((1ULL << (hi + 1u)) - 1ULL) & ((~0ULL) << lo));
}

uint32_t compute_active_packs_hash() {
    uint32_t h = 2166136261u ^ g_active_pack_count;
    for (uint32_t i = 0; i < g_active_pack_count; ++i) {
        for (uint32_t j = 0; j < g_active_pack_lens[i]; ++j) {
            h ^= static_cast<uint8_t>(g_active_packs[i][j]);
            h *= 16777619u;
        }
        h ^= 0xffu;
        h *= 16777619u;
    }
    return h;
}

void build_edges(uint32_t position) {
    g_build_horizon = position + 1;
    for (uint32_t m = 0; m <= kMaxSyllables; ++m)
        g_edge_count[position][m] = 0;
    if (!g_cover[position]) return;
    const uint8_t bucket = bucket_of(g_input[position]);
    const uint32_t remaining = g_input_len - position;

    if (g_single_ready && g_input_len == 1) {
        g_build_horizon = 2;
        const uint32_t single_end = g_single_begin[bucket + 1];
        for (uint32_t i = g_single_begin[bucket]; i < single_end; ++i)
            align_entry(g_entries[g_single_idx[i]], position);
        return;
    }

    if (g_subindex_ready) {
        const uint32_t syl_count = g_bucket_syl_count[bucket];
        for (uint32_t si = 0; si < syl_count; ++si) {
            const uint16_t syl0 = g_bucket_syls[bucket][si];
            const uint32_t syl0_len = g_syllable_types[syl0].len;
            if (syl0_len == 0) continue;
            if (position + syl0_len > g_build_horizon)
                g_build_horizon = position + syl0_len;
            const uint32_t max_k =
                syl0_len < remaining ? syl0_len : remaining;
            uint32_t ks[8];
            int32_t k_costs[8];
            uint32_t kn = 0;
            uint32_t next_c1_mask = 0;
            for (uint32_t k = 1; k <= max_k; ++k) {
                if (k > 1 && g_breaks[position + k - 1]) break;
                int32_t chunk_cost = 0;
                if (!match_chunk_cached(position, syl0, k, &chunk_cost))
                    continue;
                if (!g_cover[position + k]) continue;
                int32_t edge_cost = chunk_cost;
                if (g_input_syllable && k < syl0_len)
                    edge_cost += kSplitGuessCost;
                ks[kn] = k;
                k_costs[kn] = edge_cost;
                ++kn;
                if (position + k < g_input_len) {
                    next_c1_mask |=
                        (1u << canon_letter_idx(g_input[position + k]));
                }
            }
            if (kn == 0) continue;

            const uint32_t s1_begin = g_syl1_begin[syl0];
            const uint32_t s1_end = g_syl1_begin[syl0 + 1];
            for (uint32_t ki = 0; ki < kn; ++ki) {
                const uint32_t next = position + ks[ki];
                const int32_t cost0 = k_costs[ki];
                const bool is_whole = (position == 0 && next == g_input_len);
                const uint32_t limit1 =
                    (!is_whole && s1_end - s1_begin > kEdgesPerSpan)
                        ? (s1_begin + kEdgesPerSpan)
                        : s1_end;
                for (uint32_t idx = s1_begin; idx < limit1; ++idx) {
                    add_edge(position, g_entries[g_syl1_idx[idx]], next, cost0);
                }
            }

            uint32_t mask = next_c1_mask;
            while (mask != 0) {
                const uint32_t c1 = static_cast<uint32_t>(__builtin_ctz(mask));
                mask &= (mask - 1u);
                for (uint32_t ki = 0; ki < kn; ++ki) {
                    const uint32_t pos1 = position + ks[ki];
                    if (pos1 >= g_input_len) continue;
                    if (canon_letter_idx(g_input[pos1]) != c1) continue;
                    ensure_pos_matches(pos1);
                    if (g_pos_match_horizon[pos1] > g_build_horizon)
                        g_build_horizon = g_pos_match_horizon[pos1];
                    const int32_t cost0 = k_costs[ki];
                    const uint32_t pm_count = g_pos_match_count[pos1];
                    const PosSylMatch* pms = g_pos_matches[pos1];
                    for (uint32_t mi = 0; mi < pm_count; ++mi) {
                        const PosSylMatch& pm1 = pms[mi];
                        const Pair2Slot* sl = find_pair2(syl0, pm1.syl_id);
                        if (!sl) continue;

                        /* 2-syllable entries: [sl->begin, sl->mid2), direct
                         * zero-align emission in exact dictionary order. */
                        if (sl->begin < sl->mid2) {
                            const Edge* edges2 = g_edges[position][2];
                            for (uint32_t k1_i = 0; k1_i < pm1.kn; ++k1_i) {
                                const uint32_t next = pos1 + pm1.ks[k1_i];
                                const int32_t cost = cost0 + pm1.k_costs[k1_i];
                                const bool is_whole =
                                    (position == 0 && next == g_input_len);
                                const int32_t base_delta =
                                    -kContextLog - cost +
                                    kWordBonus * static_cast<int32_t>(
                                                     next - position - 1);
                                for (uint32_t idx = sl->begin; idx < sl->mid2;
                                     ++idx) {
                                    const Entry& e = g_entries[idx];
                                    const int32_t score =
                                        static_cast<int32_t>(e.score) +
                                        base_delta;
                                    if (is_whole) record_direct(e, score);
                                    if (g_edge_count[position][2] <
                                            kEdgesPerSpan ||
                                        score >
                                            edges2[kEdgesPerSpan - 1].score) {
                                        insert_edge(position, 2, e, next, score,
                                                    e.first_cp, e.last_cp);
                                    } else if (!is_whole &&
                                               g_pair2_score_desc) {
                                        break;
                                    }
                                }
                            }
                        }

                        /* 3+-syllable entries: [sl->mid2, sl->end), grouped
                         * naturally by contiguous identical keys in g_entries[]. */
                        if (sl->mid2 < sl->end) {
                            uint32_t pos2_c2_mask = 0;
                            uint32_t max_pos2_rem = 0;
                            for (uint32_t k1_i = 0; k1_i < pm1.kn; ++k1_i) {
                                const uint32_t pos2 = pos1 + pm1.ks[k1_i];
                                if (pos2 < g_input_len) {
                                    pos2_c2_mask |=
                                        (1u << canon_letter_idx(g_input[pos2]));
                                    if (pos2 + 1 > g_build_horizon)
                                        g_build_horizon = pos2 + 1;
                                    const uint32_t r = g_input_len - pos2;
                                    if (r > max_pos2_rem) max_pos2_rem = r;
                                } else if (g_input_len + 1 > g_build_horizon) {
                                    g_build_horizon = g_input_len + 1;
                                }
                            }
                            if (max_pos2_rem == 0) continue;

                            uint32_t idx = sl->mid2;
                            while (idx < sl->end) {
                                const Entry& rep = g_entries[idx];
                                const uint32_t m = rep.syllables;
                                uint32_t run_end = idx + 1;
                                while (run_end < sl->end) {
                                    const Entry& e2 = g_entries[run_end];
                                    if (e2.syllables != m ||
                                        e2.syllable_id[2] != rep.syllable_id[2])
                                        break;
                                    bool same = true;
                                    for (uint32_t s = 3; s < m; ++s) {
                                        if (e2.syllable_id[s] !=
                                            rep.syllable_id[s]) {
                                            same = false;
                                            break;
                                        }
                                    }
                                    if (!same) break;
                                    ++run_end;
                                }
                                if (m - 2u > max_pos2_rem) {
                                    if (position + m > g_build_horizon)
                                        g_build_horizon = position + m;
                                    idx = run_end;
                                    continue;
                                }
                                const uint32_t c2 =
                                    g_syl_canon0[rep.syllable_id[2]];
                                if (((pos2_c2_mask >> c2) & 1u) == 0) {
                                    idx = run_end;
                                    continue;
                                }
                                if (position > 0 && g_pair2_score_desc &&
                                    g_edge_count[position][m] ==
                                        kEdgesPerSpan) {
                                    const uint32_t key_letters =
                                        rep.key_len - (m - 1u);
                                    const uint32_t max_span =
                                        key_letters < remaining ? key_letters
                                                                : remaining;
                                    const int32_t upper =
                                        static_cast<int32_t>(rep.score) -
                                        kContextLog +
                                        kWordBonus * static_cast<int32_t>(
                                                         max_span - 1);
                                    if (upper <=
                                        g_edges[position][m][kEdgesPerSpan - 1]
                                            .score) {
                                        if (position + key_letters >
                                            g_build_horizon)
                                            g_build_horizon =
                                                position + key_letters;
                                        idx = run_end;
                                        continue;
                                    }
                                }
                                next_align_generation();
                                g_r_next_count = 0;
                                for (uint32_t k1_i = 0; k1_i < pm1.kn; ++k1_i) {
                                    const uint32_t pos2 = pos1 + pm1.ks[k1_i];
                                    if (pos2 >= g_input_len ||
                                        g_input_len - pos2 < m - 2u)
                                        continue;
                                    align_reading(rep, 2, pos2,
                                                  cost0 + pm1.k_costs[k1_i]);
                                }
                                if (g_r_next_count > 0) {
                                    const Edge* edges = g_edges[position][m];
                                    for (uint32_t ri = 0; ri < g_r_next_count;
                                         ++ri) {
                                        const uint32_t next = g_r_nexts[ri];
                                        const int32_t cost =
                                            g_r_best_cost[next];
                                        const bool is_whole =
                                            (position == 0 &&
                                             next == g_input_len);
                                        const int32_t base_delta =
                                            -kContextLog - cost +
                                            kWordBonus *
                                                static_cast<int32_t>(
                                                    next - position - 1);
                                        for (uint32_t j = idx; j < run_end;
                                             ++j) {
                                            const Entry& e = g_entries[j];
                                            const int32_t score =
                                                static_cast<int32_t>(e.score) +
                                                base_delta;
                                            if (is_whole)
                                                record_direct(e, score);
                                            if (g_edge_count[position][m] <
                                                    kEdgesPerSpan ||
                                                score >
                                                    edges[kEdgesPerSpan - 1]
                                                        .score) {
                                                insert_edge(position, m, e,
                                                            next, score,
                                                            e.first_cp,
                                                            e.last_cp);
                                            } else if (!is_whole &&
                                                       g_pair2_score_desc) {
                                                break;
                                            }
                                        }
                                    }
                                }
                                idx = run_end;
                            }
                        }
                    }
                }
            }
        }
    } else {
        const uint32_t begin = g_bucket_begin[bucket];
        const uint32_t end = g_bucket_begin[bucket + 1];
        for (uint32_t index = begin; index < end; ++index) {
            const Entry& entry = g_entries[index];
            if (entry.syllables > remaining) continue;
            align_entry(entry, position);
        }
    }
    exact_edges(position);
    initials_edges(position);
}

bool insert_path_edge(uint32_t position, const Path& base, const Edge& edge,
                      int32_t score) {
    uint32_t count = g_beam_count[position];
    if (count == kBeam && score <= g_beam[position][kBeam - 1].score)
        return false;
    const uint32_t new_len = base.len + edge.text_len;
    for (uint32_t i = 0; i < count; ++i) {
        Path& existing = g_beam[position][i];
        if (existing.len == new_len &&
            (base.len == 0 ||
             Frame::equal(existing.text, base.len, base.text, base.len)) &&
            (edge.text_len == 0 ||
             Frame::equal(existing.text + base.len, edge.text_len, edge.text,
                          edge.text_len))) {
            if (score > existing.score) {
                existing.score = score;
                uint32_t slot = i;
                while (slot > 0 &&
                       g_beam[position][slot - 1].score <
                           g_beam[position][slot].score) {
                    Path swap = g_beam[position][slot - 1];
                    g_beam[position][slot - 1] = g_beam[position][slot];
                    g_beam[position][slot] = swap;
                    --slot;
                }
            }
            return true;
        }
    }
    uint32_t slot = count;
    while (slot > 0 && g_beam[position][slot - 1].score < score) --slot;
    const uint32_t last = count < kBeam ? count : kBeam - 1;
    for (uint32_t i = last; i > slot; --i)
        g_beam[position][i] = g_beam[position][i - 1];
    Path& dst = g_beam[position][slot];
    if (base.len > 0) __builtin_memcpy(dst.text, base.text, base.len);
    if (edge.text_len > 0)
        __builtin_memcpy(dst.text + base.len, edge.text, edge.text_len);
    dst.len = new_len;
    dst.score = score;
    dst.last_cp = edge.last_cp;
    dst.words = static_cast<uint8_t>(base.words + 1);
    dst.last_word_off = static_cast<uint8_t>(base.len);
    dst.last_word_len = static_cast<uint8_t>(edge.text_len);
    if (count < kBeam) ++g_beam_count[position];
    return true;
}

void compose(bool ranked = true, bool use_cache = true) {
    next_match_epoch();
    g_direct_best = 0;
    g_input_syllable =
        !g_has_breaks && g_input_len > 0 && is_syllable(g_input, g_input_len);
    compute_cover();
    g_direct_count = 0;
    g_direct_pool = 0;
    g_direct_seq = 0;
    g_exact_direct_count = 0;
    g_exact_text_count = 0;
    reset_direct_hash();

    uint64_t cur_cover_bits = 0;
    uint64_t cur_break_bits = 0;
    for (uint32_t i = 0; i <= g_input_len && i < 64; ++i) {
        if (g_cover[i]) cur_cover_bits |= (1ULL << i);
        if (g_breaks[i]) cur_break_bits |= (1ULL << i);
    }
    const uint32_t packs_hash = compute_active_packs_hash();
    uint32_t common_prefix = 0;
    if (!use_cache) {
        invalidate_edge_cache();
    } else {
        if (g_fuzzy != g_cache_fuzzy ||
            g_external_dicts_enabled != g_cache_ext_enabled ||
            packs_hash != g_cache_packs_hash || g_input_syllable) {
            invalidate_edge_cache();
        }
        const uint32_t min_len =
            g_input_len < g_cache_input_len ? g_input_len : g_cache_input_len;
        while (common_prefix < min_len &&
               g_input[common_prefix] == g_cache_input[common_prefix]) {
            ++common_prefix;
        }
        for (uint32_t i = common_prefix; i < kMaxInputBytes; ++i) {
            g_edge_cache_state[i] = 0;
        }
    }

    auto edge_reusable = [&](uint32_t pos) -> bool {
        if (!use_cache || g_input_syllable || pos >= common_prefix) return false;
        if (g_edge_cache_state[pos] != 1) return false;
        const uint32_t h = g_edge_cache_horizon[pos];
        if (h >= common_prefix || h >= g_input_len) return false;
        const uint64_t rmask = horizon_range_mask(pos, h);
        return ((cur_cover_bits ^ g_edge_cache_cover[pos]) & rmask) == 0 &&
               ((cur_break_bits ^ g_edge_cache_breaks[pos]) & rmask) == 0;
    };

    uint32_t start_i = 0;
    uint32_t max_written_pos = 0;
    if (use_cache && !g_input_syllable && g_beam_ckpt_i > 0 &&
        g_beam_ckpt_i <= common_prefix && g_beam_ckpt_max_pos <= g_input_len &&
        g_collocation_weight == g_beam_ckpt_colloc_w &&
        g_word_lm_weight == g_beam_ckpt_wlm_w) {
        bool ok = true;
        for (uint32_t j = 0; j < g_beam_ckpt_i; ++j) {
            if (g_edge_cache_state[j] == 2) continue;
            if (!edge_reusable(j)) {
                ok = false;
                break;
            }
        }
        if (ok) {
            start_i = g_beam_ckpt_i;
            max_written_pos = g_beam_ckpt_max_pos;
            for (uint32_t p = 0; p <= max_written_pos; ++p) {
                const uint32_t cnt = g_beam_ckpt_count[p];
                g_beam_count[p] = cnt;
                if (cnt > 0) {
                    __builtin_memcpy(g_beam[p], g_beam_ckpt[p],
                                     cnt * sizeof(Path));
                }
            }
            for (uint32_t p = max_written_pos + 1; p <= g_input_len; ++p)
                g_beam_count[p] = 0;
        } else {
            g_beam_ckpt_i = 0;
            g_beam_ckpt_max_pos = 0;
        }
    }

    if (start_i == 0) {
        for (uint32_t i = 0; i <= g_input_len; ++i) g_beam_count[i] = 0;
        g_beam[0][0].len = 0;
        g_beam[0][0].score = 0;
        g_beam[0][0].words = 0;
        g_beam[0][0].last_word_off = 0;
        g_beam[0][0].last_word_len = 0;
        g_beam_count[0] = 1;
    }

    const bool lm_ready = (g_word_lm_weight > 0 && g_word_lm.valid());
    const int32_t max_colloc = (g_collocation_weight > 0) ? kCollocationCap : 0;
    bool prefix_clean = use_cache && !g_input_syllable;

    for (uint32_t i = start_i; i < g_input_len; ++i) {
        if (g_beam_count[i] == 0) {
            if (use_cache && !g_input_syllable) {
                g_edge_cache_state[i] = 2;
                g_edge_cache_horizon[i] = static_cast<uint8_t>(i);
            }
            continue;
        }
        const bool reused = edge_reusable(i);
        if (!reused) {
            build_edges(i);
            if (use_cache && !g_input_syllable &&
                g_build_horizon < g_input_len && g_build_horizon < 64) {
                g_edge_cache_state[i] = 1;
                g_edge_cache_horizon[i] = static_cast<uint8_t>(g_build_horizon);
                g_edge_cache_cover[i] = cur_cover_bits;
                g_edge_cache_breaks[i] = cur_break_bits;
            } else if (use_cache) {
                g_edge_cache_state[i] = 0;
            }
        }
        if (prefix_clean && g_edge_cache_state[i] != 1) {
            if (i > 0 && i > g_beam_ckpt_i) {
                g_beam_ckpt_i = i;
                g_beam_ckpt_max_pos = max_written_pos;
                g_beam_ckpt_colloc_w = g_collocation_weight;
                g_beam_ckpt_wlm_w = g_word_lm_weight;
                for (uint32_t p = 0; p <= max_written_pos; ++p) {
                    const uint32_t cnt = g_beam_count[p];
                    g_beam_ckpt_count[p] = cnt;
                    if (cnt > 0) {
                        __builtin_memcpy(g_beam_ckpt[p], g_beam[p],
                                         cnt * sizeof(Path));
                    }
                }
            }
            prefix_clean = false;
        }
        for (uint32_t p = 0; p < g_beam_count[i]; ++p) {
            const Path& base = g_beam[i][p];
            for (uint32_t m = 1; m <= kMaxSyllables; ++m) {
                if (i + m > g_input_len) break;
                const uint32_t ec = g_edge_count[i][m];
                for (uint32_t e = 0; e < ec; ++e) {
                    const Edge& edge = g_edges[i][m][e];
                    if (base.len + edge.text_len >= kPathBytes) continue;
                    const uint32_t next_pos = edge.next;
                    const bool full_beam = (g_beam_count[next_pos] == kBeam);
                    const int32_t floor_score =
                        full_beam ? g_beam[next_pos][kBeam - 1].score
                                  : (-2147483647 - 1);
                    const int32_t base_edge = base.score + edge.score;
                    const bool try_wlm = lm_ready && base.len > 0 &&
                                         base.last_word_len > 0 && p < 10 &&
                                         e < 6;
                    if (full_beam) {
                        const int32_t max_join = (base.len ? max_colloc : 0) +
                                                 (try_wlm ? 7000 : 0);
                        if (base_edge + max_join <= floor_score) continue;
                    }
                    int32_t join = 0;
                    if (base.len) {
                        join = collocation_score(base.last_cp, edge.first_cp);
                        if (try_wlm &&
                            (!full_beam ||
                             base_edge + join + 7000 > floor_score)) {
                            join += word_lm_join_score(
                                base.text + base.last_word_off,
                                base.last_word_len, edge.text, edge.text_len);
                        }
                    }
                    const int32_t total_score = base_edge + join;
                    if (full_beam && total_score <= floor_score) continue;
                    if (insert_path_edge(next_pos, base, edge, total_score) &&
                        next_pos > max_written_pos) {
                        max_written_pos = next_pos;
                    }
                }
            }
        }
    }
    if (use_cache && !g_input_syllable) {
        for (uint32_t i = 0; i < g_input_len; ++i) g_cache_input[i] = g_input[i];
        g_cache_input_len = g_input_len;
        g_cache_fuzzy = g_fuzzy;
        g_cache_ext_enabled = g_external_dicts_enabled;
        g_cache_packs_hash = packs_hash;
    }
    finish_direct(ranked);
}

void append_letter(char c) {
    if (c == '\'') {
        if (g_input_len > 0 && g_input_len < kMaxInputBytes) {
            g_breaks[g_input_len] = true;
            g_has_breaks = true;
        }
        return;
    }
    if (g_input_len >= kMaxInputBytes) return;
    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    if (c >= 'a' && c <= 'z') g_input[g_input_len++] = c;
}

/* True when the whole raw string splits into complete syllables, i.e. it can
 * only be pinyin and a raw-letters candidate would be noise. */
bool all_syllables(const char* text, uint32_t len) {
    bool reachable[kMaxInputBytes + 1] = {};
    reachable[0] = true;
    for (uint32_t i = 0; i < len; ++i) {
        if (!reachable[i]) continue;
        uint32_t limit = len - i;
        if (limit > 6) limit = 6;
        for (uint32_t n = 1; n <= limit; ++n) {
            if (is_syllable(text + i, n)) reachable[i + n] = true;
        }
    }
    return reachable[len];
}

uint32_t read_input(const Frame& frame) {
    g_input_len = 0;
    g_tail_len = 0;
    g_mixed_raw_len = 0;
    clear_breaks();

    WorkspaceKey raw = full_key(kParseId, "raw");
    const char* text = nullptr;
    uint32_t len = 0;
    if (span_text(frame.workspace_value(raw.text), &text, &len)) {
        uint32_t split = len;
        if (g_mixed_uppercase) {
            /* Longest trailing uppercase run, but only when the prefix holds a
             * lowercase letter: "ABC" alone is not a mixed segment. */
            while (split > 0 && text[split - 1] >= 'A' &&
                   text[split - 1] <= 'Z')
                --split;
            bool has_lower = false;
            for (uint32_t i = 0; i < split; ++i) {
                if (text[i] >= 'a' && text[i] <= 'z') has_lower = true;
            }
            if (!has_lower || len - split < 1 || split == 0) split = len;
        }
        if (split < len && split > 0 && len - split < sizeof(g_tail) &&
            len < sizeof(g_mixed_raw)) {
            for (uint32_t i = 0; i < split; ++i) append_letter(text[i]);
            g_tail_len = len - split;
            for (uint32_t i = 0; i < g_tail_len; ++i) g_tail[i] = text[split + i];
            for (uint32_t i = 0; i < split; ++i) g_mixed_raw[i] = g_input[i];
            for (uint32_t i = 0; i < g_tail_len; ++i)
                g_mixed_raw[split + i] = g_tail[i];
            g_mixed_raw_len = split + g_tail_len;
        } else {
            for (uint32_t i = 0; i < len; ++i) append_letter(text[i]);
        }
        if (g_input_len > 0) return g_input_len;
    }

    /* No raw buffer (standalone use): reconstruct it from the syllables. */
    WorkspaceKey key = full_key(kParseId, "syllables");
    ArrayView array = ArrayView::of(frame.workspace_value(key.text));
    if (array.valid) {
        for (uint64_t i = 0; i < array.count; ++i) {
            const char* part = nullptr;
            uint32_t part_len = 0;
            if (!span_text(array.at(i), &part, &part_len)) continue;
            for (uint32_t k = 0; k < part_len; ++k) append_letter(part[k]);
        }
    }
    return g_input_len;
}


/* ------------------------------------------------------ corrected reading */

/* Correcting a fragmented literal reading (你好好 for nihhao) changes the number
 * of characters, so it needs a much larger gain; a single lexicon entry that
 * already covers the whole input is protected (WeaveText's typo_margin rule).
 *
 * The expanded dictionary (150k words) makes rare phrases "cover" inputs that
 * used to fall through to the fragment path. Only a word that the compact
 * 16k dictionary would have shipped (weight above ~4889, log2 score 12200)
 * gets the unconditional protection; a rarer whole-input match yields to a
 * corrected spelling when the correction is at least as good after accounting
 * for the letters the correction removes. */
constexpr int32_t kCorrectionMargin = 6000;
constexpr uint32_t kProtectMinEntryScore = 12200;
constexpr uint32_t kSoftMinEntryScore = 10000;
constexpr int32_t kSoftFragmentMargin = 4500;
constexpr int32_t kSoftWeakWordMargin = 800;
constexpr int32_t kRunnerUpPenalty = 2500;

struct Built {
    Candidate list[kMaxCandidates];
    uint32_t count = 0;
    uint32_t best = 0;
};

/* Two full candidate lists live at once (literal and corrected readings).
 * Keeping them out of the call frame matters now that a list is 200 entries:
 * the wasm stack is not sized for two of them plus the output copy. */
Built g_literal;
Built g_fixed;

bool is_raw_or_mixed_source(const char* source) {
    if (!source) return false;
    const uint32_t n = cstr_len(source);
    return (n == 3 && Frame::equal(source, 3, "raw", 3)) ||
           (n == 5 && Frame::equal(source, 5, "mixed", 5));
}

/* Log2 score of the dictionary entry that produced this whole-input
 * candidate, or 0 when it did not come from a single entry. `unabbreviated`
 * reports whether the entry covered every input syllable without prefix
 * stretching ("ni hao" for "nihao" is unabbreviated; "bian hao" for "bihao"
 * or "ke yong" for "keyo" stretched an incomplete prefix). */
uint32_t direct_entry_score(const Candidate& candidate, const char* raw_plain,
                            uint32_t raw_plain_len, bool* unabbreviated) {
    if (unabbreviated) *unabbreviated = false;
    const DirectMatch* found = nullptr;
    if (!g_direct_full_sorted) {
        const uint32_t hash = text_hash(candidate.text, candidate.len);
        uint32_t hole = hash & (kDirectHash - 1);
        for (uint32_t probe = 0; probe < kDirectHash; ++probe) {
            const uint32_t ref = g_direct_hash[hole];
            if (!ref) break;
            const DirectMatch& match = g_direct[ref - 1];
            const Entry& entry = *match.entry;
            if (entry.text_len == candidate.len &&
                Frame::equal(entry.text, entry.text_len, candidate.text,
                             candidate.len)) {
                found = &match;
                break;
            }
            hole = (hole + 1) & (kDirectHash - 1);
        }
    } else {
        for (uint32_t i = 0; i < g_direct_count; ++i) {
            const Entry& entry = *g_direct[i].entry;
            if (entry.text_len == candidate.len &&
                Frame::equal(entry.text, entry.text_len, candidate.text,
                             candidate.len)) {
                found = &g_direct[i];
                break;
            }
        }
    }
    if (!found) return 0;
    const Entry& entry = *found->entry;
    if (!g_direct_full_sorted && g_direct_pool > kMaxDirect) {
        uint32_t ahead = 0;
        for (uint32_t j = 0; j < g_direct_pool; ++j) {
            if (direct_before(g_direct[j], *found) && ++ahead == kMaxDirect)
                return 0;
        }
    }
    if (unabbreviated) {
        if (key_matches_spaceless(entry.key, entry.key_len, raw_plain,
                                  raw_plain_len)) {
            *unabbreviated = true;
        } else if (g_fuzzy) {
            char c_raw[kMaxInputBytes + 8];
            char c_ent[kMaxInputBytes + 16];
            uint32_t c_ent_len = 0;
            uint32_t ks = 0;
            for (uint32_t k = 0; k <= entry.key_len; ++k) {
                if (k != entry.key_len && entry.key[k] != ' ') continue;
                if (k > ks && c_ent_len + 8 < sizeof(c_ent)) {
                    c_ent_len += canonical(entry.key + ks, k - ks,
                                           c_ent + c_ent_len);
                }
                ks = k + 1;
            }
            const uint32_t c_raw_len =
                raw_plain_len < kMaxInputBytes
                    ? canonical(raw_plain, raw_plain_len, c_raw)
                    : 0;
            if (c_raw_len > 0 && c_raw_len == c_ent_len &&
                Frame::equal(c_raw, c_raw_len, c_ent, c_ent_len))
                *unabbreviated = true;
        }
    }
    return entry.score;
}

uint32_t read_corrected(const Frame& frame, char* out, uint32_t cap) {
    WorkspaceKey key = full_key(kParseId, "corrected");
    const char* text = nullptr;
    uint32_t len = 0;
    if (!span_text(frame.workspace_value(key.text), &text, &len)) return 0;
    if (len == 0 || len >= cap) return 0;
    for (uint32_t i = 0; i < len; ++i) out[i] = lower_ascii(text[i]);
    out[len] = '\0';
    return len;
}

/* Top candidate score for the current lattice, without materialising the
 * list. The correction loop only needs best / non-empty to compare readings;
 * building the full list for every correction was wasted work. */
void best_only(Built* out) {
    out->count = g_beam_count[g_input_len] + g_direct_count;
    uint32_t best = 0;
    if (g_beam_count[g_input_len] > 0) {
        int64_t s = static_cast<int64_t>(g_beam[g_input_len][0].score) + kScoreBase;
        best = s < 0 ? 0 : static_cast<uint32_t>(s);
    }
    if (g_direct_count > 0) {
        int64_t s = static_cast<int64_t>(g_direct_best) + kScoreBase;
        uint32_t u = s < 0 ? 0 : static_cast<uint32_t>(s);
        if (u > best) best = u;
    }
    out->best = best;
}

/* Interleaves 1-2 high-confidence fallback candidates from `secondary` behind
 * the top 1-2 items of `primary` (using g_lm_scratch as temporary workspace),
 * so an automatic correction never hides the literal reading ("你好哦" behind
 * "你好", "重钩" behind "中国") and a close literal win still offers the top
 * corrected whole word on the first page ("你好" behind "你很好喔"). */
void merge_fallback_candidates(Built* primary, const Built& secondary,
                               bool primary_is_corrected, bool is_soft_corr,
                               uint32_t max_out) {
    if (primary->count == 0 || secondary.count == 0) return;

    const uint32_t cap = max_out < kMaxCandidates ? max_out : kMaxCandidates;
    /* Preserve any raw/mixed passthrough slot from literal at the very end. */
    const Candidate* tail_raw = nullptr;
    if (primary_is_corrected && secondary.count > 0 &&
        is_raw_or_mixed_source(secondary.list[secondary.count - 1].source)) {
        tail_raw = &secondary.list[secondary.count - 1];
    }
    const uint32_t body_cap = (tail_raw && cap > 1) ? cap - 1 : cap;

    uint32_t out_n = 0;
    auto push_unique = [&](const Candidate& item, uint32_t max_score) {
        if (out_n >= cap) return;
        for (uint32_t j = 0; j < out_n; ++j) {
            if (g_lm_scratch[j].len == item.len &&
                Frame::equal(g_lm_scratch[j].text, g_lm_scratch[j].len,
                             item.text, item.len))
                return;
        }
        g_lm_scratch[out_n] = item;
        if (max_score != 0xFFFFFFFFu && g_lm_scratch[out_n].score > max_score)
            g_lm_scratch[out_n].score = max_score;
        ++out_n;
    };

    /* Soft correction on an already-segmentable literal input (e.g. "anguo" ->
     * "naguo"): surface only the top 1-2 single-word corrected entries, then
     * keep the ENTIRE literal candidate list intact so valid composed words
     * ("按过", "按了") are never deleted by corrected noise. */
    if (primary_is_corrected && is_soft_corr) {
        uint32_t head = 0;
        for (uint32_t i = 0; i < primary->count && head < 2; ++i) {
            if (primary->list[i].words != 1) continue;
            if (head == 1 &&
                primary->list[0].score > primary->list[i].score + 6000)
                break;
            push_unique(primary->list[i], 0xFFFFFFFFu);
            ++head;
        }
        uint32_t anchor =
            out_n > 0 && g_lm_scratch[out_n - 1].score > 2
                ? g_lm_scratch[out_n - 1].score - 1
                : 1;
        for (uint32_t i = 0; i < secondary.count && out_n < body_cap; ++i) {
            const Candidate& c = secondary.list[i];
            if (is_raw_or_mixed_source(c.source)) continue;
            push_unique(c, anchor);
            if (anchor > 2) --anchor;
        }
        if (tail_raw && out_n < cap) push_unique(*tail_raw, 1);
        for (uint32_t i = 0; i < out_n; ++i) primary->list[i] = g_lm_scratch[i];
        primary->count = out_n;
        return;
    }

    uint32_t sec_idx[2] = {};
    uint32_t sec_pick = 0;
    for (uint32_t i = 0; i < secondary.count && sec_pick < 2; ++i) {
        const Candidate& c = secondary.list[i];
        if (is_raw_or_mixed_source(c.source)) continue;
        /* When literal won, only rescue single-word corrected entries so
         * multi-word guesses never clutter a valid sentence. */
        if (!primary_is_corrected && (c.words != 1 || sec_pick >= 1)) continue;
        if (primary_is_corrected && sec_pick >= 1 && c.words > 1) continue;
        sec_idx[sec_pick++] = i;
    }
    if (sec_pick == 0) return;

    uint32_t head = primary->count >= 2 ? 2 : primary->count;
    if (primary_is_corrected && head == 2 &&
        primary->list[0].score > primary->list[1].score + 6000) {
        head = 1;
    }

    for (uint32_t i = 0; i < head; ++i)
        push_unique(primary->list[i], 0xFFFFFFFFu);

    uint32_t anchor =
        out_n > 0 && g_lm_scratch[out_n - 1].score > 2
            ? g_lm_scratch[out_n - 1].score - 1
            : 1;
    for (uint32_t i = 0; i < sec_pick; ++i) {
        push_unique(secondary.list[sec_idx[i]], anchor);
        if (anchor > 2) --anchor;
    }

    for (uint32_t i = head; i < primary->count && out_n < body_cap; ++i)
        push_unique(primary->list[i], 0xFFFFFFFFu);
    /* If hard correction won, still preserve remaining literal candidates
     * behind the corrected list so the user can always reach them. */
    if (primary_is_corrected) {
        uint32_t tail_anchor =
            out_n > 0 && g_lm_scratch[out_n - 1].score > 2
                ? g_lm_scratch[out_n - 1].score - 1
                : 1;
        for (uint32_t i = 0; i < secondary.count && out_n < body_cap; ++i) {
            const Candidate& c = secondary.list[i];
            if (is_raw_or_mixed_source(c.source)) continue;
            push_unique(c, tail_anchor);
            if (tail_anchor > 2) --tail_anchor;
        }
    }
    if (tail_raw && out_n < cap)
        push_unique(*tail_raw, 1);

    for (uint32_t i = 0; i < out_n; ++i) primary->list[i] = g_lm_scratch[i];
    primary->count = out_n;
}

bool g_pcache_reset = true;

/* Appends shorter-prefix whole-word and first-syllable single-character
 * candidates (`consumed < raw_len`) after full-length candidates so any
 * unseen word/phrase can be composed via partial selection without backspacing. */
void append_prefix_candidates(Built* primary, const Frame& frame,
                              const char* raw, uint32_t raw_len,
                              uint32_t max_out) {
    const uint32_t cap = max_out < kMaxCandidates ? max_out : kMaxCandidates;
    if (raw_len == 0 || primary->count >= cap) return;

    WorkspaceKey skey = full_key(kParseId, "syllables");
    ArrayView sarr = ArrayView::of(frame.workspace_value(skey.text));
    if (!sarr.valid || sarr.count < 2) return;

    constexpr uint32_t kMaxSyls = 16;
    const char* syl_ptr[kMaxSyls];
    uint32_t syl_len[kMaxSyls];
    uint32_t end_byte[kMaxSyls];
    uint32_t k = 0;
    uint32_t raw_pos = 0;
    auto cur = sarr.cursor();
    for (uint64_t i = 0; i < sarr.count && k < kMaxSyls; ++i) {
        const char* st = nullptr;
        uint32_t sl = 0;
        Span ss;
        if (!cur.next(&ss) || !span_text(ss, &st, &sl) || sl == 0) return;
        while (raw_pos < raw_len && raw[raw_pos] == '\'') ++raw_pos;
        if (raw_pos + sl > raw_len) return;
        syl_ptr[k] = st;
        syl_len[k] = sl;
        raw_pos += sl;
        end_byte[k] = raw_pos;
        ++k;
    }
    if (k < 2) return;

    /* Temporarily hold any trailing raw/mixed candidate so it stays at the end. */
    bool has_tail_raw = false;
    Candidate tail_raw{};
    if (primary->count > 0 &&
        is_raw_or_mixed_source(primary->list[primary->count - 1].source)) {
        tail_raw = primary->list[--primary->count];
        has_tail_raw = true;
    }
    const uint32_t body_cap = (has_tail_raw && cap > 1) ? cap - 1 : cap;

    uint32_t min_full = 500000;
    for (uint32_t i = 0; i < primary->count; ++i) {
        if (primary->list[i].score > 0 && primary->list[i].score < min_full)
            min_full = primary->list[i].score;
    }
    uint32_t next_score = min_full > 10 ? min_full - 10 : 1;

    struct PrefixHit {
        char text[kPathBytes];
        uint32_t len;
        uint32_t score;
    };
    static PrefixHit hits[64];

    static constexpr uint32_t kPrefixCacheSize = 24;
    struct PrefixCacheEntry {
        char key[kMaxInputBytes + kMaxSyls];
        uint32_t key_len = 0;
        uint8_t hit_count = 0;
        bool capped = false;
        PrefixHit hits[64];
    };
    static PrefixCacheEntry g_pcache[kPrefixCacheSize];
    static uint32_t g_pcache_next = 0;
    static uint32_t g_pcache_packs_hash = 0;
    static bool g_pcache_ext_enabled = true;
    static bool g_pcache_valid = false;
    const uint32_t cur_packs_hash = compute_active_packs_hash();
    if (g_pcache_reset || !g_pcache_valid || cur_packs_hash != g_pcache_packs_hash ||
        g_external_dicts_enabled != g_pcache_ext_enabled) {
        for (uint32_t i = 0; i < kPrefixCacheSize; ++i) g_pcache[i].key_len = 0;
        g_pcache_next = 0;
        g_pcache_packs_hash = cur_packs_hash;
        g_pcache_ext_enabled = g_external_dicts_enabled;
        g_pcache_valid = true;
        g_pcache_reset = false;
    }

    for (uint32_t m = k - 1; m >= 1 && primary->count < body_cap; --m) {
        const uint32_t prefix_bytes = end_byte[m - 1];
        if (prefix_bytes == 0 || prefix_bytes >= raw_len) continue;

        char key[kMaxInputBytes + kMaxSyls];
        uint32_t key_len = 0;
        bool ok_key = true;
        for (uint32_t s = 0; s < m; ++s) {
            if (s > 0) {
                if (key_len + 1 >= sizeof(key)) { ok_key = false; break; }
                key[key_len++] = ' ';
            }
            if (key_len + syl_len[s] >= sizeof(key)) { ok_key = false; break; }
            for (uint32_t c = 0; c < syl_len[s]; ++c)
                key[key_len++] = lower_ascii(syl_ptr[s][c]);
        }
        if (!ok_key || key_len == 0) continue;

        const uint32_t per_len_cap = m == 1 ? 64u : 8u;
        const uint32_t raw_cap = m == 1 ? 64u : 16u;
        uint32_t hit_n = 0;

        /* Check prefix lookup cache (stores raw top hits before dedup against
         * primary->list). Falls back to live lookup only if a capped entry
         * lost too many items to primary->list dedup. */
        const PrefixCacheEntry* cached = nullptr;
        for (uint32_t ci = 0; ci < kPrefixCacheSize; ++ci) {
            if (g_pcache[ci].key_len == key_len &&
                Frame::equal(g_pcache[ci].key, key_len, key, key_len)) {
                cached = &g_pcache[ci];
                break;
            }
        }
        bool used_cache = false;
        if (cached) {
            for (uint32_t ci = 0; ci < cached->hit_count && hit_n < per_len_cap;
                 ++ci) {
                const PrefixHit& ch = cached->hits[ci];
                bool dup = false;
                for (uint32_t j = 0; j < primary->count; ++j) {
                    if (primary->list[j].len == ch.len &&
                        Frame::equal(primary->list[j].text, ch.len, ch.text,
                                     ch.len)) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) hits[hit_n++] = ch;
            }
            if (!cached->capped || hit_n >= per_len_cap) {
                used_cache = true;
            } else {
                hit_n = 0;
            }
        }

        if (!used_cache) {
            /* Populate raw top-raw_cap hits into cache slot, then filter into
             * hits[] against primary->list. */
            PrefixCacheEntry& slot = g_pcache[g_pcache_next];
            g_pcache_next = (g_pcache_next + 1u) % kPrefixCacheSize;
            __builtin_memcpy(slot.key, key, key_len);
            slot.key_len = key_len;
            uint32_t raw_n = 0;
            bool saw_overflow = false;

            auto consider_raw = [&](const char* t, uint32_t tl, uint32_t sc) {
                if (tl == 0 || tl >= kPathBytes) return;
                for (uint32_t j = 0; j < raw_n; ++j) {
                    if (slot.hits[j].len == tl &&
                        Frame::equal(slot.hits[j].text, tl, t, tl)) {
                        if (sc > slot.hits[j].score) slot.hits[j].score = sc;
                        return;
                    }
                }
                if (raw_n < raw_cap) {
                    uint32_t at = raw_n++;
                    __builtin_memcpy(slot.hits[at].text, t, tl);
                    slot.hits[at].len = tl;
                    slot.hits[at].score = sc;
                    while (at > 0 && slot.hits[at].score > slot.hits[at - 1].score) {
                        PrefixHit tmp = slot.hits[at];
                        slot.hits[at] = slot.hits[at - 1];
                        slot.hits[at - 1] = tmp;
                        --at;
                    }
                } else {
                    saw_overflow = true;
                    if (sc > slot.hits[raw_n - 1].score) {
                        uint32_t at = raw_n - 1;
                        __builtin_memcpy(slot.hits[at].text, t, tl);
                        slot.hits[at].len = tl;
                        slot.hits[at].score = sc;
                        while (at > 0 &&
                               slot.hits[at].score > slot.hits[at - 1].score) {
                            PrefixHit tmp = slot.hits[at];
                            slot.hits[at] = slot.hits[at - 1];
                            slot.hits[at - 1] = tmp;
                            --at;
                        }
                    }
                }
            };

            /* 1. In-memory base dictionary via (syl0) / (syl0, syl1) sub-index. */
            if (g_subindex_ready) {
                const uint16_t syl0 = find_syllable_id(key, syl_len[0]);
                if (syl0 != UINT16_MAX) {
                    if (m == 1) {
                        const uint32_t s_end = g_syl1_begin[syl0 + 1];
                        for (uint32_t idx = g_syl1_begin[syl0]; idx < s_end; ++idx) {
                            const Entry& e = g_entries[g_syl1_idx[idx]];
                            if (raw_n >= raw_cap &&
                                e.score <= slot.hits[raw_n - 1].score) {
                                saw_overflow = true;
                                break;
                            }
                            if (is_delta_suppressed(e.key, e.key_len, e.text,
                                                    e.text_len))
                                continue;
                            consider_raw(e.text, e.text_len, e.score);
                        }
                    } else {
                        const uint16_t syl1 =
                            find_syllable_id(key + syl_len[0] + 1, syl_len[1]);
                        const Pair2Slot* sl =
                            syl1 != UINT16_MAX ? find_pair2(syl0, syl1) : nullptr;
                        if (sl) {
                            const uint32_t rb = m == 2 ? sl->begin : sl->mid2;
                            const uint32_t re = m == 2 ? sl->mid2 : sl->end;
                            for (uint32_t idx = rb; idx < re; ++idx) {
                                const Entry& e = g_entries[idx];
                                if (m == 2 && g_pair2_score_desc &&
                                    raw_n >= raw_cap &&
                                    e.score <= slot.hits[raw_n - 1].score) {
                                    saw_overflow = true;
                                    break;
                                }
                                if (m > 2 &&
                                    (e.syllables != m ||
                                     e.key_len != key_len ||
                                     !Frame::equal(e.key, key_len, key,
                                                   key_len)))
                                    continue;
                                if (is_delta_suppressed(e.key, e.key_len, e.text,
                                                        e.text_len))
                                    continue;
                                consider_raw(e.text, e.text_len, e.score);
                            }
                        }
                    }
                }
            } else {
                const uint8_t bucket = bucket_of(key[0]);
                for (uint32_t i = g_bucket_begin[bucket];
                     i < g_bucket_begin[bucket + 1]; ++i) {
                    const Entry& e = g_entries[i];
                    if (e.syllables != m || e.key_len != key_len) continue;
                    if (!Frame::equal(e.key, key_len, key, key_len)) continue;
                    if (is_delta_suppressed(e.key, e.key_len, e.text,
                                            e.text_len))
                        continue;
                    consider_raw(e.text, e.text_len, e.score);
                }
            }

            /* 2. Paged main PDICT. */
            if (g_main_pdict.valid()) {
                g_main_pdict.lookup_exact(
                    g_page_cache, key, key_len,
                    [&](const char* ek, uint32_t ek_len, const char* et,
                        uint32_t et_len, int32_t freq) {
                        if (freq <= 0) return;
                        if (is_delta_suppressed(ek, ek_len, et, et_len)) return;
                        consider_raw(et, et_len,
                                     log2_score(static_cast<uint32_t>(freq)));
                    });
            }

            /* 3. Active external/pack/delta PDICT overlays. */
            if (g_external_dicts_enabled && g_ext_dict_count > 0) {
                for (uint32_t d = 0; d < g_ext_dict_count; ++d) {
                    const ExtDictSlot& eslot = g_ext_dicts[d];
                    if (!is_ext_active(eslot)) continue;
                    eslot.dict.lookup_exact(
                        g_page_cache, key, key_len,
                        [&](const char* ek, uint32_t ek_len, const char* et,
                            uint32_t et_len, int32_t freq) {
                            if (freq <= 0) return;
                            if (!eslot.dict.is_delta() &&
                                is_delta_suppressed(ek, ek_len, et, et_len))
                                return;
                            consider_raw(et, et_len,
                                         log2_score(static_cast<uint32_t>(freq)));
                        });
                }
            }

            slot.hit_count = static_cast<uint8_t>(raw_n);
            slot.capped = saw_overflow;

            for (uint32_t ci = 0; ci < raw_n && hit_n < per_len_cap; ++ci) {
                const PrefixHit& ch = slot.hits[ci];
                bool dup = false;
                for (uint32_t j = 0; j < primary->count; ++j) {
                    if (primary->list[j].len == ch.len &&
                        Frame::equal(primary->list[j].text, ch.len, ch.text,
                                     ch.len)) {
                        dup = true;
                        break;
                    }
                }
                if (!dup) hits[hit_n++] = ch;
            }
        }

        for (uint32_t i = 0; i < hit_n && primary->count < body_cap; ++i) {
            Candidate& cand = primary->list[primary->count++];
            for (uint32_t c = 0; c < hits[i].len; ++c)
                cand.text[c] = hits[i].text[c];
            cand.len = hits[i].len;
            cand.score = next_score;
            cand.source = "prefix";
            cand.words = 1;
            cand.consumed = static_cast<uint16_t>(prefix_bytes);
            if (next_score > 2) --next_score;
        }
    }

    if (has_tail_raw && primary->count < cap) {
        primary->list[primary->count++] = tail_raw;
    }
}

/* Collects candidates from the current g_input beam. */
void build_candidates(Built* out, bool allow_raw) {
    out->count = 0;
    out->best = 0;
    reset_dedup();
    const bool pure = all_syllables(g_input, g_input_len);
    const bool offer_raw = allow_raw && g_english_passthrough &&
                           (!pure || g_beam_count[g_input_len] == 0);
    const uint32_t wanted =
        g_context_candidates ? g_context_candidates : g_max_candidates;
    uint32_t limit = wanted < kMaxCandidates ? wanted : kMaxCandidates;
    if (offer_raw && limit > 1) --limit;
    for (uint32_t i = 0; i < g_beam_count[g_input_len] && out->count < limit;
         ++i) {
        const Path& path = g_beam[g_input_len][i];
        const uint32_t slot =
            dedup_slot(out->list, out->count, path.text, path.len);
        if (slot == kNoSlot) continue;
        int64_t score = static_cast<int64_t>(path.score) + kScoreBase;
        if (score < 0) score = 0;
        const uint32_t at = out->count;
        Candidate& candidate = out->list[at];
        for (uint32_t k = 0; k < path.len; ++k) candidate.text[k] = path.text[k];
        candidate.len = path.len;
        candidate.score = static_cast<uint32_t>(score);
        candidate.source = path.words > 1 ? "compose" : "dict";
        candidate.words = path.words;
        candidate.consumed = 0;
        out->count = at + 1;
        g_dedup[slot] = at + 1;
        g_dedup_gen[slot] = g_dedup_cur;
        if (candidate.score > out->best) out->best = candidate.score;
    }
    /* The beam only keeps its best kBeam paths. Everything the beam dropped
     * but the dictionary can actually spell for this whole input follows it,
     * already in score order, so "全部" is not an arbitrary sixteen. */
    for (uint32_t i = 0; i < g_direct_count && out->count < limit; ++i) {
        const Entry& entry = *g_direct_results[i].entry;
        if (entry.text_len >= kPathBytes) continue;
        const uint32_t slot =
            dedup_slot(out->list, out->count, entry.text, entry.text_len);
        if (slot == kNoSlot) continue;
        int64_t score = static_cast<int64_t>(g_direct_results[i].score) + kScoreBase;
        if (score < 0) score = 0;
        const uint32_t at = out->count;
        Candidate& candidate = out->list[at];
        for (uint32_t k = 0; k < entry.text_len; ++k)
            candidate.text[k] = entry.text[k];
        candidate.len = entry.text_len;
        candidate.score = static_cast<uint32_t>(score);
        candidate.source = "dict";
        candidate.words = 1;
        candidate.consumed = 0;
        out->count = at + 1;
        g_dedup[slot] = at + 1;
        g_dedup_gen[slot] = g_dedup_cur;
    }
    for (uint32_t i = 1; i < out->count; ++i) {
        if (out->list[i].words > 1) {
            out->list[i].source = "sentence";
            break;
        }
    }
    if (g_tail_len > 0) {
        for (uint32_t i = 0; i < out->count; ++i) {
            if (out->list[i].len + g_tail_len >= kPathBytes) continue;
            for (uint32_t k = 0; k < g_tail_len; ++k)
                out->list[i].text[out->list[i].len + k] = g_tail[k];
            out->list[i].len += g_tail_len;
        }
        if (out->count >= limit && out->count > 0) --out->count;
        {
            Candidate& mixed = out->list[out->count++];
            for (uint32_t k = 0; k < g_mixed_raw_len; ++k)
                mixed.text[k] = g_mixed_raw[k];
            mixed.len = g_mixed_raw_len;
            mixed.score = 1;
            mixed.source = "mixed";
            mixed.words = 1;
            mixed.consumed = 0;
        }
    }
    if (offer_raw && g_tail_len == 0 && out->count < limit) {
        Candidate& raw = out->list[out->count++];
        for (uint32_t k = 0; k < g_input_len; ++k) raw.text[k] = g_input[k];
        raw.len = g_input_len;
        raw.score = 1;
        raw.source = "raw";
        raw.words = 1;
        raw.consumed = 0;
    }
}

}  // namespace

extern "C" {

PIME_EXPORT pime_status pime_init(const uint8_t* config, uint32_t len) {
    g_dict_loaded = false;
    g_dict_len = 0;
    g_main_pdict.close();
    g_main_pdict_loaded = false;
    for (uint32_t i = 0; i < g_ext_dict_count; ++i) g_ext_dicts[i].dict.close();
    g_ext_dict_count = 0;
    g_ext_dicts_loaded = false;
    g_has_delta_dict = false;
    g_subindex_ready = false;
    g_pair2_ready = false;
    g_pair2_score_desc = false;
    for (uint32_t i = 0; i < kMaxSyllableTypes; ++i)
        g_syl_has_pdict_child[i] = 0;
    for (uint32_t i = 0; i < kMaxInputBytes; ++i) g_pos_match_epoch[i] = 0;
    invalidate_edge_cache();
    g_pcache_reset = true;
    g_external_dicts_enabled = true;
    g_active_pack_count = 0;
    g_word_lm.close();
    g_word_lm_loaded = false;
    g_word_lm_weight = 800;
    g_context_word_len = 0;
    g_page_cache.clear();
    g_exact_direct_count = 0;
    g_exact_text_count = 0;
    g_entry_count = 0;
    g_syllable_type_count = 0;
    for (uint32_t i = 0; i < kSyllableHashSlots; ++i)
        g_syllable_hash_table[i] = 0;
    g_input_len = 0;
    g_tail_len = 0;
    g_mixed_raw_len = 0;
    g_mixed_uppercase = true;
    g_fuzzy = true;
    g_english_passthrough = true;
    g_max_candidates = 4096;
    g_collocation_weight = 500;
    g_collocation_count = 0;
    g_collocations_loaded = false;
    for (uint32_t i = 0; i < kCollocationSlots; ++i) {
        g_collocations[i].key = 0;
        g_collocations[i].score = 0;
    }
    g_context_lm_weight = 1000;
    g_lm_loaded = false;
    g_context_len = 0;
    g_context_prev = 0;
    g_context_last = 0;
    for (uint32_t i = 0; i < kLmSlots; ++i) {
        g_lm_bigram[i].key = 0;
        g_lm_bigram[i].score = 0;
        g_lm_trigram[i].key = 0;
        g_lm_trigram[i].score = 0;
    }
    if (!config || !len) return PIME_OK;
    MapView root = MapView::of(Span{config, config + len});
    MapView settings = MapView::of(root.get("settings"));
    if (settings.valid) {
        uint64_t value = 0;
        if (settings.uint("max_candidates", &value) && value >= 1 &&
            value <= kMaxCandidates)
            g_max_candidates = static_cast<uint32_t>(value);
        if (settings.uint("collocation_weight", &value) && value <= 2000)
            g_collocation_weight = static_cast<uint32_t>(value);
        if (settings.uint("context_lm_weight", &value) && value <= 3000)
            g_context_lm_weight = static_cast<uint32_t>(value);
        if (settings.uint("word_lm_weight", &value) && value <= 3000)
            g_word_lm_weight = static_cast<uint32_t>(value);
        bool fuzzy = true;
        if (settings.boolean("fuzzy", &fuzzy)) g_fuzzy = fuzzy;
        bool ext = true;
        if (settings.boolean("external_dicts", &ext))
            g_external_dicts_enabled = ext;
        bool passthrough = true;
        if (settings.boolean("english_passthrough", &passthrough))
            g_english_passthrough = passthrough;
        bool mixed = true;
        if (settings.boolean("mixed_uppercase", &mixed))
            g_mixed_uppercase = mixed;
    }
    return PIME_OK;
}


PIME_EXPORT pime_status pime_process(const uint8_t* in, uint32_t in_len,
                                     uint8_t* out, uint32_t cap,
                                     uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;


    g_context_candidates = 0;
    uint64_t context_candidates = 0;
    if (frame.context.uint("max_candidates", &context_candidates) &&
        context_candidates >= 1)
        g_context_candidates =
            context_candidates > kMaxCandidates
                ? kMaxCandidates
                : static_cast<uint32_t>(context_candidates);

    /* Left context for the n-gram LM: last one/two Han characters before the
     * caret. The host freezes this at composition start, so it is stable for
     * the whole keystroke sequence. */
    g_context_len = 0;
    g_context_prev = 0;
    g_context_last = 0;
    g_context_word_len = 0;
    {
        const char* ctx = nullptr;
        uint32_t clen = 0;
        if (frame.context.text("surrounding_before", &ctx, &clen) && clen > 0) {
            const uint32_t off1 = utf8_suffix_offset(ctx, clen, 1);
            uint32_t used = 0;
            const uint32_t c1 = utf8_decode(ctx + off1, clen - off1, &used);
            if (used > 0 && is_han(c1)) {
                g_context_last = c1;
                g_context_len = 1;
                const uint32_t off2 = utf8_suffix_offset(ctx, clen, 2);
                if (off2 < off1) {
                    uint32_t used0 = 0;
                    const uint32_t c0 =
                        utf8_decode(ctx + off2, off1 - off2, &used0);
                    if (used0 > 0 && is_han(c0)) {
                        g_context_prev = c0;
                        g_context_len = 2;
                        const uint32_t wlen = clen - off2;
                        if (wlen > 0 && wlen < sizeof(g_context_word)) {
                            for (uint32_t i = 0; i < wlen; ++i)
                                g_context_word[i] = ctx[off2 + i];
                            g_context_word_len = wlen;
                        }
                    }
                }
            }
        }
    }

    /* Read enabled professional dictionary packs from pime-dict-packs. */
    g_active_pack_count = 0;
    {
        const WorkspaceKey k = full_key("pime-dict-packs", "active");
        ArrayView active = ArrayView::of(frame.workspace_value(k.text, k.len));
        if (active.valid) {
            auto cur = active.cursor();
            Span item;
            while (g_active_pack_count < kMaxActivePacks && cur.next(&item)) {
                if (!item.valid() || item.major() != 3) continue;
                const uint8_t* p = item.p;
                uint8_t major = 0;
                uint64_t n = 0;
                if (read_head(&p, item.e, &major, &n) && n > 0 &&
                    n < sizeof(g_active_packs[0]) &&
                    n <= static_cast<uint64_t>(item.e - p)) {
                    const uint32_t plen = static_cast<uint32_t>(n);
                    __builtin_memcpy(g_active_packs[g_active_pack_count], p, plen);
                    g_active_packs[g_active_pack_count][plen] = '\0';
                    g_active_pack_lens[g_active_pack_count] = plen;
                    ++g_active_pack_count;
                }
            }
        }
    }

    if (!load_dict()) return PIME_NOT_FOUND;
    if (!load_collocations()) return PIME_NOT_FOUND;
    if (g_context_len > 0 && !load_lm()) return PIME_NOT_FOUND;

    Built& literal = g_literal;
    literal.count = 0;
    literal.best = 0;
    if (read_input(frame) > 0) {
        compose();
        build_candidates(&literal, true);
    }

    /* Snapshot the typed letters; the correction lattices overwrite g_input. */
    char raw[kMaxInputBytes];
    const uint32_t raw_len = g_input_len;
    const uint32_t literal_tail_len = g_tail_len;
    for (uint32_t i = 0; i < raw_len; ++i) raw[i] = g_input[i];
    const bool literal_pure_syllables =
        !g_has_breaks && raw_len > 0 && all_syllables(raw, raw_len);

    const uint32_t literal_len = raw_len;
    bool literal_unabbreviated = false;
    const uint32_t literal_word_score =
        literal.count > 0 && literal.list[0].words == 1
            ? direct_entry_score(literal.list[0], raw, raw_len,
                                 &literal_unabbreviated)
            : 0;

    /* A strong single entry covers the whole input: intentional abbreviations
     * ("xxie" -> 谢谢) and exact full-syllable words ("nihao" -> 你好) are
     * protected. When the raw input is already pure complete syllables
     * ("bihao", "keyo"), a phrase that only matched by stretching a syllable
     * prefix ("bian hao" -> 编号, "ke yong" -> 可用) does not get unconditional
     * veto power and competes on score instead. */
    const bool literal_whole_word =
        literal.count > 0 && literal.list[0].words == 1;
    const bool strong_unabbreviated_word =
        literal_whole_word && literal_word_score >= kProtectMinEntryScore &&
        literal_unabbreviated;
    const bool strong_abbrev_word =
        literal_whole_word && literal_word_score >= kProtectMinEntryScore &&
        !literal_pure_syllables && !literal_unabbreviated;
    const bool strong_literal_word = strong_unabbreviated_word;
    const bool weak_literal_word = literal_whole_word && !strong_literal_word;

    char corrections[kMaxCorrections][kMaxInputBytes];
    uint32_t correction_count = 0;
    uint64_t primary_corr_count = 0;
    {
        WorkspaceKey pkey = full_key(kParseId, "primary_corrections");
        span_uint(frame.workspace_value(pkey.text), &primary_corr_count);

        WorkspaceKey ckey = full_key(kParseId, "corrections");
        ArrayView array = ArrayView::of(frame.workspace_value(ckey.text, ckey.len));
        if (array.valid) {
            auto cur = array.cursor();
            Span item;
            while (correction_count < kMaxCorrections && cur.next(&item)) {
                const char* part = nullptr;
                uint32_t part_len = 0;
                if (!span_text(item, &part, &part_len)) continue;
                if (part_len == 0 || part_len >= kMaxInputBytes) continue;
                for (uint32_t k = 0; k < part_len; ++k)
                    corrections[correction_count][k] = lower_ascii(part[k]);
                corrections[correction_count][part_len] = '\0';
                ++correction_count;
            }
        }
        if (correction_count == 0) {
            char one[kMaxInputBytes];
            const uint32_t one_len = read_corrected(frame, one, sizeof(one));
            if (one_len > 0) {
                for (uint32_t k = 0; k < one_len; ++k) corrections[0][k] = one[k];
                corrections[0][one_len] = '\0';
                correction_count = 1;
            }
        }
        if (primary_corr_count == 0 || primary_corr_count > correction_count)
            primary_corr_count = correction_count;
    }

    Built& fixed = g_fixed;
    fixed.count = 0;
    fixed.best = 0;
    char best_corr[kMaxInputBytes];
    uint32_t best_corr_len = 0;
    int64_t best_corr_score = 0;
    bool have_corr = false;
    bool is_soft_corr = false;
    bool last_corr_was_best = false;
    int64_t best_soft_norm_score = 0;

    for (uint32_t ci = 0; !strong_literal_word && ci < correction_count; ++ci) {
        uint32_t cand_len = 0;
        while (corrections[ci][cand_len]) ++cand_len;
        if (cand_len == 0) continue;
        /* Protect strong intentional abbreviations ("xxie" -> 谢谢) from
         * length-shrinking deletions ("xie"), while allowing same-length
         * whole-word swaps ("shemne" -> "shenme", "niaho" -> "nihao"). */
        if (strong_abbrev_word && cand_len < literal_len) continue;
        if (cand_len == raw_len &&
            Frame::equal(corrections[ci], cand_len, raw, raw_len))
            continue;
        g_input_len = 0;
        g_tail_len = 0;
        g_mixed_raw_len = 0;
        clear_breaks();
        for (uint32_t i = 0; i < cand_len; ++i) append_letter(corrections[ci][i]);
        if (g_input_len == 0) continue;
        last_corr_was_best = false;
        compose(false, true);
        best_only(&fixed);
        if (fixed.count == 0) continue;
        int64_t score = fixed.best;
        if (weak_literal_word && literal_len > cand_len)
            score += static_cast<int64_t>(kWordBonus) *
                     static_cast<int64_t>(literal_len - cand_len);
        /* Prevent an untyped inserted letter ("zhoudao" vs "zhidao") from
         * winning the tournament solely via an extra letter's cohesion bonus. */
        if (literal_len >= 3 && cand_len > literal_len)
            score -= static_cast<int64_t>(kWordBonus) *
                     static_cast<int64_t>(cand_len - literal_len);
        if (ci >= primary_corr_count) score -= kRunnerUpPenalty;
        if (!have_corr || score > best_corr_score) {
            have_corr = true;
            last_corr_was_best = true;
            best_corr_score = score;
            best_corr_len = cand_len;
            for (uint32_t k = 0; k < cand_len; ++k) best_corr[k] = corrections[ci][k];
        }
    }

    /* Soft corrections for already-segmentable inputs ("zhonggou" -> "zhongguo",
     * "pengyuo" -> "pengyou", "biejing" -> "beijing", "nihaoo" -> "nihao",
     * "shuruga" -> "shurufa"): O(1) whole-word hash probes select at most one
     * common whole-word candidate to materialize. */
    if (!strong_literal_word && !have_corr && literal_tail_len == 0) {
        WorkspaceKey skey = full_key(kParseId, "soft_corrections");
        ArrayView sarr = ArrayView::of(frame.workspace_value(skey.text));
        if (sarr.valid && sarr.count > 0) {
            auto cur = sarr.cursor();
            for (uint64_t i = 0; i < sarr.count; ++i) {
                MapView item = cur.map();
                if (!item.valid) continue;
                const char* sc_text = nullptr;
                uint32_t sc_len = 0;
                uint64_t sc_cost = 3000;
                if (!item.text("text", &sc_text, &sc_len) || sc_len == 0 ||
                    sc_len >= kMaxInputBytes)
                    continue;
                item.uint("cost", &sc_cost);
                if (sc_len == raw_len &&
                    Frame::equal(sc_text, sc_len, raw, raw_len))
                    continue;
                const Entry* ew = lookup_exact_word(sc_text, sc_len);
                if (!ew || ew->score < kSoftMinEntryScore) continue;
                const int64_t norm =
                    static_cast<int64_t>(kScoreBase) +
                    static_cast<int64_t>(ew->score) - kContextLog +
                    static_cast<int64_t>(kWordBonus) *
                        static_cast<int64_t>(literal_len > 0 ? literal_len - 1
                                                             : 0) -
                    static_cast<int64_t>(sc_cost);
                if (!have_corr || norm > best_soft_norm_score) {
                    have_corr = true;
                    is_soft_corr = true;
                    best_soft_norm_score = norm;
                    best_corr_len = sc_len;
                    for (uint32_t k = 0; k < sc_len; ++k)
                        best_corr[k] = lower_ascii(sc_text[k]);
                }
            }
        }
    }

    uint32_t corrected_len = 0;
    if (have_corr) {
        corrected_len = best_corr_len;
        if (!is_soft_corr && last_corr_was_best) {
            /* The winning correction is already the active lattice in g_beam
             * and g_direct; just rank direct matches without re-running it. */
            finish_direct(true);
        } else {
            g_input_len = 0;
            g_tail_len = 0;
            g_mixed_raw_len = 0;
            clear_breaks();
            for (uint32_t i = 0; i < corrected_len; ++i)
                append_letter(best_corr[i]);
            compose(true, true);
        }
        build_candidates(&fixed, false);
        for (uint32_t i = 0; i < fixed.count; ++i)
            fixed.list[i].source = "corrected";
    }

    bool use_corrected = false;
    if (fixed.count > 0 && !strong_literal_word) {
        if (is_soft_corr) {
            const int64_t margin =
                weak_literal_word ? kSoftWeakWordMargin : kSoftFragmentMargin;
            use_corrected =
                literal.count == 0 ||
                best_soft_norm_score >
                    static_cast<int64_t>(literal.best) + margin;
        } else {
            int64_t fixed_best = fixed.best;
            if (weak_literal_word && corrected_len > 0 &&
                literal_len > corrected_len) {
                fixed_best += static_cast<int64_t>(kWordBonus) *
                              static_cast<int64_t>(literal_len - corrected_len);
            } else if (!literal_whole_word && corrected_len > 0 &&
                       literal_len == corrected_len + 1) {
                /* Single stray key deleted ("nnihao" -> "nihao"): restore half
                 * the lost letter cohesion when the correction is a common
                 * single dictionary word; multi-letter deletions ("nihhaoo")
                 * keep the stricter unadjusted margin. */
                const Entry* ew = lookup_exact_word(best_corr, corrected_len);
                if (ew && ew->score >= kProtectMinEntryScore)
                    fixed_best += kWordBonus / 2;
            }
            use_corrected =
                literal.count == 0 ||
                fixed_best > static_cast<int64_t>(literal.best) +
                                 (weak_literal_word ? 0 : kCorrectionMargin);
        }
    }

    apply_context_lm(literal.list, literal.count);
    if (fixed.count > 0) apply_context_lm(fixed.list, fixed.count);

    const uint32_t wanted =
        g_context_candidates ? g_context_candidates : g_max_candidates;
    Built& primary = use_corrected ? fixed : literal;
    const Built& secondary = use_corrected ? literal : fixed;
    if (fixed.count > 0 && literal.count > 0)
        merge_fallback_candidates(&primary, secondary, use_corrected,
                                  is_soft_corr, wanted);
    if (literal_tail_len == 0)
        append_prefix_candidates(&primary, frame, raw, raw_len, wanted);

    Writer w(out, cap);
    w.map(4);
    w.key("state");
    w.map(0);
    w.key("workspace");
    w.map(use_corrected && corrected_len > 0 ? 2 : 1);
    w.key("candidates");
    w.array(primary.count);
    for (uint32_t i = 0; i < primary.count; ++i) {
        w.map(primary.list[i].consumed > 0 ? 5 : 4);
        w.key("text");
        w.text(primary.list[i].text, primary.list[i].len);
        w.key("score");
        w.u64(primary.list[i].score);
        w.key("source");
        w.text(primary.list[i].source);
        w.key("words");
        w.u64(primary.list[i].words);
        if (primary.list[i].consumed > 0) {
            w.key("consumed");
            w.u64(primary.list[i].consumed);
        }
    }
    if (use_corrected && corrected_len > 0) {
        w.key("corrected_raw");
        w.text(best_corr, corrected_len);
    }
    w.key("handled");
    w.boolean(primary.count > 0);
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
    g_main_pdict.close();
    g_main_pdict_loaded = false;
    for (uint32_t i = 0; i < g_ext_dict_count; ++i) g_ext_dicts[i].dict.close();
    g_ext_dict_count = 0;
    g_ext_dicts_loaded = false;
    g_has_delta_dict = false;
    g_subindex_ready = false;
    g_pair2_ready = false;
    g_pair2_score_desc = false;
    for (uint32_t i = 0; i < kMaxSyllableTypes; ++i)
        g_syl_has_pdict_child[i] = 0;
    for (uint32_t i = 0; i < kMaxInputBytes; ++i) g_pos_match_epoch[i] = 0;
    invalidate_edge_cache();
    g_pcache_reset = true;
    g_word_lm.close();
    g_word_lm_loaded = false;
    g_page_cache.clear();
    g_exact_direct_count = 0;
    g_exact_text_count = 0;
    g_entry_count = 0;
    g_input_len = 0;
    g_collocation_count = 0;
    g_collocations_loaded = false;
}

PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"
