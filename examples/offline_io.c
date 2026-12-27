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
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#if !defined(__MINGW32__)
#    include <threads.h>
#else
#    include "../c11_pthread_shim.h"
#endif /*& !defined(__MINGW32__) */

struct ctx
{
    xrcu_t* rcu;
    _Atomic bool stop;
};

static void
reclaim_item(void* p)
{
    free(p);
}

static int
io_worker(void* arg)
{
    struct ctx* c = arg;
    if (xrcu_register(c->rcu) != 0) {
        return 1;
    }

    struct timespec pause = {
        .tv_sec = 0,
        .tv_nsec = 20 * 1000 * 1000
    }; /* 20ms */

    for (
        int i = 0;
        i < 5 && !atomic_load_explicit(&c->stop, memory_order_relaxed); i++
    ) {
        /* Go offline before blocking I/O so grace periods do not wait on us. */
        xrcu_offline(c->rcu);
        thrd_sleep(&pause, NULL);
        xrcu_online(c->rcu);

        /* Resume normal RCU read-side work. */
        xrcu_qs(c->rcu);
    }

    xrcu_unregister(c->rcu);
    return 0;
}

int
main(void)
{
    xrcu_t* r = xrcu_create(1, NULL);
    if (!r || xrcu_register(r) != 0) {
        return 1;
    }

    struct ctx c = {.rcu = r};
    atomic_init(&c.stop, false);

    thrd_t worker;
    thrd_create(&worker, io_worker, &c);

    for (int i = 0; i < 1000; i++) {
        xrcu_retire(r, malloc(64), reclaim_item);
        if ((i & 63) == 63) {
            xrcu_qs(r);
        }
    }

    xrcu_flush(r);
    thrd_join(worker, NULL);

    printf(
        "offline_io: reclaimed before destroy=%llu\n",
        (unsigned long long) xrcu_reclaimed(r)
    );

    xrcu_unregister(r);
    xrcu_destroy(r);
    return 0;
}
