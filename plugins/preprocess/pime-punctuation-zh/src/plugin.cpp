/*
 * pime-punctuation-zh: decide and emit Chinese punctuation (idle direct commit
 * or inline uncommitted composition mixing when `inline_composing` is enabled).
 */
#include <pime/plugin_api.h>

#include <pimeplug/memory.hpp>

#include <pimeplug/cbor.hpp>
#include <pimeplug/commands.hpp>
#include <pimeplug/text.hpp>
#include <pimeplug/workspace.hpp>

#include "smart.hpp"

using namespace pimeplug;

namespace {

constexpr uint32_t kScratchBytes = 16384;

alignas(8) uint8_t g_scratch[kScratchBytes];
DynBuf<char> g_vbefore_buf;

bool g_enabled = true;
bool g_inline_composing = false;
bool g_chinese_quotes = true;
enum BraceStyle { kBraceAscii = 0, kBraceCorner = 1, kBraceFullwidth = 2 };
int g_braces = kBraceAscii;
bool g_multi_char = true;

enum Mode { kSmart = 0, kFull = 1, kHalf = 2 };
int g_mode = kSmart;

struct Mapping {
    char input;
    const char* output;
};

const Mapping kMappings[] = {
    {',', "，"}, {'.', "。"}, {'?', "？"}, {'!', "！"}, {':', "："},
    {';', "；"}, {'(', "（"}, {')', "）"}, {'[', "【"}, {']', "】"},
    {'\\', "、"}, {'~', "～"}, {'$', "￥"}, {'`', "·"}, {'<', "《"},
    {'>', "》"},
};

const Mapping kFullOnlyMappings[] = {
    {'@', "＠"}, {'#', "＃"}, {'%', "％"}, {'^', "＾"}, {'&', "＆"},
    {'*', "＊"}, {'-', "－"}, {'_', "＿"}, {'+', "＋"}, {'=', "＝"},
    {'|', "｜"}, {'/', "／"},
};

char ascii_lower_ch(char c) {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

/* Ignores visual syllable separators (' ' or '\'') in composition text. */
bool text_iequal(const char* text, uint32_t len, const char* expected) {
    if (!text) return false;
    const uint32_t exp_len = cstr_len(expected);
    uint32_t j = 0;
    for (uint32_t i = 0; i < len; ++i) {
        if (text[i] == ' ' || text[i] == '\'') continue;
        if (j >= exp_len || ascii_lower_ch(text[i]) != expected[j])
            return false;
        ++j;
    }
    return j == exp_len;
}

bool is_v_calc_composition(const char* comp, uint32_t comp_len,
                           bool sp_active) {
    if (sp_active || !comp || comp_len == 0) return false;
    if (comp[0] != 'v' && comp[0] != 'V') return false;
    for (uint32_t i = 1; i < comp_len; ++i) {
        if (comp[i] == ' ' || comp[i] == '\'') continue;
        return !ascii_alpha(comp[i]);
    }
    return true; /* bare "v" or "V" allows starting v-expression (e.g. "v-5", "v.5", "v(2)") */
}

char alt_english_symbol(const Frame& frame, uint64_t modifiers) {
    const bool shifted = (modifiers & 1ull) != 0;
    const char* km_inline = nullptr;
    uint32_t km_len = 0;
    if (span_text(frame.workspace_value("plugin/pime-keymap-default/inline_text"),
                  &km_inline, &km_len) &&
        km_len == 1) {
        const char c = km_inline[0];
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9');
        if (!alnum && static_cast<uint8_t>(c) > 0x20 &&
            static_cast<uint8_t>(c) < 0x7F) {
            return c;
        }
        return 0;
    }
    uint64_t keycode = 0;
    if (frame.event.uint("keycode", &keycode)) {
        if (shifted && keycode >= 48 && keycode <= 57) {
            static const char kShiftedDigits[10] = {
                ')', '!', '@', '#', '$', '%', '^', '&', '*', '('};
            return kShiftedDigits[keycode - 48];
        }
        switch (keycode) {
            case 186: return shifted ? ':' : ';';
            case 187: return shifted ? '+' : '=';
            case 188: return shifted ? '<' : ',';
            case 189: return shifted ? '_' : '-';
            case 190: return shifted ? '>' : '.';
            case 191: return shifted ? '?' : '/';
            case 192: return shifted ? '~' : '`';
            case 219: return shifted ? '{' : '[';
            case 220: return shifted ? '|' : '\\';
            case 221: return shifted ? '}' : ']';
            case 222: return shifted ? '"' : '\'';
            default: break;
        }
    }
    const char* raw = nullptr;
    uint32_t raw_len = 0;
    if (frame.event.text("text", &raw, &raw_len) && raw_len == 1) {
        const char c = raw[0];
        const bool alnum = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                           (c >= '0' && c <= '9');
        if (!alnum && static_cast<uint8_t>(c) > 0x20 &&
            static_cast<uint8_t>(c) < 0x7F) {
            return c;
        }
    }
    return 0;
}

bool blocked_action(const char* action, uint32_t len) {
    return text_equal(action, len, "space") || text_equal(action, len, "enter") ||
           text_equal(action, len, "escape") ||
           text_equal(action, len, "backspace") ||
           text_equal(action, len, "tab") || text_equal(action, len, "delete") ||
           text_equal(action, len, "pageup") ||
           text_equal(action, len, "pagedown") ||
           text_equal(action, len, "left") || text_equal(action, len, "right") ||
           text_equal(action, len, "prev_syllable") ||
           text_equal(action, len, "next_syllable") ||
           text_equal(action, len, "up") || text_equal(action, len, "down") ||
           text_equal(action, len, "home") || text_equal(action, len, "end") ||
           text_equal(action, len, "digit");
}

bool is_scheme(const char* text, uint32_t len) {
    return text_iequal(text, len, "http") || text_iequal(text, len, "https") ||
           text_iequal(text, len, "ftp") || text_iequal(text, len, "ftps") ||
           text_iequal(text, len, "file") || text_iequal(text, len, "mailto") ||
           text_iequal(text, len, "ws") || text_iequal(text, len, "wss");
}

bool is_url_dot_prefix(const char* text, uint32_t len) {
    return text_iequal(text, len, "www") || text_iequal(text, len, "ftp") ||
           text_iequal(text, len, "bbs") ||
           text_iequal(text, len, "localhost");
}

/* Scan UTF-8 buffer for net open/close paired Chinese quotes (“” or ‘’).
 * Returns 1 if last seen quote is open, 0 if closed, -1 if none seen. */
int scan_quote_balance(const char* s, uint32_t len, bool single_q) {
    int state = -1;
    const uint8_t b2_open = single_q ? 0x98 : 0x9C;
    const uint8_t b2_close = single_q ? 0x99 : 0x9D;
    for (uint32_t i = 0; i + 2 < len; ++i) {
        if (static_cast<uint8_t>(s[i]) == 0xE2 &&
            static_cast<uint8_t>(s[i + 1]) == 0x80) {
            const uint8_t b2 = static_cast<uint8_t>(s[i + 2]);
            if (b2 == b2_open) state = 1;
            else if (b2 == b2_close) state = 0;
        }
    }
    return state;
}

/* Build context-aware virtual `before` when typing punctuation inline during
 * Pinyin/Shuangpin composition: uncommitted Chinese Pinyin maps to a synthetic
 * CJK anchor ("中") while preserving trailing numeric/version/URL suffixes
 * ("中3" -> "3.14" half-width, "v1.2" -> "v1.2.3" half-width). */
uint32_t build_inline_virtual_before(const char* doc_before, uint32_t doc_len,
                                     const char* comp, uint32_t comp_len,
                                     char* out, uint32_t cap) {
    uint32_t n = 0;
    const uint32_t keep_doc = doc_len > 160 ? 160 : doc_len;
    uint32_t doc_start = doc_len - keep_doc;
    while (doc_start < doc_len &&
           (static_cast<uint8_t>(doc_before[doc_start]) & 0xC0) == 0x80) {
        ++doc_start;
    }
    for (uint32_t i = doc_start; i < doc_len && n + 32 < cap; ++i)
        out[n++] = doc_before[i];

    if (!comp || comp_len == 0) return n;

    const bool is_ver_token =
        (comp[0] == 'v' || comp[0] == 'V') && comp_len >= 2 &&
        comp[1] >= '0' && comp[1] <= '9';
    if (is_ver_token) {
        for (uint32_t i = 0; i < comp_len && n < cap; ++i)
            if (comp[i] != '\'') out[n++] = comp[i];
        return n;
    }

    /* Extract trailing numeric / operator suffix after uncommitted Pinyin */
    uint32_t tail = comp_len;
    while (tail > 0) {
        const char c = comp[tail - 1];
        const bool num_or_op =
            (c >= '0' && c <= '9') || c == '.' || c == ':' || c == '-' ||
            c == '/' || c == '\\' || c == '+' || c == '*' || c == '=' ||
            c == '_' || c == '@' || c == '#';
        if (!num_or_op) break;
        --tail;
    }

    /* Emit synthetic CJK anchor "\xE4\xB8\xAD" ("中") representing the preceding
     * uncommitted Chinese Pinyin syllables, followed by any kept numeric suffix. */
    if (n + 3 <= cap) {
        out[n++] = '\xE4';
        out[n++] = '\xB8';
        out[n++] = '\xAD';
    }
    for (uint32_t i = tail; i < comp_len && n < cap; ++i) {
        if (comp[i] != '\'') out[n++] = comp[i];
    }
    return n;
}

pime_status respond(uint8_t* out, uint32_t cap, uint32_t* out_len, bool quote,
                    bool quote_valid, bool squote, bool squote_valid,
                    const char* text, uint32_t text_len,
                    bool handled, bool precommit = false,
                    const char* inline_text = nullptr,
                    uint32_t inline_text_len = 0,
                    const char* inline_raw = nullptr,
                    uint32_t inline_raw_len = 0) {
    Writer w(out, cap);
    w.map(4);
    w.key("state");
    const uint32_t state_fields =
        (quote_valid ? 1u : 0u) + (squote_valid ? 1u : 0u);
    w.map(state_fields);
    if (quote_valid) {
        w.key("quote_open");
        w.boolean(quote);
    }
    if (squote_valid) {
        w.key("squote_open");
        w.boolean(squote);
    }
    w.key("workspace");
    const bool has_inline = inline_text && inline_text_len > 0;
    const bool has_inline_raw = has_inline && inline_raw && inline_raw_len > 0;
    w.map((has_inline ? 1u : 0u) + (has_inline_raw ? 1u : 0u));
    if (has_inline) {
        w.key("inline_text");
        w.text(inline_text, inline_text_len);
    }
    if (has_inline_raw) {
        w.key("inline_raw");
        w.text(inline_raw, inline_raw_len);
    }
    w.key("handled");
    w.boolean(handled);
    w.key("commands");
    w.array((precommit ? 1u : 0u) + (handled ? 1u : 0u));
    if (precommit) {
        w.map(1);
        w.key("type");
        w.text("precommit");
    }
    if (handled) {
        cmd_commit(w, text, text_len);
    }
    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

}  // namespace

extern "C" {

PIME_EXPORT pime_status pime_init(const uint8_t* config, uint32_t len) {
    g_enabled = true;
    g_inline_composing = false;
    g_chinese_quotes = true;
    g_braces = kBraceAscii;
    g_multi_char = true;
    g_mode = kSmart;
    if (!config || !len) return PIME_OK;
    MapView root = MapView::of(Span{config, config + len});
    MapView settings = MapView::of(root.get("settings"));
    if (!settings.valid) return PIME_OK;
    bool value = true;
    if (settings.boolean("enabled", &value)) g_enabled = value;
    if (settings.boolean("inline_composing", &value)) g_inline_composing = value;
    if (settings.boolean("multi_char", &value)) g_multi_char = value;
    const char* quotes = nullptr;
    uint32_t quotes_len = 0;
    if (settings.text("quotes", &quotes, &quotes_len))
        g_chinese_quotes = text_equal(quotes, quotes_len, "chinese");
    const char* braces = nullptr;
    uint32_t braces_len = 0;
    if (settings.text("braces", &braces, &braces_len)) {
        if (text_equal(braces, braces_len, "corner"))
            g_braces = kBraceCorner;
        else if (text_equal(braces, braces_len, "fullwidth"))
            g_braces = kBraceFullwidth;
        else
            g_braces = kBraceAscii;
    }
    const char* mode = nullptr;
    uint32_t mode_len = 0;
    if (settings.text("mode", &mode, &mode_len)) {
        if (text_equal(mode, mode_len, "full"))
            g_mode = kFull;
        else if (text_equal(mode, mode_len, "half"))
            g_mode = kHalf;
        else
            g_mode = kSmart;
    }
    return PIME_OK;
}

PIME_EXPORT pime_status pime_process(const uint8_t* in, uint32_t in_len,
                                     uint8_t* out, uint32_t cap,
                                     uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;

    bool sp_consumed = false;
    if (span_bool(
            frame.workspace_value("plugin/pime-shuangpin-standard/consumed"),
            &sp_consumed) &&
        sp_consumed) {
        MapView st = MapView::of(frame.root.get("state"));
        bool qo = false, sqo = false;
        const bool hq = st.valid && st.boolean("quote_open", &qo);
        const bool hsq = st.valid && st.boolean("squote_open", &sqo);
        return respond(out, cap, out_len, qo, hq, sqo, hsq, nullptr, 0, false);
    }
    bool sp_active = false;
    span_bool(frame.workspace_value("plugin/pime-shuangpin-standard/active"),
              &sp_active);
    const char* sp_keys = nullptr;
    uint32_t sp_keys_len = 0;
    span_text(frame.workspace_value("plugin/pime-shuangpin-standard/keys"),
              &sp_keys, &sp_keys_len);

    /* Legacy mode (!g_inline_composing): a mark typed while a preedit is active
     * first commits that preedit via `precommit`. */
    if (!g_inline_composing) {
        const char* type = nullptr;
        uint32_t type_len = 0;
        const bool has_type = frame.event.text("type", &type, &type_len);
        const bool is_key = has_type && text_equal(type, type_len, "key");
        const bool is_text = has_type && text_equal(type, type_len, "text");
        const char* strip = nullptr;
        uint32_t strip_len = 0;
        const bool strip_active =
            frame.root.text("strip", &strip, &strip_len) && strip_len > 0;
        const char* comp = nullptr;
        uint32_t comp_len = 0;
        const bool composing =
            frame.root.text("composition", &comp, &comp_len) && comp_len > 0;
        const char* raw = nullptr;
        uint32_t raw_len = 0;
        const bool has_raw =
            frame.event.text("text", &raw, &raw_len) && raw_len == 1;
        if ((is_key || is_text) && !strip_active && composing && has_raw) {
            const char c = raw[0];
            const bool alnum = (c >= 'a' && c <= 'z') ||
                               (c >= 'A' && c <= 'Z') ||
                               (c >= '0' && c <= '9');
            const bool url_dot =
                c == '.' &&
                ((comp_len > 0 && is_url_dot_prefix(comp, comp_len)) ||
                 (sp_keys_len > 0 && is_url_dot_prefix(sp_keys, sp_keys_len)));
            const bool url_colon =
                c == ':' &&
                ((comp_len > 0 && is_scheme(comp, comp_len)) ||
                 (sp_keys_len > 0 && is_scheme(sp_keys, sp_keys_len)));
            const bool excluded = c == '\'' || url_dot || url_colon;
            bool v_operator = false;
            if (is_v_calc_composition(comp, comp_len, sp_active)) {
                switch (c) {
                    case '+': case '-': case '*': case '/': case '%':
                    case '^': case '(': case ')': case '.': case '=':
                        v_operator = true;
                        break;
                    default:
                        break;
                }
            }
            uint64_t modifiers = 0;
            frame.event.uint("modifiers", &modifiers);
            const bool shortcut = (modifiers & (2ull | 4ull | 8ull)) != 0;
            const char* action = nullptr;
            uint32_t action_len = 0;
            span_text(
                frame.workspace_value("plugin/pime-keymap-default/action"),
                &action, &action_len);
            if (!alnum && !excluded && !v_operator && !shortcut &&
                action_len == 0 && c > 0x20 && c < 0x7F) {
                return respond(out, cap, out_len, false, false, false, false,
                               nullptr, 0, false, true);
            }
        }
    }

    const char* composition = nullptr;
    uint32_t composition_len = 0;
    const bool composing_body =
        frame.root.text("composition", &composition, &composition_len) &&
        composition_len > 0;
    const char* strip_text = nullptr;
    uint32_t strip_length = 0;
    const bool strip_on =
        frame.root.text("strip", &strip_text, &strip_length) && strip_length > 0;
    if (strip_on)
        return respond(out, cap, out_len, false, false, false, false, nullptr,
                       0, false);

    MapView state = MapView::of(frame.root.get("state"));
    bool quote_open = false;
    const bool has_quote = state.valid && state.boolean("quote_open", &quote_open);
    bool squote_open = false;
    const bool has_squote =
        state.valid && state.boolean("squote_open", &squote_open);

    const char* type = nullptr;
    uint32_t type_len = 0;
    const bool has_type = frame.event.text("type", &type, &type_len);
    const bool is_text = has_type && text_equal(type, type_len, "text");
    const bool is_key = has_type && text_equal(type, type_len, "key");
    if (!g_enabled || (!is_text && !is_key))
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);

    bool literal = false;
    if (frame.event.boolean("literal", &literal) && literal)
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);

    uint64_t modifiers = 0;
    frame.event.uint("modifiers", &modifiers);
    /* Alt (modifiers == 4) and Alt+Shift (modifiers == 5) explicitly produce
     * English half-width symbols in Chinese mode: direct commit when idle, or
     * inline into the candidate bar when composing. */
    if ((modifiers & 4ull) != 0 && (modifiers & (2ull | 8ull)) == 0) {
        const char alt_sym = alt_english_symbol(frame, modifiers);
        if (alt_sym != 0) {
            if (composing_body) {
                return respond(out, cap, out_len, quote_open, has_quote,
                               squote_open, has_squote, nullptr, 0, false,
                               false, &alt_sym, 1, &alt_sym, 1);
            }
            return respond(out, cap, out_len, quote_open, has_quote,
                           squote_open, has_squote, &alt_sym, 1, true);
        }
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);
    }
    if ((modifiers & ~1ull) != 0)
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);

    const char* action = nullptr;
    uint32_t action_len = 0;
    span_text(frame.workspace_value("plugin/pime-keymap-default/action"), &action,
              &action_len);
    if (blocked_action(action, action_len))
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);

    const char* raw = nullptr;
    uint32_t raw_len = 0;
    if (!frame.event.text("text", &raw, &raw_len) || raw_len != 1)
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);

    const char input = raw[0];
    const bool is_alnum = (input >= 'a' && input <= 'z') ||
                          (input >= 'A' && input <= 'Z') ||
                          (input >= '0' && input <= '9');
    if (is_alnum || static_cast<uint8_t>(input) <= 0x20 ||
        static_cast<uint8_t>(input) >= 0x7F) {
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);
    }

    const bool inline_now = composing_body && g_inline_composing;

    if (composing_body) {
        if (input == '\'' ||
            (input == '.' &&
             (is_url_dot_prefix(composition, composition_len) ||
              (sp_keys_len > 0 && is_url_dot_prefix(sp_keys, sp_keys_len)))))
            return respond(out, cap, out_len, quote_open, has_quote,
                           squote_open, has_squote, nullptr, 0, false);
        if (input == ':' &&
            (is_scheme(composition, composition_len) ||
             (sp_keys_len > 0 && is_scheme(sp_keys, sp_keys_len))))
            return respond(out, cap, out_len, quote_open, has_quote,
                           squote_open, has_squote, nullptr, 0, false);
        if (is_v_calc_composition(composition, composition_len, sp_active)) {
            switch (input) {
                case '+': case '-': case '*': case '/': case '%': case '^':
                case '(': case ')': case '.': case '=':
                    return respond(out, cap, out_len, quote_open, has_quote,
                                   squote_open, has_squote, nullptr, 0, false);
                default:
                    break;
            }
        }
    }

    if (g_mode == kHalf) {
        if (inline_now) {
            return respond(out, cap, out_len, quote_open, has_quote,
                           squote_open, has_squote, nullptr, 0, false, false,
                           raw, 1, raw, 1);
        }
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);
    }

    const char* doc_before = "";
    uint32_t doc_before_len = 0;
    if (!frame.context.text("surrounding_before", &doc_before, &doc_before_len)) {
        doc_before = "";
        doc_before_len = 0;
    }
    const char* after = "";
    uint32_t after_len = 0;
    if (!frame.context.text("surrounding_after", &after, &after_len)) {
        after = "";
        after_len = 0;
    }

    const char* before = doc_before;
    uint32_t before_len = doc_before_len;
    if (inline_now) {
        uint64_t comp_cur = composition_len;
        if (frame.root.uint("composition_cursor", &comp_cur) &&
            comp_cur > composition_len) {
            comp_cur = composition_len;
        }
        const uint32_t need_cap = doc_before_len + composition_len + 64u;
        g_vbefore_buf.reserve(need_cap);
        before_len = build_inline_virtual_before(
            doc_before, doc_before_len, composition,
            static_cast<uint32_t>(comp_cur), g_vbefore_buf.data,
            g_vbefore_buf.cap);
        before = g_vbefore_buf.data;

        /* Reconcile quote open/close state against visible surrounding + active
         * composition prefix so Backspacing an inline quote stays in sync! */
        int q_scan = scan_quote_balance(composition,
                                        static_cast<uint32_t>(comp_cur), false);
        if (q_scan < 0)
            q_scan = scan_quote_balance(doc_before, doc_before_len, false);
        if (q_scan >= 0) quote_open = (q_scan == 1);

        int sq_scan = scan_quote_balance(composition,
                                         static_cast<uint32_t>(comp_cur), true);
        if (sq_scan < 0)
            sq_scan = scan_quote_balance(doc_before, doc_before_len, true);
        if (sq_scan >= 0) squote_open = (sq_scan == 1);
    }

    auto full_width = [&]() -> bool {
        if (g_mode == kFull) return true;
        const punct::Mark decision =
            punct::decide(input, before, before_len, after, after_len);
        if (decision != punct::kContext) return decision == punct::kFull;
        return punct::prefers_full_width(before, before_len, after, after_len);
    };

    auto emit_converted = [&](bool nq, bool hq, bool nsq, bool hsq,
                              const char* conv, uint32_t conv_len) {
        if (inline_now) {
            return respond(out, cap, out_len, nq, hq, nsq, hsq, nullptr, 0,
                           false, false, conv, conv_len, raw, 1);
        }
        return respond(out, cap, out_len, nq, hq, nsq, hsq, conv, conv_len,
                       true);
    };

    auto emit_half = [&]() {
        if (inline_now) {
            return respond(out, cap, out_len, quote_open, has_quote,
                           squote_open, has_squote, nullptr, 0, false, false,
                           raw, 1, raw, 1);
        }
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);
    };

    if (input == '"' || input == '\'') {
        const bool closing_open_quote =
            (input == '"' && quote_open) || (input == '\'' && squote_open);
        const bool allow_close =
            closing_open_quote &&
            (g_mode == kFull ||
             punct::decide(input, before, before_len, after, after_len) !=
                 punct::kHalf);
        if (!g_chinese_quotes || (!full_width() && !allow_close))
            return emit_half();
        if (input == '"') {
            const char* text = quote_open ? "”" : "“";
            return emit_converted(!quote_open, true, squote_open, has_squote,
                                  text, 3);
        }
        const char* text = squote_open ? "’" : "‘";
        return emit_converted(quote_open, has_quote, !squote_open, true, text,
                              3);
    }

    if ((input == '{' || input == '}') && g_braces != kBraceAscii &&
        full_width()) {
        const char* text = nullptr;
        if (g_braces == kBraceCorner)
            text = input == '{' ? "「" : "」";
        else
            text = input == '{' ? "｛" : "｝";
        return emit_converted(quote_open, has_quote, squote_open, has_squote,
                              text, 3);
    }

    if (g_multi_char && input == '^' && full_width())
        return emit_converted(quote_open, has_quote, squote_open, has_squote,
                              "……", 6);
    if (g_multi_char && input == '_' && full_width())
        return emit_converted(quote_open, has_quote, squote_open, has_squote,
                              "——", 6);

    for (const Mapping& entry : kMappings) {
        if (entry.input != input) continue;
        if (!full_width()) return emit_half();
        return emit_converted(quote_open, has_quote, squote_open, has_squote,
                              entry.output, cstr_len(entry.output));
    }
    if (g_mode == kFull) {
        for (const Mapping& entry : kFullOnlyMappings) {
            if (entry.input != input) continue;
            return emit_converted(quote_open, has_quote, squote_open,
                                  has_squote, entry.output,
                                  cstr_len(entry.output));
        }
    }
    return emit_half();
}

PIME_EXPORT pime_status pime_on_event(const uint8_t*, uint32_t, uint8_t* out,
                                      uint32_t cap, uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    return respond(out, cap, out_len, false, false, false, false, nullptr, 0,
                   false);
}

PIME_EXPORT void pime_shutdown(void) {
    g_enabled = true;
    g_inline_composing = false;
    g_chinese_quotes = true;
    g_braces = kBraceAscii;
    g_multi_char = true;
    g_mode = kSmart;
}

PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"
