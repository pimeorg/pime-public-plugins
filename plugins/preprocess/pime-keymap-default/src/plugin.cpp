/*
 * pime-keymap-default: maps control key events to chain-wide actions.
 *
 * Text keys are passed through untouched; parse plugins read event.text
 * directly. The plugin is stateless and only writes the workspace key
 * "action" (prefixed by the core with plugin/pime-keymap-default/).
 */
#include <pime/plugin_api.h>

#include <pimeplug/memory.hpp>

#include <pimeplug/cbor.hpp>

using namespace pimeplug;

namespace {

constexpr uint32_t kScratchBytes = 16384;
alignas(8) uint8_t g_scratch[kScratchBytes];

constexpr uint64_t kModShift = 1u << 0;
constexpr uint64_t kModCtrl = 1u << 1;
constexpr uint64_t kModAlt = 1u << 2;
constexpr uint64_t kModMeta = 1u << 3;

constexpr uint64_t kKeyBackspace = 8;
constexpr uint64_t kKeyTab = 9;
constexpr uint64_t kKeyEnter = 13;
constexpr uint64_t kKeyShift = 16;
constexpr uint64_t kKeyCapsLock = 20;
constexpr uint64_t kKeyEscape = 27;
constexpr uint64_t kKeySpace = 32;
constexpr uint64_t kKeyPageUp = 33;
constexpr uint64_t kKeyPageDown = 34;
constexpr uint64_t kKeyEnd = 35;
constexpr uint64_t kKeyHome = 36;
constexpr uint64_t kKeyLeft = 37;
constexpr uint64_t kKeyUp = 38;
constexpr uint64_t kKeyRight = 39;
constexpr uint64_t kKeyDown = 40;
constexpr uint64_t kKeyDelete = 46;
constexpr uint64_t kKeyDigitFirst = 48;
constexpr uint64_t kKeyDigitLast = 57;
constexpr uint64_t kKeyAdd = 107;       /* numpad + */
constexpr uint64_t kKeySubtract = 109;  /* numpad - */
constexpr uint64_t kKeyOemPlus = 187;   /* = / + */
constexpr uint64_t kKeyOemMinus = 189;  /* - / _ */
constexpr uint64_t kKeyBacktick = 192;

bool g_space_selects = true;
bool g_candidate_keys = true;
bool g_number_selects = true;
bool g_inline_digits = false;
bool g_minus_equal_paging = true;

/* Navigation and paging only become actions while a chain has candidates;
 * candidates-format decides whether the action is consumed. Digits keep their
 * text too, so an editor without a composition still receives them. */
const char* action_for(uint64_t keycode, bool shifted) {
    switch (keycode) {
        case kKeyBackspace: return "backspace";
        case kKeyTab: return shifted ? "prev_syllable" : "tab";
        case kKeyEnter: return "enter";
        case kKeyEscape: return "escape";
        case kKeySpace: return "space";
        case kKeyDelete: return "delete";
        case kKeyShift: return "shift";
        case kKeyCapsLock: return "capslock";
        case kKeyBacktick: return shifted ? nullptr : "backtick";
        default: return nullptr;
    }
}
const char* candidate_action_for(uint64_t keycode, bool shifted) {
    switch (keycode) {
        case kKeyLeft: return "left";
        case kKeyRight: return "right";
        case kKeyUp: return "up";
        case kKeyDown: return "down";
        case kKeyPageUp: return "pageup";
        case kKeyPageDown: return "pagedown";
        /* Unshifted minus/equal (and numpad -/+ while composing) page like
         * PageUp/PageDown; Shift+- ('_') and Shift+= ('+') stay punctuation. */
        case kKeyOemMinus:
        case kKeySubtract:
            return (!shifted && g_minus_equal_paging) ? "pageup" : nullptr;
        case kKeyOemPlus:
        case kKeyAdd:
            return (!shifted && g_minus_equal_paging) ? "pagedown" : nullptr;
        case kKeyHome: return "home";
        case kKeyEnd: return "end";
        default: return nullptr;
    }
}

char alt_symbol_for_key(uint64_t keycode, bool shifted) {
    if (keycode >= kKeyDigitFirst && keycode <= kKeyDigitLast) {
        static const char kShiftedDigits[10] = {
            ')', '!', '@', '#', '$', '%', '^', '&', '*', '('};
        return shifted ? kShiftedDigits[keycode - kKeyDigitFirst]
                       : static_cast<char>('0' + (keycode - kKeyDigitFirst));
    }
    if (keycode >= 96 && keycode <= 105) {
        return static_cast<char>('0' + (keycode - 96));
    }
    switch (keycode) {
        case kKeySpace: return ' ';
        case kKeyEnter: return '\n';
        case kKeyTab: return '\t';
        case 106: return '*';
        case kKeyAdd: return '+';
        case kKeySubtract: return '-';
        case 110: return '.';
        case 111: return '/';
        case 186: return shifted ? ':' : ';';
        case kKeyOemPlus: return shifted ? '+' : '=';
        case 188: return shifted ? '<' : ',';
        case kKeyOemMinus: return shifted ? '_' : '-';
        case 190: return shifted ? '>' : '.';
        case 191: return shifted ? '?' : '/';
        case kKeyBacktick: return shifted ? '~' : '`';
        case 219: return shifted ? '{' : '[';
        case 220: return shifted ? '|' : '\\';
        case 221: return shifted ? '}' : ']';
        case 222: return shifted ? '"' : '\'';
        default: return 0;
    }
}

pime_status respond(uint8_t* out, uint32_t cap, uint32_t* out_len,
                    const char* action, int digit = -1,
                    int inline_digit = -1,
                    const char* inline_text = nullptr,
                    uint32_t inline_text_len = 0) {
    Writer w(out, cap);
    w.map(4);
    w.key("state");
    w.map(0);
    w.key("workspace");
    uint32_t fields = 0;
    if (action) ++fields;
    if (digit >= 0) ++fields;
    if (inline_digit >= 0 && inline_digit <= 9) ++fields;
    if (inline_text && inline_text_len > 0) ++fields;
    w.map(fields);
    if (action) {
        w.key("action");
        w.text(action);
    }
    if (digit >= 0) {
        w.key("digit");
        w.u64(static_cast<uint64_t>(digit));
    }
    if (inline_digit >= 0 && inline_digit <= 9) {
        char dch[2] = {static_cast<char>('0' + inline_digit), 0};
        w.key("inline_digit");
        w.text(dch, 1);
    }
    if (inline_text && inline_text_len > 0) {
        w.key("inline_text");
        w.text(inline_text, inline_text_len);
    }
    w.key("handled");
    /* Mapping a key is not consuming it: parse/format decide whether the
     * action is used, so unmatched keys still reach the editor. */
    w.boolean(false);
    w.key("commands");
    w.array(0);
    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

}  // namespace

extern "C" {

PIME_EXPORT pime_status pime_init(const uint8_t* config, uint32_t len) {
    g_space_selects = true;
    g_candidate_keys = true;
    g_number_selects = true;
    g_inline_digits = false;
    g_minus_equal_paging = true;
    if (!config || !len) return PIME_OK;
    MapView root = MapView::of(Span{config, config + len});
    if (!root.valid) return PIME_INVALID;
    MapView settings = MapView::of(root.get("settings"));
    if (settings.valid) {
        bool value = true;
        if (settings.boolean("space_selects_candidate", &value))
            g_space_selects = value;
        if (settings.boolean("candidate_keys", &value)) g_candidate_keys = value;
        if (settings.boolean("number_selects_candidate", &value))
            g_number_selects = value;
        if (settings.boolean("inline_digits", &value))
            g_inline_digits = value;
        if (settings.boolean("minus_equal_paging", &value))
            g_minus_equal_paging = value;
    }
    return PIME_OK;
}

PIME_EXPORT pime_status pime_process(const uint8_t* in, uint32_t in_len,
                                     uint8_t* out, uint32_t cap,
                                     uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;

    const char* type = nullptr;
    uint32_t type_len = 0;
    if (!frame.event.text("type", &type, &type_len) ||
        !Frame::equal(type, type_len, "key", 3))
        return respond(out, cap, out_len, nullptr);

    uint64_t action = 0;
    if (frame.event.uint("action", &action) && action != 0)
        return respond(out, cap, out_len, nullptr);

    uint64_t keycode = 0;
    if (!frame.event.uint("keycode", &keycode))
        return respond(out, cap, out_len, nullptr);

    uint64_t modifiers = 0;
    frame.event.uint("modifiers", &modifiers);
    if (modifiers & (kModCtrl | kModAlt | kModMeta)) {
        /* Ctrl+Left / Ctrl+Right jump across Pinyin syllables in 1 keystroke. */
        if (g_candidate_keys && modifiers == kModCtrl &&
            (keycode == kKeyLeft || keycode == kKeyRight)) {
            return respond(out, cap, out_len,
                           keycode == kKeyLeft ? "prev_syllable" : "next_syllable");
        }
        /* Alt + function keys (Space, Enter, Tab, -/=, `), digits (0..9 &
         * Numpad 0..9), and ASCII symbols/operators unconditionally place
         * their literal character inline into an active composition instead
         * of committing, paging, filtering, or converting to full-width. */
        if ((modifiers & kModAlt) != 0 &&
            (modifiers & (kModCtrl | kModMeta)) == 0) {
            const bool alt_shifted = (modifiers & kModShift) != 0;
            const char* alt_txt = nullptr;
            uint32_t alt_txt_len = 0;
            const bool has_alt_txt =
                frame.event.text("text", &alt_txt, &alt_txt_len) &&
                alt_txt_len == 1 &&
                (alt_txt[0] == ' ' || alt_txt[0] == '\n' ||
                 alt_txt[0] == '\t' ||
                 (static_cast<unsigned char>(alt_txt[0]) > 0x20 &&
                  static_cast<unsigned char>(alt_txt[0]) < 0x7F));
            if (!alt_shifted &&
                keycode >= kKeyDigitFirst && keycode <= kKeyDigitLast) {
                const int d = static_cast<int>(keycode - kKeyDigitFirst);
                const char dch = static_cast<char>('0' + d);
                return respond(out, cap, out_len, nullptr, -1, d, &dch, 1);
            }
            if (keycode >= 96 && keycode <= 105) {
                const int d = static_cast<int>(keycode - 96);
                const char dch = static_cast<char>('0' + d);
                return respond(out, cap, out_len, nullptr, -1, d, &dch, 1);
            }
            char sym = alt_symbol_for_key(keycode, alt_shifted);
            if (has_alt_txt && keycode != kKeySpace && keycode != kKeyEnter &&
                keycode != kKeyTab) {
                const char c = alt_txt[0];
                const bool is_alpha =
                    (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
                if (!is_alpha) {
                    const char unshifted_sym = alt_symbol_for_key(keycode, false);
                    if (sym == 0 || !alt_shifted || c != unshifted_sym) {
                        sym = c;
                    }
                }
            }
            if (sym != 0) {
                const int idig = (sym >= '0' && sym <= '9') ? (sym - '0') : -1;
                return respond(out, cap, out_len, nullptr, -1, idig, &sym, 1);
            }
        }
        return respond(out, cap, out_len, nullptr);
    }

    const char* text = nullptr;
    uint32_t text_len = 0;
    const bool has_printable =
        frame.event.text("text", &text, &text_len) && text_len > 0 &&
        static_cast<unsigned char>(text[0]) > 0x20 &&
        static_cast<unsigned char>(text[0]) != 0x7F;
    const bool ascii_nav_collision =
        has_printable &&
        ((keycode >= kKeyPageUp && keycode <= kKeyDown) ||
         keycode == kKeyDelete ||
         (keycode == kKeyAdd && text[0] != '+') ||
         (keycode == kKeySubtract && text[0] != '-'));

    const bool shifted = (modifiers & kModShift) != 0;
    const char* mapped =
        ascii_nav_collision ? nullptr : action_for(keycode, shifted);
    if (mapped && keycode == kKeySpace && !g_space_selects) mapped = nullptr;
    if (!mapped && g_candidate_keys && !ascii_nav_collision)
        mapped = candidate_action_for(keycode, shifted);
    int digit = -1;
    int inline_digit = -1;
    /* Default (!g_inline_digits): top-row 1..9 selects candidate slots 1..9,
     * while Numpad 0..9 (96..105), Alt+0..9, and top-row '0' directly mix
     * inline digits into the active composition without committing!
     * Optional g_inline_digits mode: top-row 0..9 mixes inline digits while
     * Numpad 1..9 and Alt+1..9 select candidate slots. */
    if (!mapped && !shifted) {
        if (!g_inline_digits) {
            if (g_number_selects &&
                keycode > kKeyDigitFirst && keycode <= kKeyDigitLast &&
                (!has_printable || (text[0] >= '1' && text[0] <= '9'))) {
                mapped = "digit";
                digit = static_cast<int>(keycode - kKeyDigitFirst);
            } else if (keycode >= 96 && keycode <= 105 &&
                       (!has_printable || (text[0] >= '0' && text[0] <= '9'))) {
                inline_digit = static_cast<int>(keycode - 96);
            }
        } else if (g_number_selects && keycode >= 97 && keycode <= 105 &&
                   (!has_printable || (text[0] >= '1' && text[0] <= '9'))) {
            mapped = "digit";
            digit = static_cast<int>(keycode - 97) + 1;
        }
    }
    return respond(out, cap, out_len, mapped, digit, inline_digit);
}

PIME_EXPORT pime_status pime_on_event(const uint8_t*, uint32_t, uint8_t* out,
                                      uint32_t cap, uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    return respond(out, cap, out_len, nullptr);
}

PIME_EXPORT void pime_shutdown(void) {
    g_space_selects = true;
    g_candidate_keys = true;
    g_number_selects = true;
    g_inline_digits = false;
    g_minus_equal_paging = true;
}
PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"
