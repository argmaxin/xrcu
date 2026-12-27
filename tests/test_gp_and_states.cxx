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
#include <chrono>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using namespace xrcu_test;

static std::atomic<uint64_t> g_gp_cnt {0};

static void
gp_cb(void* p)
{
    if (p) {
        g_gp_cnt.fetch_add(1, std::memory_order_relaxed);
    }
}

XRCU_TEST(gp_multiple_offline_online_cycles)
{
    g_gp_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (int c = 0; c < 15; ++c) {
        CHECK_EQ(
            xrcu_retire(r, reinterpret_cast<void*>((c + 1) * 16), gp_cb), 0
        );
        xrcu_offline(r);
        xrcu_online(r);
        xrcu_qs(r);
    }
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_gp_cnt.load() == 15 && xrcu_reclaimed(r) == 15;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(gp_qs_auto_flushes_after_cgp_advances)
{
    g_gp_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (uintptr_t i = 1; i <= 6; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), gp_cb), 0);
    }
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_gp_cnt.load() == 6 && xrcu_reclaimed(r) == 6;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(gp_unregistered_thread_ops_are_safe_noops)
{
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);

    xrcu_qs(r);
    xrcu_offline(r);
    xrcu_online(r);
    xrcu_flush(r);
    xrcu_unregister(r);

    xrcu_destroy(r);
}

XRCU_TEST(gp_offline_flushes_pending_retires)
{
    g_gp_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (uintptr_t i = 1; i <= 12; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), gp_cb), 0);
    }
    xrcu_offline(r);
    CHECK(wait_until([&]() {
        return g_gp_cnt.load() == 12 && xrcu_reclaimed(r) == 12;
    }));

    xrcu_online(r);
    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(gp_online_after_unregister_is_noop)
{
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);
    xrcu_unregister(r);
    xrcu_online(r);
    xrcu_offline(r);
    xrcu_qs(r);
    xrcu_destroy(r);
}

XRCU_TEST(gp_reregister_same_thread_after_unregister)
{
    g_gp_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);

    for (int round = 0; round < 5; ++round) {
        CHECK_EQ(xrcu_register(r), 0);
        for (uintptr_t i = 1; i <= 8; ++i) {
            CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), gp_cb), 0);
        }
        xrcu_flush(r);
        xrcu_qs(r);
        xrcu_unregister(r);
    }

    CHECK(wait_until([&]() {
        return g_gp_cnt.load() == 40 && xrcu_reclaimed(r) == 40;
    }));
    xrcu_destroy(r);
}

XRCU_TEST(gp_multi_monitor_quorum_progress)
{
    g_gp_cnt.store(0);
    xrcu_t* r = xrcu_create(4, nullptr);
    CHECK(r != nullptr);

    std::vector<std::thread> threads;
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([&]() {
            CHECK_EQ(xrcu_register(r), 0);
            for (uintptr_t i = 1; i <= 100; ++i) {
                CHECK_EQ(
                    xrcu_retire(r, reinterpret_cast<void*>(i * 16), gp_cb), 0
                );
                if ((i & 15) == 0) {
                    xrcu_qs(r);
                }
            }
            xrcu_flush(r);
            xrcu_offline(r);
            xrcu_unregister(r);
        });
    }
    for (auto& th : threads) {
        th.join();
    }

    CHECK(wait_until([&]() {
        return g_gp_cnt.load() == 800 && xrcu_reclaimed(r) == 800;
    }));
    xrcu_destroy(r);
}

XRCU_TEST(gp_single_reader_blocked_delays_reclamation_until_qs)
{
    g_gp_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);

    std::atomic<bool> ready {false};
    std::atomic<bool> unblock {false};

    std::thread blocker([&]() {
        CHECK_EQ(xrcu_register(r), 0);
        ready.store(true, std::memory_order_release);
        while (!unblock.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        xrcu_qs(r);
        xrcu_offline(r);
        xrcu_unregister(r);
    });

    CHECK(wait_until([&]() { return ready.load(std::memory_order_acquire); }));
    CHECK_EQ(xrcu_register(r), 0);
    CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(0x1000), gp_cb), 0);
    xrcu_flush(r);

    for (int i = 0; i < 8; ++i) {
        xrcu_qs(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK_EQ(g_gp_cnt.load(), 0ull);

    unblock.store(true, std::memory_order_release);
    blocker.join();

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_gp_cnt.load() == 1 && xrcu_reclaimed(r) == 1;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(gp_reclaimed_counter_monotonic_and_exact)
{
    g_gp_cnt.store(0);
    xrcu_t* r = xrcu_create(2, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    uint64_t prev = 0;
    for (int batch = 0; batch < 10; ++batch) {
        for (uintptr_t i = 1; i <= 50; ++i) {
            CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), gp_cb), 0);
        }
        xrcu_flush(r);
        xrcu_qs(r);
        uint64_t cur = xrcu_reclaimed(r);
        CHECK(cur >= prev);
        prev = cur;
    }

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return xrcu_reclaimed(r) == 500 && g_gp_cnt.load() == 500;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(gp_bulk_mixed_callbacks_preserve_exact_ptrs)
{
    static std::mutex mtx;
    static std::set<uintptr_t> seen_a, seen_b;
    seen_a.clear();
    seen_b.clear();

    auto bulk_a = [](void** ptrs, size_t n) {
        std::lock_guard<std::mutex> lk(mtx);
        for (size_t i = 0; i < n; ++i) {
            auto v = reinterpret_cast<uintptr_t>(ptrs[i]);
            CHECK(seen_a.insert(v).second);
        }
    };
    auto bulk_b = [](void** ptrs, size_t n) {
        std::lock_guard<std::mutex> lk(mtx);
        for (size_t i = 0; i < n; ++i) {
            auto v = reinterpret_cast<uintptr_t>(ptrs[i]);
            CHECK(seen_b.insert(v).second);
        }
    };

    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (uintptr_t i = 1; i <= 100; ++i) {
        if (i & 1) {
            CHECK_EQ(
                xrcu_retire_bulk(r, reinterpret_cast<void*>(i * 16), bulk_a), 0
            );
        } else {
            CHECK_EQ(
                xrcu_retire_bulk(r, reinterpret_cast<void*>(i * 16), bulk_b), 0
            );
        }
    }
    xrcu_flush(r);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return xrcu_reclaimed(r) == 100;
    }));
    CHECK_EQ(seen_a.size(), 50u);
    CHECK_EQ(seen_b.size(), 50u);

    xrcu_unregister(r);
    xrcu_destroy(r);
}
