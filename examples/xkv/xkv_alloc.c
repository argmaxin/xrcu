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

// SPDX-License-Identifier: LGPL-2.1-or-later
#include "xkv_internal.h"

_Atomic uint64_t g_xkv_ver_recl;
_Atomic uint64_t g_xkv_key_recl;
_Atomic uint64_t g_xkv_idx_recl;
_Atomic uint64_t g_xkv_nh_recl;
_Atomic uint64_t g_xkv_lpm_tbl_recl;
_Atomic uint64_t g_xkv_ffi_obj_recl;
_Atomic uint64_t g_xkv_ffi_tbl_recl;
_Atomic uint64_t g_xkv_pipe_recl;
_Atomic uint64_t g_xkv_stage_recl;

void
xkv_reclaim_counters_reset(void)
{
    atomic_store_explicit(&g_xkv_ver_recl, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_xkv_key_recl, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_xkv_idx_recl, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_xkv_nh_recl, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_xkv_lpm_tbl_recl, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_xkv_ffi_obj_recl, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_xkv_ffi_tbl_recl, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_xkv_pipe_recl, 0u, memory_order_relaxed);
    atomic_store_explicit(&g_xkv_stage_recl, 0u, memory_order_relaxed);
}

void
xkv_alloc_ctx_init(xkv_alloc_ctx_t* ctx)
{
    atomic_init(&ctx->alloc_calls, 0u);
    atomic_init(&ctx->free_calls, 0u);
    atomic_init(&ctx->live_bytes, 0u);
    atomic_init(&ctx->peak_bytes, 0u);
}

static void*
xkv_rcu_alloc_fn(size_t align, size_t size, void* opaque)
{
    xkv_alloc_ctx_t* ctx = opaque;
    size_t a = align < sizeof(void*) ? sizeof(void*) : align;
    size_t sz = (size + a - 1u) & ~(a - 1u);
    void* p = xkv_aligned_alloc(a, sz);
    if (!p) {
        return NULL;
    }
    atomic_fetch_add_explicit(&ctx->alloc_calls, 1u, memory_order_relaxed);
    uint64_t cur =
        atomic_fetch_add_explicit(&ctx->live_bytes, sz, memory_order_relaxed)
        + sz;
    uint64_t pk = atomic_load_explicit(&ctx->peak_bytes, memory_order_relaxed);
    while (cur > pk) {
        if (atomic_compare_exchange_weak_explicit(
                &ctx->peak_bytes, &pk, cur, memory_order_relaxed,
                memory_order_relaxed
            )) {
            break;
        }
    }
    return p;
}

static void
xkv_rcu_free_fn(void* ptr, size_t size, void* opaque)
{
    if (!ptr) {
        return;
    }
    xkv_alloc_ctx_t* ctx = opaque;
    atomic_fetch_add_explicit(&ctx->free_calls, 1u, memory_order_relaxed);
    atomic_fetch_sub_explicit(&ctx->live_bytes, size, memory_order_relaxed);
    xkv_free(ptr);
}

xrcu_alloc_t
xkv_alloc_make(xkv_alloc_ctx_t* ctx)
{
    xrcu_alloc_t a = {
        .alloc = xkv_rcu_alloc_fn,
        .free = xkv_rcu_free_fn,
        .ctx = ctx,
    };
    return a;
}
