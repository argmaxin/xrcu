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
#include <cstdint>
#include <mutex>
#include <set>
#include <thread>
#include <vector>

using namespace xrcu_test;

namespace
{

std::atomic<int> g_single_count {0};
std::atomic<int> g_bulk_a_count {0};
std::atomic<int> g_bulk_b_count {0};
std::mutex g_seen_mu;
std::set<uintptr_t> g_seen_bulk_a;

void
reclaim_single(void* ptr)
{
    (void) ptr;
    g_single_count.fetch_add(1, std::memory_order_relaxed);
}

void
reclaim_bulk_a(void** ptrs, size_t count)
{
    std::lock_guard<std::mutex> lk(g_seen_mu);
    for (size_t i = 0; i < count; i++) {
        g_seen_bulk_a.insert(reinterpret_cast<uintptr_t>(ptrs[i]));
    }
    g_bulk_a_count.fetch_add(
        static_cast<int>(count), std::memory_order_relaxed
    );
}

void
reclaim_bulk_b(void** ptrs, size_t count)
{
    (void) ptrs;
    g_bulk_b_count.fetch_add(
        static_cast<int>(count), std::memory_order_relaxed
    );
}

}    // namespace

XRCU_TEST(hazard_pin_null_unpins_inline_and_ext)
{
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    g_single_count.store(0);
    int a = 1;
    int b = 2;

    CHECK_EQ(xrcu_pin(r, 1, &a), 0);
    CHECK_EQ(xrcu_pin(r, 20, &b), 0);

    CHECK_EQ(xrcu_retire(r, &a, reclaim_single), 0);
    CHECK_EQ(xrcu_retire(r, &b, reclaim_single), 0);
    xrcu_flush(r);
    xrcu_qs(r);

    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK_EQ(g_single_count.load(), 0);

    CHECK_EQ(xrcu_pin(r, 1, nullptr), 0);
    CHECK_EQ(xrcu_pin(r, 20, nullptr), 0);

    CHECK(wait_until([&] {
        xrcu_qs(r);
        return g_single_count.load() == 2;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
    CHECK_EQ(ta.allocs.load(), ta.frees.load());
}

XRCU_TEST(hazard_hzbuf_growth_over_64_distinct_pins)
{
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    constexpr int N = 150;
    std::vector<int> objs(N, 0);
    g_single_count.store(0);

    for (int i = 0; i < N; i++) {
        CHECK_EQ(xrcu_pin(r, static_cast<uint32_t>(i), &objs[N - 1 - i]), 0);
    }
    for (int i = 0; i < N; i++) {
        CHECK_EQ(xrcu_retire(r, &objs[i], reclaim_single), 0);
    }
    xrcu_flush(r);
    xrcu_qs(r);

    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK_EQ(g_single_count.load(), 0);

    for (int i = 0; i < N; i += 2) {
        xrcu_unpin(r, static_cast<uint32_t>(i));
    }
    CHECK(wait_until([&] {
        xrcu_qs(r);
        return g_single_count.load() == N / 2;
    }));

    for (int i = 1; i < N; i += 2) {
        xrcu_unpin(r, static_cast<uint32_t>(i));
    }
    CHECK(wait_until([&] {
        xrcu_qs(r);
        return g_single_count.load() == N;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
    CHECK_EQ(ta.allocs.load(), ta.frees.load());
}

XRCU_TEST(reclaim_bulk_compaction_preserves_bulk_bit_and_word_boundary)
{
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    g_bulk_a_count.store(0);
    g_bulk_b_count.store(0);
    {
        std::lock_guard<std::mutex> lk(g_seen_mu);
        g_seen_bulk_a.clear();
    }

    constexpr int N = 80;
    std::vector<int> objs(N, 0);

    CHECK_EQ(xrcu_pin(r, 0, &objs[0]), 0);
    CHECK_EQ(xrcu_pin(r, 1, &objs[63]), 0);
    CHECK_EQ(xrcu_pin(r, 2, &objs[64]), 0);
    CHECK_EQ(xrcu_pin(r, 3, &objs[79]), 0);

    int expected_a = 0;
    int expected_b = 0;
    for (int i = 0; i < N; i++) {
        if (i == 30 || i == 31) {
            CHECK_EQ(xrcu_retire_bulk(r, &objs[i], reclaim_bulk_b), 0);
            expected_b++;
        } else {
            CHECK_EQ(xrcu_retire_bulk(r, &objs[i], reclaim_bulk_a), 0);
            expected_a++;
        }
    }
    xrcu_flush(r);

    CHECK(wait_until([&] {
        xrcu_qs(r);
        return g_bulk_a_count.load() == expected_a - 4
            && g_bulk_b_count.load() == expected_b;
    }));

    for (uint32_t s = 0; s < 4; s++) {
        xrcu_unpin(r, s);
    }

    CHECK(wait_until([&] {
        xrcu_qs(r);
        return g_bulk_a_count.load() == expected_a;
    }));

    {
        std::lock_guard<std::mutex> lk(g_seen_mu);
        CHECK_EQ(static_cast<int>(g_seen_bulk_a.size()), expected_a);
        CHECK(g_seen_bulk_a.count(reinterpret_cast<uintptr_t>(&objs[0])) == 1);
        CHECK(g_seen_bulk_a.count(reinterpret_cast<uintptr_t>(&objs[63])) == 1);
        CHECK(g_seen_bulk_a.count(reinterpret_cast<uintptr_t>(&objs[64])) == 1);
        CHECK(g_seen_bulk_a.count(reinterpret_cast<uintptr_t>(&objs[79])) == 1);
    }

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(alloc_oom_during_reapdead_draininl_retries_and_recovers)
{
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);

    g_single_count.store(0);
    int items[3] = {1, 2, 3};

    std::thread worker([&] {
        CHECK_EQ(xrcu_register(r), 0);
        for (int i = 0; i < 3; i++) {
            CHECK_EQ(xrcu_retire(r, &items[i], reclaim_single), 0);
        }
        ta.fail_after.store(0, std::memory_order_relaxed);
        xrcu_unregister(r);
    });
    worker.join();

    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    CHECK_EQ(g_single_count.load(), 0);

    ta.fail_after.store(-1, std::memory_order_relaxed);
    CHECK(wait_until([&] { return g_single_count.load() == 3; }));

    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
    CHECK_EQ(ta.allocs.load(), ta.frees.load());
}

XRCU_TEST(lifecycle_register_idempotent_no_slot_leak)
{
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);

    CHECK_EQ(xrcu_register(r), 0);
    size_t allocs_after_first = ta.allocs.load();

    for (int i = 0; i < 10; i++) {
        CHECK_EQ(xrcu_register(r), 0);
    }
    CHECK_EQ(ta.allocs.load(), allocs_after_first);

    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
    CHECK_EQ(ta.allocs.load(), ta.frees.load());
}

XRCU_TEST(hazard_held_slab_does_not_starve_newer_slabs)
{
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    g_single_count.store(0);
    int pinned_obj = 42;
    std::vector<int> newer_objs(300, 0);

    CHECK_EQ(xrcu_pin(r, 0, &pinned_obj), 0);
    CHECK_EQ(xrcu_retire(r, &pinned_obj, reclaim_single), 0);
    xrcu_flush(r);

    for (int& v : newer_objs) {
        CHECK_EQ(xrcu_retire(r, &v, reclaim_single), 0);
    }
    xrcu_flush(r);

    CHECK(wait_until([&] {
        xrcu_qs(r);
        return g_single_count.load() == 300;
    }));

    xrcu_unpin(r, 0);
    CHECK(wait_until([&] {
        xrcu_qs(r);
        return g_single_count.load() == 301;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(alloc_zero_leak_after_multimonitor_churn)
{
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(4, &al);
    CHECK(r != nullptr);

    g_single_count.store(0);
    constexpr int kThreads = 8;
    constexpr int kPerThread = 600;
    std::vector<int> pool(kThreads * kPerThread, 0);

    std::vector<std::thread> ts;
    for (int t = 0; t < kThreads; t++) {
        ts.emplace_back([&, t] {
            CHECK_EQ(xrcu_register(r), 0);
            int base = t * kPerThread;
            for (int i = 0; i < kPerThread; i++) {
                if ((i & 31) == 0) {
                    CHECK_EQ(xrcu_pin(r, 25, &pool[base + i]), 0);
                }
                CHECK_EQ(xrcu_retire(r, &pool[base + i], reclaim_single), 0);
                if ((i & 31) == 0) {
                    xrcu_unpin(r, 25);
                }
                if ((i & 63) == 0) {
                    xrcu_qs(r);
                }
            }
            xrcu_unregister(r);
        });
    }
    for (auto& th : ts) {
        th.join();
    }

    CHECK(wait_until([&] {
        return g_single_count.load() == kThreads * kPerThread;
    }));
    CHECK(wait_until([&] {
        return g_single_count.load() == kThreads * kPerThread
            && xrcu_reclaimed(r)
                   == static_cast<uint64_t>(kThreads * kPerThread);
    }));

    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
    CHECK_EQ(ta.allocs.load(), ta.frees.load());
}
