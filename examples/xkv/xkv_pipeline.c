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

typedef struct acl_rule
{
    uint32_t ip_prefix;
    uint32_t ip_mask;
    uint16_t port_min;
    uint16_t port_max;
    bool deny;
} acl_rule_t;

typedef struct acl_state
{
    uint32_t count;
    acl_rule_t rules[XKV_MAX_ACL_RULES];
} acl_state_t;

typedef struct rl_state
{
    uint32_t burst;
    _Atomic uint64_t consumed;
    _Atomic uint64_t rejected;
} rl_state_t;

typedef struct enrich_state
{
    uint32_t add_flags;
    uint32_t strip_flags;
} enrich_state_t;

typedef struct metrics_state
{
    _Atomic uint64_t allowed;
    _Atomic uint64_t hook_hits;
    _Atomic uint64_t async_hits;
} metrics_state_t;

static xkv_verdict_t
stage_acl_exec(
    xkv_stage_t* self,
    xkv_engine_t* eng,
    xkv_request_t* req,
    uint32_t ffi_pin_slot
)
{
    (void) eng;
    (void) ffi_pin_slot;
    acl_state_t const* st = self->state;
    atomic_fetch_add_explicit(&self->invocations, 1u, memory_order_relaxed);
    for (uint32_t i = 0; i < st->count; i++) {
        acl_rule_t const* r = &st->rules[i];
        if ((req->src_ip & r->ip_mask) == r->ip_prefix
            && req->dst_port >= r->port_min
            && req->dst_port <= r->port_max) {
            return r->deny ? XKV_VERDICT_DENY : XKV_VERDICT_CONTINUE;
        }
    }
    return XKV_VERDICT_CONTINUE;
}

static xkv_verdict_t
stage_route_exec(
    xkv_stage_t* self,
    xkv_engine_t* eng,
    xkv_request_t* req,
    uint32_t ffi_pin_slot
)
{
    (void) ffi_pin_slot;
    atomic_fetch_add_explicit(&self->invocations, 1u, memory_order_relaxed);
    xkv_status_t st =
        xkv_route_lookup(eng, req->dst_ip, req->flow_hash, &req->route);
    if (st != XKV_OK) {
        return XKV_VERDICT_DENY;
    }
    if ((req->route.flags & XKV_NH_BLACKHOLE) != 0u
        || req->pkt_len > req->route.mtu) {
        return XKV_VERDICT_DENY;
    }
    return XKV_VERDICT_CONTINUE;
}

static xkv_verdict_t
stage_rl_exec(
    xkv_stage_t* self,
    xkv_engine_t* eng,
    xkv_request_t* req,
    uint32_t ffi_pin_slot
)
{
    (void) eng;
    (void) ffi_pin_slot;
    rl_state_t* st = self->state;
    atomic_fetch_add_explicit(&self->invocations, 1u, memory_order_relaxed);
    uint64_t c =
        atomic_fetch_add_explicit(&st->consumed, 1u, memory_order_relaxed);
    if ((c % st->burst) == (st->burst - 1u) && (req->flow_hash & 7u) == 0u) {
        atomic_fetch_add_explicit(&st->rejected, 1u, memory_order_relaxed);
        return XKV_VERDICT_RATELIMIT;
    }
    return XKV_VERDICT_CONTINUE;
}

static xkv_verdict_t
stage_enrich_exec(
    xkv_stage_t* self,
    xkv_engine_t* eng,
    xkv_request_t* req,
    uint32_t ffi_pin_slot
)
{
    enrich_state_t const* st = self->state;
    atomic_fetch_add_explicit(&self->invocations, 1u, memory_order_relaxed);
    req->header_flags = (req->header_flags & ~st->strip_flags) | st->add_flags;

    uint64_t ts =
        atomic_load_explicit(&eng->mvcc.commit_clock, memory_order_acquire);
    uint64_t val = 0;
    if (xkv_get(eng, req->tenant_id, req->key, ts, &val, NULL) == XKV_OK) {
        req->enriched_val = val;
    }

    if (req->hook_handle != XKV_HANDLE_INVALID) {
        xkv_ffi_val_t in_v = {
            .i64 = (int64_t) (req->key & 0xffu),
            .u64 = req->enriched_val ^ req->flow_hash,
            .flags = req->header_flags,
            .tag = 0u,
        };
        xkv_ffi_val_t out_v = {0};
        if (xkv_ffi_call(eng, req->hook_handle, ffi_pin_slot, &in_v, &out_v)
            == XKV_OK) {
            req->enriched_val ^= out_v.u64;
        }
    }
    return XKV_VERDICT_CONTINUE;
}

static xkv_verdict_t
stage_metrics_exec(
    xkv_stage_t* self,
    xkv_engine_t* eng,
    xkv_request_t* req,
    uint32_t ffi_pin_slot
)
{
    (void) eng;
    (void) ffi_pin_slot;
    metrics_state_t* st = self->state;
    atomic_fetch_add_explicit(&self->invocations, 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&st->allowed, 1u, memory_order_relaxed);
    if (req->hook_handle != XKV_HANDLE_INVALID) {
        atomic_fetch_add_explicit(&st->hook_hits, 1u, memory_order_relaxed);
    }
    if (req->async_auth) {
        atomic_fetch_add_explicit(&st->async_hits, 1u, memory_order_relaxed);
    }
    return XKV_VERDICT_ALLOW;
}

static void
stage_destroy_state(xkv_stage_t* self)
{
    xkv_free(self->state);
    self->state = NULL;
}

static void
reclaim_pipe_one(void* ptr)
{
    xkv_pipeline_t* p = ptr;
    if (!p) {
        return;
    }
    if (p->magic != XKV_MAGIC_PIPE) {
        abort();
    }
    for (uint32_t i = 0; i < p->stage_count; i++) {
        xkv_stage_t* s = p->stages[i];
        if (!s || s->magic != XKV_MAGIC_STAGE) {
            abort();
        }
        if (s->destroy) {
            s->destroy(s);
        }
        s->magic = 0xdead0060u;
        xkv_free(s);
        atomic_fetch_add_explicit(&g_xkv_stage_recl, 1u, memory_order_relaxed);
    }
    p->magic = 0xdead0070u;
    xkv_free(p);
    atomic_fetch_add_explicit(&g_xkv_pipe_recl, 1u, memory_order_relaxed);
}

static void
reclaim_pipe_bulk(void** ptrs, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        reclaim_pipe_one(ptrs[i]);
    }
}

static xkv_stage_t*
stage_new(
    uint32_t gen,
    char const* name,
    xkv_stage_exec_fn exec,
    xkv_stage_destroy_fn destroy,
    void* state
)
{
    xkv_stage_t* s = xkv_malloc(sizeof(*s));
    if (!s) {
        xkv_free(state);
        return NULL;
    }
    s->magic = XKV_MAGIC_STAGE;
    s->generation = gen;
    s->name = name;
    s->exec = exec;
    s->destroy = destroy;
    s->state = state;
    atomic_init(&s->invocations, 0u);
    return s;
}

xkv_pipeline_t*
xkv_pipeline_compile(uint32_t gen, uint64_t seed, _Atomic uint64_t* stage_alloc)
{
    xkv_pipeline_t* p = xkv_malloc(sizeof(*p));
    if (!p) {
        return NULL;
    }
    memset(p, 0, sizeof(*p));
    p->magic = XKV_MAGIC_PIPE;
    p->generation = gen;
    atomic_init(&p->completed, 0u);

    xkv_rng_t rng = {.s = seed ? seed : 0x123456789abcdef0ull};

    acl_state_t* acl = xkv_malloc(sizeof(*acl));
    if (!acl) {
        xkv_free(p);
        return NULL;
    }
    acl->count = 8u + (xkv_rng_u32(&rng) % 16u);
    for (uint32_t i = 0; i < acl->count; i++) {
        acl->rules[i].ip_prefix = xkv_rng_u32(&rng) & 0xffff0000u;
        acl->rules[i].ip_mask = 0xffff0000u;
        acl->rules[i].port_min = 80u;
        acl->rules[i].port_max = 8443u;
        acl->rules[i].deny = (i % 5u) == 0u;
    }
    p->stages[0] =
        stage_new(gen, "acl", stage_acl_exec, stage_destroy_state, acl);
    p->stages[1] = stage_new(gen, "route", stage_route_exec, NULL, NULL);

    rl_state_t* rl = xkv_malloc(sizeof(*rl));
    if (!rl) {
        reclaim_pipe_one(p);
        return NULL;
    }
    rl->burst = 32u + (gen % 64u);
    atomic_init(&rl->consumed, 0u);
    atomic_init(&rl->rejected, 0u);
    p->stages[2] =
        stage_new(gen, "ratelimit", stage_rl_exec, stage_destroy_state, rl);

    enrich_state_t* en = xkv_malloc(sizeof(*en));
    if (!en) {
        reclaim_pipe_one(p);
        return NULL;
    }
    en->add_flags = 0x10u | (gen & 0x0fu);
    en->strip_flags = 0x04u;
    p->stages[3] =
        stage_new(gen, "enrich", stage_enrich_exec, stage_destroy_state, en);

    metrics_state_t* mt = xkv_malloc(sizeof(*mt));
    if (!mt) {
        reclaim_pipe_one(p);
        return NULL;
    }
    atomic_init(&mt->allowed, 0u);
    atomic_init(&mt->hook_hits, 0u);
    atomic_init(&mt->async_hits, 0u);
    p->stages[4] =
        stage_new(gen, "metrics", stage_metrics_exec, stage_destroy_state, mt);

    p->stage_count = 5u;
    for (uint32_t i = 0; i < p->stage_count; i++) {
        if (!p->stages[i]) {
            reclaim_pipe_one(p);
            return NULL;
        }
    }
    atomic_fetch_add_explicit(
        stage_alloc, p->stage_count, memory_order_relaxed
    );
    return p;
}

void
xkv_pipeline_retire(xrcu_t* rcu, xkv_pipeline_t* p, bool bulk)
{
    if (!p) {
        return;
    }
    int rc = bulk ? xrcu_retire_bulk(rcu, p, reclaim_pipe_bulk)
                  : xrcu_retire(rcu, p, reclaim_pipe_one);
    (void) rc;
}

xkv_status_t
xkv_pipeline_reload(xkv_engine_t* eng, uint64_t seed, bool bulk)
{
    if (!eng) {
        return XKV_ERR_INVAL;
    }
    uint32_t gen =
        atomic_fetch_add_explicit(&eng->pipe_gen, 1u, memory_order_relaxed)
        + 1u;
    xkv_pipeline_t* next = xkv_pipeline_compile(gen, seed, &eng->stage_alloc);
    if (!next) {
        return XKV_ERR_OOM;
    }
    atomic_fetch_add_explicit(&eng->pipe_alloc, 1u, memory_order_relaxed);
    xkv_pipeline_t* old =
        atomic_exchange_explicit(&eng->active_pipe, next, memory_order_acq_rel);
    if (old) {
        xkv_pipeline_retire(eng->rcu, old, bulk);
    }
    return XKV_OK;
}

xkv_verdict_t
xkv_pipeline_execute(
    xkv_engine_t* eng,
    xkv_request_t* req,
    uint32_t pin_slot,
    uint32_t ffi_pin_slot,
    uint64_t* err_counter
)
{
    if (!eng || !req) {
        return XKV_VERDICT_DENY;
    }

    xrcu_read_lock(eng->rcu);
    xkv_pipeline_t* pipe = xrcu_deref(&eng->active_pipe);
    if (!pipe || pipe->magic != XKV_MAGIC_PIPE) {
        if (err_counter) {
            (*err_counter)++;
        }
        xrcu_read_unlock(eng->rcu);
        return XKV_VERDICT_DENY;
    }

    req->observed_gen = pipe->generation;
    xkv_verdict_t v = XKV_VERDICT_CONTINUE;

    for (uint32_t s = 0; s < 3u && s < pipe->stage_count; s++) {
        xkv_stage_t* st = pipe->stages[s];
        if (st->magic != XKV_MAGIC_STAGE
            || st->generation != req->observed_gen) {
            if (err_counter) {
                (*err_counter)++;
            }
            v = XKV_VERDICT_DENY;
            break;
        }
        v = st->exec(st, eng, req, ffi_pin_slot);
        if (v != XKV_VERDICT_CONTINUE) {
            break;
        }
    }

    if (v == XKV_VERDICT_CONTINUE && req->async_auth) {
        if (xrcu_pin(eng->rcu, pin_slot, pipe) == 0) {
            xkv_pipeline_t* check = xrcu_deref(&eng->active_pipe);
            xrcu_read_unlock(eng->rcu);
            if (check == pipe) {
                xrcu_qs(eng->rcu);
                if (pipe->magic != XKV_MAGIC_PIPE
                    || pipe->generation != req->observed_gen) {
                    if (err_counter) {
                        (*err_counter)++;
                    }
                    v = XKV_VERDICT_DENY;
                } else {
                    for (uint32_t s = 3u; s < pipe->stage_count; s++) {
                        xkv_stage_t* st = pipe->stages[s];
                        if (st->magic != XKV_MAGIC_STAGE
                            || st->generation != req->observed_gen) {
                            if (err_counter) {
                                (*err_counter)++;
                            }
                            v = XKV_VERDICT_DENY;
                            break;
                        }
                        v = st->exec(st, eng, req, ffi_pin_slot);
                        if (v != XKV_VERDICT_CONTINUE) {
                            break;
                        }
                    }
                }
                atomic_fetch_add_explicit(
                    &pipe->completed, 1u, memory_order_relaxed
                );
            } else {
                v = XKV_VERDICT_ALLOW;
            }
            xrcu_unpin(eng->rcu, pin_slot);
            return v;
        }
        xrcu_read_unlock(eng->rcu);
        return XKV_VERDICT_ALLOW;
    }

    if (v == XKV_VERDICT_CONTINUE) {
        for (uint32_t s = 3u; s < pipe->stage_count; s++) {
            xkv_stage_t* st = pipe->stages[s];
            if (st->magic != XKV_MAGIC_STAGE
                || st->generation != req->observed_gen) {
                if (err_counter) {
                    (*err_counter)++;
                }
                v = XKV_VERDICT_DENY;
                break;
            }
            v = st->exec(st, eng, req, ffi_pin_slot);
            if (v != XKV_VERDICT_CONTINUE) {
                break;
            }
        }
    }
    atomic_fetch_add_explicit(&pipe->completed, 1u, memory_order_relaxed);
    xrcu_read_unlock(eng->rcu);
    return v;
}
