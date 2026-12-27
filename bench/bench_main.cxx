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

#include <iomanip>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

template<typename T>
static std::vector<T>
parse_list(std::string const& s)
{
    std::vector<T> res;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ',')) {
        if (!item.empty()) {
            res.push_back(static_cast<T>(std::stoull(item)));
        }
    }
    return res;
}

static std::string
fmt_ns(double ns)
{
    std::ostringstream oss;
    oss << std::fixed;
    if (ns >= 1e6) {
        oss << std::setprecision(2) << (ns / 1e6) << "ms";
    } else if (ns >= 1e3) {
        oss << std::setprecision(1) << (ns / 1e3) << "us";
    } else {
        oss << std::setprecision(0) << ns << "ns";
    }
    return oss.str();
}

static std::string
fmt_rss(xrcu_bench::RssStats const& rss)
{
    std::ostringstream oss;
    long d = rss.delta_kb();
    oss << rss.peak_kb << "K(" << (d >= 0 ? "+" : "") << d << "K)";
    return oss.str();
}

int
main(int argc, char** argv)
{
    xrcu_bench::BenchConfig cfg;

    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--csv") {
            cfg.csv = true;
        } else if (arg == "--no-fork") {
            cfg.fork_isolate = false;
        } else if (arg == "--fork") {
            cfg.fork_isolate = true;
        } else if (arg == "--quick") {
            cfg.threads = {1, 4};
            cfg.monitors = {1, 2};
            cfg.key_spaces = {256, 4096};
            cfg.write_pcts = {5, 25};
            cfg.list_lens = {8, 32};
            cfg.payload_sizes = {64, 4096};
            cfg.qs_strides = {16, 256};
            cfg.runs = 1;
            cfg.scale = 0.25;
            cfg.soak_sec = 0.5;
        } else if (arg.rfind("--threads=", 0) == 0) {
            cfg.threads = parse_list<int>(arg.substr(10));
        } else if (arg.rfind("--monitors=", 0) == 0) {
            cfg.monitors = parse_list<uint32_t>(arg.substr(11));
        } else if (arg.rfind("--runs=", 0) == 0) {
            cfg.runs = std::stoi(arg.substr(7));
        } else if (arg.rfind("--soak-sec=", 0) == 0) {
            cfg.soak_sec = std::stod(arg.substr(11));
        } else if (arg.rfind("--scale=", 0) == 0) {
            cfg.scale = std::stod(arg.substr(8));
        } else {
            cfg.filter = arg;
        }
    }

    std::vector<xrcu_bench::BenchResult> results;
    for (auto const& bc : xrcu_bench::registry()) {
        if (!cfg.filter.empty()
            && bc.name.find(cfg.filter) == std::string::npos) {
            continue;
        }
        xrcu_bench::run_case_isolated(bc, cfg, results);
    }

    if (cfg.csv) {
        std::cout << "suite,params,threads,monitors,total_ops,med_sec,mops_sec,"
                     "ns_per_op,"
                  << "p50_ns,p90_ns,p99_ns,p9999_ns,pmax_ns,"
                  << "rss_start_kb,rss_peak_kb,rss_end_kb,rss_delta_kb,"
                  << "retired,reclaimed,max_lag,final_lag\n";
        for (auto const& r : results) {
            std::cout << r.suite << ",\"" << r.params << "\"," << r.threads
                      << "," << r.monitors << "," << r.total_ops << ","
                      << std::fixed << std::setprecision(6) << r.med_sec << ","
                      << std::setprecision(2) << r.mops_sec << ","
                      << r.ns_per_op << "," << std::setprecision(1)
                      << r.lat.p50_ns << "," << r.lat.p90_ns << ","
                      << r.lat.p99_ns << "," << r.lat.p9999_ns << ","
                      << r.lat.pmax_ns << "," << r.rss.start_kb << ","
                      << r.rss.peak_kb << "," << r.rss.end_kb << ","
                      << r.rss.delta_kb() << "," << r.lag.retired << ","
                      << r.lag.reclaimed << "," << r.lag.max_lag << ","
                      << r.lag.final_lag() << "\n";
        }
    } else {
        std::cout << std::left << std::setw(25) << "Suite" << std::setw(30)
                  << "Params" << std::right << std::setw(4) << "Thr"
                  << std::setw(4) << "Mon" << std::setw(9) << "Mops/s"
                  << std::setw(8) << "p50" << std::setw(8) << "p90"
                  << std::setw(8) << "p99" << std::setw(9) << "p99.99"
                  << std::setw(9) << "pmax" << std::setw(17) << "RSS(pk/d)"
                  << std::setw(10) << "MaxLag" << "\n";
        std::cout << std::string(143, '-') << "\n";
        for (auto const& r : results) {
            std::cout << std::left << std::setw(25) << r.suite << std::setw(30)
                      << r.params << std::right << std::setw(4) << r.threads
                      << std::setw(4) << r.monitors << std::fixed
                      << std::setprecision(2) << std::setw(9) << r.mops_sec
                      << std::setw(8) << fmt_ns(r.lat.p50_ns) << std::setw(8)
                      << fmt_ns(r.lat.p90_ns) << std::setw(8)
                      << fmt_ns(r.lat.p99_ns) << std::setw(9)
                      << fmt_ns(r.lat.p9999_ns) << std::setw(9)
                      << fmt_ns(r.lat.pmax_ns) << std::setw(17)
                      << fmt_rss(r.rss) << std::setw(10) << r.lag.max_lag
                      << "\n";
        }
    }
    return 0;
}
