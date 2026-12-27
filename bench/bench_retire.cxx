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
#include <thread>
#include <vector>

using namespace xrcu_bench;

namespace
{

static thread_local uint64_t t_sink = 0;
static std::atomic<uint64_t> g_ret_reclaimed {0};

static void
cb_single(void* p)
{
    if (p) {
        t_sink++;
        g_ret_reclaimed.fetch_add(1, std::memory_order_relaxed);
    }
}

static void
cb_bulk(void** ptrs, size_t n)
{
    (void) ptrs;
    t_sink += n;
    g_ret_reclaimed.fetch_add(n, std::memory_order_relaxed);
}

}    // namespace

XRCU_BENCH(retire_matrix)
{
    constexpr size_t kPoolN = 2048;
    std::vector<uintptr_t> pool(kPoolN);
    for (size_t i = 0; i < kPoolN; ++i) {
        pool[i] = (i + 1) * 64;
    }

    char const* mode_names[3] = {"single", "bulk", "mixed"};
    uint64_t base_iters = static_cast<uint64_t>(100000.0 * cfg.scale);
    if (base_iters < 4096) {
        base_iters = 4096;
    }

    for (uint32_t nmon : cfg.monitors) {
        for (int nt : cfg.threads) {
            for (int mode = 0; mode < 3; ++mode) {
                for (uint32_t qs_stride : cfg.qs_strides) {
                    uint32_t qs_mask = qs_stride - 1u;
                    std::vector<double> run_secs;
                    std::vector<uint64_t> all_lats;
                    run_secs.reserve(static_cast<size_t>(cfg.runs));
                    RssStats last_rss {};
                    LagStats last_lag {};

                    for (int k = 0; k < cfg.runs; ++k) {
                        RssMonitor rmon;
                        rmon.start();
                        g_ret_reclaimed.store(0, std::memory_order_relaxed);
                        std::atomic<uint64_t> retired_tot {0};
                        std::atomic<uint64_t> max_lag {0};

                        xrcu_t* r = xrcu_create(nmon, nullptr);
                        SpinBarrier bar(nt);
                        std::vector<std::thread> ths;
                        std::vector<std::vector<uint64_t>> tlats(
                            static_cast<size_t>(nt)
                        );
                        ths.reserve(static_cast<size_t>(nt));

                        for (int t = 0; t < nt; ++t) {
                            ths.emplace_back([&, t]() {
                                auto& lat = tlats[static_cast<size_t>(t)];
                                lat.reserve(base_iters / 64u + 16u);
                                BENCH_OK(xrcu_register(r));
                                bar.wait();
                                uint64_t local_ret = 0;
                                for (uint64_t i = 0; i < base_iters; ++i) {
                                    void* p = reinterpret_cast<void*>(pool
                                            [(i
                                                 + static_cast<uint64_t>(t)
                                                       * 31u)
                                                & (kPoolN - 1)]);
                                    bool sample = ((i & 63u) == 0u);
                                    uint64_t t0 = sample ? now_ns() : 0;
                                    if (mode == 0) {
                                        BENCH_OK(xrcu_retire(r, p, cb_single));
                                    } else if (mode == 1) {
                                        BENCH_OK(
                                            xrcu_retire_bulk(r, p, cb_bulk)
                                        );
                                    } else {
                                        if (i & 1u) {
                                            BENCH_OK(
                                                xrcu_retire(r, p, cb_single)
                                            );
                                        } else {
                                            BENCH_OK(
                                                xrcu_retire_bulk(r, p, cb_bulk)
                                            );
                                        }
                                    }
                                    if (sample) {
                                        lat.push_back(now_ns() - t0);
                                    }
                                    local_ret++;
                                    if ((i & 127u) == 0u) {
                                        uint64_t est_ret =
                                            retired_tot.load(
                                                std::memory_order_relaxed
                                            )
                                            + local_ret;
                                        uint64_t est_rec = g_ret_reclaimed.load(
                                            std::memory_order_relaxed
                                        );
                                        uint64_t lag = est_ret >= est_rec
                                                         ? (est_ret - est_rec)
                                                         : 0ull;
                                        uint64_t prev = max_lag.load(
                                            std::memory_order_relaxed
                                        );
                                        while (
                                            lag > prev
                                            && !max_lag.compare_exchange_weak(
                                                prev, lag,
                                                std::memory_order_relaxed
                                            )
                                        ) {}
                                    }
                                    if ((i & qs_mask) == 0u) {
                                        xrcu_qs(r);
                                    }
                                }
                                retired_tot.fetch_add(
                                    local_ret, std::memory_order_relaxed
                                );
                                xrcu_flush(r);
                                xrcu_offline(r);
                                xrcu_unregister(r);
                            });
                        }
                        double t0 = now_sec();
                        for (auto& th : ths) {
                            th.join();
                        }
                        xrcu_destroy(r);
                        run_secs.push_back(now_sec() - t0);
                        last_rss = rmon.finish();
                        last_lag = LagStats {
                            retired_tot.load(std::memory_order_relaxed),
                            g_ret_reclaimed.load(std::memory_order_relaxed),
                            max_lag.load(std::memory_order_relaxed)
                        };
                        for (auto& v : tlats) {
                            all_lats.insert(all_lats.end(), v.begin(), v.end());
                        }
                    }

                    std::string params = std::string("mode=") + mode_names[mode]
                                       + ",qs=" + std::to_string(qs_stride);
                    out.push_back(summarize(
                        "retire_matrix", params, nt, nmon,
                        static_cast<uint64_t>(nt) * base_iters,
                        std::move(run_secs), std::move(all_lats), last_rss,
                        last_lag
                    ));
                }
            }
        }
    }
}
