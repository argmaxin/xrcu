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

enum
{
    SIM_TENANTS = 4,
    SIM_KEYS = 512,
    SIM_FFI_POOL = 96,
    SIM_DATA_WORKERS = 4,
    SIM_KV_WRITERS = 2,
    SIM_DATA_OPS = 60000,
    SIM_KV_OPS = 2500,
    SIM_CTRL_ROUNDS = 160,
    SIM_PIN_PIPE = 0,
    SIM_PIN_FFI = 1,
    SIM_PIN_CURSOR = 2
};

typedef struct host_rt
{
    mtx_t gil;
    _Atomic uint64_t upcalls;
    _Atomic uint64_t gc_cycles;
    _Atomic uint64_t finalized;
} host_rt_t;

typedef struct host_buf
{
    host_rt_t* rt;
    uint64_t seed;
    uint32_t len;
    uint8_t bytes[32];
} host_buf_t;

typedef struct host_closure
{
    host_rt_t* rt;
    int64_t mult;
    int64_t bias;
} host_closure_t;

static xkv_status_t
host_buf_invoke(void* st_ptr, xkv_ffi_val_t const* arg, xkv_ffi_val_t* out)
{
    host_buf_t* st = st_ptr;
    uint64_t acc = st->seed ^ arg->u64;
    for (uint32_t i = 0; i < st->len && i < sizeof(st->bytes); i++) {
        acc = (acc * 1315423911ull) ^ st->bytes[i];
    }
    out->u64 = acc;
    out->i64 = (int64_t) st->len;
    out->tag = XKV_FFI_BUFFER;
    out->flags = 1u;
    return XKV_OK;
}

static void
host_buf_finalize(void* st_ptr, uint64_t obj_id)
{
    host_buf_t* st = st_ptr;
    (void) obj_id;
    atomic_fetch_add_explicit(&st->rt->finalized, 1u, memory_order_relaxed);
    xkv_free(st);
}

static xkv_status_t
host_closure_invoke(void* st_ptr, xkv_ffi_val_t const* arg, xkv_ffi_val_t* out)
{
    host_closure_t* st = st_ptr;
    mtx_lock(&st->rt->gil);
    atomic_fetch_add_explicit(&st->rt->upcalls, 1u, memory_order_relaxed);
    out->i64 = arg->i64 * st->mult + st->bias;
    out->u64 = (uint64_t) out->i64;
    out->tag = XKV_FFI_CLOSURE;
    out->flags = 2u;
    mtx_unlock(&st->rt->gil);
    return XKV_OK;
}

static void
host_closure_finalize(void* st_ptr, uint64_t obj_id)
{
    host_closure_t* st = st_ptr;
    (void) obj_id;
    atomic_fetch_add_explicit(&st->rt->finalized, 1u, memory_order_relaxed);
    xkv_free(st);
}

static xkv_ffi_vtable_t const g_buf_vt = {
    .abi_version = XKV_ABI_VERSION,
    .type_tag = XKV_FFI_BUFFER,
    .type_name = "HostBuf",
    .invoke = host_buf_invoke,
    .finalize = host_buf_finalize,
    .may_block = false,
};

static xkv_ffi_vtable_t const g_closure_vt = {
    .abi_version = XKV_ABI_VERSION,
    .type_tag = XKV_FFI_CLOSURE,
    .type_name = "HostClosure",
    .invoke = host_closure_invoke,
    .finalize = host_closure_finalize,
    .may_block = true,
};

typedef struct sim_ctx
{
    xkv_engine_t* eng;
    host_rt_t host;
    _Atomic xkv_handle_t handles[SIM_FFI_POOL];
    _Atomic bool stop_gc;
    _Atomic uint64_t req_allow;
    _Atomic uint64_t req_deny;
    _Atomic uint64_t req_rl;
    _Atomic uint64_t rep_reads_ok;
    _Atomic uint64_t cursors_ok;
    _Atomic uint64_t kv_writes;
    _Atomic uint64_t invariant_errs;
} sim_ctx_t;

typedef struct sim_warg
{
    sim_ctx_t* sim;
    uint32_t id;
} sim_warg_t;

static xkv_handle_t
make_host_handle(sim_ctx_t* sim, xkv_rng_t* rng, bool closure)
{
    if (closure) {
        host_closure_t* st = xkv_malloc(sizeof(*st));
        if (!st) {
            return XKV_HANDLE_INVALID;
        }
        st->rt = &sim->host;
        st->mult = (int64_t) ((xkv_rng_next(rng) % 7u) + 1u);
        st->bias = (int64_t) (xkv_rng_next(rng) % 100u);
        xkv_handle_t h = xkv_ffi_register(sim->eng, &g_closure_vt, st);
        if (h == XKV_HANDLE_INVALID) {
            xkv_free(st);
        }
        return h;
    }
    host_buf_t* st = xkv_malloc(sizeof(*st));
    if (!st) {
        return XKV_HANDLE_INVALID;
    }
    st->rt = &sim->host;
    st->seed = xkv_rng_next(rng);
    st->len = 16u + (xkv_rng_u32(rng) % 16u);
    for (uint32_t i = 0; i < sizeof(st->bytes); i++) {
        st->bytes[i] = (uint8_t) (xkv_rng_next(rng) & 0xffu);
    }
    xkv_handle_t h = xkv_ffi_register(sim->eng, &g_buf_vt, st);
    if (h == XKV_HANDLE_INVALID) {
        xkv_free(st);
    }
    return h;
}

static int
sim_data_worker(void* arg)
{
    sim_warg_t* wa = arg;
    sim_ctx_t* sim = wa->sim;
    if (xkv_thread_attach(sim->eng) != XKV_OK) {
        return 1;
    }

    xkv_rng_t rng = {.s = 0x9e3779b97f4a7c15ull ^ (wa->id + 1u)};
    uint64_t allow = 0;
    uint64_t deny = 0;
    uint64_t rl = 0;
    uint64_t rep_ok = 0;
    uint64_t cur_ok = 0;
    uint64_t errs = 0;

    for (uint64_t i = 0; i < SIM_DATA_OPS; i++) {
        uint32_t r = xkv_rng_u32(&rng);
        xkv_tenant_id_t tid = r % SIM_TENANTS;
        uint32_t key = (r >> 8) % SIM_KEYS;
        uint32_t hidx = (r >> 16) % SIM_FFI_POOL;
        xkv_handle_t hh =
            atomic_load_explicit(&sim->handles[hidx], memory_order_acquire);

        xkv_request_t req = {
            .tenant_id = tid,
            .src_ip = r,
            .dst_ip = xkv_ipv4(
                10u, (uint8_t) (r & 0x0fu), (uint8_t) ((r >> 8) & 0x1fu),
                (uint8_t) (r >> 24)
            ),
            .dst_port = (uint16_t) (80u + (r % 8500u)),
            .method = (uint16_t) (r & 3u),
            .flow_hash = r,
            .pkt_len = 64u + (r % 1400u),
            .header_flags = 0x05u,
            .key = key,
            .enriched_val = 0u,
            .hook_handle = hh,
            .observed_gen = 0u,
            .async_auth = (i & 127u) == 0u,
        };

        xkv_verdict_t v = xkv_pipeline_execute(
            sim->eng, &req, SIM_PIN_PIPE, SIM_PIN_FFI, &errs
        );
        if (v == XKV_VERDICT_ALLOW) {
            allow++;
        } else if (v == XKV_VERDICT_DENY) {
            deny++;
        } else if (v == XKV_VERDICT_RATELIMIT) {
            rl++;
        }

        if ((i & 31u) == 0u) {
            xkv_tx_id_t snap = xkv_snapshot_begin(sim->eng, wa->id);
            uint64_t v1 = 0, v2 = 0;
            xkv_tx_id_t t1 = 0, t2 = 0;
            xkv_status_t s1 = xkv_get(sim->eng, tid, key, snap, &v1, &t1);
            xkv_status_t s2 = xkv_get(sim->eng, tid, key, snap, &v2, &t2);
            if (s1 != s2 || (s1 == XKV_OK && (v1 != v2 || t1 != t2))) {
                errs++;
            } else {
                rep_ok++;
            }
            xkv_snapshot_end(sim->eng, wa->id);
        }

        if ((i & 255u) == 0u) {
            xkv_cursor_t* c =
                xkv_cursor_open(sim->eng, tid, key, SIM_PIN_CURSOR);
            if (c) {
                xkv_thread_qs(sim->eng);
                uint64_t cv = 0;
                xkv_tx_id_t ct = 0;
                if (xkv_cursor_next(c, &cv, &ct) == XKV_OK) {
                    cur_ok++;
                }
                xkv_cursor_close(c);
            }
        }

        if ((i & 63u) == 0u) {
            xkv_thread_qs(sim->eng);
        }
    }

    atomic_fetch_add_explicit(&sim->req_allow, allow, memory_order_relaxed);
    atomic_fetch_add_explicit(&sim->req_deny, deny, memory_order_relaxed);
    atomic_fetch_add_explicit(&sim->req_rl, rl, memory_order_relaxed);
    atomic_fetch_add_explicit(&sim->rep_reads_ok, rep_ok, memory_order_relaxed);
    atomic_fetch_add_explicit(&sim->cursors_ok, cur_ok, memory_order_relaxed);
    atomic_fetch_add_explicit(&sim->invariant_errs, errs, memory_order_relaxed);

    xkv_thread_qs(sim->eng);
    xkv_thread_detach(sim->eng);
    return 0;
}

static int
sim_kv_writer(void* arg)
{
    sim_warg_t* wa = arg;
    sim_ctx_t* sim = wa->sim;
    if (xkv_thread_attach(sim->eng) != XKV_OK) {
        return 1;
    }

    xkv_rng_t rng = {.s = 0x55aa33cc11ee7799ull ^ (wa->id + 50u)};
    uint64_t writes = 0;

    for (uint64_t i = 0; i < SIM_KV_OPS; i++) {
        xkv_tenant_id_t tid = xkv_rng_u32(&rng) % SIM_TENANTS;
        uint32_t key = xkv_rng_u32(&rng) % SIM_KEYS;
        uint64_t val = xkv_rng_next(&rng);
        xkv_status_t st = (i % 19u == 0u) ? xkv_del(sim->eng, tid, key)
                                          : xkv_put(sim->eng, tid, key, val);
        if (st == XKV_OK) {
            writes++;
        }
        if ((i & 31u) == 0u) {
            xkv_thread_qs(sim->eng);
        }
    }

    atomic_fetch_add_explicit(&sim->kv_writes, writes, memory_order_relaxed);
    xkv_thread_flush(sim->eng);
    xkv_thread_detach(sim->eng);
    return 0;
}

static int
sim_control_plane(void* arg)
{
    sim_ctx_t* sim = arg;
    if (xkv_thread_attach(sim->eng) != XKV_OK) {
        return 1;
    }

    xkv_rng_t rng = {.s = 0xdeadbeef12345678ull};
    uint32_t gseq = 100u;

    for (uint32_t r = 1u; r <= SIM_CTRL_ROUNDS; r++) {
        uint8_t b = (uint8_t) (xkv_rng_u32(&rng) & 0x0fu);
        uint8_t c = (uint8_t) (xkv_rng_u32(&rng) & 0x1fu);
        uint8_t d = (uint8_t) (xkv_rng_u32(&rng) & 0xf0u);

        xkv_route_spec_t sp24 = {
            .prefix = xkv_ipv4(10u, b, c, 0u),
            .prefix_len = 24u,
            .flags = XKV_NH_ACTIVE,
            .vrf_id = 0u,
            .group_id = gseq++,
            .path_count = 2u,
            .paths = {
                      {.gateway_ip = xkv_ipv4(192, 168, b, 1),
                    .egress_iface = 1,
                    .mtu = 1500,
                    .weight = 10},
                      {.gateway_ip = xkv_ipv4(192, 168, b, 2),
                    .egress_iface = 2,
                    .mtu = 1480,
                    .weight = 20},
                      },
        };
        (void) xkv_route_upsert(sim->eng, &sp24, (r & 1u) != 0u);

        xkv_route_spec_t sp28 = {
            .prefix = xkv_ipv4(10u, b, c, d),
            .prefix_len = 28u,
            .flags = (r % 17u == 0u) ? XKV_NH_BLACKHOLE : XKV_NH_ACTIVE,
            .vrf_id = 0u,
            .group_id = gseq++,
            .path_count = 1u,
            .paths = {
                      {.gateway_ip = xkv_ipv4(192, 168, b, 100),
                    .egress_iface = 3,
                    .mtu = 1500,
                    .weight = 10},
                      },
        };
        (void) xkv_route_upsert(sim->eng, &sp28, true);

        if ((r % 15u) == 0u) {
            (void) xkv_route_withdraw_l3(sim->eng, xkv_ipv4(10u, b, c, 0u));
        }

        uint32_t slot = xkv_rng_u32(&rng) % SIM_FFI_POOL;
        xkv_handle_t nh = make_host_handle(sim, &rng, (r % 4u) == 0u);
        if (nh != XKV_HANDLE_INVALID) {
            xkv_handle_t oh = atomic_exchange_explicit(
                &sim->handles[slot], nh, memory_order_acq_rel
            );
            if (oh != XKV_HANDLE_INVALID) {
                (void) xkv_ffi_revoke(sim->eng, oh, (r & 1u) != 0u);
            }
        }

        if ((r % 2u) == 0u) {
            (void) xkv_pipeline_reload(
                sim->eng, xkv_rng_next(&rng), (r % 4u) == 0u
            );
        }

        xkv_thread_qs(sim->eng);
    }

    xkv_thread_flush(sim->eng);
    xkv_thread_detach(sim->eng);
    return 0;
}

static int
sim_host_gc(void* arg)
{
    sim_ctx_t* sim = arg;
    struct timespec pause = {.tv_sec = 0, .tv_nsec = 1000000l};
    while (!atomic_load_explicit(&sim->stop_gc, memory_order_acquire)) {
        mtx_lock(&sim->host.gil);
        atomic_fetch_add_explicit(
            &sim->host.gc_cycles, 1u, memory_order_relaxed
        );
        mtx_unlock(&sim->host.gil);
        thrd_sleep(&pause, NULL);
    }
    return 0;
}

int
main(void)
{
    xkv_config_t cfg;
    xkv_config_default(&cfg);

    xkv_engine_t* eng = xkv_engine_create(&cfg);
    if (!eng) {
        fprintf(stderr, "xkv: engine create failed\n");
        return 1;
    }

    for (uint32_t t = 0; t < SIM_TENANTS; t++) {
        char name[16];
        snprintf(name, sizeof(name), "tenant_%u", t);
        if (xkv_tenant_create(eng, t, name) != XKV_OK) {
            xkv_engine_destroy(eng);
            return 1;
        }
    }

    sim_ctx_t sim;
    memset(&sim, 0, sizeof(sim));
    sim.eng = eng;
    mtx_init(&sim.host.gil, mtx_plain);
    atomic_init(&sim.host.upcalls, 0u);
    atomic_init(&sim.host.gc_cycles, 0u);
    atomic_init(&sim.host.finalized, 0u);
    atomic_init(&sim.stop_gc, false);
    atomic_init(&sim.req_allow, 0u);
    atomic_init(&sim.req_deny, 0u);
    atomic_init(&sim.req_rl, 0u);
    atomic_init(&sim.rep_reads_ok, 0u);
    atomic_init(&sim.cursors_ok, 0u);
    atomic_init(&sim.kv_writes, 0u);
    atomic_init(&sim.invariant_errs, 0u);

    xkv_rng_t seed_rng = {.s = 0x1122334455667788ull};
    for (uint32_t i = 0; i < SIM_FFI_POOL; i++) {
        xkv_handle_t h = make_host_handle(&sim, &seed_rng, (i % 4u) == 0u);
        atomic_init(&sim.handles[i], h);
    }
    for (uint32_t t = 0; t < SIM_TENANTS; t++) {
        for (uint32_t k = 0; k < 64u; k++) {
            (void) xkv_put(eng, t, k, ((uint64_t) t << 32) | k);
        }
    }

    thrd_t workers[SIM_DATA_WORKERS];
    sim_warg_t wargs[SIM_DATA_WORKERS];
    thrd_t writers[SIM_KV_WRITERS];
    sim_warg_t kvargs[SIM_KV_WRITERS];
    thrd_t ctrl_thr;
    thrd_t gc_thr;

    thrd_create(&gc_thr, sim_host_gc, &sim);
    thrd_create(&ctrl_thr, sim_control_plane, &sim);
    for (uint32_t i = 0; i < SIM_KV_WRITERS; i++) {
        kvargs[i].sim = &sim;
        kvargs[i].id = i;
        thrd_create(&writers[i], sim_kv_writer, &kvargs[i]);
    }
    for (uint32_t i = 0; i < SIM_DATA_WORKERS; i++) {
        wargs[i].sim = &sim;
        wargs[i].id = i;
        thrd_create(&workers[i], sim_data_worker, &wargs[i]);
    }

    for (uint32_t i = 0; i < SIM_DATA_WORKERS; i++) {
        thrd_join(workers[i], NULL);
    }
    for (uint32_t i = 0; i < SIM_KV_WRITERS; i++) {
        thrd_join(writers[i], NULL);
    }
    thrd_join(ctrl_thr, NULL);

    atomic_store_explicit(&sim.stop_gc, true, memory_order_release);
    thrd_join(gc_thr, NULL);

    xkv_stats_t pre = {0};
    xkv_stats_snapshot(eng, &pre);
    xkv_engine_destroy(eng);
    mtx_destroy(&sim.host.gil);

    uint64_t ver_recl =
        atomic_load_explicit(&g_xkv_ver_recl, memory_order_relaxed);
    uint64_t key_recl =
        atomic_load_explicit(&g_xkv_key_recl, memory_order_relaxed);
    uint64_t idx_recl =
        atomic_load_explicit(&g_xkv_idx_recl, memory_order_relaxed);
    uint64_t nh_recl =
        atomic_load_explicit(&g_xkv_nh_recl, memory_order_relaxed);
    uint64_t lpm_recl =
        atomic_load_explicit(&g_xkv_lpm_tbl_recl, memory_order_relaxed);
    uint64_t ffi_recl =
        atomic_load_explicit(&g_xkv_ffi_obj_recl, memory_order_relaxed);
    uint64_t fti_recl =
        atomic_load_explicit(&g_xkv_ffi_tbl_recl, memory_order_relaxed);
    uint64_t pipe_recl =
        atomic_load_explicit(&g_xkv_pipe_recl, memory_order_relaxed);
    uint64_t stg_recl =
        atomic_load_explicit(&g_xkv_stage_recl, memory_order_relaxed);
    uint64_t host_fin =
        atomic_load_explicit(&sim.host.finalized, memory_order_relaxed);
    uint64_t errs =
        atomic_load_explicit(&sim.invariant_errs, memory_order_relaxed);

    if (ver_recl != pre.mvcc_ver_alloc
        || key_recl != pre.mvcc_key_alloc
        || idx_recl != pre.mvcc_idx_alloc
        || nh_recl != pre.lpm_nh_alloc
        || lpm_recl != pre.lpm_tbl_alloc
        || ffi_recl != pre.ffi_obj_alloc
        || fti_recl != pre.ffi_tbl_alloc
        || host_fin != pre.ffi_obj_alloc
        || pipe_recl != pre.pipe_alloc
        || stg_recl != pre.stage_alloc) {
        errs++;
    }

    printf(
        "xkv: allow=%" PRIu64 " deny=%" PRIu64 " rl=%" PRIu64 " rep_ok=%" PRIu64
        " cursors=%" PRIu64 " kv_w=%" PRIu64 " upcalls=%" PRIu64 " gc=%" PRIu64
        " ckpts=%" PRIu64 " tele=%" PRIu64 " peak_b=%" PRIu64 " ver=%" PRIu64
        "/%" PRIu64 " nh=%" PRIu64 "/%" PRIu64 " ffi=%" PRIu64 "/%" PRIu64
        " pipe=%" PRIu64 "/%" PRIu64 " errs=%" PRIu64 "\n",
        atomic_load_explicit(&sim.req_allow, memory_order_relaxed),
        atomic_load_explicit(&sim.req_deny, memory_order_relaxed),
        atomic_load_explicit(&sim.req_rl, memory_order_relaxed),
        atomic_load_explicit(&sim.rep_reads_ok, memory_order_relaxed),
        atomic_load_explicit(&sim.cursors_ok, memory_order_relaxed),
        atomic_load_explicit(&sim.kv_writes, memory_order_relaxed),
        atomic_load_explicit(&sim.host.upcalls, memory_order_relaxed),
        atomic_load_explicit(&sim.host.gc_cycles, memory_order_relaxed),
        pre.checkpoints, pre.telemetry_flushes, pre.alloc_peak_bytes, ver_recl,
        pre.mvcc_ver_alloc, nh_recl, pre.lpm_nh_alloc, ffi_recl,
        pre.ffi_obj_alloc, pipe_recl, pre.pipe_alloc, errs
    );

    return errs == 0u ? 0 : 1;
}
