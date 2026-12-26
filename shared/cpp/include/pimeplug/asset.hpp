/*
 * asset.read capability wrapper (WASM host functions).
 *
 * Envelope returned by the core:
 *   { status: uint, result: <value> }         on success
 *   { status: uint, error: {code, message} }  on failure
 *
 * Asset read returns the payload as a byte string, so the caller buffer must
 * be large enough for the envelope; the payload is moved to the front.
 */
#ifndef PIMEPLUG_ASSET_HPP
#define PIMEPLUG_ASSET_HPP

#include <pime/plugin_api.h>

#include "cbor.hpp"

namespace pimeplug {

namespace detail {

enum : uint8_t {
    kAssetList = 0,
    kAssetOpen = 1,
    kAssetSize = 2,
    kAssetRead = 3,
    kAssetMap = 4,
    kAssetClose = 5,
};

inline bool envelope_ok(const uint8_t* data, uint32_t len, Span* result) {
    return envelope_ok_fast(data, len, result);
}

inline bool asset_call(uint8_t op, const uint8_t* in, uint32_t in_len,
                       uint8_t* out, uint32_t cap, uint32_t* out_len) {
    uint32_t written = 0;
    if (pime_host_asset(&op, in, in_len, out, cap, &written) != PIME_OK)
        return false;
    if (out_len) *out_len = written;
    return true;
}

} /* namespace detail */

struct AssetHandle {
    /* Handles are (generation << 32) | index; truncating to 32 bits makes the
     * core report the handle as stale. */
    uint64_t id = 0;
    bool valid() const { return id != 0; }
};

inline bool asset_open(const char* path, AssetHandle* out) {
    uint8_t request[512];
    Writer w(request, sizeof(request));
    w.map(1);
    w.key("path");
    w.text(path);
    if (!w.ok()) return false;

    uint8_t response[512];
    uint32_t response_len = 0;
    if (!detail::asset_call(detail::kAssetOpen, request, w.size(), response,
                            sizeof(response), &response_len))
        return false;
    Span result;
    if (!detail::envelope_ok(response, response_len, &result)) return false;
    MapView map = MapView::of(result);
    uint64_t handle = 0;
    if (!map.uint("handle", &handle) || handle == 0) return false;
    if (out) out->id = handle;
    return true;
}

/* Lists assets under `prefix` (e.g. "@dicts") or the plugin asset dir when
 * prefix is null/empty. Visits each path string via `fn(const char*, uint32_t)`. */
template <class F>
inline bool asset_list(const char* prefix, F&& fn) {
    uint8_t request[256];
    Writer w(request, sizeof(request));
    if (prefix && prefix[0]) {
        w.map(1);
        w.key("prefix");
        w.text(prefix);
    } else {
        w.map(0);
    }
    if (!w.ok()) return false;

    uint8_t response[8192];
    uint32_t response_len = 0;
    if (!detail::asset_call(detail::kAssetList, request, w.size(), response,
                            sizeof(response), &response_len))
        return false;
    Span result;
    if (!detail::envelope_ok(response, response_len, &result)) return false;
    ArrayView arr = ArrayView::of(result);
    if (!arr.valid) return false;
    auto cur = arr.cursor();
    Span item;
    while (cur.next(&item)) {
        if (!item.valid() || item.major() != 3) continue;
        const uint8_t* p = item.p;
        uint8_t major = 0;
        uint64_t n = 0;
        if (read_head(&p, item.e, &major, &n) &&
            n > 0 && n <= static_cast<uint64_t>(item.e - p)) {
            fn(reinterpret_cast<const char*>(p), static_cast<uint32_t>(n));
        }
    }
    return true;
}

inline bool asset_size(AssetHandle handle, uint32_t* size) {
    uint8_t request[128];
    Writer w(request, sizeof(request));
    w.map(1);
    w.key("handle");
    w.u64(handle.id);
    if (!w.ok()) return false;

    uint8_t response[256];
    uint32_t response_len = 0;
    if (!detail::asset_call(detail::kAssetSize, request, w.size(), response,
                            sizeof(response), &response_len))
        return false;
    Span result;
    if (!detail::envelope_ok(response, response_len, &result)) return false;
    MapView map = MapView::of(result);
    uint64_t value = 0;
    if (!map.uint("size", &value)) return false;
    if (size) *size = static_cast<uint32_t>(value);
    return true;
}

/* Reads `len` bytes at `offset` into `buf` and returns a pointer directly to
 * the payload inside `buf` without shifting it via memmove. */
inline bool asset_read_view(AssetHandle handle, uint32_t offset, uint32_t len,
                            uint8_t* buf, uint32_t cap,
                            const uint8_t** out_ptr, uint32_t* out_len) {
    uint8_t request[196];
    Writer w(request, sizeof(request));
    w.map(3);
    w.key("handle");
    w.u64(handle.id);
    w.key("offset");
    w.u64(offset);
    w.key("len");
    w.u64(len);
    if (!w.ok()) return false;

    uint32_t response_len = 0;
    if (!detail::asset_call(detail::kAssetRead, request, w.size(), buf, cap,
                            &response_len))
        return false;
    Span result;
    if (!detail::envelope_ok(buf, response_len, &result)) return false;
    if (result.major() != 2) return false;
    const uint8_t* p = result.p;
    uint8_t major = 0;
    uint64_t n = 0;
    if (!read_head(&p, result.e, &major, &n)) return false;
    if (n > static_cast<uint64_t>(result.e - p)) return false;
    if (out_ptr) *out_ptr = p;
    if (out_len) *out_len = static_cast<uint32_t>(n);
    return true;
}

/* Reads `len` bytes at `offset` into `out`. `cap` must hold the envelope and
 * the payload (the payload is moved to the front before returning). */
inline bool asset_read(AssetHandle handle, uint32_t offset, uint32_t len,
                       uint8_t* out, uint32_t cap, uint32_t* out_len) {
    const uint8_t* p = nullptr;
    uint32_t n = 0;
    if (!asset_read_view(handle, offset, len, out, cap, &p, &n)) return false;
    if (n > 0 && p != out) __builtin_memmove(out, p, static_cast<size_t>(n));
    if (out_len) *out_len = n;
    return true;
}

/* Maps the whole asset into this plugin's linear memory and returns a pointer
 * to it (host places the bytes once; nothing is copied again). The mapping
 * stays valid after asset_close and until the module is torn down. */
inline bool asset_map(AssetHandle handle, const void** ptr, uint32_t* size) {
    uint8_t request[128];
    Writer w(request, sizeof(request));
    w.map(1);
    w.key("handle");
    w.u64(handle.id);
    if (!w.ok()) return false;

    uint8_t response[256];
    uint32_t response_len = 0;
    if (!detail::asset_call(detail::kAssetMap, request, w.size(), response,
                            sizeof(response), &response_len))
        return false;
    Span result;
    if (!detail::envelope_ok(response, response_len, &result)) return false;
    MapView map = MapView::of(result);
    uint64_t address = 0;
    uint64_t length = 0;
    if (!map.uint("ptr", &address) || !map.uint("size", &length)) return false;
    if (ptr) *ptr = reinterpret_cast<const void*>(
        static_cast<uintptr_t>(address));
    if (size) *size = static_cast<uint32_t>(length);
    return true;
}

inline void asset_close(AssetHandle handle) {
    if (!handle.valid()) return;
    uint8_t request[128];
    Writer w(request, sizeof(request));
    w.map(1);
    w.key("handle");
    w.u64(handle.id);
    if (!w.ok()) return;
    uint8_t response[128];
    uint32_t response_len = 0;
    detail::asset_call(detail::kAssetClose, request, w.size(), response,
                       sizeof(response), &response_len);
}

} /* namespace pimeplug */

#endif /* PIMEPLUG_ASSET_HPP */
