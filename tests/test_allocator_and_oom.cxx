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

#include "test_harness.hpp"

#include <atomic>
#include <cstdint>

#if defined(_WIN32)
#    include <windows.h>
#    define x_alloc(x, y)                                                      \
        _aligned_malloc(y, x) /* yes, sz first, alignment second */
#    define x_free(x) _aligned_free(x)
#else
#    define x_alloc(x, y) std::aligned_alloc(x, y)
#    define x_free(x)     std::free(x)
#endif /*& defined(_WIN32) */

using namespace xrcu_test;

static std::atomic<uint64_t> g_al_cnt {0};

static void
al_cb(void* p)
{
    if (p) {
        g_al_cnt.fetch_add(1, std::memory_order_relaxed);
    }
}

XRCU_TEST(alloc_custom_alignment_verified)
{
    struct AlignCheck
    {
        static void* alloc_fn(size_t align, size_t size, void* ctx)
        {
            (void) ctx;
            CHECK(align > 0 && (align & (align - 1)) == 0);
            size_t sz = (size + align - 1) & ~(align - 1);
            void* p = x_alloc(align, sz);
            CHECK(p != nullptr);
            CHECK_EQ(reinterpret_cast<uintptr_t>(p) % align, 0u);
            return p;
        }

        static void free_fn(void* p, size_t size, void* ctx)
        {
            (void) size;
            (void) ctx;
            x_free(p);
        }
    };

    xrcu_alloc_t al {&AlignCheck::alloc_fn, &AlignCheck::free_fn, nullptr};
    xrcu_t* r = xrcu_create(2, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);
    CHECK_EQ(xrcu_pin(r, 12, reinterpret_cast<void*>(0x100)), 0);
    for (uintptr_t i = 1; i <= 10; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), al_cb), 0);
    }
    xrcu_unpin(r, 12);
    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(alloc_oom_on_register)
{
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);

    ta.fail_after.store(0);
    CHECK_EQ(xrcu_register(r), -1);

    ta.fail_after.store(-1);
    CHECK_EQ(xrcu_register(r), 0);
    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(alloc_oom_on_pin_ext_chunk)
{
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    ta.fail_after.store(0);
    CHECK_EQ(xrcu_pin(r, 10, reinterpret_cast<void*>(0x100)), -1);
    CHECK_EQ(xrcu_pin(r, 0, reinterpret_cast<void*>(0x100)), 0);
    xrcu_unpin(r, 0);

    ta.fail_after.store(-1);
    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(alloc_oom_on_retire_slab_falls_back_to_inline)
{
    g_al_cnt.store(0);
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    ta.fail_after.store(0);
    for (uintptr_t i = 1; i <= 4; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), al_cb), 0);
    }
    CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(0x500), al_cb), -1);

    ta.fail_after.store(-1);
    xrcu_flush(r);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_al_cnt.load() == 4 && xrcu_reclaimed(r) == 4;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(alloc_oom_during_destroy_inline_fallback)
{
    g_al_cnt.store(0);
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (uintptr_t i = 1; i <= 3; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), al_cb), 0);
    }
    ta.fail_after.store(0);
    xrcu_destroy(r);
    CHECK_EQ(g_al_cnt.load(), 3ull);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(alloc_slab_reuse_reduces_allocations)
{
    g_al_cnt.store(0);
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    size_t allocs_before = ta.allocs.load();
    for (int round = 0; round < 20; ++round) {
        for (uintptr_t i = 1; i <= 252; ++i) {
            CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), al_cb), 0);
        }
        xrcu_flush(r);
        uint64_t target = static_cast<uint64_t>(round + 1) * 252;
        CHECK(wait_until([&]() {
            xrcu_qs(r);
            return g_al_cnt.load() >= target && xrcu_reclaimed(r) >= target;
        }));
    }
    size_t new_allocs = ta.allocs.load() - allocs_before;
    CHECK(new_allocs < 20);

    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(alloc_slab_freed_when_reader_offline)
{
    g_al_cnt.store(0);
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (uintptr_t i = 1; i <= 10; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), al_cb), 0);
    }
    size_t frees_before = ta.frees.load();
    xrcu_offline(r);

    CHECK(wait_until([&]() {
        return g_al_cnt.load() == 10
            && xrcu_reclaimed(r) == 10
            && ta.frees.load() > frees_before;
    }));

    xrcu_online(r);
    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(alloc_zero_monitors_auto_detect)
{
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(0, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);
    xrcu_qs(r);
    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(alloc_many_monitors_16)
{
    g_al_cnt.store(0);
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(16, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (uintptr_t i = 1; i <= 50; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), al_cb), 0);
    }
    xrcu_flush(r);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_al_cnt.load() == 50 && xrcu_reclaimed(r) == 50;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(alloc_partial_invalid_allocator_callbacks)
{
    TrackingAlloc ta;
    xrcu_alloc_t valid = ta.make();

    xrcu_alloc_t no_free {valid.alloc, nullptr, &ta};
    xrcu_alloc_t no_alloc {nullptr, valid.free, &ta};
    CHECK(xrcu_create(1, &no_free) == nullptr);
    CHECK(xrcu_create(1, &no_alloc) == nullptr);
    CHECK_EQ(ta.allocs.load(), 0u);
}
