#include "xrcu.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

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

static _Atomic size_t g_alloc_bytes = 0;
static _Atomic size_t g_bulk_calls = 0;
static _Atomic size_t g_bulk_items = 0;

static void*
custom_alloc(size_t align, size_t size, void* ctx)
{
    (void) ctx;
    size_t rounded = (size + align - 1u) & ~(align - 1u);
    atomic_fetch_add_explicit(&g_alloc_bytes, rounded, memory_order_relaxed);
    return aligned_alloc(align, rounded);
}

static void
custom_free(void* p, size_t size, void* ctx)
{
    (void) size;
    (void) ctx;
    free(p);
}

static void
reclaim_batch(void** ptrs, size_t n)
{
    atomic_fetch_add_explicit(&g_bulk_calls, 1u, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_bulk_items, n, memory_order_relaxed);
    for (size_t i = 0; i < n; i++) {
        free(ptrs[i]);
    }
}

int
main(void)
{
    xrcu_alloc_t al = {
        .alloc = custom_alloc,
        .free = custom_free,
        .ctx = NULL,
    };

    xrcu_t* r = xrcu_create(1, &al);
    if (!r || xrcu_register(r) != 0) {
        return 1;
    }

    for (size_t i = 0; i < 4096; i++) {
        void* item = malloc(32);
        xrcu_retire_bulk(r, item, reclaim_batch);
        if ((i & 255u) == 255u) {
            xrcu_qs(r);
        }
    }

    xrcu_flush(r);
    xrcu_unregister(r);
    xrcu_destroy(r);

    printf(
        "bulk_reclaim: items=%zu calls=%zu (avg %.1f/call), rcu_alloc=%zu "
        "bytes\n",
        atomic_load(&g_bulk_items), atomic_load(&g_bulk_calls),
        (double) atomic_load(&g_bulk_items)
            / (double) atomic_load(&g_bulk_calls),
        atomic_load(&g_alloc_bytes)
    );
    return 0;
}
