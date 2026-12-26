#include "fuzz_common.hpp"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <vector>

using namespace xrcu_fuzz;

extern "C" int
LLVMFuzzerTestOneInput(uint8_t const* data, size_t size)
{
    if (size < 2) {
        return 0;
    }

    ByteReader br {data, size, 0};
    uint32_t nmon = (br.u8() % 4u) + 1u;
    int64_t oom_at =
        (br.u8() % 16u == 0u) ? static_cast<int64_t>(br.u8() % 12u) : -1;

    FuzzAlloc fa;
    fa.fail_after.store(oom_at, std::memory_order_relaxed);
    xrcu_alloc_t al = fa.make();

    xrcu_t* r = xrcu_create(nmon, &al);
    if (!r) {
        if (fa.bytes_live.load() != 0) {
            std::abort();
        }
        return 0;
    }

    bool registered = false;
    uint64_t retired = 0;
    constexpr size_t kMaxSteps = 512;

    for (size_t step = 0; step < kMaxSteps && !br.empty(); ++step) {
        uint8_t op = br.u8() % 10u;
        switch (op) {
            case 0: {
                int rc = xrcu_register(r);
                if (rc == 0) {
                    registered = true;
                }
                break;
            }
            case 1: {
                xrcu_unregister(r);
                registered = false;
                break;
            }
            case 2: {
                auto* obj = new FuzzObj();
                int rc = xrcu_retire(r, obj, fuzz_reclaim_single);
                if (rc == 0) {
                    retired++;
                } else {
                    delete obj;
                }
                break;
            }
            case 3: {
                auto* obj = new FuzzObj();
                int rc = xrcu_retire_bulk(r, obj, fuzz_reclaim_bulk);
                if (rc == 0) {
                    retired++;
                } else {
                    delete obj;
                }
                break;
            }
            case 4: {
                uint32_t slot = br.u8() % 32u;
                void* p = reinterpret_cast<void*>(
                    static_cast<uintptr_t>((br.u8() + 1u) * 64u)
                );
                int rc = xrcu_pin(r, slot, p);
                (void) rc;
                break;
            }
            case 5: {
                uint32_t slot = br.u8() % 32u;
                xrcu_unpin(r, slot);
                break;
            }
            case 6:
                xrcu_qs(r);
                break;
            case 7:
                xrcu_offline(r);
                break;
            case 8:
                xrcu_online(r);
                break;
            default:
                xrcu_flush(r);
                break;
        }
    }

    fa.fail_after.store(-1, std::memory_order_relaxed);
    if (registered) {
        xrcu_unregister(r);
    }
    xrcu_destroy(r);

    if (fa.bytes_live.load() != 0) {
        std::abort();
    }
    (void) retired;
    return 0;
}
