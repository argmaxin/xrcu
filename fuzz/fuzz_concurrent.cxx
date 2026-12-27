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
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <thread>
#include <vector>
#include <signal.h>

using namespace xrcu_fuzz;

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

            constexpr size_t kSteps = 256;
            for (size_t s = 0; s < kSteps && !tbr.empty(); ++s) {
                uint8_t op = tbr.u8() % 8u;
                switch (op) {
                    case 0: {
                        xrcu_read_lock(r);
                        FuzzObj* p = xrcu_deref(&shared);
                        if (p
                            && p->magic.load(std::memory_order_relaxed)
                                   != FuzzObj::kAlive) {
                            std::abort();
                        }
                        xrcu_read_unlock(r);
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
                        xrcu_read_lock(r);
                        FuzzObj* p = xrcu_deref(&shared);
                        int rc = xrcu_pin(r, slot, p);
                        xrcu_read_unlock(r);
                        if (rc == 0
                            && p
                            && p->magic.load(std::memory_order_relaxed)
                                   != FuzzObj::kAlive) {
                            std::abort();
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
                    default:
                        xrcu_unregister(r);
                        if (xrcu_register(r) != 0) {
                            return;
                        }
                        break;
                }
            }
            xrcu_flush(r);
            xrcu_offline(r);
            xrcu_unregister(r);
        });
    }

    for (auto& th : ths) {
        th.join();
    }

    xrcu_destroy(r);
    delete shared.load();

    if (fa.bytes_live.load() != 0) {
        std::abort();
    }
    (void) total_retired;
    return 0;
}
