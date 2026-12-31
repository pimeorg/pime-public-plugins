/*
 * pime-shuangpin-standard: two-key syllable composition for the four common
 * schemes (Xiaohe, Ziranma, Microsoft, Sogou).
 *
 * State: { half: text } — the pending first key.
 * Workspace out:
 *   active       (bool) always true so downstream parse/rank distinguish Shuangpin
 *   consumed     (bool) when this keystroke was consumed by Shuangpin
 *   syllable     (text) completed or flushed syllable
 *   half         (text) pending odd-keystroke key (when half != 0)
 *   half_pinyin  (text) expanded pinyin initial for pending half (v->zh, i->ch, u->sh)
 */
#include <pime/plugin_api.h>

#include <pimeplug/memory.hpp>

#include <pimeplug/cbor.hpp>
#include <pimeplug/pinyin.hpp>
#include <pimeplug/text.hpp>
#include <pimeplug/workspace.hpp>

using namespace pimeplug;

namespace {

constexpr uint32_t kScratchBytes = 32768;
alignas(8) uint8_t g_scratch[kScratchBytes];
DynBuf<char> g_keys_buf;
DynBuf<char> g_all_keys_buf;

struct FinalEntry {
    char key;
    const char* finals[3];
};

struct Scheme {
    const FinalEntry* finals;
    bool o_key_zero;       /* Microsoft/Sogou */
    bool semicolon_final;  /* Microsoft/Sogou: ';' carries 'ing' on 2nd key */
};

/* Xiaohe (Flypy). */
const FinalEntry kXiaohe[] = {
    {'q', {"iu"}},        {'w', {"ei"}},          {'e', {"e"}},
    {'r', {"uan"}},       {'t', {"ue", "ve"}},    {'y', {"un"}},
    {'u', {"u"}},         {'i', {"i"}},           {'o', {"uo", "o"}},
    {'p', {"ie"}},        {'a', {"a"}},           {'s', {"iong", "ong"}},
    {'d', {"ai"}},        {'f', {"en"}},          {'g', {"eng"}},
    {'h', {"ang"}},       {'j', {"an"}},          {'k', {"ing", "uai"}},
    {'l', {"iang", "uang"}}, {'z', {"ou"}},       {'x', {"ia", "ua"}},
    {'c', {"ao"}},        {'v', {"ui", "v"}},     {'b', {"in"}},
    {'n', {"iao"}},       {'m', {"ian"}},         {0, {}},
};

/* Ziranma. */
const FinalEntry kZiranma[] = {
    {'q', {"iu"}},        {'w', {"ia", "ua"}},    {'e', {"e"}},
    {'r', {"uan"}},       {'t', {"ue", "ve"}},    {'y', {"uai", "ing"}},
    {'u', {"u"}},         {'i', {"i"}},           {'o', {"uo", "o"}},
    {'p', {"un"}},        {'a', {"a"}},           {'s', {"iong", "ong"}},
    {'d', {"iang", "uang"}}, {'f', {"en"}},       {'g', {"eng"}},
    {'h', {"ang"}},       {'j', {"an"}},          {'k', {"ao"}},
    {'l', {"ai"}},        {'z', {"ei"}},          {'x', {"ie"}},
    {'c', {"iao"}},       {'v', {"ui", "v"}},     {'b', {"ou"}},
    {'n', {"in"}},        {'m', {"ian"}},         {0, {}},
};

/* Microsoft: ing on ';' and er on 'r'. */
const FinalEntry kMicrosoft[] = {
    {'q', {"iu"}},        {'w', {"ia", "ua"}},    {'e', {"e"}},
    {'r', {"uan", "er"}}, {'t', {"ue", "ve"}},    {'y', {"uai", "v"}},
    {'u', {"u"}},         {'i', {"i"}},           {'o', {"uo", "o"}},
    {'p', {"un"}},        {'a', {"a"}},           {'s', {"iong", "ong"}},
    {'d', {"iang", "uang"}}, {'f', {"en"}},       {'g', {"eng"}},
    {'h', {"ang"}},       {'j', {"an"}},          {'k', {"ao"}},
    {'l', {"ai"}},        {';', {"ing"}},         {'z', {"ei"}},
    {'x', {"ie"}},        {'c', {"iao"}},         {'v', {"ui", "ue", "ve"}},
    {'b', {"ou"}},        {'n', {"in"}},          {'m', {"ian"}},
    {0, {}},
};

/* Sogou: same as Microsoft without ue/ve on 'v'. */
const FinalEntry kSogou[] = {
    {'q', {"iu"}},        {'w', {"ia", "ua"}},    {'e', {"e"}},
    {'r', {"uan", "er"}}, {'t', {"ue", "ve"}},    {'y', {"uai", "v"}},
    {'u', {"u"}},         {'i', {"i"}},           {'o', {"uo", "o"}},
    {'p', {"un"}},        {'a', {"a"}},           {'s', {"iong", "ong"}},
    {'d', {"iang", "uang"}}, {'f', {"en"}},       {'g', {"eng"}},
    {'h', {"ang"}},       {'j', {"an"}},          {'k', {"ao"}},
    {'l', {"ai"}},        {';', {"ing"}},         {'z', {"ei"}},
    {'x', {"ie"}},        {'c', {"iao"}},         {'v', {"ui"}},
    {'b', {"ou"}},        {'n', {"in"}},          {'m', {"ian"}},
    {0, {}},
};

const Scheme kSchemes[] = {
    {kXiaohe, false, false},
    {kZiranma, false, false},
    {kMicrosoft, true, true},
    {kSogou, true, true},
};

uint32_t g_scheme = 0;

const Scheme& scheme() { return kSchemes[g_scheme]; }

int scheme_index(const char* name, uint32_t len) {
    if (text_equal(name, len, "xiaohe")) return 0;
    if (text_equal(name, len, "ziranma")) return 1;
    if (text_equal(name, len, "microsoft")) return 2;
    if (text_equal(name, len, "sogou")) return 3;
    return -1;
}

const char* initial_for(char key) {
    switch (lower_ascii(key)) {
        case 'v': return "zh";
        case 'i': return "ch";
        case 'u': return "sh";
        default: return nullptr;
    }
}

uint32_t half_pinyin_for(char key, char out[4]) {
    const char low = lower_ascii(key);
    const char* ini = initial_for(low);
    if (ini) {
        out[0] = ini[0];
        out[1] = ini[1];
        out[2] = 0;
        return 2;
    }
    if (ascii_alpha(low)) {
        out[0] = low;
        out[1] = 0;
        return 1;
    }
    out[0] = key;
    out[1] = 0;
    return 1;
}

bool key_is(const FinalEntry& entry, char key) {
    return entry.key == key;
}

/* Returns the first final carried by `key` that keeps `initial+final` valid. */
bool compose_with_initial(const char* initial, char key, char* out,
                          uint32_t* out_len) {
    for (const FinalEntry* entry = scheme().finals; entry->key; ++entry) {
        if (!key_is(*entry, key)) continue;
        for (uint32_t i = 0; i < 3 && entry->finals[i]; ++i) {
            Buffer b(out, 16);
            b.append(initial);
            b.append(entry->finals[i]);
            if (is_syllable(b.data, b.len)) {
                *out_len = b.len;
                return true;
            }
        }
    }
    return false;
}

bool starts_with(const char* text, char c) { return text[0] == c; }

/* Zero-initial: natural (double/verbatim/key) or o-key. */
bool compose_zero(char first, char second, char* out, uint32_t* out_len) {
    if (!scheme().o_key_zero && (first == 'a' || first == 'e' || first == 'o')) {
        for (const FinalEntry* entry = scheme().finals; entry->key; ++entry) {
            if (!key_is(*entry, second)) continue;
            for (uint32_t i = 0; i < 3 && entry->finals[i]; ++i) {
                const char* fin = entry->finals[i];
                if (!starts_with(fin, first)) continue;
                Buffer b(out, 8);
                b.append(fin);
                if (!is_syllable(b.data, b.len)) continue;
                *out_len = b.len;
                return true;
            }
        }
        if (first == second) {
            out[0] = first;
            *out_len = 1;
            return true;
        }
        return false;
    }

    if (scheme().o_key_zero) {
        if (first == 'o') {
            if (second == 'u') {  /* ou typed as o,u */
                out[0] = 'o';
                out[1] = 'u';
                *out_len = 2;
                return true;
            }
            for (const FinalEntry* entry = scheme().finals; entry->key; ++entry) {
                if (!key_is(*entry, second)) continue;
                for (uint32_t i = 0; i < 3 && entry->finals[i]; ++i) {
                    Buffer b(out, 8);
                    b.append(entry->finals[i]);
                    if (is_syllable(b.data, b.len)) {
                        *out_len = b.len;
                        return true;
                    }
                }
            }
            return false;
        }
        if (first == 'a' || first == 'e') {
            for (const FinalEntry* entry = scheme().finals; entry->key; ++entry) {
                if (!key_is(*entry, second)) continue;
                for (uint32_t i = 0; i < 3 && entry->finals[i]; ++i) {
                    if (!starts_with(entry->finals[i], first)) continue;
                    Buffer b(out, 8);
                    b.append(entry->finals[i]);
                    if (is_syllable(b.data, b.len)) {
                        *out_len = b.len;
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

/* Composes the syllable for a key pair. Falls back to the raw pair so the
 * translator still sees what was typed. */
uint32_t compose(char first, char second, char* out) {
    first = lower_ascii(first);
    second = lower_ascii(second);
    uint32_t len = 0;

    const bool zero = (first == 'a' || first == 'e' || first == 'o');
    if (zero && compose_zero(first, second, out, &len)) return len;
    if (!zero) {
        const char* initial = initial_for(first);
        char single[2] = {first, 0};
        const char* ini = initial ? initial : single;
        if (compose_with_initial(ini, second, out, &len)) return len;
        /* j/q/x/y + ü key also means the u spelling. */
        if ((first == 'j' || first == 'q' || first == 'x' || first == 'y') &&
            compose_with_initial(ini, 'v', out, &len))
            return len;
    }

    out[0] = first;
    out[1] = second;
    return 2;
}

bool load_half(const Frame& frame, char* half) {
    MapView state = MapView::of(frame.root.get("state"));
    const char* text = nullptr;
    uint32_t len = 0;
    if (!state.valid || !state.text("half", &text, &len) || len == 0) return false;
    *half = text[0];
    return true;
}

uint32_t load_keys(const Frame& frame, DynBuf<char>* keys) {
    keys->clear();
    MapView state = MapView::of(frame.root.get("state"));
    const char* text = nullptr;
    uint32_t len = 0;
    if (!state.valid || !state.text("keys", &text, &len) || len == 0) return 0;
    if (!keys->assign(text, len)) return 0;
    return keys->len;
}

void push_keys(DynBuf<char>* keys, uint32_t* keys_len, const char* add,
               uint32_t add_len) {
    if (keys->append(add, add_len)) {
        *keys_len = keys->len;
    }
}

/* ';' is NEVER an initial (1st key); it is only a 2nd-key 'ing' final in
 * Microsoft and Sogou Shuangpin. */
bool is_first_key(const char* text, uint32_t len) {
    if (!text || len != 1) return false;
    return ascii_alpha(text[0]);
}

bool is_second_key(const char* text, uint32_t len) {
    if (!text || len != 1) return false;
    const char c = lower_ascii(text[0]);
    return ascii_alpha(c) || (c == ';' && scheme().semicolon_final);
}

pime_status respond(uint8_t* out, uint32_t cap, uint32_t* out_len, char half,
                    bool handled, const char* syllable, uint32_t syllable_len,
                    const char* keys = nullptr, uint32_t keys_len = 0,
                    const char* raw_pair = nullptr, uint32_t raw_pair_len = 0,
                    const char* flushed_syl = nullptr, uint32_t flushed_syl_len = 0,
                    const char* flushed_raw = nullptr, uint32_t flushed_raw_len = 0) {
    g_all_keys_buf.clear();
    if (keys && keys_len > 0) g_all_keys_buf.append(keys, keys_len);
    if (half) g_all_keys_buf.push(half);
    const char* all_keys = g_all_keys_buf.data;
    const uint32_t all_keys_len = g_all_keys_buf.len;
    const bool has_flushed = flushed_syl && flushed_syl_len > 0;
    const bool has_flushed_raw = has_flushed && flushed_raw && flushed_raw_len > 0;
    Writer w(out, cap);
    w.map(4);
    w.key("state");
    const uint32_t state_fields =
        (half ? 1u : 0u) + (keys_len > 0 ? 1u : 0u);
    w.map(state_fields);
    if (half) {
        w.key("half");
        char one[2] = {half, 0};
        w.text(one, 1);
    }
    if (keys_len > 0) {
        w.key("keys");
        w.text(keys, keys_len);
    }
    w.key("workspace");
    const uint32_t ws_fields =
        1u + (handled ? 1u : 0u) + ((handled && syllable) ? 1u : 0u) +
        ((handled && raw_pair && raw_pair_len > 0) ? 1u : 0u) +
        (has_flushed ? 1u : 0u) + (has_flushed_raw ? 1u : 0u) +
        (half ? 2u : 0u) + (all_keys_len > 0 ? 1u : 0u);
    w.map(ws_fields);
    w.key("active");
    w.boolean(true);
    if (handled) {
        w.key("consumed");
        w.boolean(true);
        if (syllable) {
            w.key("syllable");
            w.text(syllable, syllable_len);
        }
        if (raw_pair && raw_pair_len > 0) {
            w.key("raw_pair");
            w.text(raw_pair, raw_pair_len);
        }
    }
    if (has_flushed) {
        w.key("flushed_syllable");
        w.text(flushed_syl, flushed_syl_len);
        if (has_flushed_raw) {
            w.key("flushed_raw");
            w.text(flushed_raw, flushed_raw_len);
        }
    }
    if (half) {
        char one[2] = {half, 0};
        char py[4] = {};
        const uint32_t py_len = half_pinyin_for(half, py);
        w.key("half");
        w.text(one, 1);
        w.key("half_pinyin");
        w.text(py, py_len);
    }
    if (all_keys_len > 0) {
        w.key("keys");
        w.text(all_keys, all_keys_len);
    }
    w.key("handled");
    w.boolean(handled);
    w.key("commands");
    w.array(0);
    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

}  // namespace

extern "C" {

PIME_EXPORT pime_status pime_init(const uint8_t* config, uint32_t len) {
    g_scheme = 0;
    if (!config || !len) return PIME_OK;
    MapView root = MapView::of(Span{config, config + len});
    MapView settings = MapView::of(root.get("settings"));
    if (!settings.valid) return PIME_OK;
    const char* name = nullptr;
    uint32_t name_len = 0;
    if (settings.text("scheme", &name, &name_len)) {
        const int index = scheme_index(name, name_len);
        if (index >= 0) g_scheme = static_cast<uint32_t>(index);
    }
    return PIME_OK;
}

PIME_EXPORT pime_status pime_process(const uint8_t* in, uint32_t in_len,
                                     uint8_t* out, uint32_t cap,
                                     uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;

    char half = 0;
    const bool has_half = load_half(frame, &half);
    uint32_t keys_len = load_keys(frame, &g_keys_buf);
    if (frame.is_event("reset"))
        return respond(out, cap, out_len, 0, false, nullptr, 0);

    /* Partial selection locks completed syllables from pinyin-parse; preserve half. */
    if (frame.is_event("partial_select"))
        return respond(out, cap, out_len, half, false, nullptr, 0);

    /* Tab Pinyin completion replaces the active raw buffer wholesale; clear
     * any pending half-syllable so subsequent typing appends cleanly. */
    if (frame.is_event("replace_raw")) {
        const char* rep_txt = nullptr;
        uint32_t rep_len = 0;
        frame.event_text(&rep_txt, &rep_len);
        g_keys_buf.clear();
        keys_len = 0;
        if (rep_txt && rep_len > 0) {
            push_keys(&g_keys_buf, &keys_len, rep_txt, rep_len);
        }
        return respond(out, cap, out_len, 0, false, nullptr, 0,
                       g_keys_buf.data, keys_len);
    }

    if (frame.is_event("inline_append")) {
        const char* app_txt = nullptr;
        uint32_t app_len = 0;
        frame.event_text(&app_txt, &app_len);
        if (has_half && app_txt && app_len > 0) {
            char py[4] = {};
            const uint32_t py_len = half_pinyin_for(half, py);
            char one[2] = {half, 0};
            push_keys(&g_keys_buf, &keys_len, one, 1);
            push_keys(&g_keys_buf, &keys_len, app_txt, app_len);
            return respond(out, cap, out_len, 0, false, nullptr, 0,
                           g_keys_buf.data, keys_len, nullptr, 0, py, py_len,
                           one, 1);
        }
        if (app_txt && app_len > 0) {
            push_keys(&g_keys_buf, &keys_len, app_txt, app_len);
        }
        return respond(out, cap, out_len, half, false, nullptr, 0,
                       g_keys_buf.data, keys_len);
    }

    const char* action = nullptr;
    uint32_t action_len = 0;
    span_text(frame.workspace_value("plugin/pime-keymap-default/action"), &action,
              &action_len);

    if (text_equal(action, action_len, "escape")) {
        if (!has_half && keys_len == 0)
            return respond(out, cap, out_len, 0, false, nullptr, 0);
        return respond(out, cap, out_len, 0, has_half, nullptr, 0);
    }

    if (text_equal(action, action_len, "backspace")) {
        if (has_half)
            return respond(out, cap, out_len, 0, true, nullptr, 0,
                           g_keys_buf.data, keys_len);
        if (keys_len >= 2) keys_len -= 2;
        else keys_len = 0;
        g_keys_buf.len = keys_len;
        return respond(out, cap, out_len, 0, false, nullptr, 0, g_keys_buf.data,
                       keys_len);
    }

    /* Backward cursor moves flush any pending half syllable into parse buffer
     * first so the caret can step freely across the entire preedit! */
    if (text_equal(action, action_len, "left") ||
        text_equal(action, action_len, "home") ||
        text_equal(action, action_len, "prev_syllable")) {
        if (has_half) {
            char py[4] = {};
            const uint32_t py_len = half_pinyin_for(half, py);
            char one[2] = {half, 0};
            push_keys(&g_keys_buf, &keys_len, one, 1);
            return respond(out, cap, out_len, 0, false, nullptr, 0,
                           g_keys_buf.data, keys_len, nullptr, 0, py, py_len,
                           one, 1);
        }
        return respond(out, cap, out_len, 0, false, nullptr, 0, g_keys_buf.data,
                       keys_len);
    }

    /* Paging and forward arrow navigation keep a pending half syllable intact. */
    if (text_equal(action, action_len, "pageup") ||
        text_equal(action, action_len, "pagedown") ||
        text_equal(action, action_len, "up") ||
        text_equal(action, action_len, "down") ||
        text_equal(action, action_len, "right") ||
        text_equal(action, action_len, "end") ||
        text_equal(action, action_len, "next_syllable") ||
        text_equal(action, action_len, "tab")) {
        return respond(out, cap, out_len, half, false, nullptr, 0,
                       g_keys_buf.data, keys_len);
    }

    const char* text = nullptr;
    uint32_t text_len = 0;
    frame.event_text(&text, &text_len);

    const bool is_key = frame.is_event("key");
    const bool is_text = frame.is_event("text");

    if (text_equal(action, action_len, "enter") ||
        text_equal(action, action_len, "shift")) {
        if (!has_half) return respond(out, cap, out_len, 0, false, nullptr, 0);
        char one[2] = {half, 0};
        return respond(out, cap, out_len, 0, true, one, 1, nullptr, 0, one, 1);
    }

    if (text_equal(action, action_len, "space") ||
        text_equal(action, action_len, "digit") ||
        frame.is_event("candidate")) {
        if (!has_half) return respond(out, cap, out_len, 0, false, nullptr, 0);
        char py[4] = {};
        const uint32_t py_len = half_pinyin_for(half, py);
        char one[2] = {half, 0};
        return respond(out, cap, out_len, 0, true, py, py_len, nullptr, 0, one, 1);
    }

    if (!is_key && !is_text) {
        return respond(out, cap, out_len, half, false, nullptr, 0,
                       g_keys_buf.data, keys_len);
    }

    const char* inline_text = nullptr;
    uint32_t inline_text_len = 0;
    const bool has_inline_text =
        span_text(frame.workspace_value("plugin/pime-keymap-default/inline_text"),
                  &inline_text, &inline_text_len) &&
        inline_text_len > 0;

    const char* inline_digit = nullptr;
    uint32_t inline_digit_len = 0;
    const bool has_inline_digit =
        span_text(frame.workspace_value("plugin/pime-keymap-default/inline_digit"),
                  &inline_digit, &inline_digit_len) &&
        inline_digit_len == 1;
    if (has_inline_text) {
        if (has_half) {
            char py[4] = {};
            const uint32_t py_len = half_pinyin_for(half, py);
            char one[2] = {half, 0};
            push_keys(&g_keys_buf, &keys_len, one, 1);
            push_keys(&g_keys_buf, &keys_len, inline_text, inline_text_len);
            return respond(out, cap, out_len, 0, false, nullptr, 0,
                           g_keys_buf.data, keys_len, nullptr, 0, py, py_len,
                           one, 1);
        }
        if (keys_len > 0) {
            push_keys(&g_keys_buf, &keys_len, inline_text, inline_text_len);
        }
        return respond(out, cap, out_len, 0, false, nullptr, 0,
                       g_keys_buf.data, keys_len);
    }
    if (has_inline_digit && (!text || text_len == 0)) {
        text = inline_digit;
        text_len = 1;
    }

    uint64_t modifiers = 0;
    if (!has_inline_digit && frame.event.uint("modifiers", &modifiers) &&
        (modifiers & ~1ull) != 0) {
        return respond(out, cap, out_len, half, false, nullptr, 0,
                       g_keys_buf.data, keys_len);
    }

    if (!has_half) {
        if (!is_first_key(text, text_len)) {
            if (keys_len > 0 && text && text_len == 1 &&
                static_cast<uint8_t>(text[0]) > 0x20 &&
                static_cast<uint8_t>(text[0]) < 0x7F) {
                push_keys(&g_keys_buf, &keys_len, text, 1);
            }
            return respond(out, cap, out_len, 0, false, nullptr, 0,
                           g_keys_buf.data, keys_len);
        }
        return respond(out, cap, out_len, text[0], true, nullptr, 0,
                       g_keys_buf.data, keys_len);
    }

    if (!is_second_key(text, text_len)) {
        if (text && text_len == 1 && text[0] == '\'') {
            char py[4] = {};
            const uint32_t py_len = half_pinyin_for(half, py);
            char one[2] = {half, 0};
            push_keys(&g_keys_buf, &keys_len, one, 1);
            return respond(out, cap, out_len, 0, true, py, py_len,
                           g_keys_buf.data, keys_len, one, 1);
        }
        if (text && text_len == 1 &&
            static_cast<uint8_t>(text[0]) > 0x20 &&
            static_cast<uint8_t>(text[0]) < 0x7F) {
            char py[4] = {};
            const uint32_t py_len = half_pinyin_for(half, py);
            char one[2] = {half, 0};
            push_keys(&g_keys_buf, &keys_len, one, 1);
            push_keys(&g_keys_buf, &keys_len, text, 1);
            return respond(out, cap, out_len, 0, false, nullptr, 0,
                           g_keys_buf.data, keys_len, nullptr, 0, py, py_len,
                           one, 1);
        }
        return respond(out, cap, out_len, half, false, nullptr, 0,
                       g_keys_buf.data, keys_len);
    }

    char syllable[16];
    const uint32_t syllable_len = compose(half, text[0], syllable);
    char pair[2] = {half, text[0]};
    push_keys(&g_keys_buf, &keys_len, pair, 2);
    return respond(out, cap, out_len, 0, true, syllable, syllable_len,
                   g_keys_buf.data, keys_len, pair, 2);
}

PIME_EXPORT pime_status pime_on_event(const uint8_t* in, uint32_t in_len,
                                      uint8_t* out, uint32_t cap,
                                      uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;
    char half = 0;
    load_half(frame, &half);
    const uint32_t keys_len = load_keys(frame, &g_keys_buf);
    return respond(out, cap, out_len, half, false, nullptr, 0, g_keys_buf.data,
                   keys_len);
}

PIME_EXPORT void pime_shutdown(void) {
    g_scheme = 0;
    g_keys_buf.release();
    g_all_keys_buf.release();
}
PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"
