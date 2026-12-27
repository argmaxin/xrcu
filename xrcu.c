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

#if defined(__linux__) && !defined(_GNU_SOURCE)
#    define _GNU_SOURCE
#endif /*& defined(__linux__) && !defined(_GNU_SOURCE) */

#include "xrcu.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#undef XRCU_API

#if defined(_WIN32)
#    define XRCU_API __declspec(dllexport)
#else
#    define XRCU_API
#endif /*& defined(_WIN32) */

#if defined(_MSC_VER) && !defined(__clang__)
#    error "xrcu: MSVC can screw off, use clang-cl or use mingw/cygwin!"
#endif /*& defined(_MSC_VER) && !defined(__clang__) */

#if defined(_WIN32)
#    if !defined(WIN32_LEAN_AND_MEAN)
#        define WIN32_LEAN_AND_MEAN
#    endif /*& !defined(WIN32_LEAN_AND_MEAN) */
/* apparently windows doesn't like including sub-headers explicitly */
#    include <windows.h>
#else
#    include <sched.h>
#    include <sys/syscall.h>
#    include <unistd.h>
#    if defined(__linux__) && defined(__NR_membarrier)
#        include <linux/membarrier.h>
#        define xrcu_membarrier(cmd, flags, cpu_id)                            \
            syscall(__NR_membarrier, (cmd), (flags), (cpu_id))
#    elif defined(__FreeBSD__)
/*& defined(__linux__) && defined(__NR_membarrier) */
#        include <sys/membarrier.h>
#        define xrcu_membarrier(cmd, flags, cpu_id)                            \
            membarrier((cmd), (flags), (cpu_id))
#    else
#        error "xrcu: require Linux/FreeBSD mb MEMBARRIER_CMD_PRIVATE_EXPEDITED"
#    endif /*& defined(__FreeBSD__) */
#endif     /*& defined(_WIN32) */

#if !defined(__has_builtin)                                                    \
    || !defined(__has_attribute)                                               \
    || !__has_builtin(__builtin_expect)                                        \
    || !__has_builtin(__builtin_ctzll)                                         \
    || !__has_builtin(__builtin_popcountll)                                    \
    || !__has_attribute(aligned)                                               \
    || !__has_attribute(noinline)                                              \
    || !__has_attribute(cold)                                                  \
    || defined(__STDC_NO_ATOMICS__)                                            \
    || (!defined(_WIN32) && defined(__STDC_NO_THREADS__))
#    error "xrcu: unsupported compiler or C standard library features"
#endif
/*& !defined(__has_builtin) || !defined(__has_attribute) ||
 * !__has_builtin(__builtin_expect) || !__has_builtin(__builtin_ctzll) ||
 * !__has_builtin(__builtin_popcountll) || !__has_attribute(aligned) ||
 * !__has_attribute(noinline) || !__has_attribute(cold) ||
 * defined(__STDC_NO_ATOMICS__) ||(!defined(_WIN32) &&
 * defined(__STDC_NO_THREADS__)) */

#if defined(__has_include) && __has_include(<threads.h>)
#    include <threads.h>
#else
#    include "c11_pthread_shim.h"
#endif /*& defined(__has_include) && __has_include(< threads . h >) */

/* its a pain to write these repeatedly
   typedef 'em */
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;

#define CL          128u
#define SEGSLOTS    64u
#define U64BITS     64u
#define U64MASK     63u
#define WORDSHIFT   6u
#define BLOOMWORDS  4u
#define BLOOMBITS   256u
#define BLOOMMASK   255u
#define HZHASHSH1   4u
#define HZHASHSH2   12u
#define HZINL       4u
#define HZCHUNK     15u
#define HZINITCAP   64u
#define SLABCAP     252u
#define SLABWORDS   4u
#define SLABMAXSZ   4096u
#define FALLBACKPS  4096u
#define INLCAP      4u
#define CPUSPERMON  16u
#define RECLMIN     16u
#define RECLMAX     256u
#define RECLDIV     4u
#define BPMIN       256u
#define BPPERTHREAD 4u
#define BPNSPERSLAB 1000u
/* stupid C11, my eyes hurt counting zeroes */
#define BPNSMAX    1000000u
#define NSPERSEC   1000000000l
#define NSPERSECU  1000000000ull
#define NSPERUS    1000l
#define SLEEPUSMIN 50u
#define SLEEPUSMAX 250u

#define EVWORK  (1ull << 0)
#define EVSTOP  (1ull << 1)
#define EVSLEEP (1ull << 63)

#define likely(x)       __builtin_expect(!!(x), 1)
#define unlikely(x)     __builtin_expect(!!(x), 0)
#define ctzll(x)        __builtin_ctzll(x)
#define popcountll(x)   __builtin_popcountll(x)
#define alignedcl       __attribute__((aligned(CL)))
#define noinline        __attribute__((noinline))
#define cold            __attribute__((cold))
#define readonce(x)     atomic_load_explicit(&(x), memory_order_relaxed)
#define writeonce(x, v) atomic_store_explicit(&(x), (v), memory_order_relaxed)
#define loadacq(x)      atomic_load_explicit(&(x), memory_order_acquire)
#define storerel(x, v)  atomic_store_explicit(&(x), (v), memory_order_release)
#define fetchadd(x, v)                                                         \
    atomic_fetch_add_explicit(&(x), (v), memory_order_relaxed)
#define fetchsub(x, v)                                                         \
    atomic_fetch_sub_explicit(&(x), (v), memory_order_relaxed)
#define seqfence()    atomic_thread_fence(memory_order_seq_cst)
#define sigfence()    atomic_signal_fence(memory_order_seq_cst)
#define roundupcl(n)  (((size_t) (n) + CL - 1u) & ~(size_t) (CL - 1u))
#define bitof(map, i) (((map)[(i) >> WORDSHIFT] >> ((i) & U64MASK)) & 1ull)
#define foreachbit(b, m)                                                       \
    for (u64 _m = (m); _m && ((b) = (u32) ctzll(_m), 1); _m &= _m - 1ull)
#define foreachseg(g, lf)                                                      \
    for ((g) = loadacq((lf)->segs); (g); (g) = loadacq((g)->next))

struct seg;
struct leaf;
struct writer;
struct reader;
struct xrcu;

struct node
{
    _Atomic(struct node*) next;
};

struct slab
{
    struct node node;
    u64 gp;
    u32 n;
    u32 slot;
    struct seg* seg;
    u64 bulk[SLABWORDS];
    void* ptr[SLABCAP];
    void* fn[SLABCAP];
};

_Static_assert(sizeof(struct slab) <= SLABMAXSZ, "slab exceeds a page");
_Static_assert(SLABWORDS* U64BITS >= SLABCAP, "slab bulk bitset too small");

struct slabq
{
    struct slab* head;
    struct slab* tail;
};

struct hzchunk
{
    _Atomic(struct hzchunk*) next;
    _Atomic uintptr_t p[HZCHUNK];
};

struct reader
{
    _Atomic u64 qs;
    u64 lqs;
    _Atomic u64 hzgen; /* per reader hzgen, we dont want global RMW */
    u64 lhzgen;
    _Atomic u8 on;
    u8 slot;
    bool mon;
    struct seg* seg;
    struct leaf* leaf;
    struct writer* wr;
    _Atomic uintptr_t hz[HZINL];
    _Atomic(struct hzchunk*) ext;
} alignedcl;

_Static_assert(sizeof(struct reader) == CL, "reader != CL");

struct writer
{
    struct slab* cur;
    u32 fill;
    u8 inln;
    u8 inlbulk;
    u64 pubgp;
    _Atomic(struct node*) pub;
    struct node* freehead;
    struct node freestub;
    void* inlptr[INLCAP];
    void* inlfn[INLCAP];
} alignedcl;

_Static_assert(sizeof(struct writer) == CL, "writer != CL");

struct seg
{
    _Atomic u64 used;
    _Atomic u64 ready;
    _Atomic u64 dead;
    _Atomic(struct seg*) next;
    struct reader rd[SEGSLOTS];
    struct writer wr[SEGSLOTS];
    u64 wait alignedcl;
    u64 snap[SEGSLOTS];
    struct node* freetail[SEGSLOTS];
};

struct leaf
{
    _Atomic(struct seg*) segs;
    _Atomic size_t nthr;
    struct xrcu* rcu;
    u32 id;
    _Atomic bool started;
    thrd_t thread;
    _Atomic size_t inflight alignedcl;
    _Atomic u64 ev alignedcl;
    mtx_t lock;
    cnd_t cond;
    struct slabq pend alignedcl;
    struct slab* dstage;
    uintptr_t* hzbuf;
    size_t hzcap;
    u64* hzgenbuf;
    size_t hzgencap;
    u64 agp;
    u64 waiting;
    _Atomic u64 reclaimed;
};

struct xrcu
{
    /* should be fine */
    _Atomic u64 tgp alignedcl;
    _Atomic u64 cgp alignedcl;
    _Atomic u32 rem alignedcl;
    xrcu_alloc_t al alignedcl;
    size_t slabsz;
    u32 nleaf;
    u32 nleafalloc;
    tss_t key;
    struct leaf** leaf;
};

struct hzset
{
    uintptr_t const* v;
    size_t n;
    u64 bloom[BLOOMWORDS];
};

enum step
{
    STEPIDLE,
    STEPPOLL,
    STEPAGAIN
};

static void*
xalloc(struct xrcu* r, size_t align, size_t size)
{
    return likely(size != 0) ? r->al.alloc(align, size, r->al.ctx) : NULL;
}

static void
xfree(struct xrcu* r, void* p, size_t size)
{
    if (likely(p != NULL)) {
        r->al.free(p, size, r->al.ctx);
    }
}

static void*
heapalloc(size_t align, size_t size, void* ctx)
{
    (void) ctx;
#if defined(_WIN32)
    return _aligned_malloc(size, align);
#else
    return aligned_alloc(align, (size + align - 1u) & ~(align - 1u));
#endif /*& defined(_WIN32) */
}

static void
heapfree(void* p, size_t size, void* ctx)
{
    (void) size;
    (void) ctx;
#if defined(_WIN32)
    _aligned_free(p);
#else
    free(p);
#endif /*& defined(_WIN32) */
}

static inline int
smpmb(void)
{
#if defined(_WIN32)
    FlushProcessWriteBuffers();
    return 0;
#else
    if (unlikely(xrcu_membarrier(MEMBARRIER_CMD_PRIVATE_EXPEDITED, 0, 0) < 0)) {
        return 1;
    }
    return 0;
#endif /*& defined(_WIN32) */
}

static inline int
smpmbinit(void)
{
#if defined(_WIN32)
    /* windows doesnt need registration */
    return 0;
#else
    long mask = xrcu_membarrier(MEMBARRIER_CMD_QUERY, 0, 0);
    if (mask < 0
        || !((unsigned long) mask & MEMBARRIER_CMD_PRIVATE_EXPEDITED)) {
        return -1;
    }
    return xrcu_membarrier(MEMBARRIER_CMD_REGISTER_PRIVATE_EXPEDITED, 0, 0) < 0
                || smpmb()
             ? -1
             : 0;
#endif /*& defined(_WIN32) */
}

static u32
osncpus(void)
{
#if defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors ? (u32) si.dwNumberOfProcessors : 1u;
#else
    long v = sysconf(_SC_NPROCESSORS_ONLN);
    return v > 0 ? (u32) v : 1u;
#endif /*& defined(_WIN32) */
}

static size_t
ospagesz(void)
{
#if defined(_WIN32)
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwPageSize ? (size_t) si.dwPageSize : FALLBACKPS;
#else
    long v = sysconf(_SC_PAGESIZE); /* fetch it just in case */
    return v > 0 ? (size_t) v : FALLBACKPS;
#endif /*& defined(_WIN32) */
}

static u32
oscurcpu(void)
{
#if defined(_WIN32)
    return (u32) GetCurrentProcessorNumber();
#else
    int cpu = sched_getcpu();
    return cpu >= 0 ? (u32) cpu : 0u;
#endif /*& defined(_WIN32) */
}

static void
wake(struct leaf* l, u64 ev)
{
    u64 prev = atomic_fetch_or_explicit(&l->ev, ev, memory_order_acq_rel);
    if (likely(!(prev & EVSLEEP))) {
        return;
    }
    mtx_lock(&l->lock);
    cnd_signal(&l->cond);
    mtx_unlock(&l->lock);
}

static void
wakeothers(struct leaf* self)
{
    struct xrcu* r = self->rcu;
    u32 nleaf = r->nleaf;
    u32 selfid = self->id;
    struct leaf* const* leaves = r->leaf;

    for (u32 i = 0; i < nleaf; i++) {
        if (i != selfid && leaves[i]) {
            wake(leaves[i], EVWORK);
        }
    }
}

static inline struct slab*
toslab(struct node* n)
{
    return (struct slab*) n;
}

static inline struct slab*
slabnext(struct slab* s)
{
    return s ? toslab(readonce(s->node.next)) : NULL;
}

static void
slabqpush(struct slabq* q, struct slab* s)
{
    struct slab* tail = q->tail;
    writeonce(s->node.next, NULL);
    q->tail = s;
    if (likely(tail != NULL)) {
        writeonce(tail->node.next, &s->node);
    } else {
        q->head = s;
    }
}

static struct slab*
slabqpop(struct slabq* q)
{
    struct slab* s = q->head;
    if (unlikely(!s)) {
        return NULL;
    }
    struct slab* nx = slabnext(s);
    q->head = nx;
    if (!nx) {
        q->tail = NULL;
    }
    return s;
}

static void
slabqsplice(struct slabq* q, struct slabq* from)
{
    struct slab* fhead = from->head;
    if (!fhead) {
        return;
    }
    struct slab* tail = q->tail;
    q->tail = from->tail;
    if (tail) {
        writeonce(tail->node.next, &fhead->node);
    } else {
        q->head = fhead;
    }
    from->head = NULL;
    from->tail = NULL;
}

static void
pendpush(struct leaf* l, struct slab* s)
{
    s->gp = 0;
    slabqpush(&l->pend, s);
}

static void
penddstage(struct leaf* l)
{
    struct slab* d = l->dstage;
    if (!d) {
        return;
    }
    l->dstage = NULL;
    fetchadd(l->inflight, 1u);
    pendpush(l, d);
}

static struct slab*
slabnew(struct xrcu* r, struct seg* g, u32 slot)
{
    size_t slabsz = r->slabsz;
    struct slab* s = xalloc(r, slabsz, slabsz);
    if (unlikely(!s)) {
        return NULL;
    }
    memset(s, 0, offsetof(struct slab, ptr));
    s->seg = g;
    s->slot = slot;
    return s;
}

static inline void
slabput(struct slab* s, u32 i, void* ptr, void* fn, u64 bulk)
{
    u32 word = i >> WORDSHIFT;
    u64 bit = 1ull << (i & U64MASK);
    s->ptr[i] = ptr;
    s->fn[i] = fn;
    s->bulk[word] = bulk ? (s->bulk[word] | bit) : (s->bulk[word] & ~bit);
}

static inline u64
wordmask(u32 rem)
{
    return (rem >= U64BITS) ? ~0ull : ((1ull << rem) - 1ull);
}

static inline void
hzbump(struct reader* rd)
{
    u64 next = rd->lhzgen + 1u;
    rd->lhzgen = next;
    storerel(rd->hzgen, next);
}

static bool
hzreserve(struct leaf* l, size_t used, size_t need)
{
    size_t cap = l->hzcap;
    size_t req = used + need;
    if (likely(req <= cap)) {
        return true;
    }
    size_t nextcap = cap ? cap * 2u : HZINITCAP;
    while (nextcap < req) {
        nextcap *= 2u;
    }
    struct xrcu* r = l->rcu;
    uintptr_t* oldbuf = l->hzbuf;
    uintptr_t* buf = xalloc(r, CL, nextcap * sizeof(*buf));
    if (unlikely(!buf)) {
        return false;
    }
    if (used && oldbuf) {
        memcpy(buf, oldbuf, used * sizeof(*buf));
    }
    xfree(r, oldbuf, cap * sizeof(*buf));
    l->hzbuf = buf;
    l->hzcap = nextcap;
    return true;
}

static bool
hzgenreserve(struct leaf* l, size_t used, size_t need)
{
    size_t cap = l->hzgencap;
    size_t req = used + need;
    if (likely(req <= cap)) {
        return true;
    }
    size_t nextcap = cap ? cap * 2u : HZINITCAP;
    while (nextcap < req) {
        nextcap *= 2u;
    }
    struct xrcu* r = l->rcu;
    u64* oldbuf = l->hzgenbuf;
    u64* buf = xalloc(r, CL, nextcap * sizeof(*buf));
    if (unlikely(!buf)) {
        return false;
    }
    if (used && oldbuf) {
        memcpy(buf, oldbuf, used * sizeof(*buf));
    }
    xfree(r, oldbuf, cap * sizeof(*buf));
    l->hzgenbuf = buf;
    l->hzgencap = nextcap;
    return true;
}

static bool
hzgather(struct leaf* l, size_t* n, _Atomic uintptr_t const* src, u32 cnt)
{
    size_t w = *n;
    if (unlikely(!hzreserve(l, w, cnt))) {
        return false;
    }
    uintptr_t* dst = l->hzbuf;
    for (u32 i = 0; i < cnt; i++) {
        uintptr_t v = loadacq(src[i]);
        dst[w] = v;
        w += (size_t) (v != 0);
    }
    *n = w;
    return true;
}

static int
cmpuptr(void const* a, void const* b)
{
    uintptr_t x = *(uintptr_t const*) a;
    uintptr_t y = *(uintptr_t const*) b;
    return (x > y) - (x < y);
}

static inline u32
hzhash(uintptr_t p)
{
    return (u32) (((p >> HZHASHSH1) ^ (p >> HZHASHSH2)) & BLOOMMASK);
}

static bool
hzsnap(struct leaf* l, struct hzset* hz)
{
    struct xrcu* r = l->rcu;
    u32 nleaf = r->nleaf;
    struct leaf* const* leaves = r->leaf;
    size_t n = 0;

    for (;;) {
        size_t gn = 0;
        for (u32 i = 0; i < nleaf; i++) {
            if (!leaves[i]) {
                continue;
            }
            struct seg* g;
            foreachseg(g, leaves[i])
            {
                u64 ready = loadacq(g->ready);
                u32 cnt = (u32) popcountll(ready);
                if (unlikely(!hzgenreserve(l, gn, (size_t) cnt + 1u))) {
                    return false;
                }
                u64* gbuf = l->hzgenbuf;
                gbuf[gn++] = ready;
                struct reader* rds = g->rd;
                u32 b;
                foreachbit(b, ready)
                {
                    gbuf[gn++] = loadacq(rds[b].hzgen);
                }
            }
        }

        n = 0;
        size_t gi = 0;
        for (u32 i = 0; i < nleaf && gi < gn; i++) {
            if (!leaves[i]) {
                continue;
            }
            struct seg* g;
            foreachseg(g, leaves[i])
            {
                if (gi >= gn) {
                    break;
                }
                u64 ready = l->hzgenbuf[gi++];
                gi += (size_t) popcountll(ready);
                struct reader* rds = g->rd;
                u32 b;
                foreachbit(b, ready)
                {
                    struct reader* rd = &rds[b];
                    if (unlikely(!hzgather(l, &n, rd->hz, HZINL))) {
                        return false;
                    }
                    for (
                        struct hzchunk* c = loadacq(rd->ext); c;
                        c = loadacq(c->next)
                    ) {
                        if (unlikely(!hzgather(l, &n, c->p, HZCHUNK))) {
                            return false;
                        }
                    }
                }
            }
        }

        bool dirty = false;
        gi = 0;
        for (u32 i = 0; i < nleaf && gi < gn && !dirty; i++) {
            if (!leaves[i]) {
                continue;
            }
            struct seg* g;
            foreachseg(g, leaves[i])
            {
                if (gi >= gn) {
                    break;
                }
                u64 snap_ready = l->hzgenbuf[gi++];
                if (unlikely((loadacq(g->ready) & snap_ready) != snap_ready)) {
                    dirty = true;
                    break;
                }
                struct reader* rds = g->rd;
                u32 b;
                foreachbit(b, snap_ready)
                {
                    if (unlikely(loadacq(rds[b].hzgen) != l->hzgenbuf[gi++])) {
                        dirty = true;
                        break;
                    }
                }
                if (dirty) {
                    break;
                }
            }
        }

        if (likely(!dirty)) {
            break;
        }
    }

    uintptr_t* buf = l->hzbuf;
    u64 bloom[BLOOMWORDS] = {0};
    for (size_t i = 0; i < n; i++) {
        u32 h = hzhash(buf[i]);
        bloom[h >> WORDSHIFT] |= 1ull << (h & U64MASK);
    }
    memcpy(hz->bloom, bloom, sizeof(bloom));

    if (n > 1) {
        qsort(buf, n, sizeof(*buf), cmpuptr);
    }
    hz->v = buf;
    hz->n = n;
    return true;
}

static bool
hzhas(struct hzset const* hz, uintptr_t key)
{
    size_t n = hz->n;
    if (!n) {
        return false;
    }
    uintptr_t const* base = hz->v;
    while (n > 1) {
        size_t half = n / 2u;
        uintptr_t const* mid = base + half;
        base = (*mid <= key) ? mid : base;
        n -= half;
    }
    return *base == key;
}

static void
hzmark(struct hzset const* hz, struct slab const* s, u64 keep[SLABWORDS])
{
    u32 n = s->n;
    if (!n) {
        return;
    }
    void* const* ptrs = s->ptr;
    u64 const b0 = hz->bloom[0];
    u64 const b1 = hz->bloom[1];
    u64 const b2 = hz->bloom[2];
    u64 const b3 = hz->bloom[3];

    for (u32 base = 0; base < n; base += U64BITS) {
        u32 cnt = n - base;
        if (cnt > U64BITS) {
            cnt = U64BITS;
        }
        u64 kmask = 0;
        for (u32 i = 0; i < cnt; i++) {
            uintptr_t p = (uintptr_t) ptrs[base + i];
            if (unlikely(p == 0)) {
                continue;
            }
            u32 h = hzhash(p);
            u64 bw = (h < (BLOOMBITS / 2u))
                       ? ((h < U64BITS) ? b0 : b1)
                       : ((h < (BLOOMBITS - U64BITS)) ? b2 : b3);
            if (unlikely(((bw >> (h & U64MASK)) & 1ull) != 0)) {
                kmask |= (u64) hzhas(hz, p) << i;
            }
        }
        keep[base >> WORDSHIFT] = kmask;
    }
}

static u32
slabrun(struct slab* s, u64 const keep[SLABWORDS])
{
    u64 nbulk[SLABWORDS] = {0};
    u32 const n = s->n;
    if (!n) {
        return 0;
    }
    void** ptrs = s->ptr;
    void** fns = s->fn;
    u64 const* bulk = s->bulk;
    u32 w = 0;

    for (u32 base = 0; base < n; base += U64BITS) {
        u32 word = base >> WORDSHIFT;
        u32 cnt = n - base;
        if (cnt > U64BITS) {
            cnt = U64BITS;
        }
        u64 valid = wordmask(cnt);
        u64 km = keep[word] & valid;
        u64 bm = bulk[word] & valid;

        if (likely((km | bm) == 0)) {
            for (u32 i = 0; i < cnt; i++) {
                ((xrcu_reclaim_fn) (uintptr_t) fns[base + i])(ptrs[base + i]);
            }
            continue;
        }

        u32 i = 0;
        while (i < cnt) {
            u64 rest = valid >> i;
            u64 krest = km >> i;
            u64 brest = bm >> i;
            u32 idx = base + i;

            if (unlikely((krest & 1ull) != 0)) {
                u32 dst = w++;
                ptrs[dst] = ptrs[idx];
                fns[dst] = fns[idx];
                nbulk[dst >> WORDSHIFT] |= (brest & 1ull) << (dst & U64MASK);
                i++;
            } else if ((brest & 1ull) == 0) {
                u64 stop = krest | brest;
                u32 run = stop ? (u32) ctzll(stop) : (cnt - i);
                for (u32 r = 0; r < run; r++) {
                    ((xrcu_reclaim_fn) (uintptr_t) fns[idx + r])(ptrs[idx + r]);
                }
                i += run;
            } else {
                void* fn = fns[idx];
                u64 stop = krest | (~brest & rest);
                u32 maxrun = stop ? (u32) ctzll(stop) : (cnt - i);
                u32 j = 1u;
                while (j < maxrun && fns[idx + j] == fn) {
                    j++;
                }
                ((xrcu_bulk_reclaim_fn) (uintptr_t) fn)(&ptrs[idx], j);
                i += j;
            }
        }
    }

    memcpy(s->bulk, nbulk, sizeof(nbulk));
    s->n = w;
    return w;
}

static void
slabrecycle(struct xrcu* r, struct slab* s, bool force)
{
    struct seg* g = s->seg;
    u32 o = s->slot;
    u64 mask = 1ull << o;
    size_t slabsz = r->slabsz;

    if (force
        || !g
        || !(loadacq(g->ready) & mask)
        || !(loadacq(g->used) & mask)
        || !loadacq(g->rd[o].on)
        || !g->freetail[o]) {
        xfree(r, s, slabsz);
        return;
    }

    struct node* tail = g->freetail[o];
    writeonce(s->node.next, NULL);
    storerel(tail->next, &s->node);
    g->freetail[o] = &s->node;
}

static void
reclaim(struct leaf* l, u64 cgp, bool force)
{
    struct slab* head = l->pend.head;
    if (!head || (!force && head->gp > cgp)) {
        return;
    }

    struct hzset hz = {0};
    if (!force && unlikely(!hzsnap(l, &hz))) {
        return;
    }

    struct xrcu* r = l->rcu;
    struct slabq held = {NULL, NULL};
    size_t budget = RECLMIN + readonce(l->inflight) / RECLDIV;
    if (budget > RECLMAX) {
        budget = RECLMAX;
    }
    if (force) {
        budget = SIZE_MAX;
    }

    u64 done = 0;
    u64 nextgp = cgp + 1u;
    bool hashz = (hz.n != 0);

    while (budget-- && l->pend.head && (force || l->pend.head->gp <= cgp)) {
        struct slab* s = slabqpop(&l->pend);
        if (unlikely(!s)) {
            break;
        }
        u64 keep[SLABWORDS] = {0};
        u32 n = s->n;

        if (unlikely(hashz)) {
            hzmark(&hz, s, keep);
        }
        u32 kept = slabrun(s, keep);
        done += (u64) (n - kept);

        if (unlikely(kept != 0)) {
            s->gp = nextgp;
            slabqpush(&held, s);
            continue;
        }
        fetchsub(l->inflight, 1u);
        slabrecycle(r, s, force);
    }

    slabqsplice(&l->pend, &held);
    fetchadd(l->reclaimed, done);
}

static bool
draininl(struct leaf* l, struct writer* w)
{
    u32 n = w->inln;
    if (!n) {
        return true;
    }

    struct xrcu* r = l->rcu;
    u8 bulkmask = w->inlbulk;
    void* const* ptrs = w->inlptr;
    void* const* fns = w->inlfn;

    while (n > 0) {
        struct slab* d = l->dstage;
        if (!d) {
            d = l->dstage = slabnew(r, NULL, 0);
            if (unlikely(!d)) {
                w->inln = (u8) n;
                w->inlbulk = bulkmask;
                return false;
            }
        }
        u32 k = --n;
        u32 idx = d->n++;
        slabput(d, idx, ptrs[k], fns[k], (bulkmask >> k) & 1u);
        if (d->n == SLABCAP) {
            penddstage(l);
        }
    }

    w->inln = 0;
    w->inlbulk = 0;
    return true;
}

static void
collectslot(struct leaf* l, struct writer* w)
{
    struct node* n =
        atomic_exchange_explicit(&w->pub, NULL, memory_order_acquire);
    struct node* fifo = NULL;
    while (n) {
        struct node* nx = readonce(n->next);
        writeonce(n->next, fifo);
        fifo = n;
        n = nx;
    }
    while (fifo) {
        struct node* nx = readonce(fifo->next);
        pendpush(l, toslab(fifo));
        fifo = nx;
    }
}

static void
slotflush(struct leaf* l, struct seg* g, u32 b)
{
    struct xrcu* r = l->rcu;
    size_t slabsz = r->slabsz;
    struct writer* w = &g->wr[b];
    struct node* fstub = &w->freestub;

    collectslot(l, w);

    struct node* n = w->freehead;
    while (n) {
        struct node* nx = readonce(n->next);
        if (n != fstub) {
            xfree(r, n, slabsz);
        }
        n = nx;
    }

    struct slab* cur = w->cur;
    if (cur) {
        cur->n = w->fill;
        w->cur = NULL;
        w->fill = SLABCAP;
        pendpush(l, cur);
    }

    g->freetail[b] = NULL;
    w->freehead = NULL;
}

static void
reapdead(struct leaf* l)
{
    struct seg* g;
    foreachseg(g, l)
    {
        if (likely(!readonce(g->dead))) {
            continue;
        }
        u64 dead = atomic_exchange_explicit(&g->dead, 0, memory_order_acquire);
        u64 freed = 0;
        u64 retrydead = 0;
        struct writer* wrs = g->wr;
        u32 b;

        foreachbit(b, dead)
        {
            if (unlikely(!draininl(l, &wrs[b]))) {
                retrydead |= 1ull << b;
                continue;
            }
            slotflush(l, g, b);
            freed |= 1ull << b;
        }

        if (unlikely(retrydead != 0)) {
            atomic_fetch_or_explicit(&g->dead, retrydead, memory_order_release);
        }
        if (freed) {
            fetchsub(l->nthr, (size_t) popcountll(freed));
            atomic_fetch_and_explicit(&g->ready, ~freed, memory_order_relaxed);
            atomic_fetch_and_explicit(&g->used, ~freed, memory_order_release);
        }
    }
    if (l->dstage) {
        penddstage(l);
    }
}

static void
collectpub(struct leaf* l)
{
    struct seg* g;
    foreachseg(g, l)
    {
        u64 ready = loadacq(g->ready);
        u32 b;
        foreachbit(b, ready)
        {
            collectslot(l, &g->wr[b]);
        }
    }
}

static void
stamp(struct xrcu* r, struct slab* s)
{
    if (!s) {
        return;
    }
    seqfence();
    u64 gp = loadacq(r->tgp) + 1u;
    for (; s; s = slabnext(s)) {
        s->gp = gp;
    }
}

static void
gpstart(struct leaf* l)
{
    struct xrcu* r = l->rcu;
    u64 done = loadacq(r->cgp);
    if (loadacq(r->tgp) == done
        && atomic_compare_exchange_strong(&r->tgp, &done, done + 1u)) {
        wakeothers(l);
    }
}

static void
gpreport(struct leaf* l, u64 gp)
{
    struct xrcu* r = l->rcu;
    u32 nleaf = r->nleaf;
    u32 cur = loadacq(r->rem);

    while (cur > 1u) {
        if (atomic_compare_exchange_weak_explicit(
                &r->rem, &cur, cur - 1u, memory_order_acq_rel,
                memory_order_acquire
            )) {
            return;
        }
    }
    if (cur == 1u
        && atomic_compare_exchange_strong_explicit(
            &r->rem, &cur, nleaf, memory_order_acq_rel, memory_order_acquire
        )) {
        smpmb();
        storerel(r->cgp, gp);
        wakeothers(l);
    }
}

static void
gpsnap(struct leaf* l)
{
    struct seg* g;
    u64 any = 0;

    smpmb();
    foreachseg(g, l)
    {
        u64 ready = loadacq(g->ready);
        struct reader* rds = g->rd;
        u64* snaps = g->snap;
        u64 on = 0;
        u32 b;

        foreachbit(b, ready)
        {
            struct reader* rd = &rds[b];
            snaps[b] = loadacq(rd->qs);
            on |= ((u64) loadacq(rd->on) & 1ull) << b;
        }
        g->wait = on;
        any |= on;
    }
    l->waiting = any;
}

static void
gppoll(struct leaf* l)
{
    struct seg* g;
    u64 any = 0;

    foreachseg(g, l)
    {
        u64 wait = g->wait;
        if (!wait) {
            continue;
        }
        struct reader* rds = g->rd;
        u64 const* snaps = g->snap;
        u64 passed = 0;
        u32 b;

        foreachbit(b, wait)
        {
            struct reader* rd = &rds[b];
            u64 moved = (u64) (loadacq(rd->qs) != snaps[b]);
            u64 off = (u64) (!loadacq(rd->on));
            passed |= (moved | off) << b;
        }
        u64 rem = wait & ~passed;
        g->wait = rem;
        any |= rem;
    }
    l->waiting = any;
}

static void
gpadvance(struct leaf* l)
{
    u64 tgp = loadacq(l->rcu->tgp);
    u64 agp = l->agp;

    if (agp < tgp) {
        gpsnap(l);
        l->agp = tgp;
    } else if (l->waiting) {
        gppoll(l);
    } else {
        return;
    }
    if (!l->waiting) {
        gpreport(l, l->agp);
    }
}

static void
condwaitus(struct leaf* l, u32 us)
{
    struct timespec ts;
    if (timespec_get(&ts, TIME_UTC) != TIME_UTC) {
        ts.tv_sec = 0;
        ts.tv_nsec = 0;
    }
    ts.tv_nsec += (long) us * NSPERUS;
    while (ts.tv_nsec >= NSPERSEC) {
        ts.tv_sec += 1;
        ts.tv_nsec -= NSPERSEC;
    }
    cnd_timedwait(&l->cond, &l->lock, &ts);
}

static bool
monsleep(struct leaf* l, enum step st, u32* us)
{
    mtx_lock(&l->lock);
    u64 prev = atomic_fetch_or(&l->ev, EVSLEEP);
    u64 tgp = loadacq(l->rcu->tgp);
    if (unlikely((prev & EVSTOP) != 0)) {
        mtx_unlock(&l->lock);
        return false;
    }
    if ((prev & ~EVSLEEP) || l->agp != tgp) {
        *us = SLEEPUSMIN;
    } else if (st == STEPIDLE) {
        *us = SLEEPUSMIN;
        cnd_wait(&l->cond, &l->lock);
    } else {
        u32 curus = *us;
        condwaitus(l, curus);
        u32 nextus = curus << 1;
        *us = (nextus < SLEEPUSMAX) ? nextus : SLEEPUSMAX;
    }
    atomic_fetch_and_explicit(&l->ev, ~EVSLEEP, memory_order_relaxed);
    mtx_unlock(&l->lock);
    return true;
}

static enum step
monstep(struct leaf* l)
{
    struct xrcu* r = l->rcu;
    struct slab* oldtail = l->pend.tail;
    struct seg* g;

    reapdead(l);
    collectpub(l);
    stamp(r, oldtail ? slabnext(oldtail) : l->pend.head);
    if (l->pend.head) {
        gpstart(l);
    }
    gpadvance(l);

    u64 done = loadacq(r->cgp);
    reclaim(l, done, false);

    struct slab* head = l->pend.head;
    if (head && head->gp <= done) {
        return STEPAGAIN;
    }
    bool retry = (l->dstage != NULL);
    foreachseg(g, l)
    {
        if (readonce(g->dead)) {
            retry = true;
            break;
        }
    }
    return (head != NULL || l->waiting != 0 || retry) ? STEPPOLL : STEPIDLE;
}

static int
monloop(void* arg)
{
    struct leaf* l = arg;
    u32 us = SLEEPUSMIN;

    while (!(atomic_exchange(&l->ev, 0) & EVSTOP)) {
        enum step st = monstep(l);
        if (st == STEPAGAIN) {
            us = SLEEPUSMIN;
        } else if (!monsleep(l, st, &us)) {
            break;
        }
    }
    return 0;
}

static void
publish(struct leaf* l, struct writer* w)
{
    struct slab* s = w->cur;
    if (unlikely(!s)) {
        return;
    }
    u64 cgp = loadacq(l->rcu->cgp);
    s->n = w->fill;
    w->cur = NULL;
    w->fill = SLABCAP;
    w->pubgp = cgp;
    fetchadd(l->inflight, 1u);

    struct node* head = readonce(w->pub);
    do {
        writeonce(s->node.next, head);
    } while (!atomic_compare_exchange_weak_explicit(
        &w->pub, &head, &s->node, memory_order_release, memory_order_relaxed
    ));
}

static cold void
backpressure(struct leaf* l)
{
    size_t inflight = readonce(l->inflight);
    size_t nthr = readonce(l->nthr);
    size_t water = BPPERTHREAD * nthr;
    if (water < BPMIN) {
        water = BPMIN;
    }
    if (likely(inflight < water)) {
        return;
    }

    size_t over = inflight - water + 1u;
    u64 maxslabs = BPNSMAX / BPNSPERSLAB;
    u64 ns = ((u64) over < maxslabs) ? ((u64) over * BPNSPERSLAB) : BPNSMAX;
    struct timespec ts;
    ts.tv_sec = (time_t) (ns / NSPERSECU);
    ts.tv_nsec = (long) (ns % NSPERSECU);
    if (thrd_sleep(&ts, NULL) < 0) {
        thrd_yield();
    }
}

static struct slab*
slabreuse(struct writer* w)
{
    struct node* stub = &w->freestub;
    struct node* h = w->freehead;

    while (h) {
        struct node* nx = loadacq(h->next);
        if (!nx) {
            break;
        }
        w->freehead = nx;
        if (h != stub) {
            struct slab* s = toslab(h);
            s->n = 0;
            memset(s->bulk, 0, sizeof(s->bulk));
            return s;
        }
        h = nx;
    }
    return NULL;
}

static bool
inlput(struct writer* w, void* ptr, void* fn, u32 bulk)
{
    u32 i = w->inln;
    if (unlikely(i >= INLCAP)) {
        return false;
    }
    w->inlptr[i] = ptr;
    w->inlfn[i] = fn;
    u8 mask = (u8) (1u << i);
    w->inlbulk = bulk ? (u8) (w->inlbulk | mask) : (u8) (w->inlbulk & ~mask);
    w->inln = (u8) (i + 1u);
    return true;
}

static bool
flush(struct reader* rd)
{
    struct writer* w = rd->wr;
    struct leaf* l = rd->leaf;
    struct slab* cur = w->cur;

    if (!cur) {
        u8 inln = w->inln;
        if (!inln) {
            return false;
        }
        struct slab* s = slabreuse(w);
        if (!s) {
            s = slabnew(l->rcu, rd->seg, rd->slot);
        }
        if (unlikely(!s)) {
            return false;
        }
        u8 bulkmask = w->inlbulk;
        void* const* ptrs = w->inlptr;
        void* const* fns = w->inlfn;
        for (u32 i = 0; i < inln; i++) {
            slabput(s, i, ptrs[i], fns[i], (bulkmask >> i) & 1u);
        }
        w->inln = 0;
        w->inlbulk = 0;
        w->cur = s;
        w->fill = inln;
    }

    publish(l, w);
    wake(l, EVWORK);
    return true;
}

static noinline int
retireslow(struct xrcu* r, struct reader* rd, void* ptr, void* fn, u32 bulk)
{
    struct writer* w = rd->wr;
    struct leaf* l = rd->leaf;

    if (!w->cur) {
        if (likely(inlput(w, ptr, fn, bulk))) {
            return 0;
        }
    } else {
        publish(l, w);
        wake(l, EVWORK);
        backpressure(l);
    }

    struct slab* s = slabreuse(w);
    if (!s) {
        s = slabnew(r, rd->seg, rd->slot);
    }
    if (unlikely(!s)) {
        return inlput(w, ptr, fn, bulk) ? 0 : -1;
    }

    u8 inln = w->inln;
    u8 bulkmask = w->inlbulk;
    void* const* iptr = w->inlptr;
    void* const* ifn = w->inlfn;
    u32 i;
    for (i = 0; i < inln; i++) {
        slabput(s, i, iptr[i], ifn[i], (bulkmask >> i) & 1u);
    }
    slabput(s, i, ptr, fn, bulk);
    w->inln = 0;
    w->inlbulk = 0;
    w->cur = s;
    w->fill = i + 1u;
    return 0;
}

static inline int
retire(struct xrcu* r, void* ptr, void* fn, u32 bulk)
{
    if (unlikely(!r || !fn)) {
        return -1;
    }
    struct reader* rd = tss_get(r->key);
    if (unlikely(!rd)) {
        return -1;
    }
    struct writer* w = rd->wr;
    struct slab* cur = w->cur;
    u32 fill = w->fill;
    if (likely(cur != NULL && fill < SLABCAP)) {
        slabput(cur, fill, ptr, fn, bulk);
        w->fill = fill + 1u;
        return 0;
    }
    return retireslow(r, rd, ptr, fn, bulk);
}

static struct leaf*
pickleaf(struct xrcu* r)
{
    u32 nleaf = r->nleaf;
    struct leaf* const* leaves = r->leaf;
    u32 home = oscurcpu() % nleaf;
    struct leaf* best = leaves[home];
    size_t bestnthr = readonce(best->nthr);

    for (u32 i = 1u; i < nleaf; i++) {
        struct leaf* o = leaves[(home + i) % nleaf];
        size_t onthr = readonce(o->nthr);
        if (onthr < bestnthr) {
            best = o;
            bestnthr = onthr;
        }
    }
    return best;
}

static struct seg*
segappend(struct xrcu* r, _Atomic(struct seg*)* pp)
{
    size_t sz = roundupcl(sizeof(struct seg));
    struct seg* g = xalloc(r, CL, sz);
    struct seg* old = NULL;
    if (unlikely(!g)) {
        return NULL;
    }
    memset(g, 0, sz);
    if (likely(atomic_compare_exchange_strong(pp, &old, g))) {
        return g;
    }
    xfree(r, g, sz);
    return old;
}

static struct seg*
slotclaim(struct xrcu* r, struct leaf* l, u32* slot)
{
    _Atomic(struct seg*)* pp = &l->segs;
    for (;;) {
        struct seg* g = loadacq(*pp);
        if (!g && !(g = segappend(r, pp))) {
            return NULL;
        }
        u64 m = readonce(g->used);
        while (~m) {
            u32 b = (u32) ctzll(~m);
            if (atomic_compare_exchange_weak_explicit(
                    &g->used, &m, m | (1ull << b), memory_order_acq_rel,
                    memory_order_relaxed
                )) {
                *slot = b;
                return g;
            }
        }
        pp = &g->next;
    }
}

static noinline cold struct reader*
rdregister(struct xrcu* r, struct leaf* l, bool mon)
{
    u32 b = 0;
    struct seg* g = slotclaim(r, l, &b);
    if (unlikely(!g)) {
        return NULL;
    }

    struct reader* rd = &g->rd[b];
    struct writer* w = &g->wr[b];

    if (unlikely(tss_set(r->key, rd) != thrd_success)) {
        atomic_fetch_and_explicit(&g->used, ~(1ull << b), memory_order_release);
        return NULL;
    }

    fetchadd(l->nthr, 1u);
    rd->leaf = l;
    rd->seg = g;
    rd->slot = (u8) b;
    rd->wr = w;
    rd->lqs = readonce(rd->qs) + 1;
    rd->lhzgen = readonce(rd->hzgen) + 1;
    rd->mon = mon;

    w->cur = NULL;
    w->fill = SLABCAP;
    w->inln = 0;
    w->inlbulk = 0;
    w->pubgp = UINT64_MAX;
    writeonce(w->pub, NULL);
    writeonce(w->freestub.next, NULL);
    g->freetail[b] = w->freehead = &w->freestub;

    for (u32 i = 0; i < HZINL; i++) {
        writeonce(rd->hz[i], 0);
    }

    storerel(rd->qs, rd->lqs);
    storerel(rd->hzgen, rd->lhzgen);
    storerel(rd->on, mon ? 0u : 1u);
    atomic_fetch_or_explicit(&g->ready, 1ull << b, memory_order_release);
    return rd;
}

static void
teardown(struct reader* rd)
{
    if (!rd) {
        return;
    }
    struct leaf* l = rd->leaf;
    struct seg* g = rd->seg;
    u64 bit = 1ull << rd->slot;
    bool bumped = false;

    for (u32 i = 0; i < HZINL; i++) {
        if (readonce(rd->hz[i]) != 0) {
            if (!bumped) {
                hzbump(rd);
                bumped = true;
            }
            storerel(rd->hz[i], 0);
        }
    }
    for (struct hzchunk* c = readonce(rd->ext); c; c = readonce(c->next)) {
        for (u32 i = 0; i < HZCHUNK; i++) {
            if (readonce(c->p[i]) != 0) {
                if (!bumped) {
                    hzbump(rd);
                    bumped = true;
                }
                storerel(c->p[i], 0);
            }
        }
    }
    if (rd->wr && rd->wr->cur) {
        publish(l, rd->wr);
    }
    storerel(rd->on, 0);
    atomic_fetch_or_explicit(&g->dead, bit, memory_order_release);
    wake(l, EVWORK);
}

static void
tssdtor(void* arg)
{
    teardown((struct reader*) arg);
}

static _Atomic uintptr_t*
hzatslow(struct xrcu* r, struct reader* rd, u32 slot, bool grow)
{
    _Atomic(struct hzchunk*)* pp = &rd->ext;
    u32 idx = slot - HZINL;

    for (;;) {
        struct hzchunk* c = loadacq(*pp);
        if (!c) {
            if (!grow) {
                return NULL;
            }
            c = xalloc(r, CL, sizeof(*c));
            if (unlikely(!c)) {
                return NULL;
            }
            memset(c, 0, sizeof(*c));
            struct hzchunk* expected = NULL;
            if (!atomic_compare_exchange_strong_explicit(
                    pp, &expected, c, memory_order_acq_rel, memory_order_acquire
                )) {
                xfree(r, c, sizeof(*c));
                c = expected;
            }
        }
        if (idx < HZCHUNK) {
            return &c->p[idx];
        }
        idx -= HZCHUNK;
        pp = &c->next;
    }
}

static inline _Atomic uintptr_t*
hzat(struct xrcu* r, struct reader* rd, u32 slot, bool grow)
{
    if (likely(slot < HZINL)) {
        return &rd->hz[slot];
    }
    return hzatslow(r, rd, slot, grow);
}

static struct leaf*
leafnew(struct xrcu* r, u32 id)
{
    size_t sz = roundupcl(sizeof(struct leaf));
    struct leaf* l = xalloc(r, CL, sz);
    if (unlikely(!l)) {
        return NULL;
    }
    memset(l, 0, sz);
    l->rcu = r;
    l->id = id;
    if (mtx_init(&l->lock, mtx_plain) != thrd_success) {
        xfree(r, l, sz);
        return NULL;
    }
    if (cnd_init(&l->cond) != thrd_success) {
        mtx_destroy(&l->lock);
        xfree(r, l, sz);
        return NULL;
    }
    return l;
}

static bool
leafdrain(struct leaf* l)
{
    if (!l) {
        return false;
    }
    struct seg* g;
    bool any = false;

    foreachseg(g, l)
    {
        u64 ready = loadacq(g->ready);
        struct writer* wrs = g->wr;
        u32 b;
        foreachbit(b, ready)
        {
            struct writer* w = &wrs[b];
            collectslot(l, w);
            struct slab* cur = w->cur;
            if (cur) {
                cur->n = w->fill;
                w->cur = NULL;
                w->fill = SLABCAP;
                fetchadd(l->inflight, 1u);
                pendpush(l, cur);
            }
            if (unlikely(!draininl(l, w))) {
                u32 k = w->inln;
                u8 bulkmask = w->inlbulk;
                while (k > 0) {
                    u32 idx = --k;
                    void* ptr = w->inlptr[idx];
                    void* fn = w->inlfn[idx];
                    if ((bulkmask >> idx) & 1u) {
                        ((xrcu_bulk_reclaim_fn) (uintptr_t) fn)(&ptr, 1u);
                    } else {
                        ((xrcu_reclaim_fn) (uintptr_t) fn)(ptr);
                    }
                    fetchadd(l->reclaimed, 1u);
                    any = true;
                }
                w->inln = 0;
                w->inlbulk = 0;
            }
        }
    }
    if (l->dstage) {
        penddstage(l);
    }
    any |= (l->pend.head != NULL);
    reclaim(l, UINT64_MAX, true);
    return any;
}

static void
leaffree(struct leaf* l)
{
    if (!l) {
        return;
    }
    struct xrcu* r = l->rcu;
    size_t segsz = roundupcl(sizeof(struct seg));
    struct seg* g = readonce(l->segs);

    while (g) {
        struct seg* gn = readonce(g->next);
        for (u32 b = 0; b < SEGSLOTS; b++) {
            struct hzchunk* c = readonce(g->rd[b].ext);
            while (c) {
                struct hzchunk* cn = readonce(c->next);
                xfree(r, c, sizeof(*c));
                c = cn;
            }
        }
        xfree(r, g, segsz);
        g = gn;
    }

    xfree(r, l->hzbuf, l->hzcap * sizeof(*l->hzbuf));
    xfree(r, l->hzgenbuf, l->hzgencap * sizeof(*l->hzgenbuf));
    cnd_destroy(&l->cond);
    mtx_destroy(&l->lock);
    xfree(r, l, roundupcl(sizeof(*l)));
}

XRCU_API xrcu_t*
xrcu_create(uint32_t nmon, xrcu_alloc_t const* al)
{
    static xrcu_alloc_t const heap = {heapalloc, heapfree, NULL};
    xrcu_alloc_t const* useal = al ? al : &heap;
    if (unlikely(!useal->alloc || !useal->free)) {
        return NULL;
    }

    if (!nmon) {
        u32 ncpu = osncpus();
        nmon = (ncpu + CPUSPERMON - 1u) / CPUSPERMON;
        if (!nmon) {
            nmon = 1u;
        }
    }

    if (unlikely(smpmbinit() != 0)) {
        return NULL;
    }

    size_t rsz = roundupcl(sizeof(struct xrcu));
    struct xrcu* r = useal->alloc(CL, rsz, useal->ctx);
    if (unlikely(!r)) {
        return NULL;
    }
    memset(r, 0, rsz);
    r->al = *useal;
    r->slabsz = ospagesz();
    r->nleaf = nmon;
    r->nleafalloc = nmon;
    writeonce(r->rem, nmon);

    size_t leafsz = (size_t) nmon * sizeof(*r->leaf);
    r->leaf = xalloc(r, CL, leafsz);
    if (unlikely(!r->leaf)) {
        goto errfreercu;
    }
    memset(r->leaf, 0, leafsz);

    if (unlikely(tss_create(&r->key, tssdtor) != thrd_success)) {
        goto errfreeleaves;
    }

    for (u32 i = 0; i < nmon; i++) {
        r->leaf[i] = leafnew(r, i);
        if (unlikely(!r->leaf[i])) {
            r->nleaf = i;
            goto errdestroy;
        }
    }

    for (u32 i = 0; i < nmon; i++) {
        struct leaf* l = r->leaf[i];
        storerel(l->started, true);
        if (unlikely(thrd_create(&l->thread, monloop, l) != thrd_success)) {
            storerel(l->started, false);
            goto errdestroy;
        }
    }

    return r;

errdestroy:
    xrcu_destroy(r);
    return NULL;

errfreeleaves:
    xfree(r, r->leaf, leafsz);

errfreercu:
    useal->free(r, rsz, useal->ctx);
    return NULL;
}

XRCU_API void
xrcu_destroy(xrcu_t* r)
{
    if (!r) {
        return;
    }

    u32 nleaf = r->nleaf;
    struct leaf* const* leaves = r->leaf;

    for (u32 i = 0; i < nleaf; i++) {
        if (leaves[i] && loadacq(leaves[i]->started)) {
            wake(leaves[i], EVSTOP);
        }
    }
    for (u32 i = 0; i < nleaf; i++) {
        if (leaves[i] && loadacq(leaves[i]->started)) {
            thrd_join(leaves[i]->thread, NULL);
            storerel(leaves[i]->started, false);
        }
    }

    bool any;
    do {
        any = false;
        for (u32 i = 0; i < nleaf; i++) {
            any |= leafdrain(leaves[i]);
        }
    } while (any);

    for (u32 i = 0; i < nleaf; i++) {
        if (!leaves[i]) {
            continue;
        }
        struct seg* g;
        foreachseg(g, leaves[i])
        {
            u64 ready = loadacq(g->ready);
            u32 b;
            foreachbit(b, ready)
            {
                slotflush(leaves[i], g, b);
            }
        }
    }

    for (u32 i = 0; i < nleaf; i++) {
        leaffree(leaves[i]);
    }

    tss_set(r->key, NULL);
    tss_delete(r->key);
    xfree(r, r->leaf, (size_t) r->nleafalloc * sizeof(*r->leaf));
    r->al.free(r, roundupcl(sizeof(*r)), r->al.ctx);
}

XRCU_API int
xrcu_register(xrcu_t* r)
{
    if (unlikely(!r)) {
        return -1;
    }
    if (likely(tss_get(r->key) != NULL)) {
        return 0;
    }
    return rdregister(r, pickleaf(r), false) ? 0 : -1;
}

XRCU_API void
xrcu_unregister(xrcu_t* r)
{
    if (unlikely(!r)) {
        return;
    }
    struct reader* rd = tss_get(r->key);
    if (!rd || rd->mon) {
        return;
    }
    tss_set(r->key, NULL);
    teardown(rd);
}

XRCU_API void
xrcu_qs(xrcu_t* r)
{
    if (unlikely(!r)) {
        return;
    }
    struct reader* rd = tss_get(r->key);
    if (unlikely(!rd)) {
        return;
    }
    u64 nextqs = rd->lqs + 1u;
    rd->lqs = nextqs;
    sigfence();
    storerel(rd->qs, nextqs);
    sigfence();

    struct writer* w = rd->wr;
    u64 cgp = loadacq(r->cgp);
    if (unlikely((w->cur != NULL || w->inln != 0) && w->pubgp != cgp)) {
        flush(rd);
    }
}

XRCU_API void
xrcu_offline(xrcu_t* r)
{
    if (unlikely(!r)) {
        return;
    }
    struct reader* rd = tss_get(r->key);
    if (unlikely(!rd)) {
        return;
    }
    bool published = flush(rd);
    sigfence();
    rd->lqs++;
    storerel(rd->qs, rd->lqs);
    storerel(rd->on, 0);
    sigfence();
    if (unlikely(published)) {
        backpressure(rd->leaf);
    }
}

XRCU_API void
xrcu_online(xrcu_t* r)
{
    if (unlikely(!r)) {
        return;
    }
    struct reader* rd = tss_get(r->key);
    if (unlikely(!rd || rd->mon)) {
        return;
    }
    storerel(rd->on, 1);
    sigfence();
}

XRCU_API void
xrcu_flush(xrcu_t* r)
{
    if (unlikely(!r)) {
        return;
    }
    struct reader* rd = tss_get(r->key);
    if (likely(rd != NULL)) {
        flush(rd);
    }
}

XRCU_API int
xrcu_retire(xrcu_t* r, void* ptr, xrcu_reclaim_fn fn)
{
    return retire(r, ptr, (void*) (uintptr_t) fn, 0);
}

XRCU_API int
xrcu_retire_bulk(xrcu_t* r, void* ptr, xrcu_bulk_reclaim_fn fn)
{
    return retire(r, ptr, (void*) (uintptr_t) fn, 1);
}

XRCU_API int
xrcu_pin(xrcu_t* r, uint32_t slot, void* ptr)
{
    if (unlikely(!r)) {
        return -1;
    }
    struct reader* rd = tss_get(r->key);
    if (unlikely(!rd)) {
        return -1;
    }
    if (unlikely(!ptr)) {
        xrcu_unpin(r, slot);
        return 0;
    }
    _Atomic uintptr_t* h = hzat(r, rd, slot, true);
    if (unlikely(!h)) {
        return -1;
    }
    uintptr_t old = readonce(*h);
    if (unlikely(old != 0 && old != (uintptr_t) ptr)) {
        hzbump(rd);
    }
    storerel(*h, (uintptr_t) ptr);
    sigfence();
    return 0;
}

XRCU_API void
xrcu_unpin(xrcu_t* r, uint32_t slot)
{
    if (unlikely(!r)) {
        return;
    }
    struct reader* rd = tss_get(r->key);
    if (unlikely(!rd)) {
        return;
    }
    _Atomic uintptr_t* h = hzat(r, rd, slot, false);
    if (likely(h != NULL && readonce(*h) != 0)) {
        hzbump(rd);
        storerel(*h, 0);
    }
}

XRCU_API uint64_t
xrcu_reclaimed(xrcu_t const* r)
{
    if (unlikely(!r)) {
        return 0;
    }
    u32 nleaf = r->nleaf;
    struct leaf* const* leaves = r->leaf;
    u64 sum = 0;

    for (u32 i = 0; i < nleaf; i++) {
        if (leaves[i]) {
            sum += loadacq(leaves[i]->reclaimed);
        }
    }
    return sum;
}
