/*
 * pime-cangjie-parse: accumulate a Cangjie letter code and own the composition
 * lifecycle.
 *
 * State: { buf: text } — the code letters typed so far (max 5 by default).
 * Workspace out: code (text).
 * Workspace in: keymap action.
 *
 * Full-code overflow protection (满码再敲):
 *   - When the code reaches `max_code` and another letter arrives, auto-commit
 *     the top candidate from `cangjie.dict` and start a new composition with
 *     that letter.
 *   - When the full code has no match (空码), keep the current code intact and
 *     emit a `beep` with `handled = true` so TSF never swallows keys into a
 *     deadlock.
 */
#include <pime/plugin_api.h>

#include <pimeplug/memory.hpp>

#include <pimeplug/asset.hpp>
#include <pimeplug/cbor.hpp>
#include <pimeplug/commands.hpp>
#include <pimeplug/dict.hpp>

using namespace pimeplug;

namespace {

constexpr uint32_t kScratchBytes = 16384;
constexpr uint32_t kMaxCode = 8;
constexpr uint32_t kMaxDictBytes = 65536;
alignas(8) uint8_t g_scratch[kScratchBytes];
alignas(8) uint8_t g_dict[kMaxDictBytes];
uint32_t g_dict_len = 0;
bool g_dict_loaded = false;

uint32_t g_max_code = 5;
bool g_auto_commit = true;

bool text_is(const char* text, uint32_t len, const char* expected) {
    return text && len == cstr_len(expected) &&
           Frame::equal(text, len, expected, len);
}

bool load_dict() {
    if (g_dict_loaded) return g_dict_len > 0;
    g_dict_loaded = true;
    AssetHandle handle;
    if (!asset_open("cangjie.dict", &handle)) return false;
    uint32_t size = 0;
    bool ok = asset_size(handle, &size) && size > 0 && size + 64 <= sizeof(g_dict);
    if (ok) {
        uint32_t got = 0;
        ok = asset_read(handle, 0, size, g_dict, sizeof(g_dict), &got) && got > 0;
        if (ok) g_dict_len = got;
    }
    asset_close(handle);
    return ok;
}

uint32_t load_buffer(const Frame& frame, char* buffer) {
    MapView state = MapView::of(frame.root.get("state"));
    const char* text = nullptr;
    uint32_t len = 0;
    if (!state.valid || !state.text("buf", &text, &len)) return 0;
    if (len > kMaxCode) len = kMaxCode;
    for (uint32_t i = 0; i < len; ++i) buffer[i] = text[i];
    return len;
}

/* Finds the top candidate for `code`: highest-frequency exact match first,
 * falling back to highest-frequency prefix completion if any. */
bool best_candidate(const char* code, uint32_t len, const char** text,
                    uint32_t* text_len) {
    if (len == 0 || !load_dict()) return false;
    Dict dict;
    dict.load(reinterpret_cast<const char*>(g_dict), g_dict_len);
    uint32_t best_freq = 0;
    const char* best_text = nullptr;
    uint32_t best_len = 0;
    dict.match(code, len, [&](const DictEntry& entry) {
        if (!best_text || entry.freq > best_freq) {
            best_freq = entry.freq;
            best_text = entry.text;
            best_len = entry.text_len;
        }
    });
    if (!best_text) {
        dict.prefix(code, len, [&](const DictEntry& entry) {
            if (!best_text || entry.freq > best_freq) {
                best_freq = entry.freq;
                best_text = entry.text;
                best_len = entry.text_len;
            }
        });
    }
    if (!best_text) return false;
    if (text) *text = best_text;
    if (text_len) *text_len = best_len;
    return true;
}

struct AppendResult {
    bool changed = false;
    bool beep = false;
    const char* commit_text = nullptr;
    uint32_t commit_len = 0;
};

/* Appends lowercase letters; when full, pushes top candidate and starts a new
 * character, or keeps the full code and beeps if there is no match. */
AppendResult append(char* buffer, uint32_t* len, const char* text,
                    uint32_t text_len) {
    AppendResult result;
    for (uint32_t i = 0; i < text_len; ++i) {
        char c = text[i];
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        if (c < 'a' || c > 'z') continue;
        if (*len >= g_max_code) {
            const char* pushed = nullptr;
            uint32_t pushed_len = 0;
            if (!g_auto_commit ||
                !best_candidate(buffer, *len, &pushed, &pushed_len)) {
                result.beep = true;
                break;
            }
            result.commit_text = pushed;
            result.commit_len = pushed_len;
            *len = 0;
        }
        buffer[(*len)++] = c;
        result.changed = true;
    }
    return result;
}

pime_status respond(uint8_t* out, uint32_t cap, uint32_t* out_len,
                    const char* buffer, uint32_t len, bool handled,
                    bool commit_phase, const char* commit_text = nullptr,
                    uint32_t commit_len = 0, bool beep = false) {
    Writer w(out, cap);
    w.map(4);
    w.key("state");
    w.map(1);
    w.key("buf");
    /* On a commit the composition is gone, but the workspace still carries the
     * pre-commit code so format can resolve the selection. A push keeps
     * composing the new code. */
    w.text(buffer, commit_phase ? 0 : len);

    w.key("workspace");
    w.map(1);
    w.key("code");
    w.text(buffer, len);

    w.key("handled");
    w.boolean((commit_text || beep) ? true : handled);

    w.key("commands");
    if (commit_text) {
        w.array(len > 0 ? 2 : 1);
        cmd_commit(w, commit_text, commit_len);
        if (len > 0) cmd_set_composition(w, buffer, len, len);
    } else if (commit_phase) {
        w.array(0);
    } else if (len > 0) {
        w.array(beep ? 2 : 1);
        cmd_set_composition(w, buffer, len, len);
        if (beep) cmd_beep(w);
    } else if (handled || beep) {
        /* The composition is gone: finish it in the editor and drop the bar. */
        w.array(beep ? 3 : 2);
        cmd_set_composition(w, "", 0, 0);
        cmd_hide_candidates(w);
        if (beep) cmd_beep(w);
    } else {
        w.array(0);
    }

    *out_len = w.size();
    return w.ok() ? PIME_OK : PIME_BUFFER_TOO_SMALL;
}

}  // namespace

extern "C" {

PIME_EXPORT pime_status pime_init(const uint8_t* config, uint32_t len) {
    g_max_code = 5;
    g_auto_commit = true;
    g_dict_loaded = false;
    g_dict_len = 0;
    if (!config || !len) return PIME_OK;
    MapView root = MapView::of(Span{config, config + len});
    MapView settings = MapView::of(root.get("settings"));
    if (!settings.valid) return PIME_OK;
    uint64_t value = 0;
    if (settings.uint("max_code", &value) && value >= 1 && value <= kMaxCode)
        g_max_code = static_cast<uint32_t>(value);
    bool flag = true;
    if (settings.boolean("auto_commit", &flag)) g_auto_commit = flag;
    return PIME_OK;
}

PIME_EXPORT pime_status pime_process(const uint8_t* in, uint32_t in_len,
                                     uint8_t* out, uint32_t cap,
                                     uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;

    char buffer[kMaxCode];
    uint32_t len = load_buffer(frame, buffer);
    bool handled = false;
    bool beep = false;
    const char* commit_text = nullptr;
    uint32_t commit_len = 0;

    const char* type = nullptr;
    uint32_t type_len = 0;
    const bool has_type = frame.event.text("type", &type, &type_len);
    const bool is_key = has_type && text_is(type, type_len, "key");
    const bool is_text = has_type && text_is(type, type_len, "text");
    const bool is_candidate =
        has_type && text_is(type, type_len, "candidate");

    /* `reset` cancels the composition: drop the buffer and tell the host to
     * finish the preedit and close the candidate bar. */
    if (has_type && text_is(type, type_len, "reset"))
        return respond(out, cap, out_len, buffer, 0, true, false);

    const char* action = nullptr;
    uint32_t action_len = 0;
    span_text(frame.workspace_value("plugin/pime-keymap-default/action"),
              &action, &action_len);

    bool commit_phase = false;
    if (is_candidate) {
        /* The candidate is being committed: clear the state, but keep the code
         * in the workspace so format can resolve the selection. */
        commit_phase = true;
    } else if (is_key || is_text) {
        if (text_is(action, action_len, "backspace")) {
            /* Empty buffer: let the editor delete the committed text. */
            if (len > 0) {
                --len;
                handled = true;
            }
        } else if (text_is(action, action_len, "escape")) {
            len = 0;
            handled = true;
        } else if (text_is(action, action_len, "pageup") ||
                   text_is(action, action_len, "pagedown") ||
                   text_is(action, action_len, "up") ||
                   text_is(action, action_len, "down") ||
                   text_is(action, action_len, "left") ||
                   text_is(action, action_len, "right") ||
                   text_is(action, action_len, "home") ||
                   text_is(action, action_len, "end")) {
            if (len > 0) handled = true;
        } else if (text_is(action, action_len, "space") ||
                   text_is(action, action_len, "enter") ||
                   text_is(action, action_len, "shift") ||
                   (text_is(action, action_len, "digit") && len > 0)) {
            /* format commits the highlighted candidate on these keys. */
            commit_phase = true;
        } else {
            const char* text = nullptr;
            uint32_t text_len = 0;
            if (frame.event_text(&text, &text_len)) {
                AppendResult appended = append(buffer, &len, text, text_len);
                handled = appended.changed || appended.beep;
                beep = appended.beep;
                commit_text = appended.commit_text;
                commit_len = appended.commit_len;
            }
        }
    }

    return respond(out, cap, out_len, buffer, len, handled, commit_phase,
                   commit_text, commit_len, beep);
}

PIME_EXPORT pime_status pime_on_event(const uint8_t* in, uint32_t in_len,
                                      uint8_t* out, uint32_t cap,
                                      uint32_t* out_len) {
    if (!out_len) return PIME_INVALID;
    Frame frame;
    if (!frame.parse(in, in_len)) return PIME_CORRUPT;
    char buffer[kMaxCode];
    const uint32_t len = load_buffer(frame, buffer);
    return respond(out, cap, out_len, buffer, len, false, false);
}

PIME_EXPORT void pime_shutdown(void) {
    g_max_code = 5;
    g_auto_commit = true;
    g_dict_loaded = false;
    g_dict_len = 0;
}

PIME_EXPORT uint32_t pime_scratch_ptr(void) {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(g_scratch));
}

PIME_EXPORT uint32_t pime_scratch_cap(void) { return kScratchBytes; }

}  // extern "C"
