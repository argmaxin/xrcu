/*$
 *
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * xRCU: a Read-Copy-Update (RCU) implementation based on
 * Quiescent Hazard-Based Reclamation (QHBR).
 *
 * Copyright (C) 2027 Subhadip Roy Chowdhury <mail@argmax.in>
 *
 * This library is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License as published by the
 * Free Software Foundation; either version 2.1 of the License, or (at your
 * option) any later version.
 *
 * This library is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU Lesser General Public License
 * for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#pragma once

#include "xrcu.h"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace xrcu_fuzz
{

struct ByteReader
{
    uint8_t const* data;
    size_t size;
    size_t pos = 0;

    bool empty() const { return pos >= size; }

    uint8_t u8()
    {
        if (pos >= size) {
            return 0;
        }
        return data[pos++];
    }

    uint32_t u32()
    {
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            v |= static_cast<uint32_t>(u8()) << (i * 8);
        }
        return v;
    }
};

struct FuzzAlloc
{
    std::atomic<size_t> allocs {0};
    std::atomic<size_t> frees {0};
    std::atomic<size_t> bytes_live {0};
    std::atomic<int64_t> fail_after {-1};

    static void* alloc_fn(size_t align, size_t size, void* ctx)
    {
        auto* self = static_cast<FuzzAlloc*>(ctx);
        int64_t rem = self->fail_after.load(std::memory_order_relaxed);
        if (rem >= 0) {
            if (rem == 0
                || self->fail_after.fetch_sub(1, std::memory_order_relaxed)
                       <= 0) {
                return nullptr;
            }
        }
        size_t aligned_sz = (size + align - 1) & ~(align - 1);
#if defined(_WIN32)
        void* p = _aligned_malloc(aligned_sz, align);
#else
        void* p = std::aligned_alloc(align, aligned_sz);
#endif /*& defined(_WIN32) */
        if (p) {
            self->allocs.fetch_add(1, std::memory_order_relaxed);
            self->bytes_live.fetch_add(size, std::memory_order_relaxed);
        }
        return p;
    }

    static void free_fn(void* ptr, size_t size, void* ctx)
    {
        if (!ptr) {
            return;
        }
        auto* self = static_cast<FuzzAlloc*>(ctx);
        self->frees.fetch_add(1, std::memory_order_relaxed);
        self->bytes_live.fetch_sub(size, std::memory_order_relaxed);
#if defined(_WIN32)
        _aligned_free(ptr);
#else
        std::free(ptr);
#endif /*& defined(_WIN32) */
    }

    xrcu_alloc_t make()
    {
        return xrcu_alloc_t {&FuzzAlloc::alloc_fn, &FuzzAlloc::free_fn, this};
    }
};

struct FuzzObj
{
    static constexpr uint64_t kAlive = 0x5a5a5a5a12345678ull;
    static constexpr uint64_t kDead = 0xdeadbeefdeadbeefull;
    std::atomic<uint64_t> magic {kAlive};
};

inline void
fuzz_reclaim_single(void* p)
{
    if (!p) {
        return;
    }
    auto* obj = static_cast<FuzzObj*>(p);
    if (obj->magic.exchange(FuzzObj::kDead, std::memory_order_acq_rel)
        != FuzzObj::kAlive) {
        std::abort();    // double-free or corruption
    }
    delete obj;
}

inline void
fuzz_reclaim_bulk(void** ptrs, size_t n)
{
    if (!ptrs || n == 0) {
        std::abort();
    }
    for (size_t i = 0; i < n; ++i) {
        fuzz_reclaim_single(ptrs[i]);
    }
}

}    // namespace xrcu_fuzz
