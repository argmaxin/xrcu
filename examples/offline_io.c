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
