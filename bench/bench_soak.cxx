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

#include "bench_harness.hpp"

#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <thread>
#include <vector>

using namespace xrcu_bench;

namespace
{

struct SoakAlloc
{
    std::atomic<size_t> bytes_live {0};
    std::atomic<size_t> peak_bytes {0};

    static void* alloc_fn(size_t align, size_t size, void* ctx)
    {
        auto* self = static_cast<SoakAlloc*>(ctx);
        size_t sz = (size + align - 1u) & ~(align - 1u);
#if defined(_WIN32)
        void* p = _aligned_malloc(sz, align);
#else
        void* p = std::aligned_alloc(align, sz);
#endif /*& defined(_WIN32) */
        if (p) {
            size_t cur =
                self->bytes_live.fetch_add(size, std::memory_order_relaxed)
                + size;
            size_t prev = self->peak_bytes.load(std::memory_order_relaxed);
            while (
                cur > prev
                && !self->peak_bytes.compare_exchange_weak(
                    prev, cur, std::memory_order_relaxed
                )
            ) {}
        }
        return p;
    }

    static void free_fn(void* p, size_t size, void* ctx)
    {
        if (!p) {
            return;
        }
        auto* self = static_cast<SoakAlloc*>(ctx);
        self->bytes_live.fetch_sub(size, std::memory_order_relaxed);
#if defined(_WIN32)
        _aligned_free(p);
#else
        std::free(p);
#endif /*& defined(_WIN32) */
    }

    xrcu_alloc_t make()
    {
        return xrcu_alloc_t {&SoakAlloc::alloc_fn, &SoakAlloc::free_fn, this};
    }
};

struct SoakObj
{
    static constexpr uint64_t kAlive = 0x50a4cafe12345678ull;
    static constexpr uint64_t kDead = 0xdead50a4dead50a4ull;
    std::atomic<uint64_t> magic {kAlive};
    uint64_t seq;
};

static std::atomic<uint64_t> g_soak_reclaimed {0};

static void
soak_reclaim_single(void* p)
{
    auto* obj = static_cast<SoakObj*>(p);
    if (obj->magic.exchange(SoakObj::kDead, std::memory_order_acq_rel)
        != SoakObj::kAlive) {
        std::abort();
    }
    delete obj;
    g_soak_reclaimed.fetch_add(1, std::memory_order_relaxed);
}

static void
soak_reclaim_bulk(void** ptrs, size_t n)
{
    for (size_t i = 0; i < n; ++i) {
        soak_reclaim_single(ptrs[i]);
    }
}

}    // namespace

XRCU_BENCH(soak_matrix)
{
    double dur_sec = cfg.soak_sec;
    if (dur_sec <= 0.0) {
        return;
    }

    int nt = cfg.threads.empty() ? 4 : cfg.threads.back();
    uint32_t nmon = cfg.monitors.empty() ? 2u : cfg.monitors.back();

    RssMonitor rmon;
    rmon.start();

    SoakAlloc sa;
    xrcu_alloc_t al = sa.make();
    xrcu_t* r = xrcu_create(nmon, &al);
    if (!r) {
        std::abort();
    }

    g_soak_reclaimed.store(0, std::memory_order_relaxed);
    std::atomic<SoakObj*> shared {
        new SoakObj {SoakObj::kAlive, 1}
    };
    std::atomic<bool> stop {false};
    std::atomic<uint64_t> total_ops {0};
    std::atomic<uint64_t> total_retired {0};
    std::atomic<uint64_t> max_lag {0};

    SpinBarrier bar(nt + 1);
    std::vector<std::thread> ths;
    std::vector<std::vector<uint64_t>> tlats(static_cast<size_t>(nt));
    ths.reserve(static_cast<size_t>(nt));

    for (int t = 0; t < nt; ++t) {
        ths.emplace_back([&, t]() {
            auto& lat = tlats[static_cast<size_t>(t)];
            lat.reserve(65536);
            BENCH_OK(xrcu_register(r));
            bar.wait();

            uint64_t ops = 0;
            uint64_t retired = 0;
            uint64_t rng = 0x9e3779b97f4a7c15ull ^ static_cast<uint64_t>(t + 1);

            while (!stop.load(std::memory_order_acquire)) {
                rng ^= rng >> 12;
                rng ^= rng << 25;
                rng ^= rng >> 27;
                uint64_t roll = (rng * 0x2545f4914f6cdd1dull) & 255u;

                bool sample = ((ops & 255u) == 0u);
                uint64_t t0 = sample ? now_ns() : 0;

                if (roll < 200u) {
                    xrcu_read_lock(r);
                    SoakObj* p = xrcu_deref(&shared);
                    if (p->magic.load(std::memory_order_relaxed)
                        != SoakObj::kAlive) {
                        std::abort();
                    }
                    xrcu_read_unlock(r);
                } else if (roll < 224u) {
                    uint32_t slot = static_cast<uint32_t>(
                        (roll & 1u) ? (ops & 3u) : (8u + (ops & 15u))
                    );
                    xrcu_read_lock(r);
                    SoakObj* p = xrcu_deref(&shared);
                    BENCH_OK(xrcu_pin(r, slot, p));
                    xrcu_read_unlock(r);
                    if (p->magic.load(std::memory_order_relaxed)
                        != SoakObj::kAlive) {
                        std::abort();
                    }
                    xrcu_unpin(r, slot);
                } else if (roll < 252u) {
                    auto* next = new SoakObj {SoakObj::kAlive, ops};
                    SoakObj* old =
                        shared.exchange(next, std::memory_order_acq_rel);
                    if (roll & 1u) {
                        BENCH_OK(xrcu_retire(r, old, soak_reclaim_single));
                    } else {
                        BENCH_OK(xrcu_retire_bulk(r, old, soak_reclaim_bulk));
                    }
                    retired++;
                    uint64_t rec_now =
                        g_soak_reclaimed.load(std::memory_order_relaxed);
                    uint64_t lag =
                        retired >= rec_now ? (retired - rec_now) : 0ull;
                    uint64_t prev_lag = max_lag.load(std::memory_order_relaxed);
                    while (
                        lag > prev_lag
                        && !max_lag.compare_exchange_weak(
                            prev_lag, lag, std::memory_order_relaxed
                        )
                    ) {}
                } else {
                    xrcu_offline(r);
                    xrcu_online(r);
                }

                if (sample) {
                    lat.push_back(now_ns() - t0);
                }
                if ((++ops & 63u) == 0u) {
                    xrcu_qs(r);
                }
            }

            xrcu_flush(r);
            xrcu_offline(r);
            xrcu_unregister(r);
            total_ops.fetch_add(ops, std::memory_order_relaxed);
            total_retired.fetch_add(retired, std::memory_order_relaxed);
        });
    }

    bar.wait();
    double t0 = now_sec();
    std::this_thread::sleep_for(std::chrono::duration<double>(dur_sec));
    stop.store(true, std::memory_order_release);
    for (auto& th : ths) {
        th.join();
    }
    double elapsed = now_sec() - t0;

    xrcu_destroy(r);
    delete shared.load(std::memory_order_relaxed);

    RssStats rss = rmon.finish();
    LagStats lag {
        total_retired.load(std::memory_order_relaxed),
        g_soak_reclaimed.load(std::memory_order_relaxed),
        max_lag.load(std::memory_order_relaxed)
    };

    if (lag.reclaimed != lag.retired) {
        std::abort();
    }
    if (sa.bytes_live.load() != 0u) {
        std::abort();
    }

    std::vector<uint64_t> all_lats;
    for (auto& v : tlats) {
        all_lats.insert(all_lats.end(), v.begin(), v.end());
    }

    std::string params =
        "sec=" + std::to_string(static_cast<int>(dur_sec))
        + ",peak_kb=" + std::to_string(sa.peak_bytes.load() / 1024u);
    out.push_back(summarize(
        "soak_matrix", params, nt, nmon, total_ops.load(), {elapsed},
        std::move(all_lats), rss, lag
    ));
}
