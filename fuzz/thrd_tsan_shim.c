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

#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <threads.h>

struct wrap
{
    thrd_start_t fn;
    void* arg;
};

static void*
tramp(void* p)
{
    struct wrap w = *(struct wrap*) p;
    free(p);
    return (void*) (intptr_t) w.fn(w.arg);
}

int
thrd_create(thrd_t* thr, thrd_start_t fn, void* arg)
{
    struct wrap* w = malloc(sizeof(*w));
    if (!w) {
        return thrd_nomem;
    }
    w->fn = fn;
    w->arg = arg;
    if (pthread_create((pthread_t*) thr, NULL, tramp, w) != 0) {
        free(w);
        return thrd_error;
    }
    return thrd_success;
}

int
thrd_join(thrd_t thr, int* res)
{
    void* ret = NULL;
    if (pthread_join((pthread_t) thr, &ret) != 0) {
        return thrd_error;
    }
    if (res) {
        *res = (int) (intptr_t) ret;
    }
    return thrd_success;
}

