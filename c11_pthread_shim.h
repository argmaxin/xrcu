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

#if !defined(XRCU_C11_PTHREAD_SHIM_H)
#    define XRCU_C11_PTHREAD_SHIM_H

#    include <pthread.h>
#    include <sched.h>
#    include <time.h>

enum
{
    thrd_success = 0,
    thrd_error = 1,
    mtx_plain = 0,
};

typedef pthread_t thrd_t;
typedef pthread_mutex_t mtx_t;
typedef pthread_cond_t cnd_t;
typedef pthread_key_t tss_t;
typedef int (*thrd_start_t)(void*);
typedef void (*tss_dtor_t)(void*);

struct xrcu_thrd_arg
{
    thrd_start_t fn;
    void* arg;
};

static void*
xrcu_thrd_tramp(void* p)
{
    struct xrcu_thrd_arg a = *(struct xrcu_thrd_arg*) p;
    free(p);
    return (void*) (intptr_t) a.fn(a.arg);
}

static inline int
thrd_create(thrd_t* thr, thrd_start_t fn, void* arg)
{
    struct xrcu_thrd_arg* a = malloc(sizeof(*a));
    if (!a) {
        return thrd_error;
    }
    a->fn = fn;
    a->arg = arg;
    if (pthread_create(thr, NULL, xrcu_thrd_tramp, a) != 0) {
        free(a);
        return thrd_error;
    }
    return thrd_success;
}

static inline int
thrd_join(thrd_t thr, int* res)
{
    void* ret = NULL;
    if (pthread_join(thr, &ret) != 0) {
        return thrd_error;
    }
    if (res) {
        *res = (int) (intptr_t) ret;
    }
    return thrd_success;
}

static inline int
thrd_sleep(struct timespec const* dur, struct timespec* rem)
{
    return nanosleep(dur, rem);
}

static inline void
thrd_yield(void)
{
    sched_yield();
}

static inline int
mtx_init(mtx_t* m, int type)
{
    (void) type;
    return pthread_mutex_init(m, NULL) == 0 ? thrd_success : thrd_error;
}

static inline void
mtx_destroy(mtx_t* m)
{
    pthread_mutex_destroy(m);
}

static inline int
mtx_lock(mtx_t* m)
{
    return pthread_mutex_lock(m) == 0 ? thrd_success : thrd_error;
}

static inline int
mtx_unlock(mtx_t* m)
{
    return pthread_mutex_unlock(m) == 0 ? thrd_success : thrd_error;
}

static inline int
cnd_init(cnd_t* c)
{
    return pthread_cond_init(c, NULL) == 0 ? thrd_success : thrd_error;
}

static inline void
cnd_destroy(cnd_t* c)
{
    pthread_cond_destroy(c);
}

static inline int
cnd_signal(cnd_t* c)
{
    return pthread_cond_signal(c) == 0 ? thrd_success : thrd_error;
}

static inline int
cnd_wait(cnd_t* c, mtx_t* m)
{
    return pthread_cond_wait(c, m) == 0 ? thrd_success : thrd_error;
}

static inline int
cnd_timedwait(cnd_t* c, mtx_t* m, struct timespec const* ts)
{
    return pthread_cond_timedwait(c, m, ts) == 0 ? thrd_success : thrd_error;
}

static inline int
tss_create(tss_t* k, tss_dtor_t dtor)
{
    return pthread_key_create(k, dtor) == 0 ? thrd_success : thrd_error;
}

static inline void
tss_delete(tss_t k)
{
    pthread_key_delete(k);
}

static inline void*
tss_get(tss_t k)
{
    return pthread_getspecific(k);
}

static inline int
tss_set(tss_t k, void* val)
{
    return pthread_setspecific(k, val) == 0 ? thrd_success : thrd_error;
}

#endif /*& !defined(XRCU_C11_PTHREAD_SHIM_H) */
