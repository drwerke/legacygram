/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* core/tgl_fmt.c and core/tgl_react.c: bounds, overlaps and surrogate pairs, markers, edits, the flat forms, fuzz and timing. */
#include "tgl_fmt.h"
#include "tgl_react.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint32_t rnd(void)
{
    static uint32_t x = 0x9E3779B9u;                    /* reproducible */
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return x;
}

static tgl_fmt_ent ent(int type, uint32_t off, uint32_t len)
{
    tgl_fmt_ent e;
    memset(&e, 0, sizeof e);
    e.type = (uint8_t)type; e.off = off; e.len = len;
    return e;
}

/* Every entry inside the text, none empty, none splitting a surrogate pair. */
static int valid(const tgl_fmt *f, const char *text)
{
    uint32_t i, n = tgl_fmt_units(text, strlen(text)), u = 0;
    static uint8_t low[70000];
    const unsigned char *p = (const unsigned char *)text;
    if (!f) return 1;
    memset(low, 0, sizeof low);
    while (*p && u < 60000) {
        if (*p >= 0xF0) { low[u + 1] = 1; u += 2; p += 4; }
        else { u++; p += *p >= 0xE0 ? 3 : *p >= 0xC0 ? 2 : 1; }
    }
    if (f->n > TGL_FMT_MAX) return 0;
    for (i = 0; i < f->n; i++) {
        const tgl_fmt_ent *e = &f->e[i];
        if (!e->len || e->off >= n || e->len > n - e->off) return 0;
        if (low[e->off] || low[e->off + e->len]) return 0;
        if (strlen(tgl_fmt_str(f, i)) != e->slen) return 0;
    }
    return 1;
}

static void test_make(void)
{
    const char *text = "a\xF0\x9F\x98\x80" "bc";                /* a, one emoji (2 units), b, c: 5 units */
    tgl_fmt_ent l[6];
    const char *s[6] = {0};
    tgl_fmt *f, *g;
    CHECK(tgl_fmt_units(text, strlen(text)) == 5);
    l[0] = ent(TGL_FMT_BOLD, 2, 1);                             /* inside the pair: widened to it */
    l[1] = ent(TGL_FMT_ITALIC, 3, 100);                         /* clipped */
    l[2] = ent(TGL_FMT_CODE, 5, 1);                             /* outside: dropped */
    l[3] = ent(TGL_FMT_STRIKE, 1, 0);                           /* empty */
    l[4] = ent(99, 0, 1);                                       /* unknown */
    l[5] = ent(TGL_FMT_UNDERLINE, 0xFFFFFFFFu, 0xFFFFFFFFu);
    f = tgl_fmt_make(l, s, 6, text);
    CHECK(f && f->n == 2 && valid(f, text));
    CHECK(f && f->e[0].type == TGL_FMT_BOLD && f->e[0].off == 1 && f->e[0].len == 2);
    CHECK(f && f->e[1].off == 3 && f->e[1].len == 2);
    g = tgl_fmt_dup(f);
    CHECK(tgl_fmt_equal(f, g) && !tgl_fmt_equal(f, NULL) && tgl_fmt_equal(NULL, NULL));
    free(f); free(g);
    CHECK(tgl_fmt_make(l, s, 0, text) == NULL);
    CHECK(tgl_fmt_make(l, s, 2, "") == NULL);
}

static void test_markers(void)
{
    static const struct { const char *in, *out; int n; } T[] = {
        { "**bold**", "bold", 1 }, { "a __it__ and `co de`.", "a it and co de.", 2 },
        { "http://x.org/a__b__c", "http://x.org/a__b__c", 0 }, { "__init__.py", "__init__.py", 0 },
        { "** spaced **", "** spaced **", 0 }, { "`**not bold**`", "**not bold**", 1 }, { "2**10 and 3**5", "2**10 and 3**5", 0 },
        { "**", "**", 0 }, { "", "", 0 }, { "`", "`", 0 }, { "**\xF0\x9F\x98\x80**", "\xF0\x9F\x98\x80", 1 },
    };
    size_t i;
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        tgl_fmt *f = NULL;
        char *o = tgl_fmt_markers(T[i].in, &f);
        int ok = o && !strcmp(o, T[i].out) && (int)(f ? f->n : 0) == T[i].n && valid(f, o);
        if (!ok) printf("marker case %zu: \"%s\" -> \"%s\" (%u)\n", i, T[i].in, o ? o : "?", f ? f->n : 0);
        CHECK(ok);
        free(o); free(f);
    }
}

static tgl_fmt *one(int type, uint32_t off, uint32_t len, const char *text)
{
    tgl_fmt_ent e = ent(type, off, len);
    const char *s = NULL;
    return tgl_fmt_make(&e, &s, 1, text);
}

static void test_adjust(void)
{
    const char *old = "one two three";
    static const struct { const char *now; uint32_t off, len; } T[] = {
        { "one two three", 4, 3 },          /* unchanged */
        { "ONE! two three", 5, 3 },         /* typed before */
        { "one two four", 4, 3 },           /* typed after */
        { "one twXXo three", 4, 5 },        /* typed inside: grows */
        { "three, one two", 11, 3 },        /* moved: followed */
    };
    size_t i;
    tgl_fmt *f = one(TGL_FMT_BOLD, 4, 3, old), *g;
    for (i = 0; i < sizeof T / sizeof T[0]; i++) {
        g = tgl_fmt_adjust(f, old, T[i].now);
        int ok = g && g->n == 1 && g->e[0].off == T[i].off && g->e[0].len == T[i].len && valid(g, T[i].now);
        if (!ok) printf("adjust case %zu: %u+%u\n", i, g ? g->e[0].off : 0, g ? g->e[0].len : 0);
        CHECK(ok);
        free(g);
    }
    CHECK(tgl_fmt_adjust(f, old, "one three") == NULL);         /* the formatted word is gone */
    CHECK(tgl_fmt_adjust(f, old, "") == NULL);
    CHECK(tgl_fmt_adjust(NULL, old, "x") == NULL);
    g = tgl_fmt_merge(f, f, 0, old);
    CHECK(valid(g, old));
    free(g); free(f);
    f = one(TGL_FMT_SPOILER, 4, 3, old);
    {
        char *m = tgl_fmt_mask(old, f);
        CHECK(m && !strcmp(m, "one \xE2\x96\x92\xE2\x96\x92\xE2\x96\x92 three"));
        free(m);
    }
    free(f);
    f = one(TGL_FMT_BOLD, 4, 3, old);
    CHECK(tgl_fmt_mask(old, f) == NULL && tgl_fmt_mask(old, NULL) == NULL);
    free(f);
}

static void random_text(char *o, size_t max)
{
    static const char *const P[] = { "a", "b", " ", " ", "*", "*", "_", "`", ".", "\n", "\xC3\xA8", "\xE2\x80\x8F", "\xF0\x9F\x98\x80" };
    size_t n = 0, want = rnd() % (max - 5);
    while (n < want) {
        const char *p = P[rnd() % (sizeof P / sizeof P[0])];
        memcpy(o + n, p, strlen(p));
        n += strlen(p);
    }
    o[n] = 0;
}

static void test_fuzz(void)
{
    int it;
    for (it = 0; it < 20000; it++) {
        char a[200], b[200], *m;
        tgl_fmt_ent l[120];
        const char *s[120];
        tgl_fmt *f, *g, *h;
        size_t i, n = rnd() % 120, size;
        uint8_t *p;
        int bad = 0;
        random_text(a, sizeof a);
        random_text(b, sizeof b);
        for (i = 0; i < n; i++) {
            l[i] = ent((int)(rnd() % (TGL_FMT_TYPES + 3)), rnd() % 3 ? rnd() % 80 : rnd(), rnd() % 3 ? rnd() % 40 : rnd());
            l[i].id = rnd();
            s[i] = rnd() % 3 ? NULL : "http://example.com/x";
        }
        f = tgl_fmt_make(l, s, n, a);
        CHECK(valid(f, a));
        g = tgl_fmt_adjust(f, a, b);
        CHECK(valid(g, b));
        h = tgl_fmt_merge(f, g, rnd() % 50, a);
        CHECK(valid(h, a));
        free(h); free(g);
        m = tgl_fmt_mask(a, f);
        free(m);
        m = tgl_fmt_markers(a, &g);
        CHECK(m && valid(g, m));
        free(m); free(g);
        size = tgl_fmt_pack(f, NULL);
        p = (uint8_t *)malloc(size ? size : 1);
        CHECK(tgl_fmt_pack(f, p) == size);
        g = tgl_fmt_unpack(p, size, a, &bad);
        CHECK(!bad && tgl_fmt_equal(f, g));
        free(g);
        for (i = 0; size && i < 8; i++) p[rnd() % size] ^= (uint8_t)(1u << (rnd() % 8));
        g = tgl_fmt_unpack(p, size ? rnd() % (size + 1) : 0, rnd() % 2 ? a : b, &bad);
        CHECK(valid(g, a) || valid(g, b));
        free(g); free(p); free(f);
        if (fails) return;
    }
}

static void test_react(void)
{
    tgl_react *x, *y, *z;
    uint8_t buf[4096], junk[200];
    size_t n;
    int changed = 0, bad = 0, it;
    x = tgl_react_toggle(NULL, "\xF0\x9F\x91\x8D", &changed);
    CHECK(changed && x && x->n == 1 && x->r[0].mine && x->r[0].count == 1);
    y = tgl_react_toggle(x, "\xE2\x9D\xA4", &changed);          /* a second one replaces the first */
    CHECK(changed && y && y->n == 1 && !strcmp(y->r[0].emoji, "\xE2\x9D\xA4"));
    z = tgl_react_toggle(y, "\xE2\x9D\xA4", &changed);          /* ours tapped again: gone */
    CHECK(changed && z == NULL);
    n = tgl_react_pack(y, NULL);
    CHECK(n && n <= sizeof buf && tgl_react_pack(y, buf) == n);
    z = tgl_react_unpack(buf, n, &bad);
    CHECK(!bad && tgl_react_equal(y, z));
    free(z);
    z = tgl_react_dup(x);
    CHECK(tgl_react_equal(x, z) && !tgl_react_equal(x, y));
    free(z); free(x); free(y);
    x = tgl_react_toggle(NULL, "", &changed);
    CHECK(!changed && !x);
    for (it = 0; it < 50000; it++) {
        size_t i, len = rnd() % sizeof junk;
        for (i = 0; i < len; i++) junk[i] = (uint8_t)(rnd() % (i < 8 ? 6 : 256));
        x = tgl_react_unpack(junk, len, &bad);
        if (x) { CHECK(x->n <= TGL_REACT_MAX); free(x); }
    }
}

/* Cost per message of what is done for every bubble. A 3GS is some tens of times slower than the PC (and ASan slows this run). */
static void timing(void)
{
    char a[4200];
    tgl_fmt_ent l[TGL_FMT_MAX];
    const char *s[TGL_FMT_MAX] = {0};
    clock_t t0;
    int it, i;
    for (i = 0; i < 4096; i++) a[i] = i % 7 == 6 ? ' ' : 'a';
    a[4096] = 0;
    for (i = 0; i < TGL_FMT_MAX; i++) l[i] = ent(TGL_FMT_BOLD + i % 8, (uint32_t)i * 40, 20);
    t0 = clock();
    for (it = 0; it < 200; it++) {
        tgl_fmt *f = tgl_fmt_make(l, s, TGL_FMT_MAX, a);
        CHECK(f != NULL);
        free(f);
    }
    printf("fmt: 100 entities on 4096 units, %.3f ms each on this PC\n", (double)(clock() - t0) * 1000 / CLOCKS_PER_SEC / 200);
}

int main(void)
{
    test_make();
    test_markers();
    test_adjust();
    test_fuzz();
    test_react();
    timing();
    printf("fmt: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
