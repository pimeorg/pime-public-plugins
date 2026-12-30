/*
 * Compiler memory helpers & dynamic growable buffer (`DynBuf<T>`) for
 * freestanding WASM and native test builds.
 *
 * Plugins are linked with -nostdlib on WASM; clang may still lower aggregate
 * copies and zero-initialisation to memcpy/memset. Defining them here keeps
 * those calls inside the module instead of turning them into unresolved env
 * imports (the core only registers the pime_host_* functions).
 *
 * `DynBuf<T>` is intentionally trivially destructible (`~DynBuf() = default`)
 * so static/global instances in `-nostdlib` WASM plugins never emit
 * `__cxa_atexit`; call `release()` in `pime_shutdown()` if explicit teardown
 * is desired.
 */
#ifndef PIMEPLUG_MEMORY_HPP
#define PIMEPLUG_MEMORY_HPP

#include <stddef.h>
#include <stdint.h>
#include <pime/plugin_api.h>

#if !defined(__wasm32__)
#include <stdlib.h>
#include <string.h>
#endif

#if defined(__wasm32__)

extern "C" {

__attribute__((weak)) void* memset(void* dst, int value, __SIZE_TYPE__ n) {
    unsigned char* out = static_cast<unsigned char*>(dst);
    const unsigned char byte = static_cast<unsigned char>(value);
    __SIZE_TYPE__ i = 0;
    if (n >= 8) {
        const unsigned long long word =
            static_cast<unsigned long long>(byte) * 0x0101010101010101ULL;
        for (; i + 8 <= n; i += 8) {
            *reinterpret_cast<unsigned long long*>(out + i) = word;
            asm volatile("" ::: "memory");
        }
    }
    for (; i < n; ++i) {
        out[i] = byte;
        asm volatile("" ::: "memory");
    }
    return dst;
}

__attribute__((weak)) void* memcpy(void* dst, const void* src, __SIZE_TYPE__ n) {
    unsigned char* out = static_cast<unsigned char*>(dst);
    const unsigned char* in = static_cast<const unsigned char*>(src);
    __SIZE_TYPE__ i = 0;
    for (; i + 8 <= n; i += 8) {
        *reinterpret_cast<unsigned long long*>(out + i) =
            *reinterpret_cast<const unsigned long long*>(in + i);
        asm volatile("" ::: "memory");
    }
    for (; i < n; ++i) {
        out[i] = in[i];
        asm volatile("" ::: "memory");
    }
    return dst;
}

__attribute__((weak)) void* memmove(void* dst, const void* src, __SIZE_TYPE__ n) {
    unsigned char* out = static_cast<unsigned char*>(dst);
    const unsigned char* in = static_cast<const unsigned char*>(src);
    if (out < in) {
        __SIZE_TYPE__ i = 0;
        for (; i + 8 <= n; i += 8) {
            *reinterpret_cast<unsigned long long*>(out + i) =
                *reinterpret_cast<const unsigned long long*>(in + i);
            asm volatile("" ::: "memory");
        }
        for (; i < n; ++i) {
            out[i] = in[i];
            asm volatile("" ::: "memory");
        }
    } else if (out > in) {
        __SIZE_TYPE__ i = n;
        while (i >= 8) {
            i -= 8;
            *reinterpret_cast<unsigned long long*>(out + i) =
                *reinterpret_cast<const unsigned long long*>(in + i);
            asm volatile("" ::: "memory");
        }
        while (i > 0) {
            --i;
            out[i] = in[i];
            asm volatile("" ::: "memory");
        }
    }
    return dst;
}

__attribute__((weak)) int memcmp(const void* lhs, const void* rhs, __SIZE_TYPE__ n) {
    const unsigned char* a = static_cast<const unsigned char*>(lhs);
    const unsigned char* b = static_cast<const unsigned char*>(rhs);
    __SIZE_TYPE__ i = 0;
    for (; i + 8 <= n; i += 8) {
        const unsigned long long va =
            *reinterpret_cast<const unsigned long long*>(a + i);
        const unsigned long long vb =
            *reinterpret_cast<const unsigned long long*>(b + i);
        if (va != vb) {
            for (__SIZE_TYPE__ j = 0; j < 8; ++j) {
                if (a[i + j] != b[i + j])
                    return a[i + j] < b[i + j] ? -1 : 1;
            }
        }
    }
    for (; i < n; ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

}  // extern "C"

#endif  // __wasm32__

namespace pimeplug {

inline void* mem_alloc(uint32_t size, uint32_t align = 8) {
    if (size == 0) size = 1;
#if defined(__wasm32__)
    return reinterpret_cast<void*>(
        static_cast<uintptr_t>(pime_host_alloc(size, align)));
#else
    (void)align;
    return ::malloc(static_cast<size_t>(size));
#endif
}

inline void mem_free(void* ptr) {
    if (!ptr) return;
#if defined(__wasm32__)
    pime_host_free(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ptr)));
#else
    ::free(ptr);
#endif
}

template <typename T>
struct DynBuf {
    T* data = nullptr;
    uint32_t len = 0;
    uint32_t cap = 0;

    bool reserve(uint32_t needed) {
        if (needed <= cap && data != nullptr) return true;
        uint64_t next = cap ? (static_cast<uint64_t>(cap) * 2ull) : 64ull;
        if (next < needed) next = needed;
        const uint64_t bytes = next * static_cast<uint64_t>(sizeof(T));
        if (bytes > 0x7FFFFFFFull) return false;
        const uint32_t align =
            alignof(T) > 8 ? static_cast<uint32_t>(alignof(T)) : 8u;
        T* np = static_cast<T*>(
            mem_alloc(static_cast<uint32_t>(bytes), align));
        if (!np) return false;
        if (data && len > 0) {
            memcpy(np, data, static_cast<size_t>(len) * sizeof(T));
        }
        if (data) mem_free(data);
        data = np;
        cap = static_cast<uint32_t>(next);
        return true;
    }

    bool resize(uint32_t n) {
        if (n > 0 && !reserve(n)) return false;
        len = n;
        return true;
    }

    bool resize_zero(uint32_t n) {
        if (n > 0 && !reserve(n)) return false;
        if (n > 0) memset(data, 0, static_cast<size_t>(n) * sizeof(T));
        len = n;
        return true;
    }

    bool push(const T& v) {
        if (!reserve(len + 1u)) return false;
        data[len++] = v;
        return true;
    }

    bool append(const T* src, uint32_t count) {
        if (count == 0) return true;
        if (!src || !reserve(len + count)) return false;
        memcpy(data + len, src, static_cast<size_t>(count) * sizeof(T));
        len += count;
        return true;
    }

    bool assign(const T* src, uint32_t count) {
        len = 0;
        if (count == 0) {
            return reserve(1);
        }
        return append(src, count);
    }

    void clear() { len = 0; }

    void release() {
        if (data) mem_free(data);
        data = nullptr;
        len = 0;
        cap = 0;
    }

    T& operator[](uint32_t i) { return data[i]; }
    const T& operator[](uint32_t i) const { return data[i]; }
};

}  // namespace pimeplug

#endif  // PIMEPLUG_MEMORY_HPP
