/*
 * Paged binary dictionary (PDICT v1 / "PDI1") and word-level bigram language
 * model (PLM1) readers with a shared 4 KB LRU page cache.
 *
 * Designed for WASM plugins under tight linear-memory budgets: opening a
 * 50+ MB dictionary or multiple external/domain .pdict files consumes only
 * the 64-byte header per file; all index and data blocks share one fixed-size
 * PageCache backed by asset_read().
 */
#ifndef PIMEPLUG_PDICT_HPP
#define PIMEPLUG_PDICT_HPP

#include <stdint.h>

#include "asset.hpp"

namespace pimeplug {

namespace pdict_detail {

constexpr uint32_t kPageSize = 4096;
constexpr uint32_t kReadBufCap = kPageSize + 64;

inline uint16_t rd_u16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) |
           (static_cast<uint16_t>(p[1]) << 8);
}

inline int16_t rd_i16(const uint8_t* p) {
    return static_cast<int16_t>(rd_u16(p));
}

inline uint32_t rd_u32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline int32_t rd_i32(const uint8_t* p) {
    return static_cast<int32_t>(rd_u32(p));
}

inline uint64_t rd_u64(const uint8_t* p) {
    return static_cast<uint64_t>(rd_u32(p)) |
           (static_cast<uint64_t>(rd_u32(p + 4)) << 32);
}

inline int32_t cmp_bytes(const char* a, uint32_t alen,
                         const char* b, uint32_t blen) {
    const uint32_t n = alen < blen ? alen : blen;
    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t ca = static_cast<uint8_t>(a[i]);
        const uint8_t cb = static_cast<uint8_t>(b[i]);
        if (ca != cb) return ca < cb ? -1 : 1;
    }
    if (alen == blen) return 0;
    return alen < blen ? -1 : 1;
}

inline bool starts_with(const char* s, uint32_t slen,
                        const char* prefix, uint32_t plen) {
    if (slen < plen) return false;
    for (uint32_t i = 0; i < plen; ++i) {
        if (s[i] != prefix[i]) return false;
    }
    return true;
}

inline uint64_t fnv1a_pair64(const char* w1, uint32_t len1,
                             const char* w2, uint32_t len2) {
    uint64_t h = 14695981039346656037ull;
    for (uint32_t i = 0; i < len1; ++i) {
        h ^= static_cast<uint8_t>(w1[i]);
        h *= 1099511628211ull;
    }
    h ^= 0x1full;
    h *= 1099511628211ull;
    for (uint32_t i = 0; i < len2; ++i) {
        h ^= static_cast<uint8_t>(w2[i]);
        h *= 1099511628211ull;
    }
    return h;
}

}  // namespace pdict_detail

/* Shared 4 KB 4-way set-associative LRU page cache across all open PDict and
 * WordLm files. kSlots must be a power of 2 >= 4. */
template <uint32_t kSlots>
class PageCache {
public:
    static constexpr uint32_t kWays = 4;
    static constexpr uint32_t kSets = kSlots / kWays;

    void clear() {
        for (uint32_t i = 0; i < kSlots; ++i) {
            slots_[i].handle_id = 0;
            slots_[i].offset = 0;
            slots_[i].len = 0;
            slots_[i].stamp = 0;
        }
        last_handle_ = 0;
        last_offset_ = 0;
        last_data_ = nullptr;
        last_len_ = 0;
        clock_ = 1;
    }

    void invalidate(uint64_t handle_id) {
        if (last_handle_ == handle_id) {
            last_handle_ = 0;
            last_data_ = nullptr;
            last_len_ = 0;
        }
        for (uint32_t i = 0; i < kSlots; ++i) {
            if (slots_[i].handle_id == handle_id) {
                slots_[i].handle_id = 0;
                slots_[i].len = 0;
            }
        }
    }

    const uint8_t* get(AssetHandle handle, uint32_t offset, uint32_t* out_len) {
        if (!handle.valid()) return nullptr;
        const uint32_t aligned = offset & ~(pdict_detail::kPageSize - 1u);
        if (last_handle_ == handle.id && last_offset_ == aligned && last_data_) {
            if (out_len) *out_len = last_len_;
            return last_data_;
        }
        const uint32_t set =
            ((static_cast<uint32_t>(handle.id) * 2654435761u) ^
             (aligned >> 12)) &
            (kSets - 1u);
        const uint32_t base = set * kWays;
        uint32_t victim = base;
        uint32_t oldest = 0xffffffffu;
        for (uint32_t w = 0; w < kWays; ++w) {
            Slot& s = slots_[base + w];
            if (s.handle_id == handle.id && s.offset == aligned) {
                s.stamp = ++clock_;
                last_handle_ = handle.id;
                last_offset_ = aligned;
                last_data_ = s.data;
                last_len_ = s.len;
                if (out_len) *out_len = s.len;
                return s.data;
            }
            if (s.handle_id == 0) {
                victim = base + w;
                oldest = 0;
            } else if (s.stamp < oldest) {
                oldest = s.stamp;
                victim = base + w;
            }
        }
        Slot& s = slots_[victim];
        const uint8_t* ptr = nullptr;
        uint32_t got = 0;
        if (!asset_read_view(handle, aligned, pdict_detail::kPageSize,
                             s.raw, sizeof(s.raw), &ptr, &got) ||
            got == 0) {
            s.handle_id = 0;
            s.data = nullptr;
            s.len = 0;
            return nullptr;
        }
        s.handle_id = handle.id;
        s.offset = aligned;
        s.data = ptr;
        s.len = got;
        s.stamp = ++clock_;
        last_handle_ = handle.id;
        last_offset_ = aligned;
        last_data_ = ptr;
        last_len_ = got;
        if (out_len) *out_len = got;
        return s.data;
    }
private:
    struct Slot {
        uint64_t handle_id = 0;
        uint32_t offset = 0;
        uint32_t len = 0;
        uint32_t stamp = 0;
        const uint8_t* data = nullptr;
        uint8_t raw[pdict_detail::kReadBufCap];
    };

    Slot slots_[kSlots];
    uint64_t last_handle_ = 0;
    uint32_t last_offset_ = 0;
    const uint8_t* last_data_ = nullptr;
    uint32_t last_len_ = 0;
    uint32_t clock_ = 1;
};

/* Optional 2-level sparse top index for large PDicts (~34 KB total).
 * Attaching one to the main dictionary cuts block-index binary search from
 * ~15 PageCache lookups down to 0-1. */
struct PDictTopIndex {
    static constexpr uint32_t kMaxPrimSamples = 512;
    static constexpr uint32_t kMaxInitSamples = 128;

    uint32_t prim_step = 0;
    uint32_t prim_count = 0;
    uint8_t prim_keys[kMaxPrimSamples][64];

    uint32_t init_step = 0;
    uint32_t init_count = 0;
    uint8_t init_keys[kMaxInitSamples][16];

    void clear() {
        prim_step = 0;
        prim_count = 0;
        init_step = 0;
        init_count = 0;
    }
};

class PDict {
public:
    void attach_top_index(PDictTopIndex* idx) {
        top_index_ = idx;
        if (top_index_) top_index_->clear();
    }

    bool open(const char* path) {
        close();
        AssetHandle h;
        if (!asset_open(path, &h)) return false;
        uint32_t fsize = 0;
        if (!asset_size(h, &fsize) || fsize < 64) {
            asset_close(h);
            return false;
        }
        uint8_t hdr[192];
        uint32_t got = 0;
        if (!asset_read(h, 0, 64, hdr, sizeof(hdr), &got) || got < 64) {
            asset_close(h);
            return false;
        }
        if (hdr[0] != 'P' || hdr[1] != 'D' || hdr[2] != 'I' || hdr[3] != '1') {
            asset_close(h);
            return false;
        }
        const uint32_t ver = pdict_detail::rd_u32(hdr + 4);
        const uint32_t bsz = pdict_detail::rd_u32(hdr + 16);
        if (ver != 1 || bsz != pdict_detail::kPageSize) {
            asset_close(h);
            return false;
        }
        handle_ = h;
        file_size_ = fsize;
        flags_ = pdict_detail::rd_u32(hdr + 8);
        entry_count_ = pdict_detail::rd_u32(hdr + 12);
        prim_blocks_ = pdict_detail::rd_u32(hdr + 20);
        prim_idx_off_ = pdict_detail::rd_u32(hdr + 24);
        prim_data_off_ = pdict_detail::rd_u32(hdr + 28);
        init_count_ = pdict_detail::rd_u32(hdr + 32);
        init_blocks_ = pdict_detail::rd_u32(hdr + 36);
        init_idx_off_ = pdict_detail::rd_u32(hdr + 40);
        init_data_off_ = pdict_detail::rd_u32(hdr + 44);
        weight_bias_ = pdict_detail::rd_i32(hdr + 48);
        if (top_index_) top_index_->clear();
        return true;
    }

    void close() {
        if (handle_.valid()) {
            asset_close(handle_);
            handle_.id = 0;
        }
        file_size_ = 0;
        flags_ = 0;
        entry_count_ = 0;
        prim_blocks_ = 0;
        init_count_ = 0;
        init_blocks_ = 0;
        weight_bias_ = 0;
        if (top_index_) top_index_->clear();
    }

    bool valid() const { return handle_.valid(); }
    uint64_t handle_id() const { return handle_.id; }
    bool is_delta() const { return (flags_ & 1u) != 0; }
    int32_t weight_bias() const { return weight_bias_; }
    uint32_t entry_count() const { return entry_count_; }
    uint32_t init_count() const { return init_count_; }

    /* Visits all entries whose key == `key`. */
    template <uint32_t kSlots, class F>
    void lookup_exact(PageCache<kSlots>& cache, const char* key,
                      uint32_t key_len, F&& fn) const {
        if (!valid() || prim_blocks_ == 0 || key_len == 0 || key_len > 63) return;
        const uint8_t k0 = static_cast<uint8_t>(key[0]);
        const uint8_t k1 = key_len >= 2 ? static_cast<uint8_t>(key[1]) : 0;
        uint32_t block = find_primary_block(cache, key, key_len);
        while (block < prim_blocks_) {
            uint32_t len = 0;
            const uint8_t* page =
                cache.get(handle_, prim_data_off_ + block * pdict_detail::kPageSize, &len);
            if (!page || len < 4) break;
            const uint16_t count = pdict_detail::rd_u16(page);
            uint32_t pos = 4;
            bool past = false;
            for (uint16_t i = 0; i < count; ++i) {
                if (pos + 6 > len) break;
                const uint32_t rec_pos = pos;
                const uint8_t klen = page[pos];
                const uint8_t tlen = page[pos + 1];
                pos += 6;
                if (pos + klen + tlen > len) break;
                const char* ek = reinterpret_cast<const char*>(page + pos);
                const char* et = reinterpret_cast<const char*>(page + pos + klen);
                pos += klen + tlen;
                const uint8_t ek0 = klen ? static_cast<uint8_t>(ek[0]) : 0;
                if (ek0 != k0) {
                    if (ek0 < k0) continue;
                    past = true;
                    break;
                }
                if (key_len >= 2 && klen >= 2) {
                    const uint8_t ek1 = static_cast<uint8_t>(ek[1]);
                    if (ek1 != k1) {
                        if (ek1 < k1) continue;
                        past = true;
                        break;
                    }
                }
                const int32_t cmp = pdict_detail::cmp_bytes(ek, klen, key, key_len);
                if (cmp < 0) continue;
                if (cmp > 0) {
                    past = true;
                    break;
                }
                fn(ek, klen, et, tlen, pdict_detail::rd_i32(page + rec_pos + 2));
            }
            if (past) break;
            ++block;
        }
    }

    /* Visits up to `max_hits` entries whose key starts with `prefix`. */
    template <uint32_t kSlots, class F>
    void lookup_prefix(PageCache<kSlots>& cache, const char* prefix,
                       uint32_t prefix_len, uint32_t max_hits, F&& fn) const {
        if (!valid() || prim_blocks_ == 0 || prefix_len == 0 || prefix_len > 63) return;
        const uint8_t p0 = static_cast<uint8_t>(prefix[0]);
        const uint8_t p1 = prefix_len >= 2 ? static_cast<uint8_t>(prefix[1]) : 0;
        uint32_t block = find_primary_block(cache, prefix, prefix_len);
        uint32_t hits = 0;
        while (block < prim_blocks_ && hits < max_hits) {
            uint32_t len = 0;
            const uint8_t* page =
                cache.get(handle_, prim_data_off_ + block * pdict_detail::kPageSize, &len);
            if (!page || len < 4) break;
            const uint16_t count = pdict_detail::rd_u16(page);
            uint32_t pos = 4;
            bool past = false;
            for (uint16_t i = 0; i < count && hits < max_hits; ++i) {
                if (pos + 6 > len) break;
                const uint32_t rec_pos = pos;
                const uint8_t klen = page[pos];
                const uint8_t tlen = page[pos + 1];
                pos += 6;
                if (pos + klen + tlen > len) break;
                const char* ek = reinterpret_cast<const char*>(page + pos);
                const char* et = reinterpret_cast<const char*>(page + pos + klen);
                pos += klen + tlen;
                const uint8_t ek0 = klen ? static_cast<uint8_t>(ek[0]) : 0;
                if (ek0 != p0) {
                    if (ek0 < p0) continue;
                    past = true;
                    break;
                }
                if (prefix_len >= 2 && klen >= 2) {
                    const uint8_t ek1 = static_cast<uint8_t>(ek[1]);
                    if (ek1 != p1) {
                        if (ek1 < p1) continue;
                        past = true;
                        break;
                    }
                }
                if (pdict_detail::starts_with(ek, klen, prefix, prefix_len)) {
                    fn(ek, klen, et, tlen, pdict_detail::rd_i32(page + rec_pos + 2));
                    ++hits;
                } else if (pdict_detail::cmp_bytes(ek, klen, prefix, prefix_len) > 0) {
                    past = true;
                    break;
                }
            }
            if (past) break;
            ++block;
        }
    }

    template <uint32_t kSlots>
    bool has_prefix(PageCache<kSlots>& cache, const char* prefix,
                    uint32_t prefix_len) const {
        bool found = false;
        lookup_prefix(cache, prefix, prefix_len, 1,
                      [&](const char*, uint32_t, const char*, uint32_t, int32_t) {
                          found = true;
                      });
        return found;
    }

    /* Visits all exact matches (`ek == key`) and returns true iff at least one
     * multi-syllable child entry (`key + " " + ...`) exists in this PDict, in
     * a single primary-index binary search. */
    template <uint32_t kSlots, class F>
    bool lookup_exact_and_child(PageCache<kSlots>& cache, const char* key,
                                uint32_t key_len, F&& fn) const {
        if (!valid() || prim_blocks_ == 0 || key_len == 0 || key_len > 63)
            return false;
        const uint8_t k0 = static_cast<uint8_t>(key[0]);
        const uint8_t k1 = key_len >= 2 ? static_cast<uint8_t>(key[1]) : 0;
        uint32_t block = find_primary_block(cache, key, key_len);
        while (block < prim_blocks_) {
            uint32_t len = 0;
            const uint8_t* page =
                cache.get(handle_, prim_data_off_ + block * pdict_detail::kPageSize, &len);
            if (!page || len < 4) break;
            const uint16_t count = pdict_detail::rd_u16(page);
            uint32_t pos = 4;
            for (uint16_t i = 0; i < count; ++i) {
                if (pos + 6 > len) break;
                const uint32_t rec_pos = pos;
                const uint8_t klen = page[pos];
                const uint8_t tlen = page[pos + 1];
                pos += 6;
                if (pos + klen + tlen > len) break;
                const char* ek = reinterpret_cast<const char*>(page + pos);
                const char* et = reinterpret_cast<const char*>(page + pos + klen);
                pos += klen + tlen;
                const uint8_t ek0 = klen ? static_cast<uint8_t>(ek[0]) : 0;
                if (ek0 != k0) {
                    if (ek0 < k0) continue;
                    return false;
                }
                if (key_len >= 2 && klen >= 2) {
                    const uint8_t ek1 = static_cast<uint8_t>(ek[1]);
                    if (ek1 != k1) {
                        if (ek1 < k1) continue;
                        return false;
                    }
                }
                const int32_t cmp = pdict_detail::cmp_bytes(ek, klen, key, key_len);
                if (cmp < 0) continue;
                if (cmp > 0) {
                    return klen > key_len && ek[key_len] == ' ' &&
                           pdict_detail::starts_with(ek, klen, key, key_len);
                }
                fn(ek, klen, et, tlen, pdict_detail::rd_i32(page + rec_pos + 2));
            }
            ++block;
        }
        return false;
    }

    /* Visits up to `max_hits` multi-syllable entries whose initials == `init`,
     * and returns true if a longer initials entry starting with `init` may
     * exist in this PDict. */
    template <uint32_t kSlots, class F>
    bool lookup_initials_and_child(PageCache<kSlots>& cache, const char* init,
                                   uint32_t init_len, uint32_t max_hits,
                                   F&& fn) const {
        if (!valid() || init_blocks_ == 0 || init_len < 2 || init_len > 15)
            return false;
        const uint8_t i0 = static_cast<uint8_t>(init[0]);
        const uint8_t i1 = static_cast<uint8_t>(init[1]);
        uint32_t block = find_init_block(cache, init, init_len);
        uint32_t hits = 0;
        while (block < init_blocks_) {
            uint32_t len = 0;
            const uint8_t* page =
                cache.get(handle_, init_data_off_ + block * pdict_detail::kPageSize, &len);
            if (!page || len < 4) break;
            const uint16_t count = pdict_detail::rd_u16(page);
            uint32_t pos = 4;
            for (uint16_t i = 0; i < count; ++i) {
                if (pos + 8 > len) break;
                const uint32_t rec_pos = pos;
                const uint8_t ilen = page[pos];
                const uint8_t klen = page[pos + 1];
                const uint8_t tlen = page[pos + 2];
                pos += 8;
                if (pos + ilen + klen + tlen > len) break;
                const char* ei = reinterpret_cast<const char*>(page + pos);
                const char* ek = reinterpret_cast<const char*>(page + pos + ilen);
                const char* et = reinterpret_cast<const char*>(page + pos + ilen + klen);
                pos += ilen + klen + tlen;
                const uint8_t ei0 = ilen ? static_cast<uint8_t>(ei[0]) : 0;
                if (ei0 != i0) {
                    if (ei0 < i0) continue;
                    return false;
                }
                if (ilen >= 2) {
                    const uint8_t ei1 = static_cast<uint8_t>(ei[1]);
                    if (ei1 != i1) {
                        if (ei1 < i1) continue;
                        return false;
                    }
                }
                const int32_t cmp = pdict_detail::cmp_bytes(ei, ilen, init, init_len);
                if (cmp < 0) continue;
                if (cmp > 0) {
                    return ilen > init_len &&
                           pdict_detail::starts_with(ei, ilen, init, init_len);
                }
                fn(ek, klen, et, tlen, pdict_detail::rd_i32(page + rec_pos + 4));
                if (++hits >= max_hits) return true;
            }
            ++block;
        }
        return false;
    }

    /* Visits up to `max_hits` multi-syllable entries whose initials == `init`. */
    template <uint32_t kSlots, class F>
    void lookup_initials(PageCache<kSlots>& cache, const char* init,
                         uint32_t init_len, uint32_t max_hits, F&& fn) const {
        (void)lookup_initials_and_child(cache, init, init_len, max_hits, fn);
    }

private:
    void ensure_prim_top() const {
        if (!top_index_ || top_index_->prim_step != 0 || prim_blocks_ < 64)
            return;
        uint32_t step = 64;
        while ((prim_blocks_ + step - 1u) / step > PDictTopIndex::kMaxPrimSamples)
            step <<= 1;
        uint8_t buf[192];
        uint32_t n = 0;
        bool ok = true;
        for (uint32_t b = 0; b < prim_blocks_ && n < PDictTopIndex::kMaxPrimSamples;
             b += step) {
            const uint8_t* ptr = nullptr;
            uint32_t got = 0;
            if (!asset_read_view(handle_, prim_idx_off_ + b * 64u, 64u,
                                 buf, sizeof(buf), &ptr, &got) ||
                got < 64u) {
                ok = false;
                break;
            }
            __builtin_memcpy(top_index_->prim_keys[n++], ptr, 64u);
        }
        top_index_->prim_step = step;
        top_index_->prim_count = (ok && n > 0) ? n : 0;
    }

    void ensure_init_top() const {
        if (!top_index_ || top_index_->init_step != 0 || init_blocks_ < 64)
            return;
        uint32_t step = 256;
        while ((init_blocks_ + step - 1u) / step > PDictTopIndex::kMaxInitSamples)
            step <<= 1;
        uint8_t buf[192];
        uint32_t n = 0;
        bool ok = true;
        for (uint32_t b = 0; b < init_blocks_ && n < PDictTopIndex::kMaxInitSamples;
             b += step) {
            const uint8_t* ptr = nullptr;
            uint32_t got = 0;
            if (!asset_read_view(handle_, init_idx_off_ + b * 16u, 16u,
                                 buf, sizeof(buf), &ptr, &got) ||
                got < 16u) {
                ok = false;
                break;
            }
            __builtin_memcpy(top_index_->init_keys[n++], ptr, 16u);
        }
        top_index_->init_step = step;
        top_index_->init_count = (ok && n > 0) ? n : 0;
    }

    template <uint32_t kSlots>
    uint32_t find_primary_block(PageCache<kSlots>& cache, const char* key,
                                uint32_t key_len) const {
        uint32_t lo = 0;
        uint32_t hi = prim_blocks_;
        if (top_index_) {
            ensure_prim_top();
            if (top_index_->prim_count > 0) {
                uint32_t slo = 0;
                uint32_t shi = top_index_->prim_count;
                while (slo < shi) {
                    const uint32_t smid = slo + (shi - slo) / 2;
                    const uint8_t* rec = top_index_->prim_keys[smid];
                    if (pdict_detail::cmp_bytes(
                            reinterpret_cast<const char*>(rec + 1), rec[0],
                            key, key_len) < 0) {
                        slo = smid + 1;
                    } else {
                        shi = smid;
                    }
                }
                if (slo == 0) return 0;
                lo = (slo - 1u) * top_index_->prim_step + 1u;
                const uint32_t bound = slo * top_index_->prim_step;
                if (bound < hi) hi = bound;
            }
        }
        uint32_t last_page_off = 0xffffffffu;
        const uint8_t* page = nullptr;
        uint32_t plen = 0;
        while (lo < hi) {
            const uint32_t mid = lo + (hi - lo) / 2;
            const uint32_t byte_off = prim_idx_off_ + mid * 64u;
            const uint32_t page_off = byte_off & ~(pdict_detail::kPageSize - 1u);
            const uint32_t in_page = byte_off - page_off;
            if (page_off != last_page_off) {
                page = cache.get(handle_, page_off, &plen);
                last_page_off = page_off;
            }
            if (!page || in_page + 64u > plen) break;
            const uint8_t rlen = page[in_page];
            const char* rkey = reinterpret_cast<const char*>(page + in_page + 1);
            if (pdict_detail::cmp_bytes(rkey, rlen, key, key_len) < 0) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        return lo > 0 ? lo - 1 : 0;
    }

    template <uint32_t kSlots>
    uint32_t find_init_block(PageCache<kSlots>& cache, const char* init,
                             uint32_t init_len) const {
        uint32_t lo = 0;
        uint32_t hi = init_blocks_;
        if (top_index_) {
            ensure_init_top();
            if (top_index_->init_count > 0) {
                uint32_t slo = 0;
                uint32_t shi = top_index_->init_count;
                while (slo < shi) {
                    const uint32_t smid = slo + (shi - slo) / 2;
                    const uint8_t* rec = top_index_->init_keys[smid];
                    if (pdict_detail::cmp_bytes(
                            reinterpret_cast<const char*>(rec + 1), rec[0],
                            init, init_len) < 0) {
                        slo = smid + 1;
                    } else {
                        shi = smid;
                    }
                }
                if (slo == 0) return 0;
                lo = (slo - 1u) * top_index_->init_step + 1u;
                const uint32_t bound = slo * top_index_->init_step;
                if (bound < hi) hi = bound;
            }
        }
        uint32_t last_page_off = 0xffffffffu;
        const uint8_t* page = nullptr;
        uint32_t plen = 0;
        while (lo < hi) {
            const uint32_t mid = lo + (hi - lo) / 2;
            const uint32_t byte_off = init_idx_off_ + mid * 16u;
            const uint32_t page_off = byte_off & ~(pdict_detail::kPageSize - 1u);
            const uint32_t in_page = byte_off - page_off;
            if (page_off != last_page_off) {
                page = cache.get(handle_, page_off, &plen);
                last_page_off = page_off;
            }
            if (!page || in_page + 16u > plen) break;
            const uint8_t rlen = page[in_page];
            const char* rkey = reinterpret_cast<const char*>(page + in_page + 1);
            if (pdict_detail::cmp_bytes(rkey, rlen, init, init_len) < 0) {
                lo = mid + 1;
            } else {
                hi = mid;
            }
        }
        return lo > 0 ? lo - 1 : 0;
    }

    AssetHandle handle_;
    PDictTopIndex* top_index_ = nullptr;
    uint32_t file_size_ = 0;
    uint32_t flags_ = 0;
    uint32_t entry_count_ = 0;
    uint32_t prim_blocks_ = 0;
    uint32_t prim_idx_off_ = 0;
    uint32_t prim_data_off_ = 0;
    uint32_t init_count_ = 0;
    uint32_t init_blocks_ = 0;
    uint32_t init_idx_off_ = 0;
    uint32_t init_data_off_ = 0;
    int32_t weight_bias_ = 0;
};

/* Paged word-level bigram language model (PLM1) with in-memory block index
 * (up to 2048 blocks = 16 KB) and a 1024-entry direct-mapped lookup memo cache
 * so repeated beam-search queries stay O(1) in WASM RAM. */
class WordLm {
public:
    static constexpr uint32_t kMaxCachedBlocks = 2048;
    static constexpr uint32_t kMemoSlots = 4096;

    bool open(const char* path) {
        close();
        AssetHandle h;
        if (!asset_open(path, &h)) return false;
        uint32_t fsize = 0;
        if (!asset_size(h, &fsize) || fsize < 64) {
            asset_close(h);
            return false;
        }
        uint8_t hdr[192];
        uint32_t got = 0;
        if (!asset_read(h, 0, 64, hdr, sizeof(hdr), &got) || got < 64) {
            asset_close(h);
            return false;
        }
        if (hdr[0] != 'P' || hdr[1] != 'L' || hdr[2] != 'M' || hdr[3] != '1') {
            asset_close(h);
            return false;
        }
        if (pdict_detail::rd_u32(hdr + 4) != 1 ||
            pdict_detail::rd_u32(hdr + 12) != pdict_detail::kPageSize) {
            asset_close(h);
            return false;
        }
        handle_ = h;
        entry_count_ = pdict_detail::rd_u32(hdr + 8);
        block_count_ = pdict_detail::rd_u32(hdr + 16);
        index_off_ = pdict_detail::rd_u32(hdr + 20);
        data_off_ = pdict_detail::rd_u32(hdr + 24);
        idx_loaded_ = false;
        if (block_count_ > 0 && block_count_ <= kMaxCachedBlocks) {
            uint8_t buf[pdict_detail::kReadBufCap];
            uint32_t done = 0;
            bool ok = true;
            while (done < block_count_) {
                uint32_t chunk = block_count_ - done;
                if (chunk > 512) chunk = 512;
                uint32_t need = chunk * 8u;
                uint32_t rgot = 0;
                if (!asset_read(h, index_off_ + done * 8u, need, buf,
                                sizeof(buf), &rgot) ||
                    rgot < need) {
                    ok = false;
                    break;
                }
                for (uint32_t i = 0; i < chunk; ++i) {
                    idx_[done + i] = pdict_detail::rd_u64(buf + i * 8u);
                }
                done += chunk;
            }
            idx_loaded_ = ok;
        }
        clear_memo();
        return true;
    }

    void close() {
        if (handle_.valid()) {
            asset_close(handle_);
            handle_.id = 0;
        }
        entry_count_ = 0;
        block_count_ = 0;
        idx_loaded_ = false;
        clear_memo();
    }

    bool valid() const { return handle_.valid() && block_count_ > 0; }

    template <uint32_t kSlots>
    bool lookup(PageCache<kSlots>& cache, const char* w1, uint32_t len1,
                const char* w2, uint32_t len2, int16_t* score_q8) const {
        if (!valid() || len1 == 0 || len2 == 0) return false;
        const uint64_t key = pdict_detail::fnv1a_pair64(w1, len1, w2, len2);
        const uint32_t mslot =
            static_cast<uint32_t>((key ^ (key >> 32)) & (kMemoSlots - 1u));
        if (memo_[mslot].state != 0 && memo_[mslot].key == key) {
            if (memo_[mslot].state == 2) {
                if (score_q8) *score_q8 = memo_[mslot].score;
                return true;
            }
            return false;
        }

        uint32_t block = 0;
        if (idx_loaded_) {
            uint32_t lo = 0;
            uint32_t hi = block_count_;
            while (lo < hi) {
                const uint32_t mid = lo + (hi - lo) / 2;
                if (idx_[mid] < key) lo = mid + 1;
                else hi = mid;
            }
            block = lo > 0 ? lo - 1 : 0;
            if (lo < block_count_ && idx_[lo] == key) block = lo;
        } else {
            uint32_t lo = 0;
            uint32_t hi = block_count_;
            while (lo < hi) {
                const uint32_t mid = lo + (hi - lo) / 2;
                const uint32_t byte_off = index_off_ + mid * 8u;
                const uint32_t page_off = byte_off & ~(pdict_detail::kPageSize - 1u);
                const uint32_t in_page = byte_off - page_off;
                uint32_t plen = 0;
                const uint8_t* page = cache.get(handle_, page_off, &plen);
                if (!page || in_page + 8u > plen) return false;
                const uint64_t rhash = pdict_detail::rd_u64(page + in_page);
                if (rhash < key) lo = mid + 1;
                else hi = mid;
            }
            block = lo > 0 ? lo - 1 : 0;
            if (lo < block_count_) {
                const uint32_t byte_off = index_off_ + lo * 8u;
                const uint32_t page_off = byte_off & ~(pdict_detail::kPageSize - 1u);
                const uint32_t in_page = byte_off - page_off;
                uint32_t plen = 0;
                const uint8_t* page = cache.get(handle_, page_off, &plen);
                if (page && in_page + 8u <= plen &&
                    pdict_detail::rd_u64(page + in_page) == key) {
                    block = lo;
                }
            }
        }

        uint32_t dlen = 0;
        const uint8_t* dpage =
            cache.get(handle_, data_off_ + block * pdict_detail::kPageSize, &dlen);
        if (!dpage || dlen < 4) return false;
        const uint16_t count = pdict_detail::rd_u16(dpage);
        uint32_t rlo = 0;
        uint32_t rhi = count;
        while (rlo < rhi) {
            const uint32_t rmid = rlo + (rhi - rlo) / 2;
            const uint32_t off = 4u + rmid * 10u;
            if (off + 10u > dlen) return false;
            const uint64_t h = pdict_detail::rd_u64(dpage + off);
            if (h == key) {
                const int16_t sc = pdict_detail::rd_i16(dpage + off + 8u);
                memo_[mslot].key = key;
                memo_[mslot].score = sc;
                memo_[mslot].state = 2;
                if (score_q8) *score_q8 = sc;
                return true;
            }
            if (h < key) rlo = rmid + 1;
            else rhi = rmid;
        }
        memo_[mslot].key = key;
        memo_[mslot].score = 0;
        memo_[mslot].state = 1;
        return false;
    }

private:
    struct MemoSlot {
        uint64_t key = 0;
        int16_t score = 0;
        uint8_t state = 0;  // 0 = empty, 1 = miss, 2 = hit
    };

    void clear_memo() {
        for (uint32_t i = 0; i < kMemoSlots; ++i) memo_[i].state = 0;
    }

    AssetHandle handle_;
    uint32_t entry_count_ = 0;
    uint32_t block_count_ = 0;
    uint32_t index_off_ = 0;
    uint32_t data_off_ = 0;
    bool idx_loaded_ = false;
    uint64_t idx_[kMaxCachedBlocks];
    mutable MemoSlot memo_[kMemoSlots];
};

}  // namespace pimeplug

#endif /* PIMEPLUG_PDICT_HPP */
