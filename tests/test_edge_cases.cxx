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
#include <vector>

using namespace xrcu_test;

static std::atomic<uint64_t> g_edge_cnt {0};

static void
edge_cb(void* p)
{
    (void) p;
    g_edge_cnt.fetch_add(1, std::memory_order_relaxed);
}

static void
edge_bulk_cb(void** ptrs, size_t n)
{
    CHECK(ptrs != nullptr);
    g_edge_cnt.fetch_add(n, std::memory_order_relaxed);
}

XRCU_TEST(edge_reclaim_exact_slab_boundary_252)
{
    g_edge_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (uintptr_t i = 1; i <= 252; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), edge_cb), 0);
    }
    xrcu_flush(r);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_edge_cnt.load() == 252 && xrcu_reclaimed(r) == 252;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(edge_reclaim_slab_boundary_251_and_253)
{
    for (uint64_t n : {251ull, 253ull}) {
        g_edge_cnt.store(0);
        xrcu_t* r = xrcu_create(1, nullptr);
        CHECK(r != nullptr);
        CHECK_EQ(xrcu_register(r), 0);

        for (uintptr_t i = 1; i <= n; ++i) {
            CHECK_EQ(
                xrcu_retire(r, reinterpret_cast<void*>(i * 16), edge_cb), 0
            );
        }
        xrcu_flush(r);
        CHECK(wait_until([&]() {
            xrcu_qs(r);
            return g_edge_cnt.load() == n && xrcu_reclaimed(r) == n;
        }));

        xrcu_unregister(r);
        xrcu_destroy(r);
    }
}

XRCU_TEST(edge_reclaim_word_boundaries_63_64_65_128_192)
{
    for (uint64_t n : {63ull, 64ull, 65ull, 128ull, 192ull}) {
        g_edge_cnt.store(0);
        xrcu_t* r = xrcu_create(1, nullptr);
        CHECK(r != nullptr);
        CHECK_EQ(xrcu_register(r), 0);

        for (uintptr_t i = 1; i <= n; ++i) {
            if (i & 1) {
                CHECK_EQ(
                    xrcu_retire(r, reinterpret_cast<void*>(i * 16), edge_cb), 0
                );
            } else {
                CHECK_EQ(
                    xrcu_retire_bulk(
                        r, reinterpret_cast<void*>(i * 16), edge_bulk_cb
                    ),
                    0
                );
            }
        }
        xrcu_flush(r);
        CHECK(wait_until([&]() {
            xrcu_qs(r);
            return g_edge_cnt.load() == n && xrcu_reclaimed(r) == n;
        }));

        xrcu_unregister(r);
        xrcu_destroy(r);
    }
}

XRCU_TEST(edge_reclaim_inline_cap_exact_4_and_5)
{
    for (uint64_t n : {4ull, 5ull}) {
        g_edge_cnt.store(0);
        xrcu_t* r = xrcu_create(1, nullptr);
        CHECK(r != nullptr);
        CHECK_EQ(xrcu_register(r), 0);

        for (uintptr_t i = 1; i <= n; ++i) {
            CHECK_EQ(
                xrcu_retire(r, reinterpret_cast<void*>(i * 32), edge_cb), 0
            );
        }
        xrcu_flush(r);
        CHECK(wait_until([&]() {
            xrcu_qs(r);
            return g_edge_cnt.load() == n && xrcu_reclaimed(r) == n;
        }));

        xrcu_unregister(r);
        xrcu_destroy(r);
    }
}

XRCU_TEST(edge_reclaim_null_pointer_with_valid_cb)
{
    g_edge_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (int i = 0; i < 8; ++i) {
        CHECK_EQ(xrcu_retire(r, nullptr, edge_cb), 0);
    }
    xrcu_flush(r);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_edge_cnt.load() == 8 && xrcu_reclaimed(r) == 8;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(edge_flush_empty_and_repeated_flush)
{
    g_edge_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    xrcu_flush(r);
    xrcu_flush(r);
    CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(0x40), edge_cb), 0);
    xrcu_flush(r);
    xrcu_flush(r);

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_edge_cnt.load() == 1 && xrcu_reclaimed(r) == 1;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(edge_destroy_with_unflushed_inline_and_partial_slab)
{
    g_edge_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (uintptr_t i = 1; i <= 10; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), edge_cb), 0);
    }
    xrcu_destroy(r);
    CHECK_EQ(g_edge_cnt.load(), 10ull);
}

XRCU_TEST(edge_destroy_with_pinned_hazards_force_reclaims)
{
    g_edge_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    void* p = reinterpret_cast<void*>(0x12340);
    CHECK_EQ(xrcu_pin(r, 0, p), 0);
    CHECK_EQ(xrcu_retire(r, p, edge_cb), 0);
    xrcu_flush(r);

    xrcu_destroy(r);
    CHECK_EQ(g_edge_cnt.load(), 1ull);
}

XRCU_TEST(edge_retire_from_monitor_callback_returns_error)
{
    static xrcu_t* g_rcu_ptr = nullptr;
    static std::atomic<int> g_cb_ret {0};
    g_cb_ret.store(0);

    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    g_rcu_ptr = r;
    CHECK_EQ(xrcu_register(r), 0);

    auto cb = [](void* p) {
        (void) p;
        int rc =
            xrcu_retire(g_rcu_ptr, reinterpret_cast<void*>(0x9990), edge_cb);
        g_cb_ret.store(rc, std::memory_order_release);
    };

    CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(0x1000), cb), 0);
    xrcu_flush(r);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_cb_ret.load(std::memory_order_acquire) == -1
            && xrcu_reclaimed(r) == 1;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(edge_multiple_independent_rcu_instances)
{
    static std::atomic<uint64_t> c1 {0}, c2 {0};
    c1.store(0);
    c2.store(0);

    xrcu_t* r1 = xrcu_create(1, nullptr);
    xrcu_t* r2 = xrcu_create(1, nullptr);
    CHECK(r1 != nullptr && r2 != nullptr);

    CHECK_EQ(xrcu_register(r1), 0);
    CHECK_EQ(xrcu_register(r2), 0);

    for (uintptr_t i = 1; i <= 20; ++i) {
        CHECK_EQ(
            xrcu_retire(
                r1, reinterpret_cast<void*>(i * 16),
                [](void*) { c1.fetch_add(1); }
            ),
            0
        );
        CHECK_EQ(
            xrcu_retire(
                r2, reinterpret_cast<void*>(i * 32),
                [](void*) { c2.fetch_add(1); }
            ),
            0
        );
    }
    xrcu_flush(r1);
    xrcu_flush(r2);

    CHECK(wait_until([&]() {
        xrcu_qs(r1);
        xrcu_qs(r2);
        return c1.load() == 20
            && c2.load() == 20
            && xrcu_reclaimed(r1) == 20
            && xrcu_reclaimed(r2) == 20;
    }));

    xrcu_unregister(r1);
    xrcu_unregister(r2);
    xrcu_destroy(r1);
    xrcu_destroy(r2);
}
