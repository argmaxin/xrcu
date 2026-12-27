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

using namespace xrcu_test;

static std::atomic<uint64_t> g_single_a {0};
static std::atomic<uint64_t> g_single_b {0};
static std::atomic<uint64_t> g_bulk_calls {0};
static std::atomic<uint64_t> g_bulk_items {0};

static void
cb_single_a(void* p)
{
    if (p) {
        g_single_a.fetch_add(1, std::memory_order_relaxed);
    }
}

static void
cb_single_b(void* p)
{
    if (p) {
        g_single_b.fetch_add(1, std::memory_order_relaxed);
    }
}

static void
cb_bulk_a(void** ptrs, size_t n)
{
    CHECK(ptrs != nullptr);
    CHECK(n > 0);
    g_bulk_calls.fetch_add(1, std::memory_order_relaxed);
    g_bulk_items.fetch_add(n, std::memory_order_relaxed);
}

static void
cb_bulk_b(void** ptrs, size_t n)
{
    CHECK(ptrs != nullptr);
    CHECK(n > 0);
    g_bulk_calls.fetch_add(1, std::memory_order_relaxed);
    g_bulk_items.fetch_add(n, std::memory_order_relaxed);
}

XRCU_TEST(reclaim_unregistered_and_null_fn)
{
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);

    CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(0x10), cb_single_a), -1);
    CHECK_EQ(xrcu_retire_bulk(r, reinterpret_cast<void*>(0x10), cb_bulk_a), -1);

    CHECK_EQ(xrcu_register(r), 0);
    CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(0x10), nullptr), -1);
    CHECK_EQ(xrcu_retire_bulk(r, reinterpret_cast<void*>(0x10), nullptr), -1);

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(reclaim_inline_and_multislab_single)
{
    g_single_a.store(0);
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (uintptr_t i = 1; i <= 3; ++i) {
        CHECK_EQ(
            xrcu_retire(r, reinterpret_cast<void*>(i * 32), cb_single_a), 0
        );
    }
    xrcu_flush(r);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_single_a.load() == 3 && xrcu_reclaimed(r) == 3;
    }));

    constexpr uint64_t kCount = 600;
    for (uintptr_t i = 1; i <= kCount; ++i) {
        CHECK_EQ(
            xrcu_retire(r, reinterpret_cast<void*>(i * 32), cb_single_a), 0
        );
    }
    xrcu_flush(r);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_single_a.load() == 3 + kCount
            && xrcu_reclaimed(r) == 3 + kCount;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(reclaim_mixed_single_and_bulk_runs)
{
    g_single_a.store(0);
    g_single_b.store(0);
    g_bulk_calls.store(0);
    g_bulk_items.store(0);

    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    uint64_t exp_sa = 0, exp_sb = 0, exp_bulk = 0;
    for (uintptr_t i = 1; i <= 300; ++i) {
        void* p = reinterpret_cast<void*>(i * 64);
        if (i % 10 == 0) {
            CHECK_EQ(xrcu_retire(r, p, cb_single_a), 0);
            exp_sa++;
        } else if (i % 10 == 5) {
            CHECK_EQ(xrcu_retire(r, p, cb_single_b), 0);
            exp_sb++;
        } else if (i % 10 < 5) {
            CHECK_EQ(xrcu_retire_bulk(r, p, cb_bulk_a), 0);
            exp_bulk++;
        } else {
            CHECK_EQ(xrcu_retire_bulk(r, p, cb_bulk_b), 0);
            exp_bulk++;
        }
    }
    xrcu_flush(r);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_single_a.load() == exp_sa
            && g_single_b.load() == exp_sb
            && g_bulk_items.load() == exp_bulk
            && xrcu_reclaimed(r) == 300;
    }));
    CHECK(g_bulk_calls.load() < exp_bulk);

    xrcu_unregister(r);
    xrcu_destroy(r);
}
