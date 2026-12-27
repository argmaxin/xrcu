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

using namespace xrcu_test;

static std::atomic<uint64_t> g_off_reclaimed {0};

static void
off_cb(void* p)
{
    if (p) {
        g_off_reclaimed.fetch_add(1, std::memory_order_relaxed);
    }
}

XRCU_TEST(offline_allows_grace_period_progress)
{
    g_off_reclaimed.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);

    std::atomic<bool> reader_offline {false};
    std::atomic<bool> done {false};

    std::thread sleepy_reader([&]() {
        CHECK_EQ(xrcu_register(r), 0);
        xrcu_offline(r);
        reader_offline.store(true, std::memory_order_release);
        while (!done.load(std::memory_order_acquire)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        xrcu_online(r);
        xrcu_qs(r);
        xrcu_unregister(r);
    });

    CHECK(wait_until([&]() {
        return reader_offline.load(std::memory_order_acquire);
    }));

    CHECK_EQ(xrcu_register(r), 0);
    for (uintptr_t i = 1; i <= 32; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 64), off_cb), 0);
    }
    xrcu_flush(r);

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_off_reclaimed.load() == 32 && xrcu_reclaimed(r) == 32;
    }));

    done.store(true, std::memory_order_release);
    sleepy_reader.join();
    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(rcu_pointer_macros_cpp)
{
    struct Node
    {
        int value;
    };

    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    std::atomic<Node*> shared {new Node {42}};

    xrcu_read_lock(r);
    Node* cur = xrcu_deref(&shared);
    CHECK_EQ(cur->value, 42);
    xrcu_read_unlock(r);

    Node* next = new Node {99};
    xrcu_assign_ptr(&shared, next);
    CHECK_EQ(
        xrcu_retire(r, cur, [](void* p) { delete static_cast<Node*>(p); }), 0
    );
    xrcu_flush(r);

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return xrcu_reclaimed(r) == 1;
    }));

    delete shared.load();
    xrcu_unregister(r);
    xrcu_destroy(r);
}
