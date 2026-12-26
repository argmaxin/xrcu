#include "test_harness.hpp"

#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

using namespace xrcu_test;

static std::atomic<uint64_t> g_hza_cnt {0};

static void
hza_cb(void* p)
{
    if (p) {
        g_hza_cnt.fetch_add(1, std::memory_order_relaxed);
    }
}

static void
hza_bulk_cb(void** ptrs, size_t n)
{
    CHECK(ptrs != nullptr && n > 0);
    g_hza_cnt.fetch_add(n, std::memory_order_relaxed);
}

XRCU_TEST(hazard_multiple_slots_same_pointer)
{
    g_hza_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    void* p = reinterpret_cast<void*>(0x4000);
    CHECK_EQ(xrcu_pin(r, 0, p), 0);
    CHECK_EQ(xrcu_pin(r, 3, p), 0);
    CHECK_EQ(xrcu_retire(r, p, hza_cb), 0);
    xrcu_flush(r);

    xrcu_unpin(r, 0);
    for (int i = 0; i < 8; ++i) {
        xrcu_qs(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK_EQ(g_hza_cnt.load(), 0ull);

    xrcu_unpin(r, 3);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 1 && xrcu_reclaimed(r) == 1;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(hazard_overwrite_slot_releases_old_pointer)
{
    g_hza_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    void* p1 = reinterpret_cast<void*>(0x5000);
    void* p2 = reinterpret_cast<void*>(0x6000);
    CHECK_EQ(xrcu_pin(r, 0, p1), 0);
    CHECK_EQ(xrcu_retire(r, p1, hza_cb), 0);
    CHECK_EQ(xrcu_retire(r, p2, hza_cb), 0);
    CHECK_EQ(xrcu_pin(r, 0, p2), 0);
    xrcu_flush(r);

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 1 && xrcu_reclaimed(r) == 1;
    }));
    for (int i = 0; i < 6; ++i) {
        xrcu_qs(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK_EQ(g_hza_cnt.load(), 1ull);

    xrcu_unpin(r, 0);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 2 && xrcu_reclaimed(r) == 2;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(hazard_high_slot_index_multi_chunk)
{
    g_hza_cnt.store(0);
    TrackingAlloc ta;
    xrcu_alloc_t al = ta.make();
    xrcu_t* r = xrcu_create(1, &al);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    void* p = reinterpret_cast<void*>(0x7000);
    CHECK_EQ(xrcu_pin(r, 100, p), 0);
    CHECK_EQ(xrcu_retire(r, p, hza_cb), 0);
    xrcu_flush(r);

    for (int i = 0; i < 8; ++i) {
        xrcu_qs(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK_EQ(g_hza_cnt.load(), 0ull);

    xrcu_unpin(r, 100);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 1 && xrcu_reclaimed(r) == 1;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
    CHECK_EQ(ta.bytes_live.load(), 0u);
}

XRCU_TEST(hazard_unpin_unallocated_high_slot)
{
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    xrcu_unpin(r, 500);
    xrcu_unpin(r, 10000);

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(hazard_pin_across_multiple_threads_same_ptr)
{
    g_hza_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);

    void* p = reinterpret_cast<void*>(0x8000);
    std::atomic<bool> pinned {false};
    std::atomic<bool> release_b {false};

    std::thread tb([&]() {
        CHECK_EQ(xrcu_register(r), 0);
        CHECK_EQ(xrcu_pin(r, 2, p), 0);
        pinned.store(true, std::memory_order_release);
        while (!release_b.load(std::memory_order_acquire)) {
            xrcu_qs(r);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        xrcu_unpin(r, 2);
        xrcu_qs(r);
        xrcu_unregister(r);
    });

    CHECK(wait_until([&]() { return pinned.load(std::memory_order_acquire); }));
    CHECK_EQ(xrcu_register(r), 0);
    CHECK_EQ(xrcu_pin(r, 0, p), 0);
    CHECK_EQ(xrcu_retire(r, p, hza_cb), 0);
    xrcu_flush(r);

    xrcu_unpin(r, 0);
    for (int i = 0; i < 8; ++i) {
        xrcu_qs(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK_EQ(g_hza_cnt.load(), 0ull);

    release_b.store(true, std::memory_order_release);
    tb.join();

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 1 && xrcu_reclaimed(r) == 1;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(hazard_bulk_slab_with_pinned_middle_item)
{
    g_hza_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    void* pinned_ptr = reinterpret_cast<void*>(5 * 64);
    CHECK_EQ(xrcu_pin(r, 0, pinned_ptr), 0);

    for (uintptr_t i = 1; i <= 10; ++i) {
        CHECK_EQ(
            xrcu_retire_bulk(r, reinterpret_cast<void*>(i * 64), hza_bulk_cb), 0
        );
    }
    xrcu_flush(r);

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 9 && xrcu_reclaimed(r) == 9;
    }));

    xrcu_unpin(r, 0);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 10 && xrcu_reclaimed(r) == 10;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(hazard_bulk_slab_all_items_pinned_then_unpinned)
{
    g_hza_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    for (uint32_t i = 0; i < 8; ++i) {
        void* p = reinterpret_cast<void*>((i + 1) * 128);
        CHECK_EQ(xrcu_pin(r, i, p), 0);
        CHECK_EQ(xrcu_retire_bulk(r, p, hza_bulk_cb), 0);
    }
    xrcu_flush(r);

    for (int k = 0; k < 8; ++k) {
        xrcu_qs(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK_EQ(g_hza_cnt.load(), 0ull);

    for (uint32_t i = 0; i < 8; ++i) {
        xrcu_unpin(r, i);
    }
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 8 && xrcu_reclaimed(r) == 8;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(hazard_bloom_collision_stress)
{
    g_hza_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    void* pinned = reinterpret_cast<void*>(0x100000ull);
    CHECK_EQ(xrcu_pin(r, 0, pinned), 0);

    for (uintptr_t i = 1; i <= 50; ++i) {
        void* p = reinterpret_cast<void*>(i * 0x100000ull);
        CHECK_EQ(xrcu_retire(r, p, hza_cb), 0);
    }
    xrcu_flush(r);

    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 49 && xrcu_reclaimed(r) == 49;
    }));

    xrcu_unpin(r, 0);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 50 && xrcu_reclaimed(r) == 50;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}

XRCU_TEST(hazard_thread_exit_clears_pins)
{
    g_hza_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);

    void* p = reinterpret_cast<void*>(0x9000);
    std::thread t([&]() {
        CHECK_EQ(xrcu_register(r), 0);
        CHECK_EQ(xrcu_pin(r, 0, p), 0);
        CHECK_EQ(xrcu_pin(r, 10, p), 0);
        CHECK_EQ(xrcu_retire(r, p, hza_cb), 0);
    });
    t.join();

    CHECK(wait_until([&]() {
        return g_hza_cnt.load() == 1 && xrcu_reclaimed(r) == 1;
    }));
    xrcu_destroy(r);
}

XRCU_TEST(hazard_pin_retire_repin_different_slot)
{
    g_hza_cnt.store(0);
    xrcu_t* r = xrcu_create(1, nullptr);
    CHECK(r != nullptr);
    CHECK_EQ(xrcu_register(r), 0);

    void* p = reinterpret_cast<void*>(0xa000);
    CHECK_EQ(xrcu_pin(r, 0, p), 0);
    CHECK_EQ(xrcu_retire(r, p, hza_cb), 0);
    CHECK_EQ(xrcu_pin(r, 20, p), 0);
    xrcu_unpin(r, 0);
    xrcu_flush(r);

    for (int i = 0; i < 8; ++i) {
        xrcu_qs(r);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK_EQ(g_hza_cnt.load(), 0ull);

    xrcu_unpin(r, 20);
    CHECK(wait_until([&]() {
        xrcu_qs(r);
        return g_hza_cnt.load() == 1 && xrcu_reclaimed(r) == 1;
    }));

    xrcu_unregister(r);
    xrcu_destroy(r);
}
