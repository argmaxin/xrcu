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


#    if defined(__cplusplus)
#        include <atomic>
#        define XRCU_ATOMIC_NS_ ::std::
extern "C" {
#    else
#        include <stdatomic.h>
#        define XRCU_ATOMIC_NS_
#    endif /*& defined(__cplusplus) */

typedef struct xrcu xrcu_t;
typedef void (*xrcu_reclaim_fn)(void* ptr);
typedef void (*xrcu_bulk_reclaim_fn)(void** ptrs, size_t count);

typedef struct xrcu_alloc
{
    void* (*alloc)(size_t align, size_t size, void* ctx);
    void (*free)(void* ptr, size_t size, void* ctx);
    void* ctx;
} xrcu_alloc_t;

XRCU_API xrcu_t* xrcu_create(uint32_t num_monitors, xrcu_alloc_t const* alloc);
XRCU_API void xrcu_destroy(xrcu_t* rcu);
XRCU_API XRCU_CHECK int xrcu_register(xrcu_t* rcu);
XRCU_API void xrcu_unregister(xrcu_t* rcu);
XRCU_API void xrcu_qs(xrcu_t* rcu);
XRCU_API void xrcu_offline(xrcu_t* rcu);
XRCU_API void xrcu_online(xrcu_t* rcu);
XRCU_API void xrcu_flush(xrcu_t* rcu);
XRCU_API XRCU_CHECK int xrcu_retire(xrcu_t* rcu, void* ptr, xrcu_reclaim_fn fn);
XRCU_API XRCU_CHECK int
xrcu_retire_bulk(xrcu_t* rcu, void* ptr, xrcu_bulk_reclaim_fn fn);
XRCU_API XRCU_CHECK int xrcu_pin(xrcu_t* rcu, uint32_t slot, void* ptr);
XRCU_API void xrcu_unpin(xrcu_t* rcu, uint32_t slot);
XRCU_API uint64_t xrcu_reclaimed(xrcu_t const* rcu);

#    define xrcu_read_lock(rcu)                                                \
        ((void) (rcu), XRCU_ATOMIC_NS_ atomic_signal_fence(                    \
                           XRCU_ATOMIC_NS_ memory_order_acq_rel                \
                       ))
#    define xrcu_read_unlock(rcu)                                              \
        ((void) (rcu), XRCU_ATOMIC_NS_ atomic_signal_fence(                    \
                           XRCU_ATOMIC_NS_ memory_order_acq_rel                \
                       ))
#    define xrcu_assign_ptr(dst, val)                                          \
        XRCU_ATOMIC_NS_ atomic_store_explicit(                                 \
            (dst), (val), XRCU_ATOMIC_NS_ memory_order_release                 \
        )
#    define xrcu_deref(src)                                                    \
        XRCU_ATOMIC_NS_ atomic_load_explicit(                                  \
            (src), XRCU_ATOMIC_NS_ memory_order_acquire                        \
        )

#    if defined(__cplusplus)
}
#    endif          /*& defined(__cplusplus) */
#endif /* XRCU_H */ /*& !defined(XRCU_H) */
