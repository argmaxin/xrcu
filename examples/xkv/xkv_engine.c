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

void
xkv_config_default(xkv_config_t* cfg)
{
    if (!cfg) {
        return;
    }
    cfg->num_monitors = 2u;
    cfg->init_buckets = 128u;
    cfg->max_buckets = 2048u;
    cfg->init_ffi_cap = 64u;
    cfg->max_ffi_cap = 4096u;
    cfg->checkpoint_ms = 2u;
    cfg->telemetry_ms = 2u;
    cfg->enable_background_threads = true;
}

static int
bg_checkpoint_loop(void* arg)
{
    xkv_engine_t* eng = arg;
    if (xrcu_register(eng->rcu) != 0) {
        return 1;
    }
    struct timespec ts = {
        .tv_sec = 0,
        .tv_nsec = (long) eng->cfg.checkpoint_ms * 1000000l,
    };
    uint32_t snap_slot = XKV_MAX_SNAPSHOTS - 1u;

    while (!atomic_load_explicit(&eng->stop_bg, memory_order_acquire)) {
        (void) xkv_snapshot_begin(eng, snap_slot);
        xrcu_offline(eng->rcu);
        thrd_sleep(&ts, NULL);
        xrcu_online(eng->rcu);
        xkv_snapshot_end(eng, snap_slot);
        atomic_fetch_add_explicit(&eng->checkpoints, 1u, memory_order_relaxed);
        xrcu_qs(eng->rcu);
    }

    xrcu_unregister(eng->rcu);
    return 0;
}

static int
bg_telemetry_loop(void* arg)
{
    xkv_engine_t* eng = arg;
    if (xrcu_register(eng->rcu) != 0) {
        return 1;
    }
    struct timespec ts = {
        .tv_sec = 0,
        .tv_nsec = (long) eng->cfg.telemetry_ms * 1000000l,
    };

    while (!atomic_load_explicit(&eng->stop_bg, memory_order_acquire)) {
        xrcu_read_lock(eng->rcu);
        xkv_nh_group_t* def = xrcu_deref(&eng->lpm.default_route);
        if (def && def->magic == XKV_MAGIC_NH) {
            (void) atomic_load_explicit(
                &def->hit_packets, memory_order_relaxed
            );
        }
        xkv_pipeline_t* pipe = xrcu_deref(&eng->active_pipe);
        if (pipe && pipe->magic == XKV_MAGIC_PIPE) {
            (void) atomic_load_explicit(&pipe->completed, memory_order_relaxed);
        }
        xrcu_read_unlock(eng->rcu);

        xrcu_offline(eng->rcu);
        thrd_sleep(&ts, NULL);
        xrcu_online(eng->rcu);

        atomic_fetch_add_explicit(
            &eng->telemetry_flushes, 1u, memory_order_relaxed
        );
        xrcu_qs(eng->rcu);
    }

    xrcu_unregister(eng->rcu);
    return 0;
}

xkv_engine_t*
xkv_engine_create(xkv_config_t const* cfg)
{
    xkv_engine_t* eng = xkv_malloc(sizeof(*eng));
    if (!eng) {
        return NULL;
    }
    memset(eng, 0, sizeof(*eng));
    if (cfg) {
        eng->cfg = *cfg;
    } else {
        xkv_config_default(&eng->cfg);
    }

    xkv_reclaim_counters_reset();
    xkv_alloc_ctx_init(&eng->alloc_ctx);
    xrcu_alloc_t al = xkv_alloc_make(&eng->alloc_ctx);
    eng->rcu = xrcu_create(eng->cfg.num_monitors, &al);
    if (!eng->rcu || xrcu_register(eng->rcu) != 0) {
        if (eng->rcu) {
            xrcu_destroy(eng->rcu);
        }
        xkv_free(eng);
        return NULL;
    }

    if (mtx_init(&eng->tenant_lock, mtx_plain) != thrd_success) {
        xrcu_unregister(eng->rcu);
        xrcu_destroy(eng->rcu);
        xkv_free(eng);
        return NULL;
    }

    for (uint32_t i = 0; i < XKV_MAX_TENANTS; i++) {
        atomic_init(&eng->tenants[i].active, false);
    }

    if (xkv_mvcc_init(
            &eng->mvcc, eng->rcu, eng->cfg.init_buckets, eng->cfg.max_buckets
        )
        != 0) {
        mtx_destroy(&eng->tenant_lock);
        xrcu_unregister(eng->rcu);
        xrcu_destroy(eng->rcu);
        xkv_free(eng);
        return NULL;
    }

    if (xkv_lpm_init(&eng->lpm, eng->rcu) != 0) {
        xkv_mvcc_destroy(&eng->mvcc);
        mtx_destroy(&eng->tenant_lock);
        xrcu_unregister(eng->rcu);
        xrcu_destroy(eng->rcu);
        xkv_free(eng);
        return NULL;
    }

    if (xkv_ffi_init(
            &eng->ffi, eng->rcu, eng->cfg.init_ffi_cap, eng->cfg.max_ffi_cap
        )
        != 0) {
        xkv_lpm_destroy(&eng->lpm);
        xkv_mvcc_destroy(&eng->mvcc);
        mtx_destroy(&eng->tenant_lock);
        xrcu_unregister(eng->rcu);
        xrcu_destroy(eng->rcu);
        xkv_free(eng);
        return NULL;
    }

    atomic_init(&eng->pipe_gen, 1u);
    atomic_init(&eng->pipe_alloc, 0u);
    atomic_init(&eng->stage_alloc, 0u);
    atomic_init(&eng->stop_bg, false);
    atomic_init(&eng->checkpoints, 0u);
    atomic_init(&eng->telemetry_flushes, 0u);

    xkv_pipeline_t* init_p =
        xkv_pipeline_compile(1u, 0x2718281828459045ull, &eng->stage_alloc);
    if (!init_p) {
        xkv_ffi_destroy(&eng->ffi);
        xkv_lpm_destroy(&eng->lpm);
        xkv_mvcc_destroy(&eng->mvcc);
        mtx_destroy(&eng->tenant_lock);
        xrcu_unregister(eng->rcu);
        xrcu_destroy(eng->rcu);
        xkv_free(eng);
        return NULL;
    }
    atomic_fetch_add_explicit(&eng->pipe_alloc, 1u, memory_order_relaxed);
    atomic_init(&eng->active_pipe, init_p);

    if (eng->cfg.enable_background_threads) {
        if (thrd_create(&eng->ckpt_thread, bg_checkpoint_loop, eng)
                == thrd_success
            && thrd_create(&eng->tele_thread, bg_telemetry_loop, eng)
                   == thrd_success) {
            eng->bg_started = true;
        }
    }

    return eng;
}

void
xkv_engine_destroy(xkv_engine_t* eng)
{
    if (!eng) {
        return;
    }
    if (eng->bg_started) {
        atomic_store_explicit(&eng->stop_bg, true, memory_order_release);
        thrd_join(eng->ckpt_thread, NULL);
        thrd_join(eng->tele_thread, NULL);
        eng->bg_started = false;
    }

    xkv_pipeline_t* p =
        atomic_exchange_explicit(&eng->active_pipe, NULL, memory_order_acq_rel);
    if (p) {
        xkv_pipeline_retire(eng->rcu, p, false);
    }

    xkv_ffi_destroy(&eng->ffi);
    xkv_lpm_destroy(&eng->lpm);
    xkv_mvcc_destroy(&eng->mvcc);

    xrcu_flush(eng->rcu);
    xrcu_unregister(eng->rcu);
    xrcu_destroy(eng->rcu);

    mtx_destroy(&eng->tenant_lock);
    xkv_free(eng);
}

xkv_status_t
xkv_thread_attach(xkv_engine_t* eng)
{
    if (!eng) {
        return XKV_ERR_INVAL;
    }
    return xrcu_register(eng->rcu) == 0 ? XKV_OK : XKV_ERR_OOM;
}

void
xkv_thread_detach(xkv_engine_t* eng)
{
    if (eng) {
        xrcu_unregister(eng->rcu);
    }
}

void
xkv_thread_qs(xkv_engine_t* eng)
{
    if (eng) {
        xrcu_qs(eng->rcu);
    }
}

void
xkv_thread_offline(xkv_engine_t* eng)
{
    if (eng) {
        xrcu_offline(eng->rcu);
    }
}

void
xkv_thread_online(xkv_engine_t* eng)
{
    if (eng) {
        xrcu_online(eng->rcu);
    }
}

void
xkv_thread_flush(xkv_engine_t* eng)
{
    if (eng) {
        xrcu_flush(eng->rcu);
    }
}

xkv_status_t
xkv_tenant_create(xkv_engine_t* eng, xkv_tenant_id_t id, char const* name)
{
    if (!eng || id >= XKV_MAX_TENANTS || !name) {
        return XKV_ERR_INVAL;
    }
    mtx_lock(&eng->tenant_lock);
    if (atomic_load_explicit(&eng->tenants[id].active, memory_order_relaxed)) {
        mtx_unlock(&eng->tenant_lock);
        return XKV_ERR_BUSY;
    }
    size_t n = strlen(name);
    if (n >= sizeof(eng->tenants[id].name)) {
        n = sizeof(eng->tenants[id].name) - 1u;
    }
    memcpy(eng->tenants[id].name, name, n);
    eng->tenants[id].name[n] = '\0';
    atomic_store_explicit(&eng->tenants[id].active, true, memory_order_release);
    mtx_unlock(&eng->tenant_lock);
    return XKV_OK;
}

xkv_status_t
xkv_tenant_drop(xkv_engine_t* eng, xkv_tenant_id_t id)
{
    if (!eng || id >= XKV_MAX_TENANTS) {
        return XKV_ERR_INVAL;
    }
    mtx_lock(&eng->tenant_lock);
    atomic_store_explicit(
        &eng->tenants[id].active, false, memory_order_release
    );
    mtx_unlock(&eng->tenant_lock);
    return XKV_OK;
}

void
xkv_stats_snapshot(xkv_engine_t const* eng, xkv_stats_t* out)
{
    if (!eng || !out) {
        return;
    }
    out->alloc_calls =
        atomic_load_explicit(&eng->alloc_ctx.alloc_calls, memory_order_relaxed);
    out->free_calls =
        atomic_load_explicit(&eng->alloc_ctx.free_calls, memory_order_relaxed);
    out->alloc_live_bytes =
        atomic_load_explicit(&eng->alloc_ctx.live_bytes, memory_order_relaxed);
    out->alloc_peak_bytes =
        atomic_load_explicit(&eng->alloc_ctx.peak_bytes, memory_order_relaxed);
    out->mvcc_ver_alloc =
        atomic_load_explicit(&eng->mvcc.ver_alloc, memory_order_relaxed);
    out->mvcc_ver_recl =
        atomic_load_explicit(&g_xkv_ver_recl, memory_order_relaxed);
    out->mvcc_key_alloc =
        atomic_load_explicit(&eng->mvcc.key_alloc, memory_order_relaxed);
    out->mvcc_key_recl =
        atomic_load_explicit(&g_xkv_key_recl, memory_order_relaxed);
    out->mvcc_idx_alloc =
        atomic_load_explicit(&eng->mvcc.idx_alloc, memory_order_relaxed);
    out->mvcc_idx_recl =
        atomic_load_explicit(&g_xkv_idx_recl, memory_order_relaxed);
    out->mvcc_rehashes =
        atomic_load_explicit(&eng->mvcc.rehashes, memory_order_relaxed);
    out->lpm_nh_alloc =
        atomic_load_explicit(&eng->lpm.nh_alloc, memory_order_relaxed);
    out->lpm_nh_recl =
        atomic_load_explicit(&g_xkv_nh_recl, memory_order_relaxed);
    out->lpm_tbl_alloc =
        atomic_load_explicit(&eng->lpm.tbl_alloc, memory_order_relaxed);
    out->lpm_tbl_recl =
        atomic_load_explicit(&g_xkv_lpm_tbl_recl, memory_order_relaxed);
    out->ffi_obj_alloc =
        atomic_load_explicit(&eng->ffi.obj_alloc, memory_order_relaxed);
    out->ffi_obj_recl =
        atomic_load_explicit(&g_xkv_ffi_obj_recl, memory_order_relaxed);
    out->ffi_tbl_alloc =
        atomic_load_explicit(&eng->ffi.tbl_alloc, memory_order_relaxed);
    out->ffi_tbl_recl =
        atomic_load_explicit(&g_xkv_ffi_tbl_recl, memory_order_relaxed);
    out->ffi_resizes =
        atomic_load_explicit(&eng->ffi.resizes, memory_order_relaxed);
    out->pipe_alloc =
        atomic_load_explicit(&eng->pipe_alloc, memory_order_relaxed);
    out->pipe_recl =
        atomic_load_explicit(&g_xkv_pipe_recl, memory_order_relaxed);
    out->stage_alloc =
        atomic_load_explicit(&eng->stage_alloc, memory_order_relaxed);
    out->stage_recl =
        atomic_load_explicit(&g_xkv_stage_recl, memory_order_relaxed);
    out->checkpoints =
        atomic_load_explicit(&eng->checkpoints, memory_order_relaxed);
    out->telemetry_flushes =
        atomic_load_explicit(&eng->telemetry_flushes, memory_order_relaxed);
    out->xrcu_reclaimed_total = xrcu_reclaimed(eng->rcu);
}
