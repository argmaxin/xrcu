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
#include <thread>

using namespace xrcu_test;

static std::atomic<uint64_t> g_hz_reclaimed {0};
static std::atomic<uintptr_t> g_hz_last_ptr {0};

static void
hz_cb(void* p)
{
    g_hz_last_ptr.store(
        reinterpret_cast<uintptr_t>(p), std::memory_order_relaxed
    );
    g_hz_reclaimed.fetch_add(1, std::memory_order_relaxed);
}

XRCU_TEST(hazard_pin_prevents_reclamation_inline_and_ext)
{
    g_hz_reclaimed.store(0);
    g_hz_last_ptr.store(0);

    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    void* p_inline = reinterpret_cast<void*>(0x1000);
    void* p_ext = reinterpret_cast<void*>(0x2000);
    void* p_unpinned = reinterpret_cast<void*>(0x3000);

    CHECK_EQ(xrcu_pin(r, 1, p_inline), 0);
    CHECK_EQ(xrcu_pin(r, 25, p_ext), 0);

    CHECK_EQ(xrcu_retire(r, p_inline, hz_cb), 0);
    CHECK_EQ(xrcu_retire(r, p_ext, hz_cb), 0);
    CHECK_EQ(xrcu_retire(r, p_unpinned, hz_cb), 0);
    xrcu_flush(r);

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hz_reclaimed.load() == 1 && xrcu_reclaimed(r) == 1;
    }));
    CHECK_EQ(g_hz_last_ptr.load(), reinterpret_cast<uintptr_t>(p_unpinned));

    for (int i = 0; i < 10; ++i) {
        xrcu_qs(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    CHECK_EQ(g_hz_reclaimed.load(), 1ull);

    CHECK_EQ(xrcu_pin(r, 1, nullptr), 0);
    xrcu_unpin(r, 25);

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hz_reclaimed.load() == 3 && xrcu_reclaimed(r) == 3;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(hazard_unregistered_pin_fails)
{
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_pin(r, 0, reinterpret_cast<void*>(0x100)), -1);
    xrcu_unpin(r, 0);
    xrcu_destroy(r);
}
