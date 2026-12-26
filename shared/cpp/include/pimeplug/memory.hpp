/*
 * Compiler memory helpers for freestanding plugins.
 *
 * Plugins are linked with -nostdlib; clang may still lower aggregate copies and
 * zero-initialisation to memcpy/memset. Defining them here keeps those calls
 * inside the module instead of turning them into unresolved env imports (the
 * core only registers the pime_host_* functions).
 *
 * The definitions are weak: native builds link the host C library, which wins
 * over these, and wasm builds resolve the calls locally.
 */
#ifndef PIMEPLUG_MEMORY_HPP
#define PIMEPLUG_MEMORY_HPP

#include <pime/plugin_api.h>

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

namespace pimeplug {

/* Plugin-owned dynamic memory. The core grows the WASM linear memory and
 * returns a directly usable offset; the plugin keeps these pointers valid
 * until mem_free. */
inline void* mem_alloc(uint32_t size, uint32_t align = 8) {
    return reinterpret_cast<void*>(
        static_cast<uintptr_t>(pime_host_alloc(size, align)));
}

inline void mem_free(void* ptr) {
    if (ptr)
        pime_host_free(static_cast<uint32_t>(
            reinterpret_cast<uintptr_t>(ptr)));
}

}  // namespace pimeplug

#endif  // __wasm32__

#endif  // PIMEPLUG_MEMORY_HPP
