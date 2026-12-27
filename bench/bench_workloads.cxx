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
#include <mutex>
#include <thread>
#include <vector>

using namespace xrcu_bench;

namespace
{

static std::atomic<uint64_t> g_wk_retired {0};
static std::atomic<uint64_t> g_wk_reclaimed {0};

inline void
record_retire(std::atomic<uint64_t>& max_lag)
{
    uint64_t ret = g_wk_retired.fetch_add(1, std::memory_order_relaxed) + 1ull;
    uint64_t rec = g_wk_reclaimed.load(std::memory_order_relaxed);
    uint64_t lag = ret >= rec ? (ret - rec) : 0ull;
    uint64_t prev = max_lag.load(std::memory_order_relaxed);
    while (
        lag > prev
        && !max_lag.compare_exchange_weak(prev, lag, std::memory_order_relaxed)
    ) {}
}

struct HTNode
{
    uint64_t key;
    uint64_t val;
    std::atomic<HTNode*> next;
};

static void
delete_htnode(void* p)
{
    delete static_cast<HTNode*>(p);
    g_wk_reclaimed.fetch_add(1, std::memory_order_relaxed);
}

struct RcuHashTable
{
    size_t nbuckets;
    std::vector<std::atomic<HTNode*>> buckets;
    std::vector<std::mutex> locks;

    explicit RcuHashTable(size_t nb)
        : nbuckets(nb), buckets(nb), locks(nb)
    {
        for (auto& b : buckets) {
            b.store(nullptr, std::memory_order_relaxed);
        }
    }

    ~RcuHashTable()
    {
        for (auto& b : buckets) {
            HTNode* cur = b.load(std::memory_order_relaxed);
            while (cur) {
                HTNode* nx = cur->next.load(std::memory_order_relaxed);
                delete cur;
                cur = nx;
            }
        }
    }

    bool lookup(xrcu_t* r, uint64_t key, uint64_t& out_val) const
    {
        (void) r;
        size_t idx = static_cast<size_t>(key & (nbuckets - 1));
        xrcu_read_lock(r);
        HTNode* cur = xrcu_deref(&buckets[idx]);
        while (cur) {
            if (cur->key == key) {
                out_val = cur->val;
                xrcu_read_unlock(r);
                return true;
            }
            cur = xrcu_deref(&cur->next);
        }
        xrcu_read_unlock(r);
        return false;
    }

    void upsert(
        xrcu_t* r,
        uint64_t key,
        uint64_t val,
        std::atomic<uint64_t>* max_lag = nullptr
    )
    {
        size_t idx = static_cast<size_t>(key & (nbuckets - 1));
        std::lock_guard<std::mutex> lk(locks[idx]);
        HTNode* head = buckets[idx].load(std::memory_order_relaxed);
        HTNode* prev = nullptr;
        HTNode* cur = head;
        while (cur) {
            if (cur->key == key) {
                auto* repl = new HTNode {
                    key, val, cur->next.load(std::memory_order_relaxed)
                };
                if (prev) {
                    xrcu_assign_ptr(&prev->next, repl);
                } else {
                    xrcu_assign_ptr(&buckets[idx], repl);
                }
                BENCH_OK(xrcu_retire(r, cur, delete_htnode));
                if (max_lag) {
                    record_retire(*max_lag);
                }
                return;
            }
            prev = cur;
            cur = cur->next.load(std::memory_order_relaxed);
        }
        auto* n = new HTNode {key, val, head};
        xrcu_assign_ptr(&buckets[idx], n);
    }
};

struct DynPayload
{
    uint64_t version;
    size_t nwords;
    std::vector<uint64_t> data;

    DynPayload(uint64_t v, size_t bytes)
        : version(v), nwords(bytes / sizeof(uint64_t)), data(nwords, v)
    {}
};

static void
delete_dyn_payload(void* p)
{
    delete static_cast<DynPayload*>(p);
    g_wk_reclaimed.fetch_add(1, std::memory_order_relaxed);
}

struct ListNode
{
    uint64_t key;
    std::atomic<ListNode*> next;
};

static void
delete_list_node(void* p)
{
    delete static_cast<ListNode*>(p);
    g_wk_reclaimed.fetch_add(1, std::memory_order_relaxed);
}

struct GpProbe
{
    uint64_t retire_ns;
    std::atomic<uint64_t> reclaim_ns {0};
    std::atomic<bool> done {false};
};

static void
gp_probe_cb(void* p)
{
    auto* pr = static_cast<GpProbe*>(p);
    pr->reclaim_ns.store(now_ns(), std::memory_order_relaxed);
    pr->done.store(true, std::memory_order_release);
    g_wk_reclaimed.fetch_add(1, std::memory_order_relaxed);
}

}    // namespace

XRCU_BENCH(workload_hashtable_matrix)
{
    uint64_t ops_per_t = static_cast<uint64_t>(60000.0 * cfg.scale);
    if (ops_per_t < 4000) {
        ops_per_t = 4000;
    }

    for (uint32_t nmon : cfg.monitors) {
        for (int nt : cfg.threads) {
            for (size_t keys : cfg.key_spaces) {
                size_t nbuckets = keys >= 4u ? (keys / 4u) : 16u;
                for (int wpct : cfg.write_pcts) {
                    std::vector<double> run_secs;
                    std::vector<uint64_t> all_lats;
                    RssStats last_rss {};
                    LagStats last_lag {};

                    for (int k = 0; k < cfg.runs; ++k) {
                        RssMonitor rmon;
                        rmon.start();
                        g_wk_retired.store(0, std::memory_order_relaxed);
                        g_wk_reclaimed.store(0, std::memory_order_relaxed);
                        std::atomic<uint64_t> max_lag {0};

                        xrcu_t* r = xrcu_create(nmon, nullptr);
                        RcuHashTable ht(nbuckets);
                        BENCH_OK(xrcu_register(r));
                        for (uint64_t i = 0; i < keys; ++i) {
                            ht.upsert(r, i, i * 3 + 1, nullptr);
                        }
                        xrcu_unregister(r);

                        SpinBarrier bar(nt);
                        std::vector<std::thread> ths;
                        std::vector<std::vector<uint64_t>> tlats(
                            static_cast<size_t>(nt)
                        );
                        std::atomic<uint64_t> checksum {0};

                        for (int t = 0; t < nt; ++t) {
                            ths.emplace_back([&, t]() {
                                auto& lat = tlats[static_cast<size_t>(t)];
                                lat.reserve(ops_per_t / 64u + 16u);
                                BENCH_OK(xrcu_register(r));
                                bar.wait();
                                uint64_t rng = 0x9e3779b97f4a7c15ull
                                             ^ static_cast<uint64_t>(t + 1);
                                uint64_t local_sum = 0;
                                for (uint64_t i = 0; i < ops_per_t; ++i) {
                                    rng ^= rng >> 12;
                                    rng ^= rng << 25;
                                    rng ^= rng >> 27;
                                    uint64_t key = (rng * 0x2545f4914f6cdd1dull)
                                                 & (keys - 1);
                                    bool sample = ((i & 63u) == 0u);
                                    uint64_t t0 = sample ? now_ns() : 0;
                                    if (wpct > 0
                                        && static_cast<int>(i % 100u) < wpct) {
                                        ht.upsert(
                                            r, key,
                                            i + static_cast<uint64_t>(t),
                                            &max_lag
                                        );
                                    } else {
                                        uint64_t v = 0;
                                        if (ht.lookup(r, key, v)) {
                                            local_sum += v;
                                        }
                                    }
                                    if (sample) {
                                        lat.push_back(now_ns() - t0);
                                    }
                                    if ((i & 63u) == 0u) {
                                        xrcu_qs(r);
                                    }
                                }
                                checksum.fetch_add(
                                    local_sum, std::memory_order_relaxed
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
                            g_wk_retired.load(std::memory_order_relaxed),
                            g_wk_reclaimed.load(std::memory_order_relaxed),
                            max_lag.load(std::memory_order_relaxed)
                        };
                        for (auto& v : tlats) {
                            all_lats.insert(all_lats.end(), v.begin(), v.end());
                        }
                        if (checksum.load() == 0) {
                            std::cerr << "";
                        }
                    }

                    std::string params = "keys=" + std::to_string(keys)
                                       + ",w%=" + std::to_string(wpct);
                    out.push_back(summarize(
                        "wkld_ht_matrix", params, nt, nmon,
                        static_cast<uint64_t>(nt) * ops_per_t,
                        std::move(run_secs), std::move(all_lats), last_rss,
                        last_lag
                    ));
                }
            }
        }
    }
}

XRCU_BENCH(workload_config_reload_matrix)
{
    uint64_t reads_per_t = static_cast<uint64_t>(200000.0 * cfg.scale);
    if (reads_per_t < 10000) {
        reads_per_t = 10000;
    }

    for (uint32_t nmon : cfg.monitors) {
        for (int nreaders : cfg.threads) {
            for (size_t psz : cfg.payload_sizes) {
                std::vector<double> run_secs;
                std::vector<uint64_t> all_lats;
                RssStats last_rss {};
                LagStats last_lag {};

                for (int k = 0; k < cfg.runs; ++k) {
                    RssMonitor rmon;
                    rmon.start();
                    g_wk_retired.store(0, std::memory_order_relaxed);
                    g_wk_reclaimed.store(0, std::memory_order_relaxed);
                    std::atomic<uint64_t> max_lag {0};

                    xrcu_t* r = xrcu_create(nmon, nullptr);
                    std::atomic<DynPayload*> active {new DynPayload(1, psz)};
                    std::atomic<bool> stop_writer {false};
                    std::atomic<uint64_t> sink {0};

                    std::thread writer([&]() {
                        BENCH_OK(xrcu_register(r));
                        uint64_t ver = 2;
                        while (!stop_writer.load(std::memory_order_acquire)) {
                            auto* next = new DynPayload(ver++, psz);
                            DynPayload* old = active.exchange(
                                next, std::memory_order_acq_rel
                            );
                            BENCH_OK(xrcu_retire(r, old, delete_dyn_payload));
                            record_retire(max_lag);
                            if ((ver & 15u) == 0u) {
                                xrcu_qs(r);
                            }
                            std::this_thread::yield();
                        }
                        xrcu_flush(r);
                        xrcu_offline(r);
                        xrcu_unregister(r);
                    });

                    SpinBarrier bar(nreaders);
                    std::vector<std::thread> readers;
                    std::vector<std::vector<uint64_t>> tlats(
                        static_cast<size_t>(nreaders)
                    );
                    for (int t = 0; t < nreaders; ++t) {
                        readers.emplace_back([&, t]() {
                            auto& lat = tlats[static_cast<size_t>(t)];
                            lat.reserve(reads_per_t / 128u + 16u);
                            BENCH_OK(xrcu_register(r));
                            bar.wait();
                            uint64_t acc = 0;
                            for (uint64_t i = 0; i < reads_per_t; ++i) {
                                bool sample = ((i & 127u) == 0u);
                                uint64_t t0 = sample ? now_ns() : 0;
                                xrcu_read_lock(r);
                                DynPayload* p = xrcu_deref(&active);
                                acc += p->data
                                           [(i + static_cast<uint64_t>(t))
                                               % p->nwords];
                                xrcu_read_unlock(r);
                                if (sample) {
                                    lat.push_back(now_ns() - t0);
                                }
                                if ((i & 255u) == 0u) {
                                    xrcu_qs(r);
                                }
                            }
                            sink.fetch_add(acc, std::memory_order_relaxed);
                            xrcu_offline(r);
                            xrcu_unregister(r);
                        });
                    }

                    double t0 = now_sec();
                    for (auto& th : readers) {
                        th.join();
                    }
                    stop_writer.store(true, std::memory_order_release);
                    writer.join();
                    xrcu_destroy(r);
                    delete active.load();
                    run_secs.push_back(now_sec() - t0);
                    last_rss = rmon.finish();
                    last_lag = LagStats {
                        g_wk_retired.load(std::memory_order_relaxed),
                        g_wk_reclaimed.load(std::memory_order_relaxed),
                        max_lag.load(std::memory_order_relaxed)
                    };
                    for (auto& v : tlats) {
                        all_lats.insert(all_lats.end(), v.begin(), v.end());
                    }
                    if (sink.load() == 0) {
                        std::cerr << "";
                    }
                }

                std::string params = "bytes=" + std::to_string(psz)
                                   + ",r=" + std::to_string(nreaders);
                out.push_back(summarize(
                    "wkld_cfg_matrix", params, nreaders + 1, nmon,
                    static_cast<uint64_t>(nreaders) * reads_per_t,
                    std::move(run_secs), std::move(all_lats), last_rss, last_lag
                ));
            }
        }
    }
}

XRCU_BENCH(workload_hazard_list_matrix)
{
    uint64_t base_traversals = static_cast<uint64_t>(12000.0 * cfg.scale);
    if (base_traversals < 500) {
        base_traversals = 500;
    }

    for (uint32_t nmon : cfg.monitors) {
        for (int nreaders : cfg.threads) {
            for (size_t llen : cfg.list_lens) {
                uint64_t traversals =
                    std::max<uint64_t>(200, base_traversals / (llen / 8u));
                std::vector<double> run_secs;
                std::vector<uint64_t> all_lats;
                RssStats last_rss {};
                LagStats last_lag {};

                for (int k = 0; k < cfg.runs; ++k) {
                    RssMonitor rmon;
                    rmon.start();
                    g_wk_retired.store(0, std::memory_order_relaxed);
                    g_wk_reclaimed.store(0, std::memory_order_relaxed);
                    std::atomic<uint64_t> max_lag {0};

                    xrcu_t* r = xrcu_create(nmon, nullptr);
                    std::atomic<ListNode*> head {nullptr};
                    for (size_t i = 0; i < llen; ++i) {
                        head.store(
                            new ListNode {
                                i + 1, head.load(std::memory_order_relaxed)
                            },
                            std::memory_order_relaxed
                        );
                    }

                    std::mutex write_mtx;
                    std::atomic<bool> stop_writer {false};
                    std::atomic<uint64_t> sink {0};

                    std::thread writer([&]() {
                        BENCH_OK(xrcu_register(r));
                        uint64_t seq = llen + 1;
                        while (!stop_writer.load(std::memory_order_acquire)) {
                            {
                                std::lock_guard<std::mutex> lk(write_mtx);
                                ListNode* old_head =
                                    head.load(std::memory_order_relaxed);
                                ListNode* next = old_head->next.load(
                                    std::memory_order_relaxed
                                );
                                auto* repl = new ListNode {seq++, next};
                                xrcu_assign_ptr(&head, repl);
                                BENCH_OK(
                                    xrcu_retire(r, old_head, delete_list_node)
                                );
                                record_retire(max_lag);
                            }
                            if ((seq & 31u) == 0u) {
                                xrcu_qs(r);
                            }
                            std::this_thread::yield();
                        }
                        xrcu_flush(r);
                        xrcu_offline(r);
                        xrcu_unregister(r);
                    });

                    SpinBarrier bar(nreaders);
                    std::vector<std::thread> readers;
                    std::vector<std::vector<uint64_t>> tlats(
                        static_cast<size_t>(nreaders)
                    );
                    for (int t = 0; t < nreaders; ++t) {
                        readers.emplace_back([&, t]() {
                            auto& lat = tlats[static_cast<size_t>(t)];
                            lat.reserve(traversals / 16u + 16u);
                            BENCH_OK(xrcu_register(r));
                            bar.wait();
                            uint64_t acc = 0;
                            for (uint64_t i = 0; i < traversals; ++i) {
                                bool sample = ((i & 15u) == 0u);
                                uint64_t t0 = sample ? now_ns() : 0;
                                xrcu_read_lock(r);
                                ListNode* cur = xrcu_deref(&head);
                                uint32_t slot = 0;
                                while (cur) {
                                    BENCH_OK(xrcu_pin(r, slot, cur));
                                    acc += cur->key;
                                    ListNode* nx = xrcu_deref(&cur->next);
                                    slot ^= 1u;
                                    cur = nx;
                                }
                                xrcu_unpin(r, 0);
                                xrcu_unpin(r, 1);
                                xrcu_read_unlock(r);
                                if (sample) {
                                    lat.push_back(now_ns() - t0);
                                }
                                if ((i & 31u) == 0u) {
                                    xrcu_qs(r);
                                }
                            }
                            sink.fetch_add(acc, std::memory_order_relaxed);
                            xrcu_offline(r);
                            xrcu_unregister(r);
                        });
                    }

                    double t0 = now_sec();
                    for (auto& th : readers) {
                        th.join();
                    }
                    stop_writer.store(true, std::memory_order_release);
                    writer.join();
                    xrcu_destroy(r);

                    ListNode* cur = head.load(std::memory_order_relaxed);
                    while (cur) {
                        ListNode* nx =
                            cur->next.load(std::memory_order_relaxed);
                        delete cur;
                        cur = nx;
                    }
                    run_secs.push_back(now_sec() - t0);
                    last_rss = rmon.finish();
                    last_lag = LagStats {
                        g_wk_retired.load(std::memory_order_relaxed),
                        g_wk_reclaimed.load(std::memory_order_relaxed),
                        max_lag.load(std::memory_order_relaxed)
                    };
                    for (auto& v : tlats) {
                        all_lats.insert(all_lats.end(), v.begin(), v.end());
                    }
                    if (sink.load() == 0) {
                        std::cerr << "";
                    }
                }

                std::string params = "len=" + std::to_string(llen)
                                   + ",r=" + std::to_string(nreaders);
                out.push_back(summarize(
                    "wkld_hzlist_matrix", params, nreaders + 1, nmon,
                    static_cast<uint64_t>(nreaders) * traversals * llen,
                    std::move(run_secs), std::move(all_lats), last_rss, last_lag
                ));
            }
        }
    }
}

XRCU_BENCH(gp_latency_matrix)
{
    uint64_t probes = static_cast<uint64_t>(200.0 * cfg.scale);
    if (probes < 40) {
        probes = 40;
    }

    for (uint32_t nmon : cfg.monitors) {
        for (int nreaders : cfg.threads) {
            std::vector<double> run_secs;
            std::vector<uint64_t> all_lats;
            RssStats last_rss {};
            LagStats last_lag {};

            for (int k = 0; k < cfg.runs; ++k) {
                RssMonitor rmon;
                rmon.start();
                g_wk_retired.store(0, std::memory_order_relaxed);
                g_wk_reclaimed.store(0, std::memory_order_relaxed);
                std::atomic<uint64_t> max_lag {0};

                xrcu_t* r = xrcu_create(nmon, nullptr);
                std::atomic<bool> stop_readers {false};
                std::vector<std::thread> readers;

                for (int t = 0; t < nreaders; ++t) {
                    readers.emplace_back([&]() {
                        BENCH_OK(xrcu_register(r));
                        while (!stop_readers.load(std::memory_order_acquire)) {
                            xrcu_qs(r);
                            std::this_thread::yield();
                        }
                        xrcu_offline(r);
                        xrcu_unregister(r);
                    });
                }

                BENCH_OK(xrcu_register(r));
                double t0 = now_sec();
                for (uint64_t i = 0; i < probes; ++i) {
                    GpProbe pr;
                    pr.retire_ns = now_ns();
                    BENCH_OK(xrcu_retire(r, &pr, gp_probe_cb));
                    record_retire(max_lag);
                    xrcu_flush(r);
                    while (!pr.done.load(std::memory_order_acquire)) {
                        xrcu_qs(r);
                        std::this_thread::yield();
                    }
                    uint64_t dt = pr.reclaim_ns.load(std::memory_order_relaxed)
                                - pr.retire_ns;
                    all_lats.push_back(dt);
                }
                run_secs.push_back(now_sec() - t0);

                stop_readers.store(true, std::memory_order_release);
                for (auto& th : readers) {
                    th.join();
                }
                xrcu_unregister(r);
                xrcu_destroy(r);
                last_rss = rmon.finish();
                last_lag = LagStats {
                    g_wk_retired.load(std::memory_order_relaxed),
                    g_wk_reclaimed.load(std::memory_order_relaxed),
                    max_lag.load(std::memory_order_relaxed)
                };
            }

            std::string params = "readers=" + std::to_string(nreaders);
            out.push_back(summarize(
                "gp_latency_matrix", params, nreaders + 1, nmon, probes,
                std::move(run_secs), std::move(all_lats), last_rss, last_lag
            ));
        }
    }
}
