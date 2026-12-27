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

XRCU_BENCH(read_qs_pin_matrix)
{
    uint64_t iters = static_cast<uint64_t>(500000.0 * cfg.scale);
    if (iters < 10000) {
        iters = 10000;
    }
    uint32_t nmon = cfg.monitors.empty() ? 1u : cfg.monitors.front();

    for (int nt : cfg.threads) {
        // 1. read_lock + deref
        {
            std::atomic<uint64_t*> ptr {new uint64_t(42)};
            std::atomic<uint64_t> sink {0};
            std::vector<double> run_secs;
            std::vector<uint64_t> all_lats;
            RssStats last_rss {};
            for (int k = 0; k < cfg.runs; ++k) {
                RssMonitor rmon;
                rmon.start();
                xrcu_t* r = xrcu_create(nmon, nullptr);
                SpinBarrier bar(nt);
                std::vector<std::thread> ths;
                std::vector<std::vector<uint64_t>> tlats(
                    static_cast<size_t>(nt)
                );
                for (int t = 0; t < nt; ++t) {
                    ths.emplace_back([&, t]() {
                        auto& lat = tlats[static_cast<size_t>(t)];
                        lat.reserve(iters / 128u + 16u);
                        BENCH_OK(xrcu_register(r));
                        bar.wait();
                        uint64_t acc = 0;
                        for (uint64_t i = 0; i < iters; ++i) {
                            bool sample = ((i & 127u) == 0u);
                            uint64_t t0 = sample ? now_ns() : 0;
                            xrcu_read_lock(r);
                            uint64_t* p = xrcu_deref(&ptr);
                            acc += *p;
                            xrcu_read_unlock(r);
                            if (sample) {
                                lat.push_back(now_ns() - t0);
                            }
                        }
                        sink.fetch_add(acc, std::memory_order_relaxed);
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
                for (auto& v : tlats) {
                    all_lats.insert(all_lats.end(), v.begin(), v.end());
                }
            }
            delete ptr.load();
            if (sink.load() == 0) {
                std::cerr << "";
            }
            out.push_back(summarize(
                "micro_matrix", "op=read_deref", nt, nmon,
                static_cast<uint64_t>(nt) * iters, std::move(run_secs),
                std::move(all_lats), last_rss, LagStats {}
            ));
        }

        // 2. qs
        {
            std::vector<double> run_secs;
            std::vector<uint64_t> all_lats;
            RssStats last_rss {};
            for (int k = 0; k < cfg.runs; ++k) {
                RssMonitor rmon;
                rmon.start();
                xrcu_t* r = xrcu_create(nmon, nullptr);
                SpinBarrier bar(nt);
                std::vector<std::thread> ths;
                std::vector<std::vector<uint64_t>> tlats(
                    static_cast<size_t>(nt)
                );
                for (int t = 0; t < nt; ++t) {
                    ths.emplace_back([&, t]() {
                        auto& lat = tlats[static_cast<size_t>(t)];
                        lat.reserve(iters / 128u + 16u);
                        BENCH_OK(xrcu_register(r));
                        bar.wait();
                        for (uint64_t i = 0; i < iters; ++i) {
                            bool sample = ((i & 127u) == 0u);
                            uint64_t t0 = sample ? now_ns() : 0;
                            xrcu_qs(r);
                            if (sample) {
                                lat.push_back(now_ns() - t0);
                            }
                        }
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
                for (auto& v : tlats) {
                    all_lats.insert(all_lats.end(), v.begin(), v.end());
                }
            }
            out.push_back(summarize(
                "micro_matrix", "op=qs", nt, nmon,
                static_cast<uint64_t>(nt) * iters, std::move(run_secs),
                std::move(all_lats), last_rss, LagStats {}
            ));
        }

        // 3. pin/unpin across inline and extended slots
        for (uint32_t slot : {0u, 12u, 64u}) {
            void* p = reinterpret_cast<void*>(0x1000);
            std::vector<double> run_secs;
            std::vector<uint64_t> all_lats;
            RssStats last_rss {};
            for (int k = 0; k < cfg.runs; ++k) {
                RssMonitor rmon;
                rmon.start();
                xrcu_t* r = xrcu_create(nmon, nullptr);
                SpinBarrier bar(nt);
                std::vector<std::thread> ths;
                std::vector<std::vector<uint64_t>> tlats(
                    static_cast<size_t>(nt)
                );
                for (int t = 0; t < nt; ++t) {
                    ths.emplace_back([&, t]() {
                        auto& lat = tlats[static_cast<size_t>(t)];
                        lat.reserve(iters / 128u + 16u);
                        BENCH_OK(xrcu_register(r));
                        BENCH_OK(xrcu_pin(r, slot, p));
                        xrcu_unpin(r, slot);
                        bar.wait();
                        for (uint64_t i = 0; i < iters; ++i) {
                            bool sample = ((i & 127u) == 0u);
                            uint64_t t0 = sample ? now_ns() : 0;
                            BENCH_OK(xrcu_pin(r, slot, p));
                            xrcu_unpin(r, slot);
                            if (sample) {
                                lat.push_back(now_ns() - t0);
                            }
                        }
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
                for (auto& v : tlats) {
                    all_lats.insert(all_lats.end(), v.begin(), v.end());
                }
            }
            out.push_back(summarize(
                "micro_matrix", "op=pin_unpin,slot=" + std::to_string(slot), nt,
                nmon, static_cast<uint64_t>(nt) * iters, std::move(run_secs),
                std::move(all_lats), last_rss, LagStats {}
            ));
        }
    }
}
