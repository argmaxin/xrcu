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

#if !defined(__MINGW32__)
#    include <threads.h>
#else
#    include "../c11_pthread_shim.h"
#endif /*& !defined(__MINGW32__) */

struct node
{
    uint64_t val;
    _Atomic(struct node*) next;
};

struct ctx
{
    xrcu_t* rcu;
    _Atomic(struct node*) head;
    _Atomic bool stop;
};

static void
reclaim_node(void* p)
{
    free(p);
}

static struct node*
pin_load(xrcu_t* r, uint32_t slot, _Atomic(struct node*)* src)
{
    for (;;) {
        struct node* p = atomic_load_explicit(src, memory_order_acquire);
        if (!p) {
            xrcu_unpin(r, slot);
            return NULL;
        }
        xrcu_pin(r, slot, p);
        if (atomic_load_explicit(src, memory_order_acquire) == p) {
            return p;
        }
    }
}

static int
reader_fn(void* arg)
{
    struct ctx* c = arg;
    if (xrcu_register(c->rcu) != 0) {
        return 1;
    }

    uint64_t sum = 0;
    while (!atomic_load_explicit(&c->stop, memory_order_relaxed)) {
        uint32_t cur_slot = 0;
        struct node* cur = pin_load(c->rcu, cur_slot, &c->head);
        while (cur) {
            sum += cur->val;
            /* Safe to report a quiescent state while `cur` is pinned. */
            xrcu_qs(c->rcu);

            uint32_t next_slot = cur_slot ^ 1u;
            struct node* next = pin_load(c->rcu, next_slot, &cur->next);
            xrcu_unpin(c->rcu, cur_slot);
            cur = next;
            cur_slot = next_slot;
        }
    }

    xrcu_unpin(c->rcu, 0);
    xrcu_unpin(c->rcu, 1);
    xrcu_unregister(c->rcu);
    printf("hazard_list reader sum=%llu\n", (unsigned long long) sum);
    return 0;
}

int
main(void)
{
    xrcu_t* r = xrcu_create(0, NULL);
    if (!r || xrcu_register(r) != 0) {
        return 1;
    }

    struct ctx c = {.rcu = r};
    atomic_init(&c.head, NULL);
    atomic_init(&c.stop, false);

    for (uint64_t i = 1; i <= 32; i++) {
        struct node* n = malloc(sizeof(*n));
        n->val = i;
        atomic_init(
            &n->next, atomic_load_explicit(&c.head, memory_order_relaxed)
        );
        atomic_store_explicit(&c.head, n, memory_order_release);
    }

    thrd_t readers[2];
    for (int i = 0; i < 2; i++) {
        thrd_create(&readers[i], reader_fn, &c);
    }

    /* Repeatedly pop head and push a replacement node. */
    for (uint64_t i = 33; i <= 500; i++) {
        struct node* old = atomic_load_explicit(&c.head, memory_order_relaxed);
        struct node* n = malloc(sizeof(*n));
        n->val = i;
        atomic_init(
            &n->next,
            old ? atomic_load_explicit(&old->next, memory_order_relaxed) : NULL
        );
        atomic_store_explicit(&c.head, n, memory_order_release);
        if (old) {
            xrcu_retire(r, old, reclaim_node);
        }
        xrcu_qs(r);
    }

    atomic_store_explicit(&c.stop, true, memory_order_relaxed);
    for (int i = 0; i < 2; i++) {
        thrd_join(readers[i], NULL);
    }

    struct node* cur = atomic_load_explicit(&c.head, memory_order_relaxed);
    while (cur) {
        struct node* next =
            atomic_load_explicit(&cur->next, memory_order_relaxed);
        xrcu_retire(r, cur, reclaim_node);
        cur = next;
    }

    xrcu_unregister(r);
    xrcu_destroy(r);
    return 0;
}
