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

/**
 * @file xrcu.h
 * @brief Public API for xRCU (Quiescent Hazard-Based Reclamation).
 *
 * Threads participating in an xRCU domain must register via xrcu_register()
 * and periodically report quiescent states via xrcu_qs(), or mark themselves
 * offline with xrcu_offline() before blocking. Objects retired with
 * xrcu_retire() or xrcu_retire_bulk() are reclaimed asynchronously by monitor
 * threads once a grace period has elapsed and no thread holds a hazard pin on
 * the pointer.
 */

#if !defined(XRCU_H)
#    define XRCU_H
#    include <stddef.h>
#    include <stdint.h>
#
#    if !defined(__has_attribute)
#        define __has_attribute(x) 0
#    endif /*& !defined(__has_attribute) */
#
#    if defined(_WIN32)
#        if defined(XRCU_BUILD)
#            define XRCU_API __declspec(dllexport)
#        else
#            define XRCU_API __declspec(dllimport)
#        endif                        /*& defined(XRCU_BUILD) */
#    elif __has_attribute(visibility) /*& defined(_WIN32) */
#        define XRCU_API __attribute__((visibility("default")))
#    else
#        define XRCU_API
#    endif /*& __has_attribute(visibility) */
#
#
#    if __has_attribute(warn_unused_result)
#        define XRCU_CHECK __attribute__((warn_unused_result))
#    else
#        define XRCU_CHECK
#    endif /*& __has_attribute(warn_unused_result) */
#
#
#    if defined(__cplusplus)
#        include <atomic>
#        define XRCU_ATOMIC_NS_ ::std::
extern "C" {
#    else
#        include <stdatomic.h>
#        define XRCU_ATOMIC_NS_
#        if defined(__STDC_NO_ATOMICS__)
#            error "xrcu: need standard atomics (__STDC_NO_ATOMICS__)"
#        endif /*& defined(__STDC_NO_ATOMICS__) */
#    endif     /*& defined(__cplusplus) */


/** Opaque handle to an xRCU reclamation domain. */
typedef struct xrcu xrcu_t;

/**
 * @brief Reclamation callback invoked for a single retired pointer.
 *
 * Executed on an internal monitor thread (or the caller of xrcu_destroy()
 * during teardown). Callbacks must not call xrcu_retire() on the same domain
 * from a monitor thread.
 *
 * @param ptr Pointer previously passed to xrcu_retire().
 */
typedef void (*xrcu_reclaim_fn)(void* ptr);

/**
 * @brief Reclamation callback invoked for a batch of retired pointers.
 *
 * Contiguous unpinned entries in a slab that share the same callback are
 * coalesced into a single invocation.
 *
 * @param ptrs  Array of @p count retired pointers.
 * @param count Number of pointers in @p ptrs (always >= 1).
 */
typedef void (*xrcu_bulk_reclaim_fn)(void** ptrs, size_t count);

/**
 * @brief Custom allocator interface for xRCU internal metadata.
 *
 * Both @c alloc and @c free must be non-NULL when passed to xrcu_create().
 * Implementations must be thread-safe.
 */
typedef struct xrcu_alloc
{
    /** Allocate @p size bytes aligned to @p align (a power of two). */
    void* (*alloc)(size_t align, size_t size, void* ctx);
    /** Free @p ptr previously returned by @ref alloc with the same @p size. */
    void (*free)(void* ptr, size_t size, void* ctx);
    /** Opaque user pointer forwarded to @ref alloc and @ref free. */
    void* ctx;
} xrcu_alloc_t;

/**
 * @brief Begin an RCU read-side critical section.
 *
 * Emits a compiler barrier; no atomic RMW or memory fence is executed on the
 * read path. Must be paired with xrcu_read_unlock().
 */
#    define xrcu_read_lock(rcu)                                                \
        ((void) (rcu), XRCU_ATOMIC_NS_ atomic_signal_fence(                    \
                           XRCU_ATOMIC_NS_ memory_order_acq_rel                \
                       ))

/**
 * @brief End an RCU read-side critical section.
 */
#    define xrcu_read_unlock(rcu)                                              \
        ((void) (rcu), XRCU_ATOMIC_NS_ atomic_signal_fence(                    \
                           XRCU_ATOMIC_NS_ memory_order_acq_rel                \
                       ))

/**
 * @brief Publish @p val to atomic pointer @p dst with release semantics.
 */
#    define xrcu_assign_ptr(dst, val)                                          \
        XRCU_ATOMIC_NS_ atomic_store_explicit(                                 \
            (dst), (val), XRCU_ATOMIC_NS_ memory_order_release                 \
        )

/**
 * @brief Load an RCU-protected atomic pointer from @p src with acquire
 *        semantics.
 */
#    define xrcu_deref(src)                                                    \
        XRCU_ATOMIC_NS_ atomic_load_explicit(                                  \
            (src), XRCU_ATOMIC_NS_ memory_order_acquire                        \
        )

/**
 * @brief Atomically replace the pointer at @p dst with @p val and return the
 *        previous pointer with acquire-release semantics.
 */
#    define xrcu_xchg_ptr(dst, val)                                            \
        XRCU_ATOMIC_NS_ atomic_exchange_explicit(                              \
            (dst), (val), XRCU_ATOMIC_NS_ memory_order_acq_rel                 \
        )


/**
 * @brief Atomically compare the pointer at @p dst with @p expected, and if
 *        equal, replace it with @p desired using acquire-release ordering on
 *        success and acquire ordering on failure.
 *
 * On failure, @p expected is updated with the current value loaded from @p dst.
 *
 * @param dst      Pointer to the atomic pointer object.
 * @param expected Pointer to the expected pointer value (updated on failure).
 * @param desired  New pointer value to store if comparison succeeds.
 * @return true if the exchange succeeded, false otherwise.
 */
#    define xrcu_cmpxchg_ptr(dst, expected, desired)                           \
        XRCU_ATOMIC_NS_ atomic_compare_exchange_strong_explicit(               \
            (dst), (expected), (desired),                                      \
            XRCU_ATOMIC_NS_ memory_order_acq_rel,                              \
            XRCU_ATOMIC_NS_ memory_order_acquire                               \
        )

/**
 * @brief Weak variant of xrcu_cmpxchg_ptr() permitted to fail spuriously.
 *
 * Prefer inside CAS retry loops on LL/SC architectures (such as ARM64) to
 * avoid redundant inner retry instructions.
 */
#    define xrcu_cmpxchg_weak_ptr(dst, expected, desired)                      \
        XRCU_ATOMIC_NS_ atomic_compare_exchange_weak_explicit(                 \
            (dst), (expected), (desired),                                      \
            XRCU_ATOMIC_NS_ memory_order_acq_rel,                              \
            XRCU_ATOMIC_NS_ memory_order_acquire                               \
        )


/**
 * @brief Create a new xRCU domain and start its background monitor threads.
 *
 * Multiple independent domains may coexist in the same process.
 *
 * @param num_monitors Number of monitor threads to spawn, or 0 to auto-size
 *                     based on the number of online CPUs.
 * @param alloc        Optional custom allocator, or NULL for the default
 *                     aligned heap allocator.
 * @return Domain handle on success, or NULL on allocation failure, thread
 *         creation failure, or unsupported OS membarrier facilities.
 */
XRCU_API xrcu_t* xrcu_create(uint32_t num_monitors, xrcu_alloc_t const* alloc);

/**
 * @brief Shut down an xRCU domain and reclaim all remaining retired objects.
 *
 * Stops monitor threads, force-drains all pending and unflushed retirements
 * (including any still pinned), and releases internal memory. All other threads
 * must have stopped using @p rcu before calling this function.
 *
 * @param rcu Domain handle, or NULL (no-op).
 */
XRCU_API void xrcu_destroy(xrcu_t* rcu);

/**
 * @brief Register the calling thread with @p rcu.
 *
 * Must be called before using read-side sections, retirement, or hazard pins
 * on @p rcu. Calling this on an already-registered thread is a no-op and
 * returns 0. If a registered thread exits without calling xrcu_unregister(),
 * its slot is torn down automatically via TSS destructors.
 *
 * @param rcu Domain handle.
 * @return 0 on success, -1 on error (NULL @p rcu or allocation failure).
 */
XRCU_API XRCU_CHECK int xrcu_register(xrcu_t* rcu);

/**
 * @brief Unregister the calling thread from @p rcu.
 *
 * Clears any hazard pins held by the calling thread, publishes its current
 * retirement slab, and releases its reader slot. No-op if @p rcu is NULL or
 * the thread is not registered.
 *
 * @param rcu Domain handle.
 */
XRCU_API void xrcu_unregister(xrcu_t* rcu);

/**
 * @brief Report a quiescent state for the calling thread.
 *
 * Indicates that the thread holds no unpinned RCU-protected references. Must
 * not be called inside an xrcu_read_lock()/xrcu_read_unlock() section unless
 * any retained pointers are protected with xrcu_pin(). Also flushes buffered
 * retirements when a grace period has completed since the last publish.
 *
 * @param rcu Domain handle.
 */
XRCU_API void xrcu_qs(xrcu_t* rcu);

/**
 * @brief Mark the calling thread offline so grace periods do not wait on it.
 *
 * Call before blocking I/O, mutex waits, or long sleeps. Flushes any buffered
 * retirements and may apply backpressure if the monitor backlog is high.
 *
 * @param rcu Domain handle.
 */
XRCU_API void xrcu_offline(xrcu_t* rcu);

/**
 * @brief Bring an offline thread back online.
 *
 * Must be called before resuming RCU read-side accesses after xrcu_offline().
 *
 * @param rcu Domain handle.
 */
XRCU_API void xrcu_online(xrcu_t* rcu);

/**
 * @brief Publish the calling thread's buffered retirements to its monitor.
 *
 * Wakes the monitor thread immediately rather than waiting for the current
 * retirement slab to fill. Does not block until reclamation completes.
 *
 * @param rcu Domain handle.
 */
XRCU_API void xrcu_flush(xrcu_t* rcu);

/**
 * @brief Schedule @p ptr for deferred reclamation via @p fn.
 *
 * @p fn(@p ptr) is called once a grace period has elapsed and no registered
 * thread holds @p ptr pinned via xrcu_pin(). The calling thread must be
 * registered with @p rcu.
 *
 * @param rcu Domain handle.
 * @param ptr Object pointer to reclaim (may be NULL).
 * @param fn  Non-NULL reclamation callback.
 * @return 0 on success, -1 if @p rcu or @p fn is NULL, the thread is not
 *         registered, or internal slab allocation fails.
 */
XRCU_API XRCU_CHECK int xrcu_retire(xrcu_t* rcu, void* ptr, xrcu_reclaim_fn fn);

/**
 * @brief Schedule @p ptr for batched deferred reclamation via @p fn.
 *
 * Identical to xrcu_retire(), except adjacent unpinned entries sharing @p fn
 * are passed together in a single @p fn(ptrs, count) call.
 *
 * @param rcu Domain handle.
 * @param ptr Object pointer to reclaim (may be NULL).
 * @param fn  Non-NULL bulk reclamation callback.
 * @return 0 on success, -1 on error.
 */
XRCU_API XRCU_CHECK int
xrcu_retire_bulk(xrcu_t* rcu, void* ptr, xrcu_bulk_reclaim_fn fn);

/**
 * @brief Pin @p ptr in hazard slot @p slot for the calling thread.
 *
 * Prevents reclamation of @p ptr even across quiescent states and offline
 * periods. After pinning, callers must re-validate that @p ptr is still
 * reachable from the shared structure before dereferencing it outside a read
 * section. Slots 0..3 are stored inline; higher slot indices allocate
 * extension chunks on demand. Passing @p ptr == NULL unpins @p slot.
 *
 * @param rcu  Domain handle.
 * @param slot Per-thread hazard slot index.
 * @param ptr  Pointer to protect, or NULL to clear @p slot.
 * @return 0 on success, -1 if unregistered or extension allocation fails.
 */
XRCU_API XRCU_CHECK int xrcu_pin(xrcu_t* rcu, uint32_t slot, void* ptr);

/**
 * @brief Release the hazard pin in @p slot for the calling thread.
 *
 * Safe to call on an empty or unallocated slot.
 *
 * @param rcu  Domain handle.
 * @param slot Per-thread hazard slot index.
 */
XRCU_API void xrcu_unpin(xrcu_t* rcu, uint32_t slot);

/**
 * @brief Return the cumulative number of objects reclaimed by @p rcu.
 *
 * @param rcu Domain handle, or NULL.
 * @return Total reclaimed object count across all monitors, or 0 if @p rcu is
 *         NULL.
 */
XRCU_API uint64_t xrcu_reclaimed(xrcu_t const* rcu);

#    if defined(__cplusplus)
}
#    endif /*& defined(__cplusplus) */

#endif     /*& !defined(XRCU_H) */
