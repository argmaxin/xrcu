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

#include "xrcu.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>

#if !defined(__MINGW32__)
#    include <threads.h>
#else
#    include "../c11_pthread_shim.h"
#endif /*& !defined(__MINGW32__) */

#if defined(_WIN32)
/* You don't need to worry about these,
 * I am too lazy to rewrite things so
 * deal with this patch. Thanks in advance!
 */
#    define malloc(x) _aligned_malloc(x, sizeof(max_align_t)) /* hack!!! */
#    define aligned_alloc(x, y)                                                \
        _aligned_malloc(y, x) /* yup, classic windows! */
#    define free(x) _aligned_free(x)
#endif                        /*& defined(_WIN32) */

struct config
{
    uint64_t version;
    uint32_t timeout_ms;
};

struct ctx
{
    xrcu_t* rcu;
    _Atomic(struct config*) cfg;
    _Atomic bool stop;
};

static void
reclaim_config(void* p)
{
    free(p);
}

static int
reader_fn(void* arg)
{
    struct ctx* c = arg;
    if (xrcu_register(c->rcu) != 0) {
        return 1;
    }

    uint64_t reads = 0;
    uint64_t last_ver = 0;
    while (!atomic_load_explicit(&c->stop, memory_order_relaxed)) {
        struct config* cur =
            atomic_load_explicit(&c->cfg, memory_order_acquire);
        last_ver = cur->version;
        reads++;
        if ((reads & 63u) == 0) {
            xrcu_qs(c->rcu);
        }
    }

    xrcu_qs(c->rcu);
    xrcu_unregister(c->rcu);
    printf(
        "reader done: reads=%llu last_version=%llu\n",
        (unsigned long long) reads, (unsigned long long) last_ver
    );
    return 0;
}

int
main(void)
{
    xrcu_t* r = xrcu_create(0, NULL);
    if (!r || xrcu_register(r) != 0) {
        return 1;
    }

    struct config* init = malloc(sizeof(*init));
    *init = (struct config) {.version = 1, .timeout_ms = 100};

    struct ctx c = {.rcu = r};
    atomic_init(&c.cfg, init);
    atomic_init(&c.stop, false);

    thrd_t readers[4];
    for (int i = 0; i < 4; i++) {
        thrd_create(&readers[i], reader_fn, &c);
    }

    for (uint64_t v = 2; v <= 500; v++) {
        struct config* next = malloc(sizeof(*next));
        *next =
            (struct config) {.version = v, .timeout_ms = (uint32_t) (100 + v)};
        struct config* old =
            atomic_exchange_explicit(&c.cfg, next, memory_order_acq_rel);
        xrcu_retire(r, old, reclaim_config);
        xrcu_qs(r);
    }

    atomic_store_explicit(&c.stop, true, memory_order_relaxed);
    for (int i = 0; i < 4; i++) {
        thrd_join(readers[i], NULL);
    }

    struct config* final_cfg =
        atomic_load_explicit(&c.cfg, memory_order_relaxed);
    xrcu_retire(r, final_cfg, reclaim_config);
    xrcu_unregister(r);
    xrcu_destroy(r);
    return 0;
}
