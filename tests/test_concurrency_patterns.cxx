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
#include <vector>

using namespace xrcu_test;

XRCU_TEST(conc_rcu_linked_list_concurrent_lookup_and_swap)
{
    struct Node
    {
        uint64_t val;
        std::atomic<Node*> next;
    };

    xrcu_t* r = xrcu_create(2, nullptr);
    CHECK(r != nullptr);

    std::atomic<Node*> head {
        new Node {1, nullptr}
    };
    std::atomic<bool> stop {false};

    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&]() {
            CHECK_EQ(xrcu_register(r), 0);
            uint64_t iter = 0;
            while (!stop.load(std::memory_order_acquire)) {
                xrcu_read_lock(r);
                Node* cur = xrcu_deref(&head);
                while (cur) {
                    CHECK(cur->val > 0);
                    cur = xrcu_deref(&cur->next);
                }
                xrcu_read_unlock(r);
                if ((++iter & 31) == 0) {
                    xrcu_qs(r);
                }
            }
            xrcu_unregister(r);
        });
    }

    CHECK_EQ(xrcu_register(r), 0);
    for (uint64_t i = 2; i <= 2000; ++i) {
        Node* n = new Node {i, nullptr};
        Node* old = head.exchange(n, std::memory_order_acq_rel);
        CHECK_EQ(
            xrcu_retire(r, old, [](void* p) { delete static_cast<Node*>(p); }),
            0
        );
        if ((i & 31) == 0) {
            xrcu_qs(r);
        }
    }
    xrcu_flush(r);

    stop.store(true, std::memory_order_release);
    for (auto& th : readers) {
        th.join();
    }

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return xrcu_reclaimed(r) == 1999;
    }));

    delete head.load();
    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(conc_rcu_config_hot_reload)
{
    struct Config
    {
        uint64_t version;
        uint64_t checksum;
    };

    xrcu_t* r = xrcu_create(2, nullptr);
    CHECK(r != nullptr);

    std::atomic<Config*> cfg {
        new Config {1, 1 ^ 0xa5a5a5a5ull}
    };
    std::atomic<bool> stop {false};

    std::vector<std::thread> readers;
    for (int t = 0; t < 6; ++t) {
        readers.emplace_back([&]() {
            CHECK_EQ(xrcu_register(r), 0);
            uint64_t it = 0;
            while (!stop.load(std::memory_order_acquire)) {
                xrcu_read_lock(r);
                Config* c = xrcu_deref(&cfg);
                CHECK_EQ(c->checksum, c->version ^ 0xa5a5a5a5ull);
                xrcu_read_unlock(r);
                if ((++it & 63) == 0) {
                    xrcu_qs(r);
                }
            }
            xrcu_unregister(r);
        });
    }

    CHECK_EQ(xrcu_register(r), 0);
    for (uint64_t v = 2; v <= 3000; ++v) {
        Config* next = new Config {v, v ^ 0xa5a5a5a5ull};
        Config* old = cfg.exchange(next, std::memory_order_acq_rel);
        CHECK_EQ(
            xrcu_retire(
                r, old, [](void* p) { delete static_cast<Config*>(p); }
            ),
            0
        );
        if ((v & 63) == 0) {
            xrcu_qs(r);
        }
    }
    xrcu_flush(r);

    stop.store(true, std::memory_order_release);
    for (auto& th : readers) {
        th.join();
    }

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return xrcu_reclaimed(r) == 2999;
    }));

    delete cfg.load();
    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(conc_bulk_and_single_mixed_multithread)
{
    static std::atomic<uint64_t> tot {0};
    tot.store(0);

    auto s1 = [](void*) {
        tot.fetch_add(1, std::memory_order_relaxed);
    };
    auto s2 = [](void*) {
        tot.fetch_add(1, std::memory_order_relaxed);
    };
    auto b1 = [](void**, size_t n) {
        tot.fetch_add(n, std::memory_order_relaxed);
    };
    auto b2 = [](void**, size_t n) {
        tot.fetch_add(n, std::memory_order_relaxed);
    };

    xrcu_t* r = xrcu_create(2, nullptr);
    CHECK(r != nullptr);

    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&, t]() {
            CHECK_EQ(xrcu_register(r), 0);
            for (uintptr_t i = 1; i <= 2000; ++i) {
                void* p = reinterpret_cast<void*>((i + t * 4096) * 16);
                switch (i & 3) {
                    case 0:
                        CHECK_EQ(xrcu_retire(r, p, s1), 0);
                        break;
                    case 1:
                        CHECK_EQ(xrcu_retire(r, p, s2), 0);
                        break;
                    case 2:
                        CHECK_EQ(xrcu_retire_bulk(r, p, b1), 0);
                        break;
                    default:
                        CHECK_EQ(xrcu_retire_bulk(r, p, b2), 0);
                        break;
                }
                if ((i & 63) == 0) {
                    xrcu_qs(r);
                }
            }
            xrcu_flush(r);
            xrcu_offline(r);
            xrcu_unregister(r);
        });
    }
    for (auto& th : workers) {
        th.join();
    }

    CHECK(wait_until([&]() {
        return tot.load() == 8000 && xrcu_reclaimed(r) == 8000;
    }));
    xrcu_destroy(r);
}

XRCU_TEST(conc_high_slot_hazard_churn_multithread)
{
    static std::atomic<uint64_t> tot {0};
    tot.store(0);
    auto cb = [](void*) {
        tot.fetch_add(1, std::memory_order_relaxed);
    };

    xrcu_t* r = xrcu_create(2, nullptr);
    CHECK(r != nullptr);

    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&, t]() {
            CHECK_EQ(xrcu_register(r), 0);
            for (uint32_t i = 1; i <= 1000; ++i) {
                uint32_t slot = (i + t * 7) % 40;
                void* p =
                    reinterpret_cast<void*>(static_cast<uintptr_t>(i * 64));
                CHECK_EQ(xrcu_pin(r, slot, p), 0);
                CHECK_EQ(xrcu_retire(r, p, cb), 0);
                xrcu_unpin(r, slot);
                if ((i & 31) == 0) {
                    xrcu_qs(r);
                }
            }
            xrcu_flush(r);
            xrcu_offline(r);
            xrcu_unregister(r);
        });
    }
    for (auto& th : workers) {
        th.join();
    }

    CHECK(wait_until([&]() {
        return tot.load() == 4000 && xrcu_reclaimed(r) == 4000;
    }));
    xrcu_destroy(r);
}

XRCU_TEST(conc_backpressure_under_heavy_retire_burst)
{
    static std::atomic<uint64_t> tot {0};
    tot.store(0);
    auto cb = [](void*) {
        tot.fetch_add(1, std::memory_order_relaxed);
    };

    xrcu_t* r = xrcu_create(2, nullptr);
    CHECK(r != nullptr);

    constexpr uint64_t kPerThread = 50000;
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&]() {
            CHECK_EQ(xrcu_register(r), 0);
            for (uintptr_t i = 1; i <= kPerThread; ++i) {
                CHECK_EQ(
                    xrcu_retire(r, reinterpret_cast<void*>(i * 16), cb), 0
                );
                if ((i & 255) == 0) {
                    xrcu_qs(r);
                }
            }
            xrcu_flush(r);
            xrcu_offline(r);
            xrcu_unregister(r);
        });
    }
    for (auto& th : workers) {
        th.join();
    }

    CHECK(wait_until([&]() {
        return tot.load() == 4 * kPerThread
            && xrcu_reclaimed(r) == 4 * kPerThread;
    }, std::chrono::milliseconds(5000)));
    xrcu_destroy(r);
}

XRCU_TEST(conc_rapid_register_unregister_storm)
{
    static std::atomic<uint64_t> tot {0};
    tot.store(0);
    auto cb = [](void*) {
        tot.fetch_add(1, std::memory_order_relaxed);
    };

    xrcu_t* r = xrcu_create(2, nullptr);
    CHECK(r != nullptr);

    std::vector<std::thread> workers;
    for (int t = 0; t < 8; ++t) {
        workers.emplace_back([&]() {
            for (int i = 0; i < 100; ++i) {
                CHECK_EQ(xrcu_register(r), 0);
                CHECK_EQ(
                    xrcu_retire(r, reinterpret_cast<void*>((i + 1) * 16), cb), 0
                );
                xrcu_qs(r);
                xrcu_unregister(r);
            }
        });
    }
    for (auto& th : workers) {
        th.join();
    }

    CHECK(wait_until([&]() {
        return tot.load() == 800 && xrcu_reclaimed(r) == 800;
    }));
    xrcu_destroy(r);
}

XRCU_TEST(conc_offline_online_storm_with_writers)
{
    static std::atomic<uint64_t> tot {0};
    tot.store(0);
    auto cb = [](void*) {
        tot.fetch_add(1, std::memory_order_relaxed);
    };

    xrcu_t* r = xrcu_create(2, nullptr);
    CHECK(r != nullptr);
    std::atomic<bool> stop {false};

    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&]() {
            CHECK_EQ(xrcu_register(r), 0);
            while (!stop.load(std::memory_order_acquire)) {
                xrcu_offline(r);
                xrcu_online(r);
                xrcu_qs(r);
            }
            xrcu_unregister(r);
        });
    }

    std::vector<std::thread> writers;
    for (int t = 0; t < 2; ++t) {
        writers.emplace_back([&]() {
            CHECK_EQ(xrcu_register(r), 0);
            for (uintptr_t i = 1; i <= 5000; ++i) {
                CHECK_EQ(
                    xrcu_retire(r, reinterpret_cast<void*>(i * 16), cb), 0
                );
                if ((i & 63) == 0) {
                    xrcu_qs(r);
                }
            }
            xrcu_flush(r);
            xrcu_offline(r);
            xrcu_unregister(r);
        });
    }

    for (auto& th : writers) {
        th.join();
    }
    stop.store(true, std::memory_order_release);
    for (auto& th : readers) {
        th.join();
    }

    CHECK(wait_until([&]() {
        return tot.load() == 10000 && xrcu_reclaimed(r) == 10000;
    }));
    xrcu_destroy(r);
}

XRCU_TEST(conc_multi_segment_over_64_simultaneous_threads)
{
    static std::atomic<uint64_t> tot {0};
    tot.store(0);
    auto cb = [](void*) {
        tot.fetch_add(1, std::memory_order_relaxed);
    };

    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);

    constexpr int kThreads = 70;
    std::atomic<int> registered {0};
    std::atomic<bool> go {false};

    std::vector<std::thread> workers;
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&]() {
            CHECK_EQ(xrcu_register(r), 0);
            registered.fetch_add(1, std::memory_order_acq_rel);
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(0x100), cb), 0);
            xrcu_flush(r);
            xrcu_offline(r);
            xrcu_unregister(r);
        });
    }

    CHECK(wait_until([&]() {
        return registered.load(std::memory_order_acquire) == kThreads;
    }));
    go.store(true, std::memory_order_release);
    for (auto& th : workers) {
        th.join();
    }

    CHECK(wait_until([&]() {
        return tot.load() == kThreads && xrcu_reclaimed(r) == kThreads;
    }));
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(conc_hazard_protect_during_long_read_section)
{
    static std::atomic<bool> pinned_freed {false};
    static std::atomic<uint64_t> other_freed {0};
    pinned_freed.store(false);
    other_freed.store(0);

    void* target = reinterpret_cast<void*>(0xcafe0000ull);
    auto cb = [](void* p) {
        if (p == reinterpret_cast<void*>(0xcafe0000ull)) {
            pinned_freed.store(true, std::memory_order_release);
        } else {
            other_freed.fetch_add(1, std::memory_order_relaxed);
        }
    };

    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);

    std::atomic<bool> pinned {false};
    std::thread reader([&]() {
        CHECK_EQ(xrcu_register(r), 0);
        CHECK_EQ(xrcu_pin(r, 0, target), 0);
        pinned.store(true, std::memory_order_release);
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
        CHECK(!pinned_freed.load(std::memory_order_acquire));
        xrcu_unpin(r, 0);
        xrcu_qs(r);
        xrcu_unregister(r);
    });

    CHECK(wait_until([&]() { return pinned.load(std::memory_order_acquire); }));
    CHECK_EQ(xrcu_register(r), 0);
    CHECK_EQ(xrcu_retire(r, target, cb), 0);
    for (uintptr_t i = 1; i <= 1000; ++i) {
        CHECK_EQ(xrcu_retire(r, reinterpret_cast<void*>(i * 16), cb), 0);
    }
    xrcu_flush(r);

    reader.join();
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return pinned_freed.load(std::memory_order_acquire)
            && other_freed.load() == 1000
            && xrcu_reclaimed(r) == 1001;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(conc_destroy_with_active_reclaim_backlog)
{
    static std::atomic<uint64_t> tot {0};
    tot.store(0);
    auto cb = [](void*) {
        tot.fetch_add(1, std::memory_order_relaxed);
    };

    xrcu_t* r = xrcu_create(2, nullptr);
    CHECK(r != nullptr);

    constexpr uint64_t kPerThread = 12500;
    std::vector<std::thread> workers;
    for (int t = 0; t < 4; ++t) {
        workers.emplace_back([&]() {
            CHECK_EQ(xrcu_register(r), 0);
            for (uintptr_t i = 1; i <= kPerThread; ++i) {
                CHECK_EQ(
                    xrcu_retire(r, reinterpret_cast<void*>(i * 16), cb), 0
                );
            }
            xrcu_unregister(r);
        });
    }
    for (auto& th : workers) {
        th.join();
    }

    xrcu_destroy(r);
    CHECK_EQ(tot.load(), 4 * kPerThread);
}
