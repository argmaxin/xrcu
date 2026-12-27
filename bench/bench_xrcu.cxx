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
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace xrcu_bench;

namespace
{

struct XSlot
{
    uint64_t version;
    uint64_t data[8];
};

static std::atomic<uint64_t>* g_x_rec_ptr = nullptr;

static void
xrcu_free_slot_cb(void* p)
{
    delete static_cast<XSlot*>(p);
    auto* reclaimed = g_x_rec_ptr;
    if (reclaimed) {
        reclaimed->fetch_add(1, std::memory_order_relaxed);
    }
}

static inline void
xrcu_update_max(std::atomic<uint64_t>& maximum, uint64_t value)
{
    uint64_t prev = maximum.load(std::memory_order_relaxed);
    while (
        value > prev
        && !maximum.compare_exchange_weak(
            prev, value, std::memory_order_relaxed, std::memory_order_relaxed
        )
    ) {}
}

static inline void
xrcu_record_lag(
    std::atomic<uint64_t>& retired,
    std::atomic<uint64_t>& reclaimed,
    std::atomic<uint64_t>& max_lag
)
{
    uint64_t const ret = retired.fetch_add(1, std::memory_order_relaxed) + 1;
    uint64_t const rec = reclaimed.load(std::memory_order_relaxed);
    xrcu_update_max(max_lag, ret >= rec ? (ret - rec) : 0);
}

static inline XSlot*
make_xrcu_slot(uint64_t v)
{
    return new XSlot {
        v, {v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7}
    };
}

static inline uint64_t
xrcu_fast_rng(uint64_t& state)
{
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return state;
}

template<typename Fn>
static void
run_xrcu_isolated(
    BenchConfig const& cfg,
    std::string const& params,
    int nt,
    uint32_t nmon,
    uint64_t ops,
    std::vector<BenchResult>& out,
    Fn&& body
)
{
#if !defined(_WIN32)
    if (!cfg.fork_isolate) {
        std::vector<double> run_secs;
        std::vector<uint64_t> all_lats;
        RssStats last_rss {};
        LagStats last_lag {};
        body(run_secs, all_lats, last_rss, last_lag);
        out.push_back(summarize(
            "cmp_urcu_w", params, nt, nmon, ops, std::move(run_secs),
            std::move(all_lats), last_rss, last_lag
        ));
        return;
    }
    int pipefd[2];
    if (pipe(pipefd) != 0) {
        std::abort();
    }
    pid_t pid = fork();
    if (pid < 0) {
        std::abort();
    }
    if (pid == 0) {
        close(pipefd[0]);
        std::vector<double> run_secs;
        std::vector<uint64_t> all_lats;
        RssStats last_rss {};
        LagStats last_lag {};
        body(run_secs, all_lats, last_rss, last_lag);
        std::vector<BenchResult> single {summarize(
            "cmp_urcu_w", params, nt, nmon, ops, std::move(run_secs),
            std::move(all_lats), last_rss, last_lag
        )};
        std::string payload = serialize_results(single);
        size_t off = 0;
        while (off < payload.size()) {
            ssize_t w =
                write(pipefd[1], payload.data() + off, payload.size() - off);
            if (w <= 0) {
                std::abort();
            }
            off += static_cast<size_t>(w);
        }
        close(pipefd[1]);
        std::fflush(stdout);
        std::_Exit(0);
    }
    close(pipefd[1]);
    std::string buf;
    char tmp[8192];
    for (;;) {
        ssize_t n = read(pipefd[0], tmp, sizeof(tmp));
        if (n <= 0) {
            break;
        }
        buf.append(tmp, static_cast<size_t>(n));
    }
    close(pipefd[0]);
    int status = 0;
    if (waitpid(pid, &status, 0) < 0
        || !WIFEXITED(status)
        || WEXITSTATUS(status) != 0) {
        std::cerr << "FAIL: isolated xrcu run (" << params
                  << ") exited abnormally\n";
        std::abort();
    }
    auto parsed = deserialize_results(buf);
    out.insert(out.end(), parsed.begin(), parsed.end());
#else
    std::vector<double> run_secs;
    std::vector<uint64_t> all_lats;
    RssStats last_rss {};
    LagStats last_lag {};
    body(run_secs, all_lats, last_rss, last_lag);
    out.push_back(summarize(
        "cmp_urcu_w", params, nt, nmon, ops, std::move(run_secs),
        std::move(all_lats), last_rss, last_lag
    ));
#endif /*& !defined(_WIN32) */
}

static void
bench_xrcu_w(BenchConfig const& cfg, std::vector<BenchResult>& out)
{
    uint64_t iters = static_cast<uint64_t>(200000.0 * cfg.scale);
    if (iters < 10000) {
        iters = 10000;
    }
    uint32_t const nmon = cfg.monitors.empty() ? 1u : cfg.monitors.front();

    for (int nt : cfg.threads) {
        if (nt <= 0) {
            continue;
        }
        uint64_t const ops = static_cast<uint64_t>(nt) * iters;

        for (int wpct : cfg.write_pcts) {
            if (wpct < 0) {
                wpct = 0;
            }
            if (wpct > 100) {
                wpct = 100;
            }
            uint64_t const w_pct = static_cast<uint64_t>(wpct);
            std::string const params = "flavor=xrcu,w%=" + std::to_string(wpct)
                                     + ",r=" + std::to_string(nt);

            run_xrcu_isolated(
                cfg, params, nt, nmon, ops, out,
                [&](std::vector<double>& run_secs,
                    std::vector<uint64_t>& all_lats, RssStats& last_rss,
                    LagStats& last_lag) {
                for (int k = 0; k < cfg.runs; ++k) {
                    RssMonitor rmon;
                    rmon.start();
                    std::atomic<uint64_t> retired {0}, reclaimed {0},
                        max_lag {0}, ver_gen {2}, sink {0};
                    g_x_rec_ptr = &reclaimed;
                    xrcu_t* domain = xrcu_create(nmon, nullptr);
                    if (!domain) {
                        g_x_rec_ptr = nullptr;
                        throw std::runtime_error("xrcu_create failed");
                    }
                    std::atomic<XSlot*> active {make_xrcu_slot(1)};
                    SpinBarrier start_barrier(nt);
                    std::vector<std::thread> threads;
                    std::vector<std::vector<uint64_t>> thread_lats(
                        static_cast<size_t>(nt)
                    );
                    threads.reserve(static_cast<size_t>(nt));

                    for (int t = 0; t < nt; ++t) {
                        threads.emplace_back([&, t] {
                            auto& lat = thread_lats[static_cast<size_t>(t)];
                            lat.reserve(
                                static_cast<size_t>(iters / 128u + 16u)
                            );
                            BENCH_OK(xrcu_register(domain));
                            start_barrier.wait();
                            uint64_t rng = 0x9e3779b97f4a7c15ull
                                         ^ (static_cast<uint64_t>(t + 1)
                                             * 0xbf58476d1ce4e5b9ull);
                            uint64_t acc = 0;

                            for (uint64_t i = 0; i < iters; ++i) {
                                bool const is_write =
                                    (xrcu_fast_rng(rng) % 100ull) < w_pct;
                                bool const sample = ((i & 127u) == 0u);
                                uint64_t const t0 = sample ? now_ns() : 0;

                                if (is_write) {
                                    uint64_t v = ver_gen.fetch_add(
                                        1, std::memory_order_relaxed
                                    );
                                    XSlot* next = make_xrcu_slot(v);
                                    XSlot* old = active.exchange(
                                        next, std::memory_order_acq_rel
                                    );
                                    if (old) {
                                        xrcu_record_lag(
                                            retired, reclaimed, max_lag
                                        );
                                        BENCH_OK(xrcu_retire(
                                            domain, old, xrcu_free_slot_cb
                                        ));
                                    }
                                } else {
                                    xrcu_read_lock(domain);
                                    XSlot* slot = xrcu_deref(&active);
                                    acc += slot->data
                                               [(i + static_cast<uint64_t>(t))
                                                   & 7u];
                                    xrcu_read_unlock(domain);
                                }

                                if ((i & 255u) == 0u) {
                                    xrcu_qs(domain);
                                }
                                if (sample) {
                                    lat.push_back(now_ns() - t0);
                                }
                            }

                            sink.fetch_add(acc, std::memory_order_relaxed);
                            xrcu_qs(domain);
                            xrcu_offline(domain);
                            xrcu_unregister(domain);
                        });
                    }

                    double const t0 = now_sec();
                    for (auto& th : threads) {
                        th.join();
                    }
                    run_secs.push_back(now_sec() - t0);
                    xrcu_destroy(domain);
                    g_x_rec_ptr = nullptr;
                    delete active.load(std::memory_order_acquire);
                    last_rss = rmon.finish();
                    last_lag = LagStats {
                        retired.load(std::memory_order_relaxed),
                        reclaimed.load(std::memory_order_relaxed),
                        max_lag.load(std::memory_order_relaxed)
                    };
                    (void) sink.load(std::memory_order_relaxed);
                    for (auto& values : thread_lats) {
                        all_lats.insert(
                            all_lats.end(), values.begin(), values.end()
                        );
                    }
                }
            }
            );
        }
    }
}

static ::xrcu_bench::Registrar reg_xrcu_w("xrcu", bench_xrcu_w);

}    // namespace
