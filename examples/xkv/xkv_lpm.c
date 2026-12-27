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

static void
reclaim_nh_one(void* ptr)
{
    xkv_nh_group_t* nh = ptr;
    if (!nh) {
        return;
    }
    if (nh->magic != XKV_MAGIC_NH) {
        abort();
    }
    nh->magic = 0xdead0010u;
    xkv_free(nh);
    atomic_fetch_add_explicit(&g_xkv_nh_recl, 1u, memory_order_relaxed);
}

static void
reclaim_nh_bulk(void** ptrs, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        reclaim_nh_one(ptrs[i]);
    }
}

static void
reclaim_l2_one(void* ptr)
{
    xkv_l2_table_t* t = ptr;
    if (!t) {
        return;
    }
    if (t->magic != XKV_MAGIC_L2) {
        abort();
    }
    t->magic = 0xdead0020u;
    xkv_free(t);
    atomic_fetch_add_explicit(&g_xkv_lpm_tbl_recl, 1u, memory_order_relaxed);
}

static void
reclaim_l3_one(void* ptr)
{
    xkv_l3_table_t* t = ptr;
    if (!t) {
        return;
    }
    if (t->magic != XKV_MAGIC_L3) {
        abort();
    }
    t->magic = 0xdead0030u;
    xkv_free(t);
    atomic_fetch_add_explicit(&g_xkv_lpm_tbl_recl, 1u, memory_order_relaxed);
}

static xkv_nh_group_t*
nh_alloc_from_spec(xkv_lpm_t* lpm, xkv_route_spec_t const* spec, uint32_t ver)
{
    xkv_nh_group_t* nh = xkv_malloc(sizeof(*nh));
    if (!nh) {
        return NULL;
    }
    memset(nh, 0, sizeof(*nh));
    nh->magic = XKV_MAGIC_NH;
    nh->group_id = spec->group_id;
    nh->version = ver;
    nh->prefix_len = spec->prefix_len;
    nh->flags = spec->flags;
    nh->vrf_id = spec->vrf_id;

    uint32_t pc = spec->path_count;
    if (pc == 0u) {
        pc = 1u;
    }
    if (pc > XKV_MAX_ECMP) {
        pc = XKV_MAX_ECMP;
    }
    nh->path_count = pc;

    uint32_t wsum = 0;
    for (uint32_t i = 0; i < pc; i++) {
        nh->paths[i] = spec->paths[i];
        if (nh->paths[i].weight == 0u) {
            nh->paths[i].weight = 1u;
        }
        wsum += nh->paths[i].weight;
    }
    nh->total_weight = wsum;
    atomic_init(&nh->hit_packets, 0u);
    atomic_init(&nh->hit_bytes, 0u);
    atomic_fetch_add_explicit(&lpm->nh_alloc, 1u, memory_order_relaxed);
    return nh;
}

static xkv_l2_table_t*
l2_alloc(xkv_lpm_t* lpm, uint32_t gen)
{
    xkv_l2_table_t* t = xkv_malloc(sizeof(*t));
    if (!t) {
        return NULL;
    }
    t->magic = XKV_MAGIC_L2;
    t->generation = gen;
    for (size_t i = 0; i < XKV_L2_SIZE; i++) {
        atomic_init(&t->slots[i].nh, NULL);
        atomic_init(&t->slots[i].child, NULL);
        atomic_init(&t->slots[i].depth, 0u);
    }
    atomic_fetch_add_explicit(&lpm->tbl_alloc, 1u, memory_order_relaxed);
    return t;
}

static xkv_l3_table_t*
l3_alloc(xkv_lpm_t* lpm, uint32_t gen)
{
    xkv_l3_table_t* t = xkv_malloc(sizeof(*t));
    if (!t) {
        return NULL;
    }
    t->magic = XKV_MAGIC_L3;
    t->generation = gen;
    for (size_t i = 0; i < XKV_L3_SIZE; i++) {
        atomic_init(&t->slots[i].nh, NULL);
        atomic_init(&t->slots[i].child, NULL);
        atomic_init(&t->slots[i].depth, 0u);
    }
    atomic_fetch_add_explicit(&lpm->tbl_alloc, 1u, memory_order_relaxed);
    return t;
}

int
xkv_lpm_init(xkv_lpm_t* lpm, xrcu_t* rcu)
{
    memset(lpm, 0, sizeof(*lpm));
    lpm->rcu = rcu;
    if (mtx_init(&lpm->control_lock, mtx_plain) != thrd_success) {
        return -1;
    }
    lpm->l1 = xkv_malloc(sizeof(xkv_lpm_entry_t) * XKV_L1_SIZE);
    if (!lpm->l1) {
        mtx_destroy(&lpm->control_lock);
        return -1;
    }
    for (size_t i = 0; i < XKV_L1_SIZE; i++) {
        atomic_init(&lpm->l1[i].nh, NULL);
        atomic_init(&lpm->l1[i].child, NULL);
        atomic_init(&lpm->l1[i].depth, 0u);
    }
    atomic_init(&lpm->generation, 1u);
    atomic_init(&lpm->nh_alloc, 0u);
    atomic_init(&lpm->tbl_alloc, 0u);

    xkv_route_spec_t def_spec = {
        .prefix = 0u,
        .prefix_len = 0u,
        .flags = XKV_NH_ACTIVE,
        .vrf_id = 0u,
        .group_id = 0u,
        .path_count = 2u,
        .paths = {
                  {.gateway_ip = xkv_ipv4(10, 0, 0, 1),
                .egress_iface = 0,
                .mtu = 1500,
                .weight = 10},
                  {.gateway_ip = xkv_ipv4(10, 0, 0, 2),
                .egress_iface = 1,
                .mtu = 1500,
                .weight = 10},
                  },
    };
    xkv_nh_group_t* def = nh_alloc_from_spec(lpm, &def_spec, 1u);
    if (!def) {
        xkv_free(lpm->l1);
        mtx_destroy(&lpm->control_lock);
        return -1;
    }
    atomic_init(&lpm->default_route, def);
    return 0;
}

void
xkv_lpm_destroy(xkv_lpm_t* lpm)
{
    xkv_nh_group_t* def = atomic_exchange_explicit(
        &lpm->default_route, NULL, memory_order_acq_rel
    );
    if (def) {
        int rc = xrcu_retire(lpm->rcu, def, reclaim_nh_one);
        (void) rc;
    }

    for (size_t i = 0; i < XKV_L1_SIZE; i++) {
        xkv_l2_table_t* l2 = atomic_exchange_explicit(
            &lpm->l1[i].child, NULL, memory_order_acq_rel
        );
        if (!l2) {
            continue;
        }
        for (size_t j = 0; j < XKV_L2_SIZE; j++) {
            xkv_l3_table_t* l3 = atomic_exchange_explicit(
                &l2->slots[j].child, NULL, memory_order_acq_rel
            );
            if (l3) {
                xkv_nh_group_t* seen[XKV_L3_SIZE];
                size_t n = 0;
                for (size_t k = 0; k < XKV_L3_SIZE; k++) {
                    xkv_nh_group_t* nh = atomic_load_explicit(
                        &l3->slots[k].nh, memory_order_relaxed
                    );
                    if (!nh) {
                        continue;
                    }
                    bool dup = false;
                    for (size_t s = 0; s < n; s++) {
                        if (seen[s] == nh) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) {
                        seen[n++] = nh;
                        int rc =
                            xrcu_retire_bulk(lpm->rcu, nh, reclaim_nh_bulk);
                        (void) rc;
                    }
                }
                int rc = xrcu_retire(lpm->rcu, l3, reclaim_l3_one);
                (void) rc;
            }
            xkv_nh_group_t* nh2 =
                atomic_load_explicit(&l2->slots[j].nh, memory_order_relaxed);
            if (nh2) {
                int rc = xrcu_retire_bulk(lpm->rcu, nh2, reclaim_nh_bulk);
                (void) rc;
            }
        }
        int rc = xrcu_retire(lpm->rcu, l2, reclaim_l2_one);
        (void) rc;
    }

    xkv_free(lpm->l1);
    mtx_destroy(&lpm->control_lock);
}

static void
retire_nh(xrcu_t* rcu, xkv_nh_group_t* nh, bool bulk)
{
    int rc = bulk ? xrcu_retire_bulk(rcu, nh, reclaim_nh_bulk)
                  : xrcu_retire(rcu, nh, reclaim_nh_one);
    (void) rc;
}

xkv_status_t
xkv_route_upsert(xkv_engine_t* eng, xkv_route_spec_t const* spec, bool bulk)
{
    if (!eng || !spec || spec->prefix_len > 32u) {
        return XKV_ERR_INVAL;
    }
    xkv_lpm_t* lpm = &eng->lpm;
    mtx_lock(&lpm->control_lock);
    uint32_t gen =
        atomic_fetch_add_explicit(&lpm->generation, 1u, memory_order_relaxed)
        + 1u;
    xkv_nh_group_t* nh = nh_alloc_from_spec(lpm, spec, gen);
    if (!nh) {
        mtx_unlock(&lpm->control_lock);
        return XKV_ERR_OOM;
    }

    uint8_t plen = spec->prefix_len;
    if (plen == 0u) {
        xkv_nh_group_t* old = atomic_exchange_explicit(
            &lpm->default_route, nh, memory_order_acq_rel
        );
        mtx_unlock(&lpm->control_lock);
        if (old) {
            retire_nh(lpm->rcu, old, bulk);
        }
        return XKV_OK;
    }

    uint32_t l1_idx = spec->prefix >> 16;
    if (plen <= 16u) {
        uint32_t span = 1u << (16u - plen);
        uint32_t base = l1_idx & ~(span - 1u);
        xkv_nh_group_t* retired_once = NULL;
        for (uint32_t i = 0; i < span; i++) {
            xkv_lpm_entry_t* e = &lpm->l1[base + i];
            uint8_t cur_d =
                atomic_load_explicit(&e->depth, memory_order_relaxed);
            if (plen >= cur_d) {
                xkv_nh_group_t* old =
                    atomic_exchange_explicit(&e->nh, nh, memory_order_acq_rel);
                atomic_store_explicit(&e->depth, plen, memory_order_release);
                if (old && old != retired_once && old != nh) {
                    retired_once = old;
                    retire_nh(lpm->rcu, old, bulk);
                }
            }
        }
        mtx_unlock(&lpm->control_lock);
        return XKV_OK;
    }

    xkv_l2_table_t* l2 =
        atomic_load_explicit(&lpm->l1[l1_idx].child, memory_order_acquire);
    if (!l2) {
        l2 = l2_alloc(lpm, gen);
        if (!l2) {
            mtx_unlock(&lpm->control_lock);
            retire_nh(lpm->rcu, nh, bulk);
            return XKV_ERR_OOM;
        }
        xrcu_assign_ptr(&lpm->l1[l1_idx].child, l2);
    }

    uint32_t l2_idx = (spec->prefix >> 8) & 0xffu;
    if (plen <= 24u) {
        uint32_t span = 1u << (24u - plen);
        uint32_t base = l2_idx & ~(span - 1u);
        xkv_nh_group_t* retired_once = NULL;
        for (uint32_t i = 0; i < span; i++) {
            xkv_lpm_entry_t* e = &l2->slots[base + i];
            uint8_t cur_d =
                atomic_load_explicit(&e->depth, memory_order_relaxed);
            if (plen >= cur_d) {
                xkv_nh_group_t* old =
                    atomic_exchange_explicit(&e->nh, nh, memory_order_acq_rel);
                atomic_store_explicit(&e->depth, plen, memory_order_release);
                if (old && old != retired_once && old != nh) {
                    retired_once = old;
                    retire_nh(lpm->rcu, old, bulk);
                }
            }
        }
        mtx_unlock(&lpm->control_lock);
        return XKV_OK;
    }

    xkv_l3_table_t* l3 =
        atomic_load_explicit(&l2->slots[l2_idx].child, memory_order_acquire);
    if (!l3) {
        l3 = l3_alloc(lpm, gen);
        if (!l3) {
            mtx_unlock(&lpm->control_lock);
            retire_nh(lpm->rcu, nh, bulk);
            return XKV_ERR_OOM;
        }
        xrcu_assign_ptr(&l2->slots[l2_idx].child, l3);
    }

    uint32_t l3_idx = spec->prefix & 0xffu;
    uint32_t span = 1u << (32u - plen);
    uint32_t base = l3_idx & ~(span - 1u);
    xkv_nh_group_t* retired_once = NULL;
    for (uint32_t i = 0; i < span; i++) {
        xkv_lpm_entry_t* e = &l3->slots[base + i];
        uint8_t cur_d = atomic_load_explicit(&e->depth, memory_order_relaxed);
        if (plen >= cur_d) {
            xkv_nh_group_t* old =
                atomic_exchange_explicit(&e->nh, nh, memory_order_acq_rel);
            atomic_store_explicit(&e->depth, plen, memory_order_release);
            if (old && old != retired_once && old != nh) {
                retired_once = old;
                retire_nh(lpm->rcu, old, bulk);
            }
        }
    }
    mtx_unlock(&lpm->control_lock);
    return XKV_OK;
}

xkv_status_t
xkv_route_withdraw_l3(xkv_engine_t* eng, uint32_t prefix24)
{
    if (!eng) {
        return XKV_ERR_INVAL;
    }
    xkv_lpm_t* lpm = &eng->lpm;
    mtx_lock(&lpm->control_lock);
    uint32_t l1_idx = prefix24 >> 16;
    uint32_t l2_idx = (prefix24 >> 8) & 0xffu;
    xkv_l2_table_t* l2 =
        atomic_load_explicit(&lpm->l1[l1_idx].child, memory_order_acquire);
    if (!l2) {
        mtx_unlock(&lpm->control_lock);
        return XKV_ERR_NOTFOUND;
    }
    xkv_l3_table_t* l3 = atomic_exchange_explicit(
        &l2->slots[l2_idx].child, NULL, memory_order_acq_rel
    );
    mtx_unlock(&lpm->control_lock);
    if (!l3) {
        return XKV_ERR_NOTFOUND;
    }

    xkv_nh_group_t* seen[XKV_L3_SIZE];
    size_t n = 0;
    for (size_t i = 0; i < XKV_L3_SIZE; i++) {
        xkv_nh_group_t* nh =
            atomic_load_explicit(&l3->slots[i].nh, memory_order_relaxed);
        if (!nh) {
            continue;
        }
        bool dup = false;
        for (size_t j = 0; j < n; j++) {
            if (seen[j] == nh) {
                dup = true;
                break;
            }
        }
        if (!dup) {
            seen[n++] = nh;
            retire_nh(lpm->rcu, nh, true);
        }
    }
    int rc = xrcu_retire(lpm->rcu, l3, reclaim_l3_one);
    (void) rc;
    return XKV_OK;
}

xkv_nh_group_t*
xkv_lpm_lookup_raw(xkv_lpm_t const* lpm, uint32_t dst_ip)
{
    xkv_nh_group_t* best = xrcu_deref(&lpm->default_route);
    xkv_lpm_entry_t const* e1 = &lpm->l1[dst_ip >> 16];
    xkv_nh_group_t* nh1 = xrcu_deref(&e1->nh);
    if (nh1) {
        best = nh1;
    }
    xkv_l2_table_t* l2 = xrcu_deref(&e1->child);
    if (!l2) {
        return best;
    }
    xkv_lpm_entry_t const* e2 = &l2->slots[(dst_ip >> 8) & 0xffu];
    xkv_nh_group_t* nh2 = xrcu_deref(&e2->nh);
    if (nh2) {
        best = nh2;
    }
    xkv_l3_table_t* l3 = xrcu_deref(&e2->child);
    if (!l3) {
        return best;
    }
    xkv_nh_group_t* nh3 = xrcu_deref(&l3->slots[dst_ip & 0xffu].nh);
    if (nh3) {
        best = nh3;
    }
    return best;
}

xkv_status_t
xkv_route_lookup(
    xkv_engine_t* eng,
    uint32_t dst_ip,
    uint32_t flow_hash,
    xkv_route_result_t* out
)
{
    if (!eng || !out) {
        return XKV_ERR_INVAL;
    }
    xrcu_read_lock(eng->rcu);
    xkv_nh_group_t* nh = xkv_lpm_lookup_raw(&eng->lpm, dst_ip);
    if (!nh || nh->magic != XKV_MAGIC_NH) {
        xrcu_read_unlock(eng->rcu);
        return XKV_ERR_STALE;
    }
    uint32_t target = flow_hash % nh->total_weight;
    uint32_t acc = 0;
    xkv_ecmp_path_t const* chosen = &nh->paths[0];
    for (uint32_t i = 0; i < nh->path_count; i++) {
        acc += nh->paths[i].weight;
        if (target < acc) {
            chosen = &nh->paths[i];
            break;
        }
    }
    out->group_id = nh->group_id;
    out->gateway_ip = chosen->gateway_ip;
    out->egress_iface = chosen->egress_iface;
    out->mtu = chosen->mtu;
    out->prefix_len = nh->prefix_len;
    out->flags = nh->flags;
    atomic_fetch_add_explicit(&nh->hit_packets, 1u, memory_order_relaxed);
    xrcu_read_unlock(eng->rcu);
    return XKV_OK;
}
