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

