/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_poll.h. Everything parsed here comes from the network or from a snapshot: counts and lengths are capped. */
#include "tgl_poll.h"
#include "tgl_client.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>

/* What a poll is built from: pointers into a parsed value, an older poll or a snapshot. */
typedef struct { const uint8_t *p; size_t n; } span;
typedef struct {
    int64_t id, hash;
    int32_t total, close_date, close_period;
    unsigned flags;
    int n;
    span q, sol;
    struct { span text, data; int32_t voters; unsigned flags; } o[TGL_POLL_MAX_OPTIONS];
} draft;

static const char *str_at(const tgl_poll *p, unsigned off) { return (const char *)p + off; }
const char *tgl_poll_question(const tgl_poll *p) { return str_at(p, p->question); }
const char *tgl_poll_text(const tgl_poll *p, int i) { return i >= 0 && i < p->n ? str_at(p, p->opt[i].text) : ""; }
const uint8_t *tgl_poll_data(const tgl_poll *p, int i) { return (const uint8_t *)str_at(p, p->opt[i >= 0 && i < p->n ? i : 0].data); }
const char *tgl_poll_solution(const tgl_poll *p) { return str_at(p, p->solution); }

/* Cuts to the cap on a character boundary and stops at a NUL. */
static span clip(span s, size_t cap)
{
    const uint8_t *z = s.n ? memchr(s.p, 0, s.n) : NULL;
    if (z)
        s.n = (size_t)(z - s.p);
    if (s.n > cap) {
        s.n = cap;
        while (s.n && (s.p[s.n] & 0xc0) == 0x80)
            s.n--;
    }
    return s;
}

static tgl_poll *build(const draft *d)
{
    span q = clip(d->q, TGL_POLL_QUESTION), sol = clip(d->sol, TGL_POLL_SOLUTION), text[TGL_POLL_MAX_OPTIONS];
    size_t size, at;
    tgl_poll *p;
    int i;
    if (d->n <= 0 || d->n > TGL_POLL_MAX_OPTIONS)
        return NULL;
    size = sizeof *p + (size_t)d->n * sizeof p->opt[0] + q.n + 1 + sol.n + 1;
    for (i = 0; i < d->n; i++) {
        text[i] = clip(d->o[i].text, TGL_POLL_TEXT);
        size += text[i].n + 1 + d->o[i].data.n + 1;
    }
    if (size > UINT16_MAX || !(p = (tgl_poll *)calloc(1, size)))
        return NULL;
    p->id = d->id; p->hash = d->hash; p->size = (uint32_t)size; p->total = d->total;
    p->close_date = d->close_date; p->close_period = d->close_period;
    p->flags = (uint16_t)d->flags; p->n = (uint8_t)d->n;
    at = sizeof *p + (size_t)d->n * sizeof p->opt[0];
#define PUT(field, s) do { (field) = (uint16_t)at; if ((s).n) memcpy((char *)p + at, (s).p, (s).n); at += (s).n + 1; } while (0)
    PUT(p->question, q);
    PUT(p->solution, sol);
    for (i = 0; i < d->n; i++) {
        PUT(p->opt[i].text, text[i]);
        PUT(p->opt[i].data, d->o[i].data);
        p->opt[i].data_len = (uint8_t)d->o[i].data.n;
        p->opt[i].voters = d->o[i].voters;
        p->opt[i].flags = (uint8_t)d->o[i].flags;
    }
#undef PUT
    return p;
}

static span span_str(const char *s) { span x; x.p = (const uint8_t *)s; x.n = strlen(s); return x; }

static void draft_of(const tgl_poll *p, draft *d)
{
    int i;
    memset(d, 0, sizeof *d);
    d->id = p->id; d->hash = p->hash; d->total = p->total; d->close_date = p->close_date; d->close_period = p->close_period;
    d->flags = p->flags; d->n = p->n;
    d->q = span_str(tgl_poll_question(p));
    d->sol = span_str(tgl_poll_solution(p));
    for (i = 0; i < p->n; i++) {
        d->o[i].text = span_str(tgl_poll_text(p, i));
        d->o[i].data.p = tgl_poll_data(p, i);
        d->o[i].data.n = p->opt[i].data_len;
        d->o[i].voters = p->opt[i].voters;
        d->o[i].flags = p->opt[i].flags;
    }
}

tgl_poll *tgl_poll_dup(const tgl_poll *p)
{
    tgl_poll *d = p ? (tgl_poll *)malloc(p->size) : NULL;
    if (d)
        memcpy(d, p, p->size);
    return d;
}

int tgl_poll_equal(const tgl_poll *a, const tgl_poll *b)
{
    if (!a || !b)
        return a == b;
    return a->size == b->size && memcmp(a, b, a->size) == 0;
}

static int flag(const tgl_value *o, const char *k)
{
    const tgl_value *v = tgl_get(o, k);
    return v && v->i;
}

static int32_t count_of(const tgl_value *v, int32_t none)
{
    return v && v->kind == TGL_V_INT && v->i >= 0 && v->i < INT_MAX ? (int32_t)v->i : none;
}

static span bytes_of(const tgl_value *v)
{
    span s = { NULL, 0 };
    if (v && v->kind == TGL_V_BYTES) { s.p = v->bytes; s.n = v->nbytes; }
    return s;
}

static size_t items(const tgl_value *v, size_t cap)
{
    return v && v->kind == TGL_V_VECTOR && v->items ? (v->count < cap ? v->count : cap) : 0;
}

/* Poll -> the definition of d (results cleared). Options without a usable identifier are dropped. */
static int read_def(const tgl_value *poll, draft *d)
{
    static const struct { const char *name; unsigned bit; } bits[] = {
        { "closed", TGL_POLL_CLOSED }, { "public_voters", TGL_POLL_PUBLIC }, { "multiple_choice", TGL_POLL_MULTIPLE },
        { "quiz", TGL_POLL_QUIZ }, { "revoting_disabled", TGL_POLL_NO_REVOTE }, { "hide_results_until_close", TGL_POLL_HIDE_RESULTS },
    };
    const tgl_value *id = tgl_get(poll, "id"), *hash = tgl_get(poll, "hash"), *vec = tgl_get(poll, "answers");
    size_t i, n = items(vec, 256);
    if (!id || !id->i)
        return 0;
    memset(d, 0, sizeof *d);
    d->id = id->i;
    d->hash = hash ? hash->i : 0;
    d->total = -1;
    for (i = 0; i < sizeof bits / sizeof bits[0]; i++)
        if (flag(poll, bits[i].name))
            d->flags |= bits[i].bit;
    d->close_date = count_of(tgl_get(poll, "close_date"), 0);
    d->close_period = count_of(tgl_get(poll, "close_period"), 0);
    d->q = bytes_of(tgl_get(poll, "question.text"));
    for (i = 0; i < n && d->n < TGL_POLL_MAX_OPTIONS; i++) {
        span data = bytes_of(tgl_get(vec->items[i], "option"));
        if (!data.n || data.n > TGL_POLL_DATA)
            continue;
        d->o[d->n].data = data;
        d->o[d->n].text = bytes_of(tgl_get(vec->items[i], "text.text"));
        d->o[d->n].voters = -1;
        d->n++;
    }
    return d->n > 0;
}

static int same_data(span a, span b) { return a.n == b.n && (!a.n || memcmp(a.p, b.p, a.n) == 0); }

static void apply_results(draft *d, const tgl_value *r)
{
    const tgl_value *vec = tgl_get(r, "results"), *sol = tgl_get(r, "solution");
    int min = flag(r, "min"), i;
    size_t k, n = items(vec, 256);
    int32_t total = count_of(tgl_get(r, "total_voters"), -1);
    if (!r)
        return;
    d->flags = (d->flags & ~(unsigned)TGL_POLL_MIN) | (min ? TGL_POLL_MIN : 0);
    if (total >= 0)
        d->total = total;
    if (!n && !min)                             /* nothing voted, or hidden: no counts and no choice of ours */
        for (i = 0; i < d->n; i++) {
            d->o[i].voters = d->total == 0 ? 0 : -1;
            d->o[i].flags &= ~(unsigned)TGL_POLL_CHOSEN;
        }
    for (k = 0; k < n; k++) {
        const tgl_value *e = vec->items[k];
        span data = bytes_of(tgl_get(e, "option"));
        for (i = 0; i < d->n; i++) {
            if (!same_data(data, d->o[i].data))
                continue;
            d->o[i].voters = count_of(tgl_get(e, "voters"), 0);
            if (!min)
                d->o[i].flags = 0;
            if (flag(e, "chosen"))
                d->o[i].flags |= TGL_POLL_CHOSEN;
            if (flag(e, "correct"))
                d->o[i].flags |= TGL_POLL_CORRECT;
        }
    }
    if (sol && sol->kind == TGL_V_BYTES)
        d->sol = bytes_of(sol);
}

tgl_poll *tgl_poll_parse(const tgl_value *media)
{
    draft *d;
    tgl_poll *p = NULL;
    if (!media || !media->name || strcmp(media->name, "messageMediaPoll") != 0 || !(d = (draft *)malloc(sizeof *d)))
        return NULL;
    if (read_def(tgl_get(media, "poll"), d)) {
        apply_results(d, tgl_get(media, "results"));
        p = build(d);
    }
    free(d);
    return p;
}

tgl_poll *tgl_poll_update(const tgl_poll *old, const tgl_value *poll, const tgl_value *results)
{
    draft *d = (draft *)malloc(2 * sizeof *d), *was;
    tgl_poll *p = NULL;
    int i, k;
    if (!d)
        return NULL;
    was = d + 1;
    if (old)
        draft_of(old, was);
    if (poll && read_def(poll, d)) {
        /* a new definition: the counts and our choice of the options that stay come along */
        if (old && old->id == d->id) {
            d->total = was->total;
            d->sol = was->sol;
            d->flags |= was->flags & TGL_POLL_MIN;
            for (i = 0; i < d->n; i++)
                for (k = 0; k < was->n; k++)
                    if (same_data(d->o[i].data, was->o[k].data)) {
                        d->o[i].voters = was->o[k].voters;
                        d->o[i].flags = was->o[k].flags;
                    }
        }
    } else if (old) {
        *d = *was;
    } else {
        free(d);
        return NULL;
    }
    apply_results(d, results);
    p = build(d);
    free(d);
    return p;
}

tgl_poll *tgl_poll_keep_mine(tgl_poll *fresh, const tgl_poll *old)
{
    draft *d;
    tgl_poll *p;
    int i, k;
    if (!fresh || !old || fresh->id != old->id || !(fresh->flags & TGL_POLL_MIN) || !(d = (draft *)malloc(sizeof *d)))
        return fresh;
    draft_of(fresh, d);
    for (i = 0; i < d->n; i++)
        for (k = 0; k < old->n; k++) {
            span o;
            o.p = tgl_poll_data(old, k); o.n = old->opt[k].data_len;
            if (same_data(d->o[i].data, o))
                d->o[i].flags |= old->opt[k].flags;
        }
    if (!d->sol.n)
        d->sol = span_str(tgl_poll_solution(old));
    p = build(d);
    free(d);
    if (!p)
        return fresh;
    free(fresh);
    return p;
}

unsigned tgl_poll_chosen(const tgl_poll *p)
{
    unsigned m = 0;
    int i;
    for (i = 0; p && i < p->n; i++)
        if (p->opt[i].flags & TGL_POLL_CHOSEN)
            m |= 1u << i;
    return m;
}

static int open_now(const tgl_poll *p, int64_t now)
{
    return p && !(p->flags & TGL_POLL_CLOSED) && (!p->close_date || now < p->close_date);
}

int tgl_poll_can_vote(const tgl_poll *p, int64_t now) { return open_now(p, now) && !tgl_poll_chosen(p); }

int tgl_poll_can_retract(const tgl_poll *p, int64_t now)
{
    return open_now(p, now) && tgl_poll_chosen(p) && !(p->flags & (TGL_POLL_QUIZ | TGL_POLL_NO_REVOTE));
}

int tgl_poll_shows_results(const tgl_poll *p)
{
    int i;
    if (!p || (!(p->flags & TGL_POLL_CLOSED) && (!tgl_poll_chosen(p) || (p->flags & TGL_POLL_HIDE_RESULTS))))
        return 0;
    for (i = 0; i < p->n; i++)
        if (p->opt[i].voters < 0)
            return 0;
    return 1;
}

tgl_poll *tgl_poll_choose(const tgl_poll *p, unsigned mask, int64_t now)
{
    tgl_poll *x;
    unsigned had = tgl_poll_chosen(p);
    int i;
    if (!open_now(p, now) || (p->n < 32 && mask >> p->n))
        return NULL;
    if (mask ? (had != 0 || (!(p->flags & TGL_POLL_MULTIPLE) && (mask & (mask - 1)))) : !tgl_poll_can_retract(p, now))
        return NULL;
    if (!(x = tgl_poll_dup(p)))
        return NULL;
    for (i = 0; i < x->n; i++) {
        int on = (mask >> i) & 1, was = (had >> i) & 1;
        if (x->opt[i].voters >= 0 && on != was) {
            if (on && x->opt[i].voters < INT_MAX)
                x->opt[i].voters++;
            else if (!on && x->opt[i].voters > 0)
                x->opt[i].voters--;
        }
        x->opt[i].flags = (uint8_t)((x->opt[i].flags & ~TGL_POLL_CHOSEN) | (on ? TGL_POLL_CHOSEN : 0));
    }
    if (x->total >= 0 && !had != !mask) {
        if (mask && x->total < INT_MAX)
            x->total++;
        else if (!mask && x->total > 0)
            x->total--;
    }
    return x;
}

void tgl_poll_percents(const tgl_poll *p, int *out)
{
    int64_t sum = 0, rem[TGL_POLL_MAX_OPTIONS];
    int i, k, left = 100, done[TGL_POLL_MAX_OPTIONS];
    if (!p || !out)
        return;
    for (i = 0; i < p->n; i++)
        sum += p->opt[i].voters > 0 ? p->opt[i].voters : 0;
    if (p->flags & TGL_POLL_MULTIPLE) {
        int64_t of = p->total > 0 ? p->total : sum;
        for (i = 0; i < p->n; i++) {
            int64_t v = p->opt[i].voters > 0 ? p->opt[i].voters : 0;
            out[i] = of > 0 ? (int)((v * 200 + of) / (2 * of)) : 0;
            if (out[i] > 100)
                out[i] = 100;
        }
        return;
    }
    for (i = 0; i < p->n; i++) {
        int64_t v = p->opt[i].voters > 0 ? p->opt[i].voters : 0;
        out[i] = sum > 0 ? (int)(v * 100 / sum) : 0;
        rem[i] = sum > 0 ? v * 100 % sum : 0;
        done[i] = rem[i] == 0;
        left -= out[i];
    }
    /* largest remainder, all the options with the same count at once or none of them */
    while (sum > 0 && left > 0) {
        int best = -1, same = 0;
        for (i = 0; i < p->n; i++)
            if (!done[i] && (best < 0 || rem[i] > rem[best]))
                best = i;
        if (best < 0)
            break;
        for (k = 0; k < p->n; k++)
            if (!done[k] && p->opt[k].voters == p->opt[best].voters)
                same++;
        for (k = 0; k < p->n; k++)
            if (!done[k] && p->opt[k].voters == p->opt[best].voters) {
                done[k] = 1;
                if (same <= left)
                    out[k]++;
            }
        if (same <= left)
            left -= same;
    }
}

/* ---- snapshot: little endian, id hash total close_date close_period flags n, question, solution, then per option
 * voters flags data text ---- */

typedef struct { uint8_t *p; size_t n; } wr;
static void wn(wr *w, uint64_t v, int bytes)
{
    int i;
    for (i = 0; i < bytes; i++, w->n++)
        if (w->p)
            w->p[w->n] = (uint8_t)(v >> (8 * i));
}
static void ws(wr *w, const void *s, size_t n, int lenbytes)
{
    wn(w, n, lenbytes);
    if (w->p && n)
        memcpy(w->p + w->n, s, n);
    w->n += n;
}

size_t tgl_poll_pack(const tgl_poll *p, uint8_t *out)
{
    wr w;
    int i;
    w.p = out; w.n = 0;
    if (!p)
        return 0;
    wn(&w, (uint64_t)p->id, 8); wn(&w, (uint64_t)p->hash, 8);
    wn(&w, (uint32_t)p->total, 4); wn(&w, (uint32_t)p->close_date, 4); wn(&w, (uint32_t)p->close_period, 4);
    wn(&w, p->flags, 2); wn(&w, p->n, 1);
    ws(&w, tgl_poll_question(p), strlen(tgl_poll_question(p)), 2);
    ws(&w, tgl_poll_solution(p), strlen(tgl_poll_solution(p)), 2);
    for (i = 0; i < p->n; i++) {
        wn(&w, (uint32_t)p->opt[i].voters, 4); wn(&w, p->opt[i].flags, 1);
        ws(&w, tgl_poll_data(p, i), p->opt[i].data_len, 1);
        ws(&w, tgl_poll_text(p, i), strlen(tgl_poll_text(p, i)), 2);
    }
    return w.n;
}

typedef struct { const uint8_t *p; size_t n, at; int bad; } rd;
static uint64_t rn(rd *r, int bytes)
{
    uint64_t v = 0;
    int i;
    if (r->bad || (size_t)bytes > r->n - r->at) { r->bad = 1; return 0; }
    for (i = 0; i < bytes; i++)
        v |= (uint64_t)r->p[r->at++] << (8 * i);
    return v;
}
static span rs(rd *r, int lenbytes, size_t cap)
{
    span s = { NULL, 0 };
    size_t n = (size_t)rn(r, lenbytes);
    if (r->bad || n > cap || n > r->n - r->at) { r->bad = 1; return s; }
    s.p = r->p + r->at; s.n = n;
    r->at += n;
    return s;
}

tgl_poll *tgl_poll_unpack(const uint8_t *b, size_t n, int *bad)
{
    rd r;
    draft *d;
    tgl_poll *p = NULL;
    int i;
    *bad = 0;
    if (!n)
        return NULL;
    r.p = b; r.n = n; r.at = 0; r.bad = !b;
    if (!(d = (draft *)calloc(1, sizeof *d))) { *bad = 1; return NULL; }
    d->id = (int64_t)rn(&r, 8); d->hash = (int64_t)rn(&r, 8);
    d->total = (int32_t)rn(&r, 4); d->close_date = (int32_t)rn(&r, 4); d->close_period = (int32_t)rn(&r, 4);
    d->flags = (unsigned)rn(&r, 2); d->n = (int)rn(&r, 1);
    d->q = rs(&r, 2, TGL_POLL_QUESTION);
    d->sol = rs(&r, 2, TGL_POLL_SOLUTION);
    if (!d->id || d->total < -1 || d->close_date < 0 || d->close_period < 0 || (d->flags & ~(unsigned)TGL_POLL_FLAGS) ||
        d->n < 1 || d->n > TGL_POLL_MAX_OPTIONS)
        r.bad = 1;
    for (i = 0; !r.bad && i < d->n; i++) {
        d->o[i].voters = (int32_t)rn(&r, 4);
        d->o[i].flags = (unsigned)rn(&r, 1);
        d->o[i].data = rs(&r, 1, TGL_POLL_DATA);
        d->o[i].text = rs(&r, 2, TGL_POLL_TEXT);
        if (d->o[i].voters < -1 || (d->o[i].flags & ~3u) || !d->o[i].data.n)
            r.bad = 1;
    }
    if (!r.bad && r.at == n)
        p = build(d);
    free(d);
    *bad = !p;
    return p;
}
