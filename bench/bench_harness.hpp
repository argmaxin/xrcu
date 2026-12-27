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

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if !defined(_WIN32)
#    include <sys/types.h>
#    include <sys/wait.h>
#    include <unistd.h>
#endif /*& !defined(_WIN32) */

namespace xrcu_bench
{

struct BenchConfig
{
    std::vector<int> threads = {1, 2, 4, 8};
    std::vector<uint32_t> monitors = {1, 2, 4};
    std::vector<size_t> key_spaces = {256, 4096, 65536};
    std::vector<int> write_pcts = {0, 1, 5, 10, 25, 50, 75, 90, 95, 99, 100};
    std::vector<size_t> list_lens = {8, 32, 128};
    std::vector<size_t> payload_sizes = {64, 384, 512, 768, 1536, 4096};
    std::vector<uint32_t> qs_strides = {16, 64, 256};
    int runs = 3;
    double soak_sec = 5.0;
    double scale = 1.0;
    bool fork_isolate = true;
    bool csv = false;
    std::string filter;
};

struct LatStats
{
    double p50_ns = 0.0;
    double p90_ns = 0.0;
    double p99_ns = 0.0;
    double p9999_ns = 0.0;
    double pmax_ns = 0.0;
};

struct RssStats
{
    long start_kb = 0;
    long peak_kb = 0;
    long end_kb = 0;

    long delta_kb() const { return end_kb - start_kb; }
};

struct LagStats
{
    uint64_t retired = 0;
    uint64_t reclaimed = 0;
    uint64_t max_lag = 0;

    uint64_t final_lag() const
    {
        return retired >= reclaimed ? (retired - reclaimed) : 0ull;
    }
};

struct BenchResult
{
    std::string suite;
    std::string params;
    int threads;
    uint32_t monitors;
    uint64_t total_ops;
    double med_sec;
    double mops_sec;
    double ns_per_op;
    LatStats lat;
    RssStats rss;
    LagStats lag;
};

struct BenchCase
{
    std::string name;
    std::function<void(BenchConfig const&, std::vector<BenchResult>&)> fn;
};

inline std::vector<BenchCase>&
registry()
{
    static std::vector<BenchCase> cases;
    return cases;
}

struct Registrar
{
    Registrar(
        char const* name,
        std::function<void(BenchConfig const&, std::vector<BenchResult>&)> fn
    )
    {
        registry().push_back({name, std::move(fn)});
    }
};

#define BENCH_OK(expr)                                                         \
    do {                                                                       \
        if ((expr) != 0)                                                       \
            std::abort();                                                      \
    } while (0)

#define XRCU_BENCH(name)                                                       \
    static void bench_##name(                                                  \
        const ::xrcu_bench::BenchConfig& cfg,                                  \
        std::vector<::xrcu_bench::BenchResult>& out                            \
    );                                                                         \
    static ::xrcu_bench::Registrar reg_##name(#name, bench_##name);            \
    static void bench_##name(                                                  \
        const ::xrcu_bench::BenchConfig& cfg,                                  \
        std::vector<::xrcu_bench::BenchResult>& out                            \
    )

inline double
now_sec()
{
    using clock = std::chrono::steady_clock;
    return std::chrono::duration<double>(clock::now().time_since_epoch())
        .count();
}

inline uint64_t
now_ns()
{
    using clock = std::chrono::steady_clock;
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            clock::now().time_since_epoch()
        )
            .count()
    );
}

inline long
current_rss_kb()
{
#if !defined(_WIN32)
    FILE* f = std::fopen("/proc/self/statm", "r");
    if (!f) {
        return 0;
    }
    long pages = 0, rss_pages = 0;
    if (std::fscanf(f, "%ld %ld", &pages, &rss_pages) != 2) {
        std::fclose(f);
        return 0;
    }
    std::fclose(f);
    long ps_kb = sysconf(_SC_PAGESIZE) / 1024l;
    if (ps_kb <= 0) {
        ps_kb = 4l;
    }
    return rss_pages * ps_kb;
#else
    return 0;
#endif /*& !defined(_WIN32) */
}

struct RssMonitor
{
    RssStats stats {};
    std::atomic<bool> stop {false};
    std::thread poller;

    void start()
    {
        long s = current_rss_kb();
        stats.start_kb = s;
        stats.peak_kb = s;
        stats.end_kb = s;
        stop.store(false, std::memory_order_release);
        poller = std::thread([this]() {
            while (!stop.load(std::memory_order_acquire)) {
                long cur = current_rss_kb();
                if (cur > stats.peak_kb) {
                    stats.peak_kb = cur;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        });
    }

    RssStats finish()
    {
        stop.store(true, std::memory_order_release);
        if (poller.joinable()) {
            poller.join();
        }
        long e = current_rss_kb();
        stats.end_kb = e;
        if (e > stats.peak_kb) {
            stats.peak_kb = e;
        }
        return stats;
    }
};

inline double
pct_at(std::vector<uint64_t> const& sorted, double p)
{
    if (sorted.empty()) {
        return 0.0;
    }
    size_t idx = static_cast<size_t>(
        (p / 100.0) * static_cast<double>(sorted.size() - 1)
    );
    if (idx >= sorted.size()) {
        idx = sorted.size() - 1;
    }
    return static_cast<double>(sorted[idx]);
}

inline LatStats
compute_lat(std::vector<uint64_t>& samples_ns)
{
    if (samples_ns.empty()) {
        return LatStats {};
    }
    std::sort(samples_ns.begin(), samples_ns.end());
    return LatStats {
        pct_at(samples_ns, 50.0), pct_at(samples_ns, 90.0),
        pct_at(samples_ns, 99.0), pct_at(samples_ns, 99.99),
        static_cast<double>(samples_ns.back())
    };
}

struct SpinBarrier
{
    std::atomic<int> arrived {0};
    int target;

    explicit SpinBarrier(int n)
        : target(n)
    {}

    void wait()
    {
        arrived.fetch_add(1, std::memory_order_acq_rel);
        while (arrived.load(std::memory_order_acquire) < target) {
            std::this_thread::yield();
        }
    }
};

inline BenchResult
summarize(
    std::string const& suite,
    std::string const& params,
    int threads,
    uint32_t monitors,
    uint64_t total_ops,
    std::vector<double> run_secs,
    std::vector<uint64_t> lat_samples_ns,
    RssStats rss = RssStats {},
    LagStats lag = LagStats {}
)
{
    std::sort(run_secs.begin(), run_secs.end());
    double med_s = run_secs[run_secs.size() / 2];
    double mops = (static_cast<double>(total_ops) / med_s) / 1e6;
    double ns_op = (med_s * 1e9) / static_cast<double>(total_ops);
    LatStats lat = compute_lat(lat_samples_ns);
    return BenchResult {
        suite, params, threads, monitors, total_ops, med_s, mops, ns_op, lat,
        rss, lag
    };
}

inline std::string
serialize_results(std::vector<BenchResult> const& res)
{
    std::ostringstream oss;
    oss << res.size() << "\n";
    for (auto const& r : res) {
        // Encode spaces in suite/params as '_' for line-safe transport
        std::string s_esc = r.suite;
        std::string p_esc = r.params;
        for (char& c : s_esc) {
            if (c == ' ') {
                c = '_';
            }
        }
        for (char& c : p_esc) {
            if (c == ' ') {
                c = '_';
            }
        }
        oss << s_esc << " " << p_esc << " " << r.threads << " " << r.monitors
            << " " << r.total_ops << " " << r.med_sec << " " << r.mops_sec
            << " " << r.ns_per_op << " " << r.lat.p50_ns << " " << r.lat.p90_ns
            << " " << r.lat.p99_ns << " " << r.lat.p9999_ns << " "
            << r.lat.pmax_ns << " " << r.rss.start_kb << " " << r.rss.peak_kb
            << " " << r.rss.end_kb << " " << r.lag.retired << " "
            << r.lag.reclaimed << " " << r.lag.max_lag << "\n";
    }
    return oss.str();
}

inline std::vector<BenchResult>
deserialize_results(std::string const& blob)
{
    std::istringstream iss(blob);
    size_t n = 0;
    if (!(iss >> n)) {
        std::abort();
    }
    std::vector<BenchResult> out;
    out.reserve(n);
    for (size_t i = 0; i < n; ++i) {
        BenchResult r {};
        if (!(iss >> r.suite >> r.params >> r.threads >> r.monitors
                >> r.total_ops >> r.med_sec >> r.mops_sec >> r.ns_per_op
                >> r.lat.p50_ns >> r.lat.p90_ns >> r.lat.p99_ns
                >> r.lat.p9999_ns >> r.lat.pmax_ns >> r.rss.start_kb
                >> r.rss.peak_kb >> r.rss.end_kb >> r.lag.retired
                >> r.lag.reclaimed >> r.lag.max_lag)) {
            std::abort();
        }
        out.push_back(std::move(r));
    }
    return out;
}

inline void
run_case_isolated(
    BenchCase const& bc,
    BenchConfig const& cfg,
    std::vector<BenchResult>& out
)
{
#if !defined(_WIN32)
    if (!cfg.fork_isolate) {
        bc.fn(cfg, out);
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
        std::vector<BenchResult> child_res;
        bc.fn(cfg, child_res);
        std::string payload = serialize_results(child_res);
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
        std::cerr << "FAIL: forked benchmark case '" << bc.name
                  << "' exited abnormally\n";
        std::abort();
    }
    auto parsed = deserialize_results(buf);
    out.insert(out.end(), parsed.begin(), parsed.end());
#else
    bc.fn(cfg, out);
#endif /*& !defined(_WIN32) */
}

}    // namespace xrcu_bench
