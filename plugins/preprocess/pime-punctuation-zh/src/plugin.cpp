/*
 * pime-punctuation-zh: decide and emit Chinese punctuation.
 *
 * mode:
 *   - smart (default): read surrounding_before/after from frame.context and
 *     pick full-width for Chinese prose, half-width for strict ASCII formats;
 *   - full: always convert;
 *   - half: never convert (the host types the key as ASCII).
 *
 * Other settings:
 *   - braces:  "{ }" -> full-width braces (default) or corner brackets "「」";
 *   - multi_char: "^" -> "……", "_" -> "——" (multi-character output);
 *   - quotes: chinese (alternating “ ” / ‘ ’) or straight (pass through).
 *
 * State: { quote_open: bool } so quotes alternate across calls.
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

bool g_enabled = true;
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

bool is_v_calc_composition(const char* comp, uint32_t comp_len) {
    if (!comp || comp_len == 0) return false;
    if (comp[0] != 'v' && comp[0] != 'V') return false;
    for (uint32_t i = 1; i < comp_len; ++i) {
        if (comp[i] == ' ' || comp[i] == '\'') continue;
        return !ascii_alpha(comp[i]);
    }
    return true; /* bare "v" or "V" allows starting v-expression (e.g. "v-5", "v.5", "v(2)") */
}

bool blocked_action(const char* action, uint32_t len) {
    return text_equal(action, len, "space") || text_equal(action, len, "enter") ||
           text_equal(action, len, "escape") ||
           text_equal(action, len, "backspace") ||
           text_equal(action, len, "tab") || text_equal(action, len, "delete") ||
           text_equal(action, len, "pageup") ||
           text_equal(action, len, "pagedown") ||
           text_equal(action, len, "left") || text_equal(action, len, "right") ||
           text_equal(action, len, "up") || text_equal(action, len, "down") ||
           text_equal(action, len, "home") || text_equal(action, len, "end");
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

pime_status respond(uint8_t* out, uint32_t cap, uint32_t* out_len, bool quote,
                    bool quote_valid, bool squote, bool squote_valid,
                    const char* text, uint32_t text_len,
                    bool handled, bool precommit = false) {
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
    w.map(0);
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
    const char* sp_keys = nullptr;
    uint32_t sp_keys_len = 0;
    span_text(frame.workspace_value("plugin/pime-shuangpin-standard/keys"),
              &sp_keys, &sp_keys_len);

    /* A mark typed while a preedit is active must first commit that preedit:
     * ask the core to replay the key after a synthetic Space commit. */
    {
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
            if (is_v_calc_composition(comp, comp_len)) {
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
    if (!g_enabled || (!is_text && !is_key) || g_mode == kHalf)
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);

    bool literal = false;
    if (frame.event.boolean("literal", &literal) && literal)
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, nullptr, 0, false);

    uint64_t modifiers = 0;
    if (frame.event.uint("modifiers", &modifiers) && (modifiers & ~1ull) != 0)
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
        if (is_v_calc_composition(composition, composition_len)) {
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

    /* smart: the caret's neighbourhood decides; full: always convert. */
    const char* before = "";
    uint32_t before_len = 0;
    if (!frame.context.text("surrounding_before", &before, &before_len)) {
        before = "";
        before_len = 0;
    }
    const char* after = "";
    uint32_t after_len = 0;
    if (!frame.context.text("surrounding_after", &after, &after_len)) {
        after = "";
        after_len = 0;
    }
    auto full_width = [&]() -> bool {
        if (g_mode == kFull) return true;
        const punct::Mark decision =
            punct::decide(input, before, before_len, after, after_len);
        if (decision != punct::kContext) return decision == punct::kFull;
        return punct::prefers_full_width(before, before_len, after, after_len);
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
            return respond(out, cap, out_len, quote_open, has_quote,
                           squote_open, has_squote, nullptr, 0, false);
        if (input == '"') {
            const char* text = quote_open ? "”" : "“";
            return respond(out, cap, out_len, !quote_open, true, squote_open,
                           has_squote, text, 3, true);
        }
        const char* text = squote_open ? "’" : "‘";
        return respond(out, cap, out_len, quote_open, has_quote, !squote_open,
                       true, text, 3, true);
    }

    if ((input == '{' || input == '}') && g_braces != kBraceAscii &&
        full_width()) {
        const char* text = nullptr;
        if (g_braces == kBraceCorner)
            text = input == '{' ? "「" : "」";
        else
            text = input == '{' ? "｛" : "｝";
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, text, 3, true);
    }

    if (g_multi_char && input == '^' && full_width())
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, "……", 6, true);
    if (g_multi_char && input == '_' && full_width())
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, "——", 6, true);

    for (const Mapping& entry : kMappings) {
        if (entry.input != input) continue;
        if (!full_width())
            return respond(out, cap, out_len, quote_open, has_quote,
                           squote_open, has_squote, nullptr, 0, false);
        return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                       has_squote, entry.output, cstr_len(entry.output), true);
    }
    if (g_mode == kFull) {
        for (const Mapping& entry : kFullOnlyMappings) {
            if (entry.input != input) continue;
            return respond(out, cap, out_len, quote_open, has_quote,
                           squote_open, has_squote, entry.output,
                           cstr_len(entry.output), true);
        }
    }
    return respond(out, cap, out_len, quote_open, has_quote, squote_open,
                   has_squote, nullptr, 0, false);
}

PIME_EXPORT pime_status pime_on_event(const uint8_t*, uint32_t, uint8_t* out,
                                      uint32_t cap, uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    return respond(out, cap, out_len, false, false, false, false, nullptr, 0,
                   false);
}

PIME_EXPORT void pime_shutdown(void) {
    g_enabled = true;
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
