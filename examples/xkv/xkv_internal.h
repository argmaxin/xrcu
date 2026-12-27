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
#if !defined(XKV_INTERNAL_H)
#    define XKV_INTERNAL_H

#    include "xkv.h"
#    include "xrcu.h"

#    include <inttypes.h>
#    include <stdatomic.h>
#    include <stdbool.h>
#    include <stddef.h>
#    include <stdint.h>
#    include <stdio.h>
#    include <stdlib.h>
#    include <string.h>

#    if !defined(__MINGW32__)
#        include <threads.h>
#    else
#        include "../../c11_pthread_shim.h"
#    endif /*& !defined(__MINGW32__) */

#    if defined(_WIN32)
#        define xkv_malloc(x) _aligned_malloc((x), sizeof(max_align_t))
#        define xkv_aligned_alloc(a, s) _aligned_malloc((s), (a))
#        define xkv_free(x)             _aligned_free((x))
#    else
#        define xkv_malloc(x)           malloc((x))
#        define xkv_aligned_alloc(a, s) aligned_alloc((a), (s))
#        define xkv_free(x)             free((x))
#    endif /*& defined(_WIN32) */

enum
{
    XKV_CL = 64,
    XKV_MAX_SNAPSHOTS = 32,
    XKV_L1_SIZE = 1u << 16,
    XKV_L2_SIZE = 1u << 8,
    XKV_L3_SIZE = 1u << 8,
    XKV_MAX_ACL_RULES = 32,
    XKV_MAGIC_VER = 0x58564552u,
    XKV_MAGIC_KEY = 0x584b4559u,
    XKV_MAGIC_IDX = 0x58494458u,
    XKV_MAGIC_NH = 0x584e4831u,
    XKV_MAGIC_L2 = 0x584c3232u,
    XKV_MAGIC_L3 = 0x584c3333u,
    XKV_MAGIC_FFI_OBJ = 0x58464f42u,
    XKV_MAGIC_FFI_TBL = 0x58465442u,
    XKV_MAGIC_PIPE = 0x58504950u,
    XKV_MAGIC_STAGE = 0x58535447u,
    XKV_VER_TOMBSTONE = 1u << 0,
    XKV_NH_ACTIVE = 1u << 0,
    XKV_NH_BLACKHOLE = 1u << 1
};

typedef struct xkv_rng
{
    uint64_t s;
} xkv_rng_t;

static inline uint64_t
xkv_rng_next(xkv_rng_t* r)
{
    uint64_t x = r->s;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    r->s = x;
    return x * 2685821657736338717ull;
}

static inline uint32_t
xkv_rng_u32(xkv_rng_t* r)
{
    return (uint32_t) (xkv_rng_next(r) >> 32);
}

static inline uint32_t
xkv_hash_u32(uint32_t k)
{
    k ^= k >> 16;
    k *= 0x7feb352du;
    k ^= k >> 15;
    k *= 0x846ca68bu;
    k ^= k >> 16;
    return k;
}

static inline uint64_t
xkv_hash_u64(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ull;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebull;
    x ^= x >> 31;
    return x;
}

static inline uint32_t
xkv_ipv4(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    return ((uint32_t) a << 24) | ((uint32_t) b << 16) | ((uint32_t) c << 8)
         | (uint32_t) d;
}

typedef struct xkv_alloc_ctx
{
    _Atomic uint64_t alloc_calls;
    _Atomic uint64_t free_calls;
    _Atomic uint64_t live_bytes;
    _Atomic uint64_t peak_bytes;
} xkv_alloc_ctx_t;

typedef struct xkv_version
{
    uint32_t magic;
    uint32_t flags;
    uint64_t commit_ts;
    uint64_t value;
    uint64_t checksum;
    _Atomic(struct xkv_version*) older;
} xkv_version_t;

typedef struct xkv_key_node
{
    uint32_t magic;
    uint32_t key;
    xkv_tenant_id_t tenant_id;
    uint32_t pad;
    _Atomic(xkv_version_t*) head_ver;
    _Atomic(struct xkv_key_node*) next;
} xkv_key_node_t;

typedef struct xkv_bucket
{
    _Atomic(xkv_key_node_t*) head;
} xkv_bucket_t;

typedef struct xkv_index
{
    uint32_t magic;
    uint32_t num_buckets;
    uint32_t mask;
    uint32_t rehash_gen;
    xkv_bucket_t buckets[];
} xkv_index_t;

typedef struct xkv_mvcc
{
    xrcu_t* rcu;
    mtx_t write_lock;
    uint32_t max_buckets;
    _Atomic(xkv_index_t*) index;
    _Atomic uint64_t commit_clock;
    _Atomic uint64_t active_snapshots[XKV_MAX_SNAPSHOTS];
    _Atomic uint64_t key_count;
    _Atomic uint64_t ver_alloc;
    _Atomic uint64_t key_alloc;
    _Atomic uint64_t idx_alloc;
    _Atomic uint64_t rehashes;
} xkv_mvcc_t;

struct xkv_cursor
{
    xkv_engine_t* eng;
    xkv_version_t* cur;
    uint32_t pin_slot;
    uint32_t key;
    bool pinned;
};

typedef struct xkv_nh_group
{
    uint32_t magic;
    uint32_t group_id;
    uint32_t version;
    uint32_t path_count;
    uint32_t total_weight;
    uint8_t prefix_len;
    uint8_t flags;
    uint16_t vrf_id;
    xkv_ecmp_path_t paths[XKV_MAX_ECMP];
    _Atomic uint64_t hit_packets;
    _Atomic uint64_t hit_bytes;
} xkv_nh_group_t;

typedef struct xkv_lpm_entry
{
    _Atomic(xkv_nh_group_t*) nh;
    _Atomic(void*) child;
    _Atomic uint8_t depth;
} xkv_lpm_entry_t;

typedef struct xkv_l3_table
{
    uint32_t magic;
    uint32_t generation;
    xkv_lpm_entry_t slots[XKV_L3_SIZE];
} xkv_l3_table_t;

typedef struct xkv_l2_table
{
    uint32_t magic;
    uint32_t generation;
    xkv_lpm_entry_t slots[XKV_L2_SIZE];
} xkv_l2_table_t;

typedef struct xkv_lpm
{
    xrcu_t* rcu;
    mtx_t control_lock;
    xkv_lpm_entry_t* l1;
    _Atomic(xkv_nh_group_t*) default_route;
    _Atomic uint32_t generation;
    _Atomic uint64_t nh_alloc;
    _Atomic uint64_t tbl_alloc;
} xkv_lpm_t;

typedef struct xkv_ffi_obj
{
    uint32_t magic;
    uint32_t generation;
    uint64_t obj_id;
    xkv_ffi_vtable_t const* vtable;
    void* foreign_state;
    _Atomic uint64_t call_count;
    _Atomic bool revoked;
} xkv_ffi_obj_t;

typedef struct xkv_ffi_slot
{
    _Atomic uint32_t generation;
    _Atomic(xkv_ffi_obj_t*) obj;
} xkv_ffi_slot_t;

typedef struct xkv_ffi_table
{
    uint32_t magic;
    uint32_t capacity;
    uint32_t table_gen;
    xkv_ffi_slot_t slots[];
} xkv_ffi_table_t;

typedef struct xkv_ffi
{
    xrcu_t* rcu;
    mtx_t table_lock;
    uint32_t max_cap;
    uint32_t next_slot_hint;
    uint64_t next_obj_id;
    _Atomic(xkv_ffi_table_t*) table;
    _Atomic uint64_t obj_alloc;
    _Atomic uint64_t tbl_alloc;
    _Atomic uint64_t resizes;
} xkv_ffi_t;

struct xkv_stage;
typedef xkv_verdict_t (*xkv_stage_exec_fn)(
    struct xkv_stage* self,
    xkv_engine_t* eng,
    xkv_request_t* req,
    uint32_t ffi_pin_slot
);
typedef void (*xkv_stage_destroy_fn)(struct xkv_stage* self);

typedef struct xkv_stage
{
    uint32_t magic;
    uint32_t generation;
    char const* name;
    xkv_stage_exec_fn exec;
    xkv_stage_destroy_fn destroy;
    void* state;
    _Atomic uint64_t invocations;
} xkv_stage_t;

typedef struct xkv_pipeline
{
    uint32_t magic;
    uint32_t generation;
    uint32_t stage_count;
    xkv_stage_t* stages[XKV_MAX_STAGES];
    _Atomic uint64_t completed;
} xkv_pipeline_t;

typedef struct xkv_tenant
{
    _Atomic bool active;
    char name[32];
} xkv_tenant_t;

struct xkv_engine
{
    xkv_config_t cfg;
    xkv_alloc_ctx_t alloc_ctx;
    xrcu_t* rcu;
    xkv_mvcc_t mvcc;
    xkv_lpm_t lpm;
    xkv_ffi_t ffi;
    _Atomic(xkv_pipeline_t*) active_pipe;
    _Atomic uint32_t pipe_gen;
    _Atomic uint64_t pipe_alloc;
    _Atomic uint64_t stage_alloc;
    mtx_t tenant_lock;
    xkv_tenant_t tenants[XKV_MAX_TENANTS];
    _Atomic bool stop_bg;
    bool bg_started;
    thrd_t ckpt_thread;
    thrd_t tele_thread;
    _Atomic uint64_t checkpoints;
    _Atomic uint64_t telemetry_flushes;
};

extern _Atomic uint64_t g_xkv_ver_recl;
extern _Atomic uint64_t g_xkv_key_recl;
extern _Atomic uint64_t g_xkv_idx_recl;
extern _Atomic uint64_t g_xkv_nh_recl;
extern _Atomic uint64_t g_xkv_lpm_tbl_recl;
extern _Atomic uint64_t g_xkv_ffi_obj_recl;
extern _Atomic uint64_t g_xkv_ffi_tbl_recl;
extern _Atomic uint64_t g_xkv_pipe_recl;
extern _Atomic uint64_t g_xkv_stage_recl;

void xkv_alloc_ctx_init(xkv_alloc_ctx_t* ctx);
xrcu_alloc_t xkv_alloc_make(xkv_alloc_ctx_t* ctx);
void xkv_reclaim_counters_reset(void);

int xkv_mvcc_init(xkv_mvcc_t* mv, xrcu_t* rcu, uint32_t init_b, uint32_t max_b);
void xkv_mvcc_destroy(xkv_mvcc_t* mv);
uint64_t xkv_mvcc_min_snapshot(xkv_mvcc_t const* mv);

int xkv_lpm_init(xkv_lpm_t* lpm, xrcu_t* rcu);
void xkv_lpm_destroy(xkv_lpm_t* lpm);
xkv_nh_group_t* xkv_lpm_lookup_raw(xkv_lpm_t const* lpm, uint32_t dst_ip);

int
xkv_ffi_init(xkv_ffi_t* ffi, xrcu_t* rcu, uint32_t init_cap, uint32_t max_cap);
void xkv_ffi_destroy(xkv_ffi_t* ffi);

xkv_pipeline_t* xkv_pipeline_compile(
    uint32_t gen,
    uint64_t seed,
    _Atomic uint64_t* stage_alloc
);
void xkv_pipeline_retire(xrcu_t* rcu, xkv_pipeline_t* p, bool bulk);

#endif /*& !defined(XKV_INTERNAL_H) */
