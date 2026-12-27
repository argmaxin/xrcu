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

static inline xkv_handle_t
ffi_pack(uint32_t slot, uint32_t gen)
{
    return (((uint64_t) gen) << 32) | ((uint64_t) (slot + 1u));
}

static inline bool
ffi_unpack(xkv_handle_t h, uint32_t* slot, uint32_t* gen)
{
    if (h == XKV_HANDLE_INVALID) {
        return false;
    }
    uint32_t lo = (uint32_t) (h & 0xffffffffu);
    if (lo == 0u) {
        return false;
    }
    *slot = lo - 1u;
    *gen = (uint32_t) (h >> 32);
    return true;
}

static void
reclaim_ffi_obj_one(void* ptr)
{
    xkv_ffi_obj_t* obj = ptr;
    if (!obj) {
        return;
    }
    if (obj->magic != XKV_MAGIC_FFI_OBJ) {
        abort();
    }
    if (obj->vtable && obj->vtable->finalize && obj->foreign_state) {
        obj->vtable->finalize(obj->foreign_state, obj->obj_id);
        obj->foreign_state = NULL;
    }
    obj->magic = 0xdead0040u;
    xkv_free(obj);
    atomic_fetch_add_explicit(&g_xkv_ffi_obj_recl, 1u, memory_order_relaxed);
}

static void
reclaim_ffi_obj_bulk(void** ptrs, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        reclaim_ffi_obj_one(ptrs[i]);
    }
}

static void
reclaim_ffi_tbl_one(void* ptr)
{
    xkv_ffi_table_t* tbl = ptr;
    if (!tbl) {
        return;
    }
    if (tbl->magic != XKV_MAGIC_FFI_TBL) {
        abort();
    }
    tbl->magic = 0xdead0050u;
    xkv_free(tbl);
    atomic_fetch_add_explicit(&g_xkv_ffi_tbl_recl, 1u, memory_order_relaxed);
}

static xkv_ffi_table_t*
ffi_table_alloc(xkv_ffi_t* ffi, uint32_t cap, uint32_t gen)
{
    size_t sz = sizeof(xkv_ffi_table_t) + sizeof(xkv_ffi_slot_t) * cap;
    xkv_ffi_table_t* tbl = xkv_malloc(sz);
    if (!tbl) {
        return NULL;
    }
    tbl->magic = XKV_MAGIC_FFI_TBL;
    tbl->capacity = cap;
    tbl->table_gen = gen;
    for (uint32_t i = 0; i < cap; i++) {
        atomic_init(&tbl->slots[i].generation, 1u);
        atomic_init(&tbl->slots[i].obj, NULL);
    }
    atomic_fetch_add_explicit(&ffi->tbl_alloc, 1u, memory_order_relaxed);
    return tbl;
}

int
xkv_ffi_init(xkv_ffi_t* ffi, xrcu_t* rcu, uint32_t init_cap, uint32_t max_cap)
{
    memset(ffi, 0, sizeof(*ffi));
    ffi->rcu = rcu;
    ffi->max_cap = max_cap;
    ffi->next_obj_id = 1u;
    if (mtx_init(&ffi->table_lock, mtx_plain) != thrd_success) {
        return -1;
    }
    atomic_init(&ffi->obj_alloc, 0u);
    atomic_init(&ffi->tbl_alloc, 0u);
    atomic_init(&ffi->resizes, 0u);
    xkv_ffi_table_t* tbl = ffi_table_alloc(ffi, init_cap, 1u);
    if (!tbl) {
        mtx_destroy(&ffi->table_lock);
        return -1;
    }
    atomic_init(&ffi->table, tbl);
    return 0;
}

void
xkv_ffi_destroy(xkv_ffi_t* ffi)
{
    xkv_ffi_table_t* tbl =
        atomic_exchange_explicit(&ffi->table, NULL, memory_order_acq_rel);
    if (tbl) {
        for (uint32_t i = 0; i < tbl->capacity; i++) {
            xkv_ffi_obj_t* obj = atomic_exchange_explicit(
                &tbl->slots[i].obj, NULL, memory_order_acq_rel
            );
            if (obj) {
                int rc = xrcu_retire_bulk(ffi->rcu, obj, reclaim_ffi_obj_bulk);
                (void) rc;
            }
        }
        int rc = xrcu_retire(ffi->rcu, tbl, reclaim_ffi_tbl_one);
        (void) rc;
    }
    mtx_destroy(&ffi->table_lock);
}

static xkv_status_t
ffi_grow_locked(xkv_ffi_t* ffi)
{
    xkv_ffi_table_t* old =
        atomic_load_explicit(&ffi->table, memory_order_relaxed);
    if (old->capacity >= ffi->max_cap) {
        return XKV_ERR_LIMIT;
    }
    uint32_t new_cap = old->capacity * 2u;
    xkv_ffi_table_t* next = ffi_table_alloc(ffi, new_cap, old->table_gen + 1u);
    if (!next) {
        return XKV_ERR_OOM;
    }
    for (uint32_t i = 0; i < old->capacity; i++) {
        uint32_t g = atomic_load_explicit(
            &old->slots[i].generation, memory_order_relaxed
        );
        xkv_ffi_obj_t* o =
            atomic_load_explicit(&old->slots[i].obj, memory_order_relaxed);
        atomic_store_explicit(
            &next->slots[i].generation, g, memory_order_relaxed
        );
        atomic_store_explicit(&next->slots[i].obj, o, memory_order_relaxed);
    }
    xrcu_assign_ptr(&ffi->table, next);
    atomic_fetch_add_explicit(&ffi->resizes, 1u, memory_order_relaxed);
    int rc = xrcu_retire(ffi->rcu, old, reclaim_ffi_tbl_one);
    return rc == 0 ? XKV_OK : XKV_ERR_OOM;
}

xkv_handle_t
xkv_ffi_register(
    xkv_engine_t* eng,
    xkv_ffi_vtable_t const* vtable,
    void* foreign_state
)
{
    if (!eng
        || !vtable
        || vtable->abi_version != XKV_ABI_VERSION
        || !vtable->invoke) {
        return XKV_HANDLE_INVALID;
    }
    xkv_ffi_obj_t* obj = xkv_malloc(sizeof(*obj));
    if (!obj) {
        return XKV_HANDLE_INVALID;
    }

    xkv_ffi_t* ffi = &eng->ffi;
    mtx_lock(&ffi->table_lock);
    xkv_ffi_table_t* tbl =
        atomic_load_explicit(&ffi->table, memory_order_relaxed);

    uint32_t chosen = UINT32_MAX;
    for (uint32_t probe = 0; probe < tbl->capacity; probe++) {
        uint32_t idx = (ffi->next_slot_hint + probe) % tbl->capacity;
        if (atomic_load_explicit(&tbl->slots[idx].obj, memory_order_relaxed)
            == NULL) {
            chosen = idx;
            ffi->next_slot_hint = (idx + 1u) % tbl->capacity;
            break;
        }
    }

    if (chosen == UINT32_MAX) {
        if (ffi_grow_locked(ffi) != XKV_OK) {
            mtx_unlock(&ffi->table_lock);
            xkv_free(obj);
            return XKV_HANDLE_INVALID;
        }
        tbl = atomic_load_explicit(&ffi->table, memory_order_relaxed);
        chosen = tbl->capacity / 2u;
        ffi->next_slot_hint = (chosen + 1u) % tbl->capacity;
    }

    uint32_t gen = atomic_fetch_add_explicit(
                       &tbl->slots[chosen].generation, 1u, memory_order_relaxed
                   )
                 + 1u;
    if (gen == 0u) {
        gen = 1u;
        atomic_store_explicit(
            &tbl->slots[chosen].generation, gen, memory_order_relaxed
        );
    }

    obj->magic = XKV_MAGIC_FFI_OBJ;
    obj->generation = gen;
    obj->obj_id = ffi->next_obj_id++;
    obj->vtable = vtable;
    obj->foreign_state = foreign_state;
    atomic_init(&obj->call_count, 0u);
    atomic_init(&obj->revoked, false);

    xrcu_assign_ptr(&tbl->slots[chosen].obj, obj);
    atomic_fetch_add_explicit(&ffi->obj_alloc, 1u, memory_order_relaxed);
    mtx_unlock(&ffi->table_lock);

    return ffi_pack(chosen, gen);
}

xkv_status_t
xkv_ffi_revoke(xkv_engine_t* eng, xkv_handle_t handle, bool bulk)
{
    uint32_t slot = 0;
    uint32_t gen = 0;
    if (!eng || !ffi_unpack(handle, &slot, &gen)) {
        return XKV_ERR_INVAL;
    }
    xkv_ffi_t* ffi = &eng->ffi;
    mtx_lock(&ffi->table_lock);
    xkv_ffi_table_t* tbl =
        atomic_load_explicit(&ffi->table, memory_order_relaxed);
    if (slot >= tbl->capacity) {
        mtx_unlock(&ffi->table_lock);
        return XKV_ERR_INVAL;
    }
    xkv_ffi_obj_t* obj =
        atomic_load_explicit(&tbl->slots[slot].obj, memory_order_relaxed);
    if (!obj || obj->generation != gen) {
        mtx_unlock(&ffi->table_lock);
        return XKV_ERR_STALE;
    }
    atomic_store_explicit(&obj->revoked, true, memory_order_release);
    atomic_store_explicit(&tbl->slots[slot].obj, NULL, memory_order_release);
    mtx_unlock(&ffi->table_lock);

    int rc = bulk ? xrcu_retire_bulk(ffi->rcu, obj, reclaim_ffi_obj_bulk)
                  : xrcu_retire(ffi->rcu, obj, reclaim_ffi_obj_one);
    return rc == 0 ? XKV_OK : XKV_ERR_OOM;
}

static xkv_ffi_obj_t*
ffi_pin_borrow(xkv_ffi_t* ffi, uint32_t slot, uint32_t gen, uint32_t pin_slot)
{
    for (int attempt = 0; attempt < 4; attempt++) {
        xrcu_read_lock(ffi->rcu);
        xkv_ffi_table_t* tbl = xrcu_deref(&ffi->table);
        if (!tbl || slot >= tbl->capacity) {
            xrcu_read_unlock(ffi->rcu);
            return NULL;
        }
        xkv_ffi_obj_t* obj = xrcu_deref(&tbl->slots[slot].obj);
        if (!obj || obj->generation != gen) {
            xrcu_read_unlock(ffi->rcu);
            return NULL;
        }
        if (xrcu_pin(ffi->rcu, pin_slot, obj) != 0) {
            xrcu_read_unlock(ffi->rcu);
            return NULL;
        }
        xkv_ffi_table_t* tbl2 = xrcu_deref(&ffi->table);
        xkv_ffi_obj_t* obj2 = (tbl2 && slot < tbl2->capacity)
                                ? xrcu_deref(&tbl2->slots[slot].obj)
                                : NULL;
        xrcu_read_unlock(ffi->rcu);
        if (obj2 == obj && obj->generation == gen) {
            return obj;
        }
        xrcu_unpin(ffi->rcu, pin_slot);
    }
    return NULL;
}

xkv_status_t
xkv_ffi_call(
    xkv_engine_t* eng,
    xkv_handle_t handle,
    uint32_t pin_slot,
    xkv_ffi_val_t const* arg,
    xkv_ffi_val_t* out
)
{
    uint32_t slot = 0;
    uint32_t gen = 0;
    if (!eng || !arg || !out || !ffi_unpack(handle, &slot, &gen)) {
        return XKV_ERR_INVAL;
    }

    xkv_ffi_t* ffi = &eng->ffi;
    xrcu_read_lock(ffi->rcu);
    xkv_ffi_table_t* tbl = xrcu_deref(&ffi->table);
    if (!tbl || slot >= tbl->capacity) {
        xrcu_read_unlock(ffi->rcu);
        return XKV_ERR_INVAL;
    }
    xkv_ffi_obj_t* obj = xrcu_deref(&tbl->slots[slot].obj);
    if (!obj || obj->generation != gen) {
        xrcu_read_unlock(ffi->rcu);
        return XKV_ERR_STALE;
    }
    if (obj->magic != XKV_MAGIC_FFI_OBJ) {
        abort();
    }
    if (!obj->vtable->may_block) {
        atomic_fetch_add_explicit(&obj->call_count, 1u, memory_order_relaxed);
        xkv_status_t st = obj->vtable->invoke(obj->foreign_state, arg, out);
        xrcu_read_unlock(ffi->rcu);
        return st;
    }
    xrcu_read_unlock(ffi->rcu);

    xkv_ffi_obj_t* borrowed = ffi_pin_borrow(ffi, slot, gen, pin_slot);
    if (!borrowed) {
        return XKV_ERR_STALE;
    }
    if (borrowed->magic != XKV_MAGIC_FFI_OBJ) {
        abort();
    }
    atomic_fetch_add_explicit(&borrowed->call_count, 1u, memory_order_relaxed);
    xrcu_offline(ffi->rcu);
    xkv_status_t st =
        borrowed->vtable->invoke(borrowed->foreign_state, arg, out);
    xrcu_online(ffi->rcu);
    xrcu_unpin(ffi->rcu, pin_slot);
    return st;
}
