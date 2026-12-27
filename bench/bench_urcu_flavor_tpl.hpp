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
#if !defined(_LGPL_SOURCE)
#    define _LGPL_SOURCE
#endif /*& !defined(_LGPL_SOURCE) */
#if !defined(URCU_API_MAP)
#    define URCU_API_MAP
#endif /*& !defined(URCU_API_MAP) */
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#define assert(x)

#if defined(XRCU_HAVE_LIBURCU)
#    include XRCU_FLAVOR_HEADER
#    include <urcu.h>
#    include <urcu/call-rcu.h>
#    include <urcu/pointer.h>
#    include <urcu/compiler.h>
#endif /*& defined(XRCU_HAVE_LIBURCU) */

#define XRCU_CAT2_IMPL(a, b)    a##b
#define XRCU_CAT2(a, b)         XRCU_CAT2_IMPL(a, b)
#define XRCU_FLAVOR_SYM(suffix) XRCU_CAT2(XRCU_FLAVOR_PREFIX, suffix)
#define XRCU_BENCH_FN_NAME XRCU_CAT2(bench_urcu_flavor_, XRCU_FLAVOR_PREFIX)

#undef rcu_barrier
#undef call_rcu

#define rcu_barrier(x) XRCU_FLAVOR_SYM(_barrier())
#define call_rcu(x, y) XRCU_FLAVOR_SYM(_call_rcu(x, y))

namespace
{
#if defined(XRCU_HAVE_LIBURCU)

struct FlavorSlot
{
    uint64_t version;
    uint64_t data[8];
    struct rcu_head rcu_h;
};

static std::atomic<uint64_t> g_flavor_reclaimed {0};

static void
flavor_free_slot_cb(struct rcu_head* rh)
{
    auto* slot = caa_container_of(rh, struct FlavorSlot, rcu_h);
    delete slot;
    g_flavor_reclaimed.fetch_add(1, std::memory_order_relaxed);
}

static inline void
flavor_update_max(std::atomic<uint64_t>& maximum, uint64_t value)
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
flavor_record_lag(
    std::atomic<uint64_t>& retired,
    std::atomic<uint64_t>& max_lag
)
{
    uint64_t const ret = retired.fetch_add(1, std::memory_order_relaxed) + 1;
    uint64_t const rec = g_flavor_reclaimed.load(std::memory_order_relaxed);
    flavor_update_max(max_lag, ret >= rec ? (ret - rec) : 0);
}

static inline FlavorSlot*
make_flavor_slot(uint64_t v)
{
    return new FlavorSlot {
        v, {v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7},
         {}
    };
}

static inline uint64_t
flavor_fast_rng(uint64_t& state)
{
    state = state * 6364136223846793005ull + 1442695040888963407ull;
    return state;
}

static inline void
flavor_thread_enter()
{
#    if XRCU_FLAVOR_HAS_QS
    XRCU_FLAVOR_SYM(_register_thread)();
#    endif /*& XRCU_FLAVOR_HAS_QS */
}

static inline void
flavor_thread_exit()
{
#    if XRCU_FLAVOR_HAS_QS
    XRCU_FLAVOR_SYM(_unregister_thread)();
#    endif /*& XRCU_FLAVOR_HAS_QS */
}

static inline void
flavor_qs_step(uint64_t i)
{
#    if XRCU_FLAVOR_HAS_QS
    if ((i & 255u) == 0u) {
        XRCU_FLAVOR_SYM(_quiescent_state)();
    }
#    else
    (void) i;
#    endif /*& XRCU_FLAVOR_HAS_QS */
}

template<typename Fn>
static void
run_flavor_isolated(
    xrcu_bench::BenchConfig const& cfg,
    std::string const& params,
    int nt,
    uint32_t nmon,
    uint64_t ops,
    std::vector<xrcu_bench::BenchResult>& out,
    Fn&& body
)
{
#    if !defined(_WIN32)
    if (!cfg.fork_isolate) {
        std::vector<double> run_secs;
        std::vector<uint64_t> all_lats;
        xrcu_bench::RssStats last_rss {};
        xrcu_bench::LagStats last_lag {};
        body(run_secs, all_lats, last_rss, last_lag);
        out.push_back(
            xrcu_bench::summarize(
                "cmp_urcu_w", params, nt, nmon, ops, std::move(run_secs),
                std::move(all_lats), last_rss, last_lag
            )
        );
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
        xrcu_bench::RssStats last_rss {};
        xrcu_bench::LagStats last_lag {};
        body(run_secs, all_lats, last_rss, last_lag);
        std::vector<xrcu_bench::BenchResult> single {xrcu_bench::summarize(
            "cmp_urcu_w", params, nt, nmon, ops, std::move(run_secs),
            std::move(all_lats), last_rss, last_lag
        )};
        std::string payload = xrcu_bench::serialize_results(single);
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
        std::cerr << "FAIL: isolated flavor run (" << params
                  << ") exited abnormally\n";
        std::abort();
    }
    auto parsed = xrcu_bench::deserialize_results(buf);
    out.insert(out.end(), parsed.begin(), parsed.end());
#    else
    std::vector<double> run_secs;
    std::vector<uint64_t> all_lats;
    xrcu_bench::RssStats last_rss {};
    xrcu_bench::LagStats last_lag {};
    body(run_secs, all_lats, last_rss, last_lag);
    out.push_back(
        xrcu_bench::summarize(
            "cmp_urcu_w", params, nt, nmon, ops, std::move(run_secs),
            std::move(all_lats), last_rss, last_lag
        )
    );
#    endif /*& !defined(_WIN32) */
}

static void
XRCU_BENCH_FN_NAME(
    xrcu_bench::BenchConfig const& cfg,
    std::vector<xrcu_bench::BenchResult>& out
)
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
            std::string const params = std::string("flavor=") + XRCU_FLAVOR_TAG
                                     + ",w%=" + std::to_string(wpct)
                                     + ",r=" + std::to_string(nt);

            run_flavor_isolated(
                cfg, params, nt, nmon, ops, out,
                [&](std::vector<double>& run_secs,
                    std::vector<uint64_t>& all_lats,
                    xrcu_bench::RssStats& last_rss,
                    xrcu_bench::LagStats& last_lag) {
                for (int k = 0; k < cfg.runs; ++k) {
                    xrcu_bench::RssMonitor rmon;
                    rmon.start();
                    g_flavor_reclaimed.store(0, std::memory_order_relaxed);
                    std::atomic<uint64_t> retired {0}, max_lag {0}, ver_gen {2},
                        sink {0};
                    FlavorSlot* active = make_flavor_slot(1);
                    xrcu_bench::SpinBarrier start_barrier(nt);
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
                            flavor_thread_enter();
                            start_barrier.wait();
                            uint64_t rng = 0x9e3779b97f4a7c15ull
                                         ^ (static_cast<uint64_t>(t + 1)
                                             * 0xbf58476d1ce4e5b9ull);
                            uint64_t acc = 0;

                            for (uint64_t i = 0; i < iters; ++i) {
                                bool const is_write =
                                    (flavor_fast_rng(rng) % 100ull) < w_pct;
                                bool const sample = ((i & 127u) == 0u);
                                uint64_t const t0 =
                                    sample ? xrcu_bench::now_ns() : 0;

                                if (is_write) {
                                    uint64_t v = ver_gen.fetch_add(
                                        1, std::memory_order_relaxed
                                    );
                                    FlavorSlot* next = make_flavor_slot(v);
                                    FlavorSlot* old =
                                        rcu_xchg_pointer(&active, next);
                                    if (old) {
                                        flavor_record_lag(retired, max_lag);
                                        call_rcu(
                                            &old->rcu_h, flavor_free_slot_cb
                                        );
                                    }
                                } else {
                                    XRCU_FLAVOR_SYM(_read_lock)();
                                    FlavorSlot* slot = rcu_dereference(active);
                                    acc += slot->data
                                               [(i + static_cast<uint64_t>(t))
                                                   & 7u];
                                    XRCU_FLAVOR_SYM(_read_unlock)();
                                }

                                flavor_qs_step(i);
                                if (sample) {
                                    lat.push_back(xrcu_bench::now_ns() - t0);
                                }
                            }

                            sink.fetch_add(acc, std::memory_order_relaxed);
                            flavor_thread_exit();
                        });
                    }

                    double const t0 = xrcu_bench::now_sec();
                    for (auto& th : threads) {
                        th.join();
                    }
                    run_secs.push_back(xrcu_bench::now_sec() - t0);
                    rcu_barrier();
                    last_rss = rmon.finish();
                    delete rcu_dereference(active);
                    last_lag = xrcu_bench::LagStats {
                        retired.load(std::memory_order_relaxed),
                        g_flavor_reclaimed.load(std::memory_order_relaxed),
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

static ::xrcu_bench::Registrar XRCU_CAT2(reg_urcu_flavor_, XRCU_FLAVOR_PREFIX)(
    XRCU_FLAVOR_TAG,
    XRCU_BENCH_FN_NAME
);

#endif /*& defined(XRCU_HAVE_LIBURCU) */    // XRCU_HAVE_LIBURCU
}    // namespace
