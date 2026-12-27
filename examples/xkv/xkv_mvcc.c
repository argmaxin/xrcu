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

#include "xkv_internal.h"

static inline uint32_t
mvcc_composite_hash(xkv_tenant_id_t tid, uint32_t key)
{
    return xkv_hash_u32(key ^ (tid * 0x9e3779b9u));
}

static inline uint64_t
mvcc_checksum(
    xkv_tenant_id_t tid,
    uint32_t key,
    uint64_t ts,
    uint64_t val,
    uint32_t flags
)
{
    return xkv_hash_u64(((uint64_t) tid << 32) | key) ^ xkv_hash_u64(ts)
         ^ xkv_hash_u64(val) ^ (uint64_t) flags;
}

static void
reclaim_ver_one(void* ptr)
{
    xkv_version_t* v = ptr;
    if (!v) {
        return;
    }
    if (v->magic != XKV_MAGIC_VER) {
        abort();
    }
    v->magic = 0xdead0001u;
    xkv_free(v);
    atomic_fetch_add_explicit(&g_xkv_ver_recl, 1u, memory_order_relaxed);
}

static void
reclaim_ver_bulk(void** ptrs, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        reclaim_ver_one(ptrs[i]);
    }
}

static void
reclaim_key_one(void* ptr)
{
    xkv_key_node_t* kn = ptr;
    if (!kn) {
        return;
    }
    if (kn->magic != XKV_MAGIC_KEY) {
        abort();
    }
    kn->magic = 0xdead0002u;
    xkv_free(kn);
    atomic_fetch_add_explicit(&g_xkv_key_recl, 1u, memory_order_relaxed);
}

static void
reclaim_idx_one(void* ptr)
{
    xkv_index_t* idx = ptr;
    if (!idx) {
        return;
    }
    if (idx->magic != XKV_MAGIC_IDX) {
        abort();
    }
    idx->magic = 0xdead0003u;
    xkv_free(idx);
    atomic_fetch_add_explicit(&g_xkv_idx_recl, 1u, memory_order_relaxed);
}

static xkv_index_t*
mvcc_index_alloc(xkv_mvcc_t* mv, uint32_t buckets, uint32_t gen)
{
    size_t sz = sizeof(xkv_index_t) + sizeof(xkv_bucket_t) * buckets;
    xkv_index_t* idx = xkv_malloc(sz);
    if (!idx) {
        return NULL;
    }
    idx->magic = XKV_MAGIC_IDX;
    idx->num_buckets = buckets;
    idx->mask = buckets - 1u;
    idx->rehash_gen = gen;
    for (uint32_t i = 0; i < buckets; i++) {
        atomic_init(&idx->buckets[i].head, NULL);
    }
    atomic_fetch_add_explicit(&mv->idx_alloc, 1u, memory_order_relaxed);
    return idx;
}

int
xkv_mvcc_init(xkv_mvcc_t* mv, xrcu_t* rcu, uint32_t init_b, uint32_t max_b)
{
    memset(mv, 0, sizeof(*mv));
    mv->rcu = rcu;
    mv->max_buckets = max_b;
    if (mtx_init(&mv->write_lock, mtx_plain) != thrd_success) {
        return -1;
    }
    atomic_init(&mv->commit_clock, 1u);
    atomic_init(&mv->key_count, 0u);
    atomic_init(&mv->ver_alloc, 0u);
    atomic_init(&mv->key_alloc, 0u);
    atomic_init(&mv->idx_alloc, 0u);
    atomic_init(&mv->rehashes, 0u);
    for (uint32_t i = 0; i < XKV_MAX_SNAPSHOTS; i++) {
        atomic_init(&mv->active_snapshots[i], UINT64_MAX);
    }
    xkv_index_t* idx = mvcc_index_alloc(mv, init_b, 1u);
    if (!idx) {
        mtx_destroy(&mv->write_lock);
        return -1;
    }
    atomic_init(&mv->index, idx);
    return 0;
}

void
xkv_mvcc_destroy(xkv_mvcc_t* mv)
{
    xkv_index_t* idx =
        atomic_exchange_explicit(&mv->index, NULL, memory_order_acq_rel);
    if (idx) {
        for (uint32_t b = 0; b < idx->num_buckets; b++) {
            xkv_key_node_t* kn = atomic_exchange_explicit(
                &idx->buckets[b].head, NULL, memory_order_acq_rel
            );
            while (kn) {
                xkv_key_node_t* nxt_k =
                    atomic_load_explicit(&kn->next, memory_order_relaxed);
                xkv_version_t* v = atomic_exchange_explicit(
                    &kn->head_ver, NULL, memory_order_acq_rel
                );
                while (v) {
                    xkv_version_t* older =
                        atomic_load_explicit(&v->older, memory_order_relaxed);
                    int rc = xrcu_retire_bulk(mv->rcu, v, reclaim_ver_bulk);
                    (void) rc;
                    v = older;
                }
                int rc = xrcu_retire(mv->rcu, kn, reclaim_key_one);
                (void) rc;
                kn = nxt_k;
            }
        }
        int rc = xrcu_retire(mv->rcu, idx, reclaim_idx_one);
        (void) rc;
    }
    mtx_destroy(&mv->write_lock);
}

xkv_tx_id_t
xkv_snapshot_begin(xkv_engine_t* eng, uint32_t reader_slot)
{
    if (!eng || reader_slot >= XKV_MAX_SNAPSHOTS) {
        return 0;
    }
    xkv_mvcc_t* mv = &eng->mvcc;
    mtx_lock(&mv->write_lock);

    uint64_t ts = atomic_load_explicit(&mv->commit_clock, memory_order_relaxed);
    atomic_store_explicit(
        &mv->active_snapshots[reader_slot], ts, memory_order_release
    );

    mtx_unlock(&mv->write_lock);
    return ts;
}

void
xkv_snapshot_end(xkv_engine_t* eng, uint32_t reader_slot)
{
    if (!eng || reader_slot >= XKV_MAX_SNAPSHOTS) {
        return;
    }
    atomic_store_explicit(
        &eng->mvcc.active_snapshots[reader_slot], UINT64_MAX,
        memory_order_release
    );
}

uint64_t
xkv_mvcc_min_snapshot(xkv_mvcc_t const* mv)
{
    uint64_t min_ts =
        atomic_load_explicit(&mv->commit_clock, memory_order_acquire);
    for (uint32_t i = 0; i < XKV_MAX_SNAPSHOTS; i++) {
        uint64_t s = atomic_load_explicit(
            &mv->active_snapshots[i], memory_order_acquire
        );
        if (s < min_ts) {
            min_ts = s;
        }
    }
    return min_ts;
}

static void
mvcc_rehash_locked(xkv_mvcc_t* mv)
{
    xkv_index_t* old = atomic_load_explicit(&mv->index, memory_order_relaxed);
    if (old->num_buckets >= mv->max_buckets) {
        return;
    }
    uint32_t new_cap = old->num_buckets * 2u;
    xkv_index_t* next = mvcc_index_alloc(mv, new_cap, old->rehash_gen + 1u);
    if (!next) {
        return;
    }

    for (uint32_t b = 0; b < old->num_buckets; b++) {
        xkv_key_node_t* kn =
            atomic_load_explicit(&old->buckets[b].head, memory_order_relaxed);
        while (kn) {
            xkv_key_node_t* copy = xkv_malloc(sizeof(*copy));
            if (!copy) {
                for (uint32_t nb = 0; nb < next->num_buckets; nb++) {
                    xkv_key_node_t* c = atomic_load_explicit(
                        &next->buckets[nb].head, memory_order_relaxed
                    );
                    while (c) {
                        xkv_key_node_t* nxt = atomic_load_explicit(
                            &c->next, memory_order_relaxed
                        );
                        xkv_free(c);
                        c = nxt;
                    }
                }
                xkv_free(next);
                return;
            }
            copy->magic = XKV_MAGIC_KEY;
            copy->key = kn->key;
            copy->tenant_id = kn->tenant_id;
            copy->pad = 0;
            atomic_init(
                &copy->head_ver,
                atomic_load_explicit(&kn->head_ver, memory_order_relaxed)
            );
            uint32_t dst_b =
                mvcc_composite_hash(kn->tenant_id, kn->key) & next->mask;
            atomic_init(
                &copy->next,
                atomic_load_explicit(
                    &next->buckets[dst_b].head, memory_order_relaxed
                )
            );
            atomic_store_explicit(
                &next->buckets[dst_b].head, copy, memory_order_relaxed
            );
            atomic_fetch_add_explicit(&mv->key_alloc, 1u, memory_order_relaxed);
            kn = atomic_load_explicit(&kn->next, memory_order_relaxed);
        }
    }

    xrcu_assign_ptr(&mv->index, next);
    atomic_fetch_add_explicit(&mv->rehashes, 1u, memory_order_relaxed);

    for (uint32_t b = 0; b < old->num_buckets; b++) {
        xkv_key_node_t* kn =
            atomic_load_explicit(&old->buckets[b].head, memory_order_relaxed);
        while (kn) {
            xkv_key_node_t* nxt =
                atomic_load_explicit(&kn->next, memory_order_relaxed);
            int rc = xrcu_retire(mv->rcu, kn, reclaim_key_one);
            (void) rc;
            kn = nxt;
        }
    }
    int rc = xrcu_retire(mv->rcu, old, reclaim_idx_one);
    (void) rc;
}

static xkv_status_t
mvcc_write(
    xkv_engine_t* eng,
    xkv_tenant_id_t tid,
    uint32_t key,
    uint64_t val,
    bool del
)
{
    if (!eng || tid >= XKV_MAX_TENANTS) {
        return XKV_ERR_INVAL;
    }
    xkv_mvcc_t* mv = &eng->mvcc;
    xkv_version_t* nv = xkv_malloc(sizeof(*nv));
    if (!nv) {
        return XKV_ERR_OOM;
    }

    mtx_lock(&mv->write_lock);

    uint64_t ts =
        atomic_load_explicit(&mv->commit_clock, memory_order_relaxed) + 1u;
    uint32_t flags = del ? XKV_VER_TOMBSTONE : 0u;
    nv->magic = XKV_MAGIC_VER;
    nv->flags = flags;
    nv->commit_ts = ts;
    nv->value = val;
    nv->checksum = mvcc_checksum(tid, key, ts, val, flags);
    atomic_init(&nv->older, NULL);
    atomic_fetch_add_explicit(&mv->ver_alloc, 1u, memory_order_relaxed);

    xkv_index_t* idx = atomic_load_explicit(&mv->index, memory_order_relaxed);
    uint32_t b = mvcc_composite_hash(tid, key) & idx->mask;
    xkv_key_node_t* kn =
        atomic_load_explicit(&idx->buckets[b].head, memory_order_relaxed);

    while (kn && (kn->key != key || kn->tenant_id != tid)) {
        kn = atomic_load_explicit(&kn->next, memory_order_relaxed);
    }

    if (!kn) {
        kn = xkv_malloc(sizeof(*kn));
        if (!kn) {
            mtx_unlock(&mv->write_lock);
            xkv_free(nv);
            return XKV_ERR_OOM;
        }
        kn->magic = XKV_MAGIC_KEY;
        kn->key = key;
        kn->tenant_id = tid;
        kn->pad = 0;
        atomic_init(&kn->head_ver, nv);
        atomic_init(
            &kn->next,
            atomic_load_explicit(&idx->buckets[b].head, memory_order_relaxed)
        );
        xrcu_assign_ptr(&idx->buckets[b].head, kn);
        atomic_store_explicit(&mv->commit_clock, ts, memory_order_release);
        atomic_fetch_add_explicit(&mv->key_alloc, 1u, memory_order_relaxed);
        uint64_t kc =
            atomic_fetch_add_explicit(&mv->key_count, 1u, memory_order_relaxed)
            + 1u;
        if (kc > (uint64_t) idx->num_buckets * 2u) {
            mvcc_rehash_locked(mv);
        }
        mtx_unlock(&mv->write_lock);
        return XKV_OK;
    }

    xkv_version_t* prev_head =
        atomic_load_explicit(&kn->head_ver, memory_order_relaxed);
    atomic_store_explicit(&nv->older, prev_head, memory_order_relaxed);
    xrcu_assign_ptr(&kn->head_ver, nv);
    atomic_store_explicit(&mv->commit_clock, ts, memory_order_release);

    uint64_t lwm = xkv_mvcc_min_snapshot(mv);
    xkv_version_t* cur = nv;
    xkv_version_t* prune_head = NULL;
    while (cur) {
        if (cur->commit_ts <= lwm) {
            prune_head = atomic_exchange_explicit(
                &cur->older, NULL, memory_order_acq_rel
            );
            break;
        }
        cur = atomic_load_explicit(&cur->older, memory_order_relaxed);
    }

    mtx_unlock(&mv->write_lock);

    while (prune_head) {
        xkv_version_t* nxt =
            atomic_load_explicit(&prune_head->older, memory_order_relaxed);
        int rc = xrcu_retire_bulk(mv->rcu, prune_head, reclaim_ver_bulk);
        (void) rc;
        prune_head = nxt;
    }
    return XKV_OK;
}

xkv_status_t
xkv_put(xkv_engine_t* eng, xkv_tenant_id_t tid, uint32_t key, uint64_t val)
{
    return mvcc_write(eng, tid, key, val, false);
}

xkv_status_t
xkv_del(xkv_engine_t* eng, xkv_tenant_id_t tid, uint32_t key)
{
    return mvcc_write(eng, tid, key, 0u, true);
}

xkv_status_t
xkv_get(
    xkv_engine_t* eng,
    xkv_tenant_id_t tid,
    uint32_t key,
    xkv_tx_id_t snap_ts,
    uint64_t* out_val,
    xkv_tx_id_t* out_commit_ts
)
{
    if (!eng || tid >= XKV_MAX_TENANTS) {
        return XKV_ERR_INVAL;
    }
    uint32_t h = mvcc_composite_hash(tid, key);
    xrcu_read_lock(eng->rcu);
    xkv_index_t* idx = xrcu_deref(&eng->mvcc.index);
    if (!idx || idx->magic != XKV_MAGIC_IDX) {
        xrcu_read_unlock(eng->rcu);
        return XKV_ERR_STALE;
    }
    xkv_key_node_t* kn = xrcu_deref(&idx->buckets[h & idx->mask].head);
    while (kn) {
        if (kn->magic != XKV_MAGIC_KEY) {
            xrcu_read_unlock(eng->rcu);
            return XKV_ERR_STALE;
        }
        if (kn->key == key && kn->tenant_id == tid) {
            xkv_version_t* v = xrcu_deref(&kn->head_ver);
            while (v) {
                if (v->magic != XKV_MAGIC_VER) {
                    xrcu_read_unlock(eng->rcu);
                    return XKV_ERR_STALE;
                }
                if (v->commit_ts <= snap_ts) {
                    uint64_t exp = mvcc_checksum(
                        tid, key, v->commit_ts, v->value, v->flags
                    );
                    if (exp != v->checksum) {
                        xrcu_read_unlock(eng->rcu);
                        return XKV_ERR_STALE;
                    }
                    bool alive = (v->flags & XKV_VER_TOMBSTONE) == 0u;
                    if (alive) {
                        if (out_val) {
                            *out_val = v->value;
                        }
                        if (out_commit_ts) {
                            *out_commit_ts = v->commit_ts;
                        }
                    }
                    xrcu_read_unlock(eng->rcu);
                    return alive ? XKV_OK : XKV_ERR_NOTFOUND;
                }
                v = xrcu_deref(&v->older);
            }
            xrcu_read_unlock(eng->rcu);
            return XKV_ERR_NOTFOUND;
        }
        kn = xrcu_deref(&kn->next);
    }
    xrcu_read_unlock(eng->rcu);
    return XKV_ERR_NOTFOUND;
}

xkv_cursor_t*
xkv_cursor_open(
    xkv_engine_t* eng,
    xkv_tenant_id_t tid,
    uint32_t key,
    uint32_t pin_slot
)
{
    if (!eng || tid >= XKV_MAX_TENANTS) {
        return NULL;
    }
    xkv_cursor_t* c = xkv_malloc(sizeof(*c));
    if (!c) {
        return NULL;
    }
    uint32_t h = mvcc_composite_hash(tid, key);
    for (int attempt = 0; attempt < 4; attempt++) {
        xrcu_read_lock(eng->rcu);
        xkv_index_t* idx = xrcu_deref(&eng->mvcc.index);
        xkv_key_node_t* kn =
            idx ? xrcu_deref(&idx->buckets[h & idx->mask].head) : NULL;
        while (kn && (kn->key != key || kn->tenant_id != tid)) {
            kn = xrcu_deref(&kn->next);
        }
        xkv_version_t* head = kn ? xrcu_deref(&kn->head_ver) : NULL;
        if (!head) {
            xrcu_read_unlock(eng->rcu);
            xkv_free(c);
            return NULL;
        }
        if (xrcu_pin(eng->rcu, pin_slot, head) != 0) {
            xrcu_read_unlock(eng->rcu);
            xkv_free(c);
            return NULL;
        }
        xkv_version_t* check = xrcu_deref(&kn->head_ver);
        xrcu_read_unlock(eng->rcu);
        if (check == head) {
            c->eng = eng;
            c->cur = head;
            c->pin_slot = pin_slot;
            c->key = key;
            c->pinned = true;
            return c;
        }
        xrcu_unpin(eng->rcu, pin_slot);
    }
    xkv_free(c);
    return NULL;
}

xkv_status_t
xkv_cursor_next(xkv_cursor_t* cur, uint64_t* out_val, xkv_tx_id_t* out_ts)
{
    if (!cur || !cur->pinned || !cur->cur) {
        return XKV_ERR_NOTFOUND;
    }
    xkv_version_t* v = cur->cur;
    if (v->magic != XKV_MAGIC_VER) {
        return XKV_ERR_STALE;
    }
    if (out_val) {
        *out_val = v->value;
    }
    if (out_ts) {
        *out_ts = v->commit_ts;
    }
    xkv_version_t* older = xrcu_deref(&v->older);
    if (!older) {
        xrcu_unpin(cur->eng->rcu, cur->pin_slot);
        cur->cur = NULL;
        cur->pinned = false;
        return XKV_OK;
    }
    if (xrcu_pin(cur->eng->rcu, cur->pin_slot, older) != 0) {
        xrcu_unpin(cur->eng->rcu, cur->pin_slot);
        cur->cur = NULL;
        cur->pinned = false;
        return XKV_ERR_OOM;
    }
    cur->cur = older;
    return XKV_OK;
}

void
xkv_cursor_close(xkv_cursor_t* cur)
{
    if (!cur) {
        return;
    }
    if (cur->pinned) {
        xrcu_unpin(cur->eng->rcu, cur->pin_slot);
        cur->pinned = false;
    }
    xkv_free(cur);
}
