#include "test_harness.hpp"

#include <atomic>
#include <thread>
#include <vector>

using namespace xrcu_test;

struct Payload
{
    std::atomic<uint64_t> magic;
};

static constexpr uint64_t kAliveMagic = 0xcafebabe12345678ull;
static constexpr uint64_t kDeadMagic = 0xdeaddeaddeaddeadull;

static void
delete_payload(void* p)
{
    auto* obj = static_cast<Payload*>(p);
    CHECK_EQ(obj->magic.load(std::memory_order_relaxed), kAliveMagic);
    obj->magic.store(kDeadMagic, std::memory_order_relaxed);
    delete obj;
}

XRCU_TEST(stress_concurrent_rcu_readers_and_writers)
{
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(2, &al);
    CHECK(r != nullptr);

    std::atomic<Payload*> global_ptr {new Payload {kAliveMagic}};
    std::atomic<bool> stop {false};

    std::vector<std::thread> readers;
    for (int t = 0; t < 4; ++t) {
        readers.emplace_back([&]() {
            CHECK_EQ(xrcu_register(r), 0);
            uint64_t iter = 0;
            while (!stop.load(std::memory_order_acquire)) {
                xrcu_read_lock(r);
                Payload* p = xrcu_deref(&global_ptr);
                CHECK_EQ(p->magic.load(std::memory_order_relaxed), kAliveMagic);
                if ((iter & 15) == 0) {
                    CHECK_EQ(xrcu_pin(r, iter & 7, p), 0);
                    CHECK_EQ(
                        p->magic.load(std::memory_order_relaxed), kAliveMagic
                    );
                    xrcu_unpin(r, iter & 7);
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
    constexpr int kUpdates = 20000;
    for (int i = 0; i < kUpdates; ++i) {
        Payload* next = new Payload {kAliveMagic};
        Payload* old = global_ptr.exchange(next, std::memory_order_acq_rel);
        CHECK_EQ(xrcu_retire(r, old, delete_payload), 0);
        if ((i & 63) == 0) {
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
        return xrcu_reclaimed(r) == kUpdates;
    }));

    delete global_ptr.load();
    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(stress_thread_churn_multi_segment)
{
    static std::atomic<uint64_t> churn_reclaimed {0};
    churn_reclaimed.store(0);

    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(2, &al);
    CHECK(r != nullptr);

    auto cb = [](void* p) {
        if (p) {
            churn_reclaimed.fetch_add(1, std::memory_order_relaxed);
        }
    };

    constexpr int kWaves = 6;
    constexpr int kThreadsPerWave = 16;
    constexpr int kRetiresPerThread = 20;

    for (int w = 0; w < kWaves; ++w) {
        std::vector<std::thread> wave;
        for (int t = 0; t < kThreadsPerWave; ++t) {
            wave.emplace_back([&]() {
                CHECK_EQ(xrcu_register(r), 0);
                for (uintptr_t i = 1; i <= kRetiresPerThread; ++i) {
                    CHECK_EQ(
                        xrcu_retire(r, reinterpret_cast<void*>(i * 16), cb), 0
                    );
                }
                xrcu_qs(r);
                xrcu_unregister(r);
            });
        }
        for (auto& th : wave) {
            th.join();
        }
    }

    uint64_t expected = kWaves * kThreadsPerWave * kRetiresPerThread;
    CHECK(wait_until([&]() {
        return churn_reclaimed.load() == expected
            && xrcu_reclaimed(r) == expected;
    }));

    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}
