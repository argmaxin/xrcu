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
#include <chrono>
#include <cstdlib>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace xrcu_test
{

struct TestCase
{
    std::string name;
    std::function<void()> fn;
};

inline std::vector<TestCase>&
registry()
{
    static std::vector<TestCase> tests;
    return tests;
}

struct Registrar
{
    Registrar(char const* name, std::function<void()> fn)
    {
        registry().push_back({name, std::move(fn)});
    }
};

#define XRCU_TEST(name)                                                        \
    static void test_##name();                                                 \
    static ::xrcu_test::Registrar reg_##name(#name, test_##name);              \
    static void test_##name()

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__               \
                      << "]: " << #cond << "\n";                               \
            std::abort();                                                      \
        }                                                                      \
    } while (0)

#define CHECK_EQ(a, b)                                                         \
    do {                                                                       \
        auto _a = (a);                                                         \
        auto _b = (b);                                                         \
        if (!(_a == _b)) {                                                     \
            std::cerr << "FAIL [" << __FILE__ << ":" << __LINE__               \
                      << "]: " << #a << " (" << _a << ") != " << #b << " ("    \
                      << _b << ")\n";                                          \
            std::abort();                                                      \
        }                                                                      \
    } while (0)

struct TrackingAlloc
{
    std::atomic<size_t> allocs {0};
    std::atomic<size_t> frees {0};
    std::atomic<size_t> bytes_live {0};
    std::atomic<int64_t> fail_after {-1};

    static void* alloc_fn(size_t align, size_t size, void* ctx)
    {
        auto* self = static_cast<TrackingAlloc*>(ctx);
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
        auto* self = static_cast<TrackingAlloc*>(ctx);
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
        return xrcu_alloc_t {
            &TrackingAlloc::alloc_fn, &TrackingAlloc::free_fn, this
        };
    }
};

template<typename Pred>
inline bool
wait_until(
    Pred&& pred,
    std::chrono::milliseconds timeout = std::chrono::milliseconds(3000)
)
{
    auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(200));
    }
    return pred();
}

}    // namespace xrcu_test
