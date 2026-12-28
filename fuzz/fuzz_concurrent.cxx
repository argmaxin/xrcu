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
#include "fuzz_common.hpp"

#include <atomic>
#include <cinttypes>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>
#include <signal.h>

using namespace xrcu_fuzz;

namespace
{

struct FailureDiag
{
    std::atomic<bool> triggered {false};
    std::atomic<uintptr_t> ptr_val {0};
    std::atomic<uint64_t> magic_val {0};
    std::atomic<uint32_t> slot {0};
    std::atomic<uint32_t> where {0};

    void record(void* p, uint64_t m, uint32_t s, uint32_t w)
    {
        bool expected = false;
        if (triggered.compare_exchange_strong(
                expected, true, std::memory_order_acq_rel,
                std::memory_order_relaxed
            )) {
            ptr_val.store(
                reinterpret_cast<uintptr_t>(p), std::memory_order_relaxed
            );
            magic_val.store(m, std::memory_order_relaxed);
            slot.store(s, std::memory_order_relaxed);
            where.store(w, std::memory_order_relaxed);
        }
    }
};

}    // namespace

extern "C" int
LLVMFuzzerTestOneInput(uint8_t const* data, size_t size)
{
    if (size < 4) {
        return 0;
    }
    sigset_t alarm_set, old_set;
    sigemptyset(&alarm_set);
    sigaddset(&alarm_set, SIGALRM);
    pthread_sigmask(SIG_BLOCK, &alarm_set, &old_set);

    ByteReader br {data, size, 0};
    uint32_t nmon = (br.u8() % 2u) + 1u;
    int nthreads = static_cast<int>((br.u8() % 4u) + 2u);

    FuzzAlloc fa;
    xrcu_alloc_t al = fa.make();
    xrcu_t* r = xrcu_create(nmon, &al);
    if (!r) {
        pthread_sigmask(SIG_SETMASK, &old_set, nullptr);
        return 0;
    }

    std::atomic<FuzzObj*> shared {new FuzzObj()};
    std::atomic<uint64_t> total_retired {0};
    FailureDiag diag;

    size_t rem = size - br.pos;
    size_t per_thread = rem / static_cast<size_t>(nthreads);
    if (per_thread == 0) {
        per_thread = 1;
    }

    std::vector<std::thread> ths;
    ths.reserve(static_cast<size_t>(nthreads));

    for (int t = 0; t < nthreads; ++t) {
        size_t off =
            br.pos + (static_cast<size_t>(t) * per_thread) % (rem ? rem : 1);
        size_t len = (off + per_thread <= size) ? per_thread : (size - off);
        ths.emplace_back([&, off, len]() {
            ByteReader tbr {data + off, len, 0};
            if (xrcu_register(r) != 0) {
                return;
            }

            bool held_pin = false;
            uint32_t held_slot = 0;
            FuzzObj* held_ptr = nullptr;

            auto check_obj = [&](FuzzObj* obj, uint32_t s_idx,
                                 uint32_t tag) -> bool {
                if (!obj) {
                    return true;
                }
                uint64_t m = obj->magic.load(std::memory_order_acquire);
                if (m != FuzzObj::kAlive) {
                    diag.record(obj, m, s_idx, tag);
                    return false;
                }
                return true;
            };

            auto release_held_pin = [&](uint32_t tag) {
                if (held_pin) {
                    check_obj(held_ptr, held_slot, tag);
                    xrcu_unpin(r, held_slot);
                    held_pin = false;
                    held_ptr = nullptr;
                }
            };

            constexpr size_t kSteps = 256;
            for (size_t s = 0; s < kSteps && !tbr.empty(); ++s) {
                if (diag.triggered.load(std::memory_order_acquire)) {
                    break;
                }
                if (held_pin && !check_obj(held_ptr, held_slot, 1u)) {
                    break;
                }

                uint8_t op = tbr.u8() % 9u;
                switch (op) {
                    case 0: {
                        xrcu_read_lock(r);
                        FuzzObj* p = xrcu_deref(&shared);
                        bool ok = check_obj(p, 0u, 2u);
                        xrcu_read_unlock(r);
                        if (!ok) {
                            goto done;
                        }
                        break;
                    }
                    case 1: {
                        auto* next = new FuzzObj();
                        FuzzObj* old =
                            shared.exchange(next, std::memory_order_acq_rel);
                        if (xrcu_retire(r, old, fuzz_reclaim_single) == 0) {
                            total_retired.fetch_add(
                                1, std::memory_order_relaxed
                            );
                        } else {
                            delete old;
                        }
                        break;
                    }
                    case 2: {
                        auto* next = new FuzzObj();
                        FuzzObj* old =
                            shared.exchange(next, std::memory_order_acq_rel);
                        if (xrcu_retire_bulk(r, old, fuzz_reclaim_bulk) == 0) {
                            total_retired.fetch_add(
                                1, std::memory_order_relaxed
                            );
                        } else {
                            delete old;
                        }
                        break;
                    }
                    case 3: {
                        uint32_t slot = tbr.u8() % 16u;
                        if (held_pin && slot == held_slot) {
                            release_held_pin(3u);
                        }
                        xrcu_read_lock(r);
                        FuzzObj* p = xrcu_deref(&shared);
                        int rc = xrcu_pin(r, slot, p);
                        xrcu_read_unlock(r);
                        if (rc == 0 && !check_obj(p, slot, 3u)) {
                            xrcu_unpin(r, slot);
                            goto done;
                        }
                        xrcu_unpin(r, slot);
                        break;
                    }
                    case 4:
                        xrcu_qs(r);
                        break;
                    case 5:
                        xrcu_offline(r);
                        xrcu_online(r);
                        break;
                    case 6:
                        xrcu_flush(r);
                        break;
                    case 7: {
                        if (!held_pin) {
                            uint32_t slot = tbr.u8() % 16u;
                            xrcu_read_lock(r);
                            FuzzObj* p = xrcu_deref(&shared);
                            int rc = xrcu_pin(r, slot, p);
                            xrcu_read_unlock(r);
                            if (rc == 0 && p) {
                                if (!check_obj(p, slot, 4u)) {
                                    xrcu_unpin(r, slot);
                                    goto done;
                                }
                                held_pin = true;
                                held_slot = slot;
                                held_ptr = p;
                            }
                        } else {
                            release_held_pin(5u);
                        }
                        break;
                    }
                    default:
                        release_held_pin(6u);
                        xrcu_unregister(r);
                        if (xrcu_register(r) != 0) {
                            return;
                        }
                        break;
                }
            }

done:
            release_held_pin(7u);
            xrcu_flush(r);
            xrcu_offline(r);
            xrcu_unregister(r);
        });
    }

    for (auto& th : ths) {
        th.join();
    }

    bool failed = diag.triggered.load(std::memory_order_acquire);
    if (failed) {
        std::fprintf(
            stderr,
            "fuzz_concurrent failure: where=%" PRIu32 " slot=%" PRIu32
            " ptr=0x%" PRIxPTR " magic=0x%" PRIx64 "\n",
            diag.where.load(std::memory_order_relaxed),
            diag.slot.load(std::memory_order_relaxed),
            diag.ptr_val.load(std::memory_order_relaxed),
            diag.magic_val.load(std::memory_order_relaxed)
        );
    }

    xrcu_destroy(r);
    delete shared.load();

    if (failed) {
        pthread_sigmask(SIG_SETMASK, &old_set, nullptr);
        std::abort();
    }

    if (fa.bytes_live.load() != 0) {
        pthread_sigmask(SIG_SETMASK, &old_set, nullptr);
        std::abort();
    }
    (void) total_retired;
    pthread_sigmask(SIG_SETMASK, &old_set, nullptr);
    return 0;
}
