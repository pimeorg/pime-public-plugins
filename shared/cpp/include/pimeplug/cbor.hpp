/*
 * Minimal definite-length CBOR (RFC 8949) reader/writer for pime plugins.
 *
 * Header-only, freestanding: no STL, no exceptions, no allocation. Every
 * accessor takes a value span produced by the core frame; nothing here owns
 * memory.
 */
#ifndef PIMEPLUG_CBOR_HPP
#define PIMEPLUG_CBOR_HPP

#include <stddef.h>
#include <stdint.h>

#include "memory.hpp"

namespace pimeplug {

inline constexpr uint32_t cstr_len(const char* text) {
    uint32_t n = 0;
    while (text && text[n]) ++n;
    return n;
}

/* One complete encoded CBOR value, head included. */
struct Span {
    const uint8_t* p = nullptr;
    const uint8_t* e = nullptr;

    bool valid() const { return p && e && p < e; }
    uint32_t size() const { return valid() ? static_cast<uint32_t>(e - p) : 0; }
    uint8_t major() const { return valid() ? static_cast<uint8_t>(p[0] >> 5) : 0xff; }
};

inline bool read_head(const uint8_t** p, const uint8_t* e, uint8_t* major,
                      uint64_t* arg) {
    if (!p || !*p || *p >= e) return false;
    const uint8_t* q = *p;
    const uint8_t b = *q++;
    const uint8_t info = static_cast<uint8_t>(b & 0x1f);
    *major = static_cast<uint8_t>(b >> 5);
    if (info < 24) {
        *p = q;
        *arg = info;
        return true;
    }
    uint32_t extra = 0;
    switch (info) {
        case 24: extra = 1; break;
        case 25: extra = 2; break;
        case 26: extra = 4; break;
        case 27: extra = 8; break;
        default: return false; /* indefinite length is not accepted */
    }
    if (static_cast<size_t>(e - q) < extra) return false;
    uint64_t value = 0;
    for (uint32_t i = 0; i < extra; ++i) value = (value << 8) | q[i];
    *p = q + extra;
    *arg = value;
    return true;
}

/* Non-recursive iterative CBOR value skipper: avoids WASM call-frame overhead
 * when traversing nested candidate arrays and maps. */
inline bool skip_value(const uint8_t** p, const uint8_t* e) {
    const uint8_t* q = *p;
    uint32_t remaining = 1;
    while (remaining > 0) {
        --remaining;
        if (q >= e) return false;
        const uint8_t b = *q++;
        const uint8_t major = static_cast<uint8_t>(b >> 5);
        const uint8_t info = static_cast<uint8_t>(b & 0x1f);
        uint64_t arg = info;
        if (info >= 24) {
            if (info == 24) {
                if (q >= e) return false;
                arg = *q++;
            } else if (info == 25) {
                if (static_cast<size_t>(e - q) < 2) return false;
                arg = (static_cast<uint64_t>(q[0]) << 8) | q[1];
                q += 2;
            } else if (info == 26) {
                if (static_cast<size_t>(e - q) < 4) return false;
                arg = (static_cast<uint64_t>(q[0]) << 24) |
                      (static_cast<uint64_t>(q[1]) << 16) |
                      (static_cast<uint64_t>(q[2]) << 8) | q[3];
                q += 4;
            } else if (info == 27) {
                if (static_cast<size_t>(e - q) < 8) return false;
                arg = 0;
                for (uint32_t i = 0; i < 8; ++i) arg = (arg << 8) | q[i];
                q += 8;
            } else {
                return false;
            }
        }
        if (major <= 1 || major == 7) continue;
        if (major <= 3) {
            if (arg > static_cast<uint64_t>(e - q)) return false;
            q += static_cast<size_t>(arg);
            continue;
        }
        if (major == 4) {
            if (arg > static_cast<uint64_t>(e - q)) return false;
            remaining += static_cast<uint32_t>(arg);
            continue;
        }
        if (major == 5) {
            if (arg > static_cast<uint64_t>(e - q) / 2u) return false;
            remaining += static_cast<uint32_t>(arg * 2u);
            continue;
        }
        if (major == 6) {
            ++remaining;
            continue;
        }
        return false;
    }
    *p = q;
    return true;
}

inline bool value_span(const uint8_t* p, const uint8_t* e, Span* out) {
    if (!p || p >= e) return false;
    const uint8_t* q = p;
    if (!skip_value(&q, e)) return false;
    if (out) {
        out->p = p;
        out->e = q;
    }
    return true;
}

/* Fast parser for host capability reply envelopes:
 *   { status: uint, result: <value> }
 * Avoids Frame::parse() overhead and skips zero bytes when "result" is the
 * final entry in the map. */
inline bool envelope_ok_fast(const uint8_t* data, uint32_t len, Span* result) {
    if (!data || len == 0) return false;
    const uint8_t* p = data;
    const uint8_t* e = data + len;
    uint8_t major = 0;
    uint64_t count = 0;
    if (!read_head(&p, e, &major, &count) || major != 5) return false;
    bool have_status = false;
    uint64_t status = 1;
    Span res;
    for (uint64_t i = 0; i < count; ++i) {
        uint8_t km = 0;
        uint64_t klen = 0;
        if (!read_head(&p, e, &km, &klen) || km != 3 ||
            klen > static_cast<uint64_t>(e - p))
            return false;
        const uint8_t* kptr = p;
        p += klen;
        if (klen == 6 && kptr[0] == 's' &&
            __builtin_memcmp(kptr, "status", 6) == 0) {
            uint8_t vm = 0;
            uint64_t v = 0;
            if (!read_head(&p, e, &vm, &v) || vm != 0) return false;
            have_status = true;
            status = v;
            if (status != 0) return false;
        } else if (klen == 6 && kptr[0] == 'r' &&
                   __builtin_memcmp(kptr, "result", 6) == 0) {
            if (i + 1 == count) {
                if (p >= e) return false;
                res = Span{p, e};
                p = e;
            } else {
                if (!value_span(p, e, &res)) return false;
                p = res.e;
            }
            if (have_status && status == 0) {
                if (result) *result = res;
                return true;
            }
        } else {
            if (!skip_value(&p, e)) return false;
        }
    }
    if (!have_status || status != 0) return false;
    if (result) *result = res;
    return true;
}

/* Reads a text/bytes payload. */
inline bool span_text(Span s, const char** out, uint32_t* len) {
    if (!s.valid() || s.major() != 3) return false;
    const uint8_t* p = s.p;
    uint8_t major = 0;
    uint64_t n = 0;
    if (!read_head(&p, s.e, &major, &n)) return false;
    if (n > static_cast<uint64_t>(s.e - p)) return false;
    if (out) *out = reinterpret_cast<const char*>(p);
    if (len) *len = static_cast<uint32_t>(n);
    return true;
}

/* Reads a CBOR byte-string payload. */
inline bool span_bytes(Span s, const uint8_t** out, uint32_t* len) {
    if (!s.valid() || s.major() != 2) return false;
    const uint8_t* p = s.p;
    uint8_t major = 0;
    uint64_t n = 0;
    if (!read_head(&p, s.e, &major, &n)) return false;
    if (n > static_cast<uint64_t>(s.e - p)) return false;
    if (out) *out = p;
    if (len) *len = static_cast<uint32_t>(n);
    return true;
}

inline bool span_uint(Span s, uint64_t* out) {    if (!s.valid() || s.major() != 0) return false;
    const uint8_t* p = s.p;
    uint8_t major = 0;
    uint64_t n = 0;
    if (!read_head(&p, s.e, &major, &n)) return false;
    if (out) *out = n;
    return true;
}

inline bool span_bool(Span s, bool* out) {
    if (!s.valid() || s.major() != 7) return false;
    const uint8_t* p = s.p;
    uint8_t major = 0;
    uint64_t n = 0;
    if (!read_head(&p, s.e, &major, &n)) return false;
    if (n != 20 && n != 21) return false;
    if (out) *out = (n == 21);
    return true;
}

struct MapView {
    const uint8_t* body = nullptr;
    const uint8_t* end = nullptr;
    uint64_t count = 0;
    bool valid = false;

    static MapView of(Span s) {
        MapView m;
        if (!s.valid() || s.major() != 5) return m;
        const uint8_t* p = s.p;
        uint8_t major = 0;
        uint64_t n = 0;
        if (!read_head(&p, s.e, &major, &n)) return m;
        m.body = p;
        m.end = s.e;
        m.count = n;
        m.valid = true;
        return m;
    }

    Span get(const char* key, uint32_t key_len) const {
        Span none;
        if (!valid) return none;
        const uint8_t* p = body;
        const uint8_t first = key_len > 0 ? static_cast<uint8_t>(key[0]) : 0;
        for (uint64_t i = 0; i < count; ++i) {
            uint8_t kmajor = 0;
            uint64_t klen = 0;
            if (!read_head(&p, end, &kmajor, &klen)) return none;
            if (kmajor != 3 || klen > static_cast<uint64_t>(end - p)) return none;
            const uint8_t* value_start = p + klen;
            const bool match =
                (klen == key_len) &&
                (key_len == 0 ||
                 (p[0] == first && __builtin_memcmp(p, key, key_len) == 0));
            p = value_start;
            if (match) {
                if (i + 1 == count) {
                    if (p >= end) return none;
                    return Span{p, end};
                }
                Span value;
                if (!value_span(p, end, &value)) return none;
                return value;
            }
            if (!skip_value(&p, end)) return none;
        }
        return none;
    }

    Span get(const char* key) const { return get(key, cstr_len(key)); }

    bool text(const char* key, const char** out, uint32_t* len) const {
        return span_text(get(key), out, len);
    }
    bool uint(const char* key, uint64_t* out) const {
        return span_uint(get(key), out);
    }
    bool boolean(const char* key, bool* out) const {
        return span_bool(get(key), out);
    }

    /* Single-pass iterator over a CBOR map's text-keyed entries. Avoids
     * re-scanning the map from the beginning for each field of a candidate. */
    struct Cursor {
        const uint8_t* p = nullptr;
        const uint8_t* end = nullptr;
        uint64_t left = 0;

        bool next(const char** key, uint32_t* key_len, Span* val) {
            if (left == 0) return false;
            uint8_t km = 0;
            uint64_t kl = 0;
            if (!read_head(&p, end, &km, &kl) || km != 3 ||
                kl > static_cast<uint64_t>(end - p)) {
                left = 0;
                return false;
            }
            if (key) *key = reinterpret_cast<const char*>(p);
            if (key_len) *key_len = static_cast<uint32_t>(kl);
            p += kl;
            Span s;
            if (left == 1) {
                if (p >= end) {
                    left = 0;
                    return false;
                }
                s = Span{p, end};
                p = end;
            } else {
                if (!value_span(p, end, &s)) {
                    left = 0;
                    return false;
                }
                p = s.e;
            }
            --left;
            if (val) *val = s;
            return true;
        }
    };

    Cursor cursor() const { return Cursor{body, end, valid ? count : 0}; }
};

struct ArrayView {
    const uint8_t* body = nullptr;
    const uint8_t* end = nullptr;
    uint64_t count = 0;
    bool valid = false;

    static ArrayView of(Span s) {
        ArrayView a;
        if (!s.valid() || s.major() != 4) return a;
        const uint8_t* p = s.p;
        uint8_t major = 0;
        uint64_t n = 0;
        if (!read_head(&p, s.e, &major, &n)) return a;
        a.body = p;
        a.end = s.e;
        a.count = n;
        a.valid = true;
        return a;
    }

    Span at(uint64_t index) const {
        Span none;
        if (!valid || index >= count) return none;
        const uint8_t* p = body;
        for (uint64_t i = 0; i < index; ++i)
            if (!skip_value(&p, end)) return none;
        Span value;
        if (!value_span(p, end, &value)) return none;
        return value;
    }

    /* Walks the array in one pass. `at()` rescans from the head for every
     * index, which turns a loop over the whole array quadratic; candidate
     * lists can hold hundreds of entries, so hot loops use this instead. */
    struct Cursor {
        const uint8_t* p = nullptr;
        const uint8_t* end = nullptr;
        uint64_t left = 0;

        bool next(Span* out) {
            if (left == 0) return false;
            Span value;
            if (!value_span(p, end, &value)) return false;
            p = value.e;
            --left;
            if (out) *out = value;
            return true;
        }

        MapView map() {
            Span value;
            if (!next(&value)) return MapView{};
            return MapView::of(value);
        }
    };

    Cursor cursor() const { return Cursor{body, end, valid ? count : 0}; }
};

/* Fixed-capacity writer. Overflow is sticky and reported by ok(). */
class Writer {
public:
    Writer(uint8_t* buf, uint32_t cap) : buf_(buf), cap_(cap) {}

    bool ok() const { return ok_; }
    uint32_t size() const { return len_; }
    uint8_t* data() { return buf_; }
    const uint8_t* data() const { return buf_; }
    uint32_t capacity() const { return cap_; }

    bool fits(uint32_t extra) const {
        return ok_ && static_cast<uint64_t>(len_) + extra <= cap_;
    }

    void map(uint64_t n) { head(5, n); }
    void array(uint64_t n) { head(4, n); }
    void text(const char* s) { text(s, cstr_len(s)); }
    void text(const char* s, uint32_t n) {
        if (!s && n) return fail();
        head(3, n);
        raw(reinterpret_cast<const uint8_t*>(s), n);
    }
    void bytes(const uint8_t* d, uint32_t n) {
        head(2, n);
        raw(d, n);
    }
    void key(const char* k) { text(k); }
    void key(const char* k, uint32_t n) { text(k, n); }
    void u64(uint64_t v) { head(0, v); }
    void i64(int64_t v) {
        if (v >= 0) {
            head(0, static_cast<uint64_t>(v));
        } else {
            head(1, static_cast<uint64_t>(-(v + 1)));
        }
    }
    void boolean(bool b) { head(7, b ? 21 : 20); }
    void null() { head(7, 22); }
    void raw(const uint8_t* d, uint32_t n) {
        if (n == 0) return;
        if (!ok_ || static_cast<uint64_t>(len_) + n > cap_) {
            ok_ = false;
            len_ += n;
            return;
        }
        __builtin_memcpy(buf_ + len_, d, n);
        len_ += n;
    }

private:
    void fail() { ok_ = false; }

    void put_raw(uint8_t b) {
        if (len_ >= cap_) {
            ok_ = false;
            ++len_;
            return;
        }
        buf_[len_++] = b;
    }

    void head(uint8_t major, uint64_t v) {
        const uint8_t m = static_cast<uint8_t>(major << 5);
        if (v < 24) {
            put_raw(static_cast<uint8_t>(m | v));
        } else if (v <= 0xff) {
            put_raw(static_cast<uint8_t>(m | 24));
            put_raw(static_cast<uint8_t>(v));
        } else if (v <= 0xffff) {
            put_raw(static_cast<uint8_t>(m | 25));
            put_raw(static_cast<uint8_t>(v >> 8));
            put_raw(static_cast<uint8_t>(v));
        } else if (v <= 0xffffffffull) {
            put_raw(static_cast<uint8_t>(m | 26));
            for (int shift = 24; shift >= 0; shift -= 8)
                put_raw(static_cast<uint8_t>(v >> shift));
        } else {
            put_raw(static_cast<uint8_t>(m | 27));
            for (int shift = 56; shift >= 0; shift -= 8)
                put_raw(static_cast<uint8_t>(v >> shift));
        }
    }

    uint8_t* buf_;
    uint32_t cap_;
    uint32_t len_ = 0;
    bool ok_ = true;
};

/* Common frame accessors shared by all plugins. */
struct Frame {
    MapView root;
    MapView event;
    MapView context;
    MapView config;
    MapView settings;
    MapView workspace;

    bool parse(const uint8_t* data, uint32_t len) {
        ws_inited_ = false;
        ws_entry_count_ = 0;
        ws_scan_p_ = nullptr;
        ws_scan_left_ = 0;
        Span whole{data, data + len};
        root = MapView::of(whole);
        if (!root.valid) return false;
        event = MapView{};
        context = MapView{};
        config = MapView{};
        settings = MapView{};
        workspace = MapView{};

        const uint8_t* p = root.body;
        const uint8_t* end = root.end;
        for (uint64_t i = 0; i < root.count; ++i) {
            uint8_t kmajor = 0;
            uint64_t klen = 0;
            if (!read_head(&p, end, &kmajor, &klen) || kmajor != 3 ||
                klen > static_cast<uint64_t>(end - p))
                return false;
            const uint8_t* kptr = p;
            p += klen;
            const bool is_last = (i + 1 == root.count);

            auto grab = [&](MapView* dst) -> bool {
                Span s;
                if (is_last) {
                    if (p >= end) return false;
                    s = Span{p, end};
                    p = end;
                } else {
                    if (!value_span(p, end, &s)) return false;
                    p = s.e;
                }
                *dst = MapView::of(s);
                return true;
            };

            if (klen == 5 && kptr[0] == 'e' &&
                __builtin_memcmp(kptr, "event", 5) == 0) {
                if (!grab(&event)) return false;
            } else if (klen == 7 && kptr[0] == 'c' &&
                       __builtin_memcmp(kptr, "context", 7) == 0) {
                if (!grab(&context)) return false;
            } else if (klen == 6 && kptr[0] == 'c' &&
                       __builtin_memcmp(kptr, "config", 6) == 0) {
                if (!grab(&config)) return false;
                settings = MapView::of(config.get("settings"));
            } else if (klen == 9 && kptr[0] == 'w' &&
                       __builtin_memcmp(kptr, "workspace", 9) == 0) {
                if (!grab(&workspace)) return false;
            } else {
                if (is_last) {
                    if (p >= end) return false;
                    p = end;
                } else if (!skip_value(&p, end)) {
                    return false;
                }
            }
        }
        return true;
    }

    bool is_event(const char* type) const {
        const char* value = nullptr;
        uint32_t len = 0;
        return event.text("type", &value, &len) && len == cstr_len(type) &&
               equal(value, len, type, len);
    }

    bool event_text(const char** out, uint32_t* len) const {
        return event.text("text", out, len);
    }

    bool setting_bool(const char* key, bool* out) const {
        return settings.boolean(key, out);
    }
    bool setting_uint(const char* key, uint64_t* out) const {
        return settings.uint(key, out);
    }

    /* Reads a workspace value by full key, e.g. plugin/x/y.
     * Incrementally caches scanned entries so repeated lookups across large
     * candidate lists never re-skip previously traversed workspace values. */
    Span workspace_value(const char* key, uint32_t key_len) const {
        Span none;
        if (!workspace.valid || workspace.count == 0) return none;
        const uint32_t h = ws_hash(key, key_len);
        for (uint32_t i = 0; i < ws_entry_count_; ++i) {
            const WsEntry& e = ws_entries_[i];
            if (e.hash == h && e.key_len == key_len &&
                (key_len == 0 || __builtin_memcmp(e.key, key, key_len) == 0)) {
                return e.val;
            }
        }
        if (!ws_inited_) {
            ws_inited_ = true;
            ws_scan_p_ = workspace.body;
            ws_scan_left_ = workspace.count;
        }
        while (ws_scan_left_ > 0) {
            uint8_t kmajor = 0;
            uint64_t klen = 0;
            if (!read_head(&ws_scan_p_, workspace.end, &kmajor, &klen) ||
                kmajor != 3 ||
                klen > static_cast<uint64_t>(workspace.end - ws_scan_p_)) {
                ws_scan_left_ = 0;
                return none;
            }
            const char* kptr = reinterpret_cast<const char*>(ws_scan_p_);
            const uint32_t kl = static_cast<uint32_t>(klen);
            ws_scan_p_ += kl;
            Span val;
            if (ws_scan_left_ == 1) {
                if (ws_scan_p_ >= workspace.end) {
                    ws_scan_left_ = 0;
                    return none;
                }
                val = Span{ws_scan_p_, workspace.end};
                ws_scan_p_ = workspace.end;
            } else {
                if (!value_span(ws_scan_p_, workspace.end, &val)) {
                    ws_scan_left_ = 0;
                    return none;
                }
                ws_scan_p_ = val.e;
            }
            --ws_scan_left_;
            const uint32_t eh = ws_hash(kptr, kl);
            if (ws_entry_count_ < kMaxWsCache) {
                ws_entries_[ws_entry_count_++] = WsEntry{kptr, kl, eh, val};
            }
            if (eh == h && kl == key_len &&
                (key_len == 0 || __builtin_memcmp(kptr, key, key_len) == 0)) {
                return val;
            }
        }
        return none;
    }

    Span workspace_value(const char* key) const {
        return workspace_value(key, cstr_len(key));
    }

    static inline bool equal(const char* a, uint32_t an, const char* b,
                             uint32_t bn) {
        if (an != bn) return false;
        if (an == 0) return true;
        if (a[0] != b[0]) return false;
        for (uint32_t i = 1; i < an; ++i) {
            if (a[i] != b[i]) return false;
        }
        return true;
    }

private:
    static constexpr uint32_t kMaxWsCache = 48;
    struct WsEntry {
        const char* key;
        uint32_t key_len;
        uint32_t hash;
        Span val;
    };

    static uint32_t ws_hash(const char* s, uint32_t n) {
        uint32_t h = 2166136261u;
        for (uint32_t i = 0; i < n; ++i) {
            h ^= static_cast<uint8_t>(s[i]);
            h *= 16777619u;
        }
        return h;
    }

    mutable const uint8_t* ws_scan_p_ = nullptr;
    mutable uint64_t ws_scan_left_ = 0;
    mutable uint8_t ws_entry_count_ = 0;
    mutable bool ws_inited_ = false;
    mutable WsEntry ws_entries_[kMaxWsCache];
};

} /* namespace pimeplug */

#endif /* PIMEPLUG_CBOR_HPP */
