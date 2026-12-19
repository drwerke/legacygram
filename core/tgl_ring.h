/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Lock-free single-producer / single-consumer ring of int16 samples: the bridge between the audio thread (a render or capture
 * callback that must never block) and the client thread. Free-running 32-bit counters, power-of-two capacity, acquire / release
 * ordering (correct on ARMv7, which reorders). Exactly ONE thread may call write(), exactly ONE other thread read() / skip();
 * avail() and space() are safe from both. Nothing here allocates after init, takes a lock or logs. */
#ifndef TGL_RING_H
#define TGL_RING_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    int16_t *buf;
    uint32_t cap, mask;
    uint32_t head;      /* written by the producer */
    uint32_t tail;      /* written by the consumer */
} tgl_ring;

static inline int tgl_ring_init(tgl_ring *r, uint32_t cap_pow2)
{
    memset(r, 0, sizeof *r);
    if (cap_pow2 < 2 || (cap_pow2 & (cap_pow2 - 1))) return -1;
    r->buf = (int16_t *)calloc(cap_pow2, sizeof(int16_t));
    if (!r->buf) return -1;
    r->cap = cap_pow2; r->mask = cap_pow2 - 1;
    return 0;
}
static inline void tgl_ring_free(tgl_ring *r) { free(r->buf); memset(r, 0, sizeof *r); }
/* Not thread safe: only while no thread uses the ring. */
static inline void tgl_ring_reset(tgl_ring *r) { r->head = r->tail = 0; if (r->buf) memset(r->buf, 0, r->cap * sizeof(int16_t)); }

static inline uint32_t tgl_ring_avail(const tgl_ring *r)
{
    uint32_t h = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE), t = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE);
    return h - t;
}
static inline uint32_t tgl_ring_space(const tgl_ring *r) { return r->cap - tgl_ring_avail(r); }

/* Producer: copies as many of the n samples as fit; returns how many were taken (the rest is dropped by the caller's choice). */
static inline uint32_t tgl_ring_write(tgl_ring *r, const int16_t *src, uint32_t n)
{
    uint32_t h = r->head, t = __atomic_load_n(&r->tail, __ATOMIC_ACQUIRE), space = r->cap - (h - t), i;
    if (n > space) n = space;
    for (i = 0; i < n; i++) r->buf[(h + i) & r->mask] = src[i];
    __atomic_store_n(&r->head, h + n, __ATOMIC_RELEASE);
    return n;
}
/* Consumer: copies up to n samples out; returns how many. */
static inline uint32_t tgl_ring_read(tgl_ring *r, int16_t *dst, uint32_t n)
{
    uint32_t t = r->tail, h = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE), have = h - t, i;
    if (n > have) n = have;
    for (i = 0; i < n; i++) dst[i] = r->buf[(t + i) & r->mask];
    __atomic_store_n(&r->tail, t + n, __ATOMIC_RELEASE);
    return n;
}
/* Consumer: throws away up to n samples (oldest first). */
static inline uint32_t tgl_ring_skip(tgl_ring *r, uint32_t n)
{
    uint32_t t = r->tail, h = __atomic_load_n(&r->head, __ATOMIC_ACQUIRE), have = h - t;
    if (n > have) n = have;
    __atomic_store_n(&r->tail, t + n, __ATOMIC_RELEASE);
    return n;
}
#endif
