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
#if !defined(XKV_H)
#    define XKV_H

#    include <stdbool.h>
#    include <stddef.h>
#    include <stdint.h>

#    if defined(__cplusplus)
extern "C" {
#    endif /*& defined(__cplusplus) */

typedef struct xkv_engine xkv_engine_t;
typedef struct xkv_cursor xkv_cursor_t;
typedef uint64_t xkv_handle_t;
typedef uint64_t xkv_tx_id_t;
typedef uint32_t xkv_tenant_id_t;

enum
{
    XKV_HANDLE_INVALID = 0,
    XKV_ABI_VERSION = 1,
    XKV_MAX_TENANTS = 64,
    XKV_MAX_ECMP = 4,
    XKV_MAX_STAGES = 6,
    XKV_MAX_KEY_LEN = 64,
    XKV_MAX_VAL_LEN = 256
};

typedef enum xkv_status
{
    XKV_OK = 0,
    XKV_ERR_INVAL = -1,
    XKV_ERR_OOM = -2,
    XKV_ERR_NOTFOUND = -3,
    XKV_ERR_STALE = -4,
    XKV_ERR_BUSY = -5,
    XKV_ERR_TYPE = -6,
    XKV_ERR_LIMIT = -7,
    XKV_ERR_DENIED = -8,
    XKV_ERR_RATELIMIT = -9
} xkv_status_t;

typedef enum xkv_ffi_type
{
    XKV_FFI_BUFFER = 1,
    XKV_FFI_CLOSURE = 2,
    XKV_FFI_STREAM = 3
} xkv_ffi_type_t;

typedef enum xkv_verdict
{
    XKV_VERDICT_CONTINUE = 0,
    XKV_VERDICT_ALLOW = 1,
    XKV_VERDICT_DENY = 2,
    XKV_VERDICT_RATELIMIT = 3
} xkv_verdict_t;

typedef struct xkv_config
{
    uint32_t num_monitors;
    uint32_t init_buckets;
    uint32_t max_buckets;
    uint32_t init_ffi_cap;
    uint32_t max_ffi_cap;
    uint32_t checkpoint_ms;
    uint32_t telemetry_ms;
    bool enable_background_threads;
} xkv_config_t;

typedef struct xkv_ffi_val
{
    int64_t i64;
    uint64_t u64;
    uint32_t flags;
    uint32_t tag;
} xkv_ffi_val_t;

typedef xkv_status_t (*xkv_ffi_invoke_fn)(
    void* foreign_state,
    xkv_ffi_val_t const* arg,
    xkv_ffi_val_t* out
);
typedef void (*xkv_ffi_finalize_fn)(void* foreign_state, uint64_t obj_id);

typedef struct xkv_ffi_vtable
{
    uint32_t abi_version;
    uint32_t type_tag;
    char const* type_name;
    xkv_ffi_invoke_fn invoke;
    xkv_ffi_finalize_fn finalize;
    bool may_block;
} xkv_ffi_vtable_t;

typedef struct xkv_ecmp_path
{
    uint32_t gateway_ip;
    uint16_t egress_iface;
    uint16_t mtu;
    uint32_t weight;
} xkv_ecmp_path_t;

typedef struct xkv_route_spec
{
    uint32_t prefix;
    uint8_t prefix_len;
    uint8_t flags;
    uint16_t vrf_id;
    uint32_t group_id;
    uint32_t path_count;
    xkv_ecmp_path_t paths[XKV_MAX_ECMP];
} xkv_route_spec_t;

typedef struct xkv_route_result
{
    uint32_t group_id;
    uint32_t gateway_ip;
    uint16_t egress_iface;
    uint16_t mtu;
    uint8_t prefix_len;
    uint8_t flags;
} xkv_route_result_t;

typedef struct xkv_request
{
    xkv_tenant_id_t tenant_id;
    uint32_t src_ip;
    uint32_t dst_ip;
    uint16_t dst_port;
    uint16_t method;
    uint32_t flow_hash;
    uint32_t pkt_len;
    uint32_t header_flags;
    uint32_t key;
    uint64_t enriched_val;
    xkv_handle_t hook_handle;
    xkv_route_result_t route;
    uint32_t observed_gen;
    bool async_auth;
} xkv_request_t;

typedef struct xkv_stats
{
    uint64_t alloc_calls;
    uint64_t free_calls;
    uint64_t alloc_live_bytes;
    uint64_t alloc_peak_bytes;
    uint64_t mvcc_ver_alloc;
    uint64_t mvcc_ver_recl;
    uint64_t mvcc_key_alloc;
    uint64_t mvcc_key_recl;
    uint64_t mvcc_idx_alloc;
    uint64_t mvcc_idx_recl;
    uint64_t mvcc_rehashes;
    uint64_t lpm_nh_alloc;
    uint64_t lpm_nh_recl;
    uint64_t lpm_tbl_alloc;
    uint64_t lpm_tbl_recl;
    uint64_t ffi_obj_alloc;
    uint64_t ffi_obj_recl;
    uint64_t ffi_tbl_alloc;
    uint64_t ffi_tbl_recl;
    uint64_t ffi_resizes;
    uint64_t pipe_alloc;
    uint64_t pipe_recl;
    uint64_t stage_alloc;
    uint64_t stage_recl;
    uint64_t checkpoints;
    uint64_t telemetry_flushes;
    uint64_t xrcu_reclaimed_total;
} xkv_stats_t;

void xkv_config_default(xkv_config_t* cfg);
xkv_engine_t* xkv_engine_create(xkv_config_t const* cfg);
void xkv_engine_destroy(xkv_engine_t* eng);

xkv_status_t xkv_thread_attach(xkv_engine_t* eng);
void xkv_thread_detach(xkv_engine_t* eng);
void xkv_thread_qs(xkv_engine_t* eng);
void xkv_thread_offline(xkv_engine_t* eng);
void xkv_thread_online(xkv_engine_t* eng);
void xkv_thread_flush(xkv_engine_t* eng);

xkv_status_t
xkv_tenant_create(xkv_engine_t* eng, xkv_tenant_id_t id, char const* name);
xkv_status_t xkv_tenant_drop(xkv_engine_t* eng, xkv_tenant_id_t id);

xkv_tx_id_t xkv_snapshot_begin(xkv_engine_t* eng, uint32_t reader_slot);
void xkv_snapshot_end(xkv_engine_t* eng, uint32_t reader_slot);
xkv_status_t
xkv_put(xkv_engine_t* eng, xkv_tenant_id_t tid, uint32_t key, uint64_t val);
xkv_status_t xkv_del(xkv_engine_t* eng, xkv_tenant_id_t tid, uint32_t key);
xkv_status_t xkv_get(
    xkv_engine_t* eng,
    xkv_tenant_id_t tid,
    uint32_t key,
    xkv_tx_id_t snap_ts,
    uint64_t* out_val,
    xkv_tx_id_t* out_commit_ts
);

xkv_cursor_t* xkv_cursor_open(
    xkv_engine_t* eng,
    xkv_tenant_id_t tid,
    uint32_t key,
    uint32_t pin_slot
);
xkv_status_t
xkv_cursor_next(xkv_cursor_t* cur, uint64_t* out_val, xkv_tx_id_t* out_ts);
void xkv_cursor_close(xkv_cursor_t* cur);

xkv_status_t
xkv_route_upsert(xkv_engine_t* eng, xkv_route_spec_t const* spec, bool bulk);
xkv_status_t xkv_route_withdraw_l3(xkv_engine_t* eng, uint32_t prefix24);
xkv_status_t xkv_route_lookup(
    xkv_engine_t* eng,
    uint32_t dst_ip,
    uint32_t flow_hash,
    xkv_route_result_t* out
);

xkv_handle_t xkv_ffi_register(
    xkv_engine_t* eng,
    xkv_ffi_vtable_t const* vtable,
    void* foreign_state
);
xkv_status_t xkv_ffi_revoke(xkv_engine_t* eng, xkv_handle_t handle, bool bulk);
xkv_status_t xkv_ffi_call(
    xkv_engine_t* eng,
    xkv_handle_t handle,
    uint32_t pin_slot,
    xkv_ffi_val_t const* arg,
    xkv_ffi_val_t* out
);

xkv_status_t xkv_pipeline_reload(xkv_engine_t* eng, uint64_t seed, bool bulk);
xkv_verdict_t xkv_pipeline_execute(
    xkv_engine_t* eng,
    xkv_request_t* req,
    uint32_t pin_slot,
    uint32_t ffi_pin_slot,
    uint64_t* err_counter
);

void xkv_stats_snapshot(xkv_engine_t const* eng, xkv_stats_t* out);

#    if defined(__cplusplus)
}
#    endif /*& defined(__cplusplus) */
#endif     /*& !defined(XKV_H) */
