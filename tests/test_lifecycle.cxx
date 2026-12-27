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
#include <thread>
#include <vector>

using namespace xrcu_test;

XRCU_TEST(lifecycle_null_and_invalid_args)
{
    xrcu_destroy(nullptr);
    xrcu_unregister(nullptr);
    xrcu_qs(nullptr);
    xrcu_offline(nullptr);
    xrcu_online(nullptr);
    xrcu_flush(nullptr);
    xrcu_unpin(nullptr, 0);
    CHECK_EQ(xrcu_reclaimed(nullptr), 0ull);
    CHECK_EQ(xrcu_register(nullptr), -1);
    CHECK_EQ(xrcu_pin(nullptr, 0, reinterpret_cast<void*>(0x100)), -1);
    CHECK_EQ(xrcu_retire(nullptr, nullptr, nullptr), -1);
    CHECK_EQ(xrcu_retire_bulk(nullptr, nullptr, nullptr), -1);

    xrcu_alloc_t bad1 {nullptr, nullptr, nullptr};
    CHECK(xrcu_create(1, &bad1) == nullptr);
}

XRCU_TEST(lifecycle_create_destroy_default_and_custom_alloc)
{
    xrcu_t* r_default = xrcu_create(0, nullptr);
    CHECK(r_default != nullptr);
    xrcu_destroy(r_default);

    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(2, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);
    CHECK_EQ(xrcu_register(r), 0);
    xrcu_unregister(r);
    xrcu_unregister(r);
    xrcu_destroy(r);

    CHECK(ta.allocs.load() > 0);
    CHECK_EQ(ta.allocs.load(), ta.frees.load());
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(lifecycle_oom_during_create)
{
    for (int64_t fail_at = 0; fail_at < 8; ++fail_at) {
        TrackingAlloc ta;
        ta.fail_after.store(fail_at);
        xrcu_alloc_t al = ta.make();
        xrcu_t* r = xrcu_create(2, &al);
        if (r) {
            xrcu_destroy(r);
        }
        CHECK_EQ(ta.allocs.load(), ta.frees.load());
        CHECK_EQ(ta.bytes_live.load(), 0u);
    }
}

XRCU_TEST(lifecycle_tss_destructor_on_thread_exit)
{
    static std::atomic<uint64_t> cb_count {0};
    cb_count.store(0);

    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);

    auto cb = [](void* p) {
        if (p) {
            cb_count.fetch_add(1, std::memory_order_relaxed);
        }
    };

    std::thread t([&]() {
        CHECK_EQ(xrcu_register(r), 0);
        for (uintptr_t i = 1; i <= 10; ++i) {
            CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), cb), 0);
        }
    });
    t.join();

    CHECK(wait_until([&]() {
        return cb_count.load() == 10 && xrcu_reclaimed(r) == 10;
    }));

    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}
