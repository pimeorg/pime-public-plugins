/*
 * pime-candidates-format: candidate display, paging, selection and commit.
 *
 * Reads the first non-empty candidate array written earlier in the chain and
 * turns it into host commands. Paging state survives calls, so PageUp/PageDown
 * (and the arrow aliases) move through a long list while digits select inside
 * the visible page. Comments (annotation) and labels (selection key) are
 * emitted per item; a candidate may supply `comment` or `pinyin` for the
 * annotation. Writes "committed" (plus `committed_raw` / `selected_index`) so
 * learn/user-dict plugins can observe the selection in the same chain call.
 *
 * Dynamic buffers throughout: no fixed combined-commit or candidate count cap.
 */
#include <pime/plugin_api.h>

#include <pimeplug/memory.hpp>

#include <pimeplug/cbor.hpp>
#include <pimeplug/commands.hpp>
#include <pimeplug/workspace.hpp>

using namespace pimeplug;

namespace {

constexpr uint32_t kScratchBytes = 32768;

/* Paging keys that also carry text: in a v-mode expression they are
 * operators, not paging. */
constexpr uint64_t kKeyAdd = 107;
constexpr uint64_t kKeySubtract = 109;
constexpr uint64_t kKeyOemPlus = 187;
constexpr uint64_t kKeyOemMinus = 189;

alignas(8) uint8_t g_scratch[kScratchBytes];
DynBuf<char> g_combined;

uint32_t g_page_size = 5;
enum EnterAction { kEnterRaw = 0, kEnterCandidate = 1, kEnterClear = 2 };
int g_enter_action = kEnterRaw;
bool g_commit_on_enter = true;
bool g_commit_raw = true;
bool g_show_labels = true;
bool g_show_comments = true;

/* Special candidates come first: they are a merged view of the ranked list
 * (dates keep the ordinary first candidate), so preferring them never hides
 * anything the other arrays hold. */
const char* const kCandidateSources[] = {
    /* Traditional Chinese converter sits above neural-context so toggling
     * pime-hans-hant ON converts V4/V5 candidates cleanly (when OFF it emits 0). */
    "pime-hans-hant",
    /* V5 End-to-End Neural + PDI1 Lexicon engine (merges shortcuts, dates & u-shape). */
    "pime-neural-context",
    "pime-shape-translate",
    "pime-shortcuts",
    "pime-english-translate",
    "pime-special-candidates",
    "pime-pinyin-rank",
    "pime-rank-default",
    "pime-pinyin-translate",
    "pime-wubi-translate",
    "pime-cangjie-translate",
    "pime-t9-translate",
    "pime-emoji-suggest",
    "pime-clip-code",
    "pime-predict-context",
    "pime-handwriting-ncnn",
    "pime-speech-ncnn",
};

const char* const kRawSources[] = {
    "pime-pinyin-parse", "pime-wubi-parse", "pime-cangjie-parse",
    "pime-t9-parse",     "pime-english-parse",
};
const char* const kRawKeys[] = {"raw", "code", "code", "raw", "raw"};
constexpr uint32_t kRawSourceCount = 5;

/* Accepts both CBOR text (major 3, WASM plugins) and bytes (major 2, Lua plugins). */
bool span_str(Span s, const char** out, uint32_t* len) {
    if (!s.valid() || (s.major() != 3 && s.major() != 2)) return false;
    const uint8_t* p = s.p;
    uint8_t major = 0;
    uint64_t n = 0;
    if (!read_head(&p, s.e, &major, &n)) return false;
    if (n > static_cast<uint64_t>(s.e - p)) return false;
    if (out) *out = reinterpret_cast<const char*>(p);
    if (len) *len = static_cast<uint32_t>(n);
    return true;
}

bool same(const char* text, uint32_t len, const char* expected) {
    return text && len == cstr_len(expected) &&
           Frame::equal(text, len, expected, len);
}

bool raw_has_code_char(const char* raw, uint32_t len) {
    if (!raw) return false;
    for (uint32_t i = 0; i < len; ++i) {
        const char c = raw[i];
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '_' || c == '-' || c == '.' || c == '/') {
            return true;
        }
    }
    return false;
}

ArrayView find_candidates(const Frame& frame) {
    for (const char* id : kCandidateSources) {
        WorkspaceKey key = full_key(id, "candidates");
        ArrayView array = ArrayView::of(frame.workspace_value(key.text));
        if (array.valid && array.count > 0) return array;
    }
    return ArrayView{};
}

bool raw_text(const Frame& frame, const char** text, uint32_t* len) {
    for (uint32_t i = 0; i < kRawSourceCount; ++i) {
        WorkspaceKey key = full_key(kRawSources[i], kRawKeys[i]);
        if (span_text(frame.workspace_value(key.text), text, len)) return true;
    }
    return false;
}

uint32_t read_page(const Frame& frame) {
    MapView state = MapView::of(frame.root.get("state"));
    uint64_t value = 0;
    if (state.valid && state.uint("page", &value))
        return static_cast<uint32_t>(value);
    return 0;
}

struct Reply {
    bool handled = false;
    /* 0 none, 1 show, 2 hide, 3 commit, 4 clear, 5 partial, 6 inline_append */
    uint8_t command = 0;
    ArrayView candidates{};
    uint32_t page = 0;
    /* Page size for this call (context override wins over the setting). */
    uint32_t page_size = 0;
    const char* committed = nullptr;
    uint32_t committed_len = 0;
    bool committed_raw = false;
    bool has_selected = false;
    uint32_t selected_index = 0;
    uint32_t partial_consumed = 0;
    char inline_ch[4] = {};
    uint32_t inline_len = 0;
};

void write_items(Writer& w, const Reply& reply) {
    const uint32_t total = static_cast<uint32_t>(reply.candidates.count);
    const uint32_t page_size = reply.page_size ? reply.page_size : g_page_size;
    const uint64_t start64 =
        static_cast<uint64_t>(reply.page) * static_cast<uint64_t>(page_size);
    const uint32_t start =
        start64 > total ? total : static_cast<uint32_t>(start64);
    uint32_t shown = total - start;
    if (shown > page_size) shown = page_size;

    cmd_show_candidates_begin(w, shown);
    auto cursor = reply.candidates.cursor();
    for (uint32_t i = 0; i < start; ++i) cursor.next(nullptr);
    for (uint32_t i = 0; i < shown; ++i) {
        MapView item = cursor.map();
        const char* text = "";
        uint32_t text_len = 0;
        const char* comment = nullptr;
        uint32_t comment_len = 0;
        const char* pinyin = nullptr;
        uint32_t pinyin_len = 0;
        if (item.valid) {
            auto mc = item.cursor();
            const char* k = nullptr;
            uint32_t klen = 0;
            Span v;
            while (mc.next(&k, &klen, &v)) {
                if (klen == 4 && k[0] == 't' && Frame::equal(k, 4, "text", 4)) {
                    span_str(v, &text, &text_len);
                } else if (g_show_comments && klen == 7 && k[0] == 'c' &&
                           Frame::equal(k, 7, "comment", 7)) {
                    span_str(v, &comment, &comment_len);
                } else if (g_show_comments && klen == 6 && k[0] == 'p' &&
                           Frame::equal(k, 6, "pinyin", 6)) {
                    span_str(v, &pinyin, &pinyin_len);
                }
            }
        }
        if (!comment && pinyin) {
            comment = pinyin;
            comment_len = pinyin_len;
        }
        char label[2] = {0, 0};
        uint32_t label_len = 0;
        if (g_show_labels && i < 9) {
            label[0] = static_cast<char>('1' + i);
            label_len = 1;
        }
        cmd_candidate_item_ex(w, text, text_len, comment, comment_len, label,
                              label_len);
    }
}

pime_status respond(uint8_t* out, uint32_t cap, uint32_t* out_len,
                    const Reply& reply) {
    Writer w(out, cap);
    w.map(4);
    w.key("state");
    if (reply.page > 0) {
        w.map(1);
        w.key("page");
        w.u64(reply.page);
    } else {
        w.map(0);
    }

    w.key("workspace");
    if (reply.committed && reply.command != 5 && reply.command != 6) {
        const uint32_t ws_cnt =
            1u + (reply.committed_raw ? 1u : 0u) +
            (reply.has_selected ? 1u : 0u);
        w.map(ws_cnt);
        w.key("committed");
        w.text(reply.committed, reply.committed_len);
        if (reply.committed_raw) {
            w.key("committed_raw");
            w.boolean(true);
        }
        if (reply.has_selected) {
            w.key("selected_index");
            w.u64(reply.selected_index);
        }
    } else {
        w.map(0);
    }

    w.key("handled");
    w.boolean(reply.handled);

    w.key("commands");
    if (reply.command == 0) {
        w.array(0);
    } else if (reply.command == 4) {
        w.array(2);
        cmd_set_composition(w, "", 0, 0);
        cmd_hide_candidates(w);
    } else if (reply.command == 5) {
        w.array(1);
        w.map(3);
        w.key("type");
        w.text("partial_select");
        w.key("text");
        w.text(reply.committed, reply.committed_len);
        w.key("consumed");
        w.u64(reply.partial_consumed);
    } else if (reply.command == 6) {
        w.array(1);
        w.map(2);
        w.key("type");
        w.text("inline_append");
        w.key("text");
        w.text(reply.inline_ch, reply.inline_len);
    } else {
        w.array(1);
        if (reply.command == 1) {
            write_items(w, reply);
        } else if (reply.command == 2) {
            cmd_hide_candidates(w);
        } else {
            cmd_commit(w, reply.committed, reply.committed_len);
        }
    }

    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

}  // namespace

extern "C" {

PIME_EXPORT pime_status pime_init(const uint8_t* config, uint32_t len) {
    g_page_size = 5;
    g_enter_action = kEnterRaw;
    g_commit_on_enter = true;
    g_commit_raw = true;
    g_show_labels = true;
    g_show_comments = true;
    if (!config || !len) return PIME_OK;
    MapView root = MapView::of(Span{config, config + len});
    MapView settings = MapView::of(root.get("settings"));
    if (!settings.valid) return PIME_OK;
    uint64_t size = 0;
    if (settings.uint("page_size", &size) && size >= 1 &&
        size <= 0x7FFFFFFFull) {
        g_page_size = static_cast<uint32_t>(size);
    }
    bool value = true;
    if (settings.boolean("commit_on_enter", &value)) g_commit_on_enter = value;
    if (settings.boolean("commit_raw", &value)) g_commit_raw = value;
    if (settings.boolean("show_labels", &value)) g_show_labels = value;
    if (settings.boolean("show_comments", &value)) g_show_comments = value;
    const char* enter_text = nullptr;
    uint32_t enter_len = 0;
    if (settings.text("enter_action", &enter_text, &enter_len)) {
        if (same(enter_text, enter_len, "candidate"))
            g_enter_action = kEnterCandidate;
        else if (same(enter_text, enter_len, "clear"))
            g_enter_action = kEnterClear;
        else
            g_enter_action = kEnterRaw;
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
    frame.event.text("type", &type, &type_len);
    const bool is_key = same(type, type_len, "key");
    const bool is_text = same(type, type_len, "text");
    const bool is_candidate = same(type, type_len, "candidate");
    const bool is_partial_select = same(type, type_len, "partial_select");
    const bool is_inline_append = same(type, type_len, "inline_append");
    const bool is_replace_raw = same(type, type_len, "replace_raw");

    /* `reset` cancels the composition: drop the paging state and close the
     * candidate bar. */
    if (same(type, type_len, "reset")) {
        Reply reply;
        reply.handled = true;
        reply.command = 2;
        return respond(out, cap, out_len, reply);
    }

    const char* action = nullptr;
    uint32_t action_len = 0;
    span_text(frame.workspace_value("plugin/pime-keymap-default/action"), &action,
              &action_len);

    if (is_key && same(action, action_len, "escape")) {
        Reply reply;
        reply.handled = true;
        reply.command = 2;
        reply.page = 0;
        return respond(out, cap, out_len, reply);
    }

    const ArrayView candidates = find_candidates(frame);
    const uint32_t total = static_cast<uint32_t>(candidates.count);

    uint32_t page_size = g_page_size;
    uint64_t context_page = 0;
    if (frame.context.uint("page_size", &context_page) && context_page > 0) {
        page_size = context_page > 0x7FFFFFFFull
                        ? 0x7FFFFFFFu
                        : static_cast<uint32_t>(context_page);
    }

    uint32_t page = read_page(frame);
    const uint32_t last_page = total == 0 ? 0 : (total - 1) / page_size;
    if (page > last_page) page = last_page;

    Reply reply;
    reply.candidates = candidates;
    reply.page = page;
    reply.page_size = page_size;

    const char* raw = nullptr;
    uint32_t raw_len = 0;
    const bool has_raw = raw_text(frame, &raw, &raw_len) && raw_len > 0;
    const char* typed = nullptr;
    uint32_t typed_len = 0;
    const bool has_typed =
        span_text(frame.workspace_value("plugin/pime-pinyin-parse/typed"),
                  &typed, &typed_len) &&
        typed_len > 0;
    const char* locked = nullptr;
    uint32_t locked_len = 0;
    span_text(frame.workspace_value("plugin/pime-pinyin-parse/locked"), &locked,
              &locked_len);
    const bool has_composition = has_raw || locked_len > 0;
    bool sp_active = false;
    span_bool(frame.workspace_value("plugin/pime-shuangpin-standard/active"),
              &sp_active);
    const auto is_alpha_ch = [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
    };
    const bool v_lead =
        !sp_active && has_raw && raw_len == 1 && (raw[0] == 'v' || raw[0] == 'V');
    const bool v_mode =
        !sp_active && has_raw && raw_len >= 2 &&
        (raw[0] == 'v' || raw[0] == 'V') && !is_alpha_ch(raw[1]);
    uint64_t keycode = 0;
    frame.event.uint("keycode", &keycode);
    const bool v_operator_key =
        keycode == kKeyOemMinus || keycode == kKeyOemPlus ||
        keycode == kKeySubtract || keycode == kKeyAdd;
    const char* ev_text = nullptr;
    uint32_t ev_text_len = 0;
    const bool has_ev_char =
        frame.event_text(&ev_text, &ev_text_len) && ev_text_len == 1;

    bool paging_blocked = false;
    span_bool(frame.workspace_value("plugin/pime-pinyin-parse/paging_blocked"),
              &paging_blocked);

    bool paging = false;
    if (is_key && !paging_blocked && !((v_mode || v_lead) && v_operator_key)) {
        if (same(action, action_len, "pagedown") ||
            same(action, action_len, "down")) {
            if (page < last_page) {
                ++page;
                paging = true;
            } else if (has_composition && has_ev_char && ev_text[0] == '=' &&
                       (last_page == 0 || raw_has_code_char(raw, raw_len))) {
                /* Qingjian boundary passthrough: '=' when no next page exists
                 * (or inside an identifier/code token) appends literal '='. */
                reply.handled = true;
                reply.command = 6;
                reply.inline_ch[0] = '=';
                reply.inline_len = 1;
                return respond(out, cap, out_len, reply);
            } else {
                paging = true;
            }
        } else if (same(action, action_len, "pageup") ||
                   same(action, action_len, "up")) {
            if (page > 0) {
                --page;
                paging = true;
            } else if (has_composition && has_ev_char && ev_text[0] == '-') {
                /* Qingjian boundary passthrough: '-' on page 0 appends '-' into
                 * the active composition (e.g. "utf-8", "gpt-4o", "wi-fi"). */
                reply.handled = true;
                reply.command = 6;
                reply.inline_ch[0] = '-';
                reply.inline_len = 1;
                return respond(out, cap, out_len, reply);
            } else {
                paging = true;
            }
        } else if (same(action, action_len, "home")) {
            page = 0;
            paging = true;
        } else if (same(action, action_len, "end")) {
            page = last_page;
            paging = true;
        }
    }
    reply.page = page;

    const bool is_cursor_nav =
        same(action, action_len, "left") ||
        same(action, action_len, "right") ||
        same(action, action_len, "home") ||
        same(action, action_len, "end") ||
        same(action, action_len, "prev_syllable") ||
        same(action, action_len, "next_syllable") ||
        same(action, action_len, "tab");
    if ((is_key && !paging && !is_cursor_nav) || is_text ||
        is_partial_select || is_inline_append || is_replace_raw) {
        reply.page = 0;
    }
    bool is_precommit = false;
    frame.event.boolean("precommit", &is_precommit);
    uint64_t host_selected = 0;
    const bool has_host_selected =
        frame.event.uint("selected_index", &host_selected);

    bool commit = false;
    bool raw_fallback = false;
    uint64_t index = 0;
    if (is_key && same(action, action_len, "space")) {
        index = has_host_selected
                    ? host_selected
                    : static_cast<uint64_t>(page) * page_size;
        if (index >= total) index = 0;
        commit = total > 0;
        raw_fallback = !commit;
    } else if (is_key && same(action, action_len, "shift")) {
        raw_fallback = true;
    } else if (is_key && same(action, action_len, "enter")) {
        if (g_enter_action == kEnterClear) {
            reply.handled = has_composition || total > 0;
            reply.command = reply.handled ? 4 : 0;
            reply.page = 0;
            return respond(out, cap, out_len, reply);
        }
        if (g_enter_action == kEnterCandidate) {
            index = has_host_selected
                        ? host_selected
                        : static_cast<uint64_t>(page) * page_size;
            if (index >= total) index = 0;
            commit = total > 0;
            raw_fallback = !commit && g_commit_on_enter;
        } else {
            raw_fallback = g_commit_on_enter;
        }
    } else if (is_key && same(action, action_len, "digit")) {
        /* v-mode keeps digits literal: "v1234" is a number/expression, not a
         * candidate selection. English words starting with v ("vip") allow 1-9. */
        uint64_t digit = 0;
        if (!(v_mode || v_lead) &&
            span_uint(frame.workspace_value("plugin/pime-keymap-default/digit"),
                      &digit) &&
            digit >= 1 && digit <= 9) {
            const uint64_t page_start64 =
                static_cast<uint64_t>(page) * static_cast<uint64_t>(page_size);
            const uint32_t page_start =
                page_start64 > total ? total
                                     : static_cast<uint32_t>(page_start64);
            uint32_t page_shown = total - page_start;
            if (page_shown > page_size) page_shown = page_size;
            if (digit <= page_shown) {
                index = page_start + static_cast<uint32_t>(digit) - 1;
                commit = true;
            } else if (has_composition) {
                /* Qingjian out-of-range digit passthrough: when the current
                 * page shows fewer than `digit` items (e.g. 3 candidates for
                 * "gpt" and key '6' is pressed), append '6' inline ("gpt6")
                 * instead of dropping or wiping the active composition. */
                reply.handled = true;
                reply.command = 6;
                reply.inline_ch[0] = static_cast<char>('0' + digit);
                reply.inline_len = 1;
                return respond(out, cap, out_len, reply);
            }
        }
    } else if (is_candidate && frame.event.uint("index", &index)) {
        commit = index < total;
    }

    const char* text = nullptr;
    uint32_t text_len = 0;
    MapView picked_item;
    if (commit && candidates.valid && index < candidates.count) {
        picked_item = MapView::of(candidates.at(index));
    }
    if (commit && picked_item.valid && span_str(picked_item.get("text"), &text, &text_len)) {
        const char* ctext = nullptr;
        uint32_t ctext_len = 0;
        if (span_str(picked_item.get("commit_text"), &ctext, &ctext_len) &&
            ctext_len > 0) {
            text = ctext;
            text_len = ctext_len;
        }
        uint64_t consumed = 0;
        picked_item.uint("consumed", &consumed);
        if (consumed > 0 && has_raw && consumed < raw_len) {
            /* Punctuation precommit must flush the entire active composition in
             * one step rather than leaving a partial tail uncommitted. */
            if (is_precommit && index != 0 && candidates.count > 0) {
                MapView top_item = MapView::of(candidates.at(0));
                const char* top_text = nullptr;
                uint32_t top_len = 0;
                uint64_t top_cons = 0;
                top_item.uint("consumed", &top_cons);
                if (top_item.valid &&
                    span_str(top_item.get("text"), &top_text, &top_len) &&
                    (top_cons == 0 || top_cons >= raw_len)) {
                    text = top_text;
                    text_len = top_len;
                    consumed = top_cons;
                    index = 0;
                }
            }
        }
        if (consumed > 0 && has_raw && consumed < raw_len && !is_precommit) {
            reply.handled = true;
            reply.command = 5;
            reply.committed = text;
            reply.committed_len = text_len;
            reply.partial_consumed = static_cast<uint32_t>(consumed);
            reply.page = 0;
            return respond(out, cap, out_len, reply);
        }
        reply.handled = true;
        reply.command = 3;
        reply.has_selected = true;
        reply.selected_index = static_cast<uint32_t>(index);
        if (locked_len > 0) {
            g_combined.clear();
            g_combined.append(locked, locked_len);
            g_combined.append(text, text_len);
            reply.committed = g_combined.data;
            reply.committed_len = g_combined.len;
        } else {
            reply.committed = text;
            reply.committed_len = text_len;
        }
        reply.page = 0;
        return respond(out, cap, out_len, reply);
    }

    /* Raw commit: the composition is already the text the user wants (for
     * example an English word typed in Quanpin or Shuangpin). Prefer the exact
     * typed keystrokes (`typed`) when present so Shuangpin Enter/Shift commits
     * "vscode" rather than expanded Quanpin "zhongcuode". */
    const char* raw_commit = has_typed ? typed : raw;
    const uint32_t raw_commit_len = has_typed ? typed_len : raw_len;
    const bool has_raw_commit = has_typed || has_raw;
    if (raw_fallback && (g_commit_raw || same(action, action_len, "shift")) &&
        has_composition) {
        reply.handled = true;
        reply.command = 3;
        reply.committed_raw = true;
        if (locked_len > 0) {
            g_combined.clear();
            g_combined.append(locked, locked_len);
            if (has_raw_commit) {
                g_combined.append(raw_commit, raw_commit_len);
            }
            reply.committed = g_combined.data;
            reply.committed_len = g_combined.len;
        } else {
            reply.committed = has_raw_commit ? raw_commit : locked;
            reply.committed_len = has_raw_commit ? raw_commit_len : locked_len;
        }
        reply.page = 0;
        return respond(out, cap, out_len, reply);
    }

    if (total > 0 && has_composition) {
        reply.handled = true;
        reply.command = 1;
        return respond(out, cap, out_len, reply);
    }
    return respond(out, cap, out_len, reply);
}

PIME_EXPORT pime_status pime_on_event(const uint8_t*, uint32_t, uint8_t* out,
                                      uint32_t cap, uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Reply reply;
    return respond(out, cap, out_len, reply);
}

PIME_EXPORT void pime_shutdown(void) {
    g_combined.release();
    g_page_size = 5;
    g_enter_action = kEnterRaw;
    g_commit_on_enter = true;
    g_commit_raw = true;
    g_show_labels = true;
    g_show_comments = true;
}

PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"
