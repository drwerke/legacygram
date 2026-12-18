/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* test_emoji.c: host test of core/tgl_emoji.c.
 * Build (see docs/EMOJI.md):
 *   gcc -std=c99 -g -fsanitize=address,undefined -Icore tests/test_emoji.c core/tgl_emoji.c core/tgl_emoji_data.c -o build/emoji/test_emoji
 * Run: build/emoji/test_emoji [path/to/emoji-test.txt]   (default toolchain/dl-unicode/emoji-test.txt) */
#include "tgl_emoji.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

/* UTF-8 of a list of code points, 0 terminated. */
static size_t u8(char *o, const unsigned *cp)
{
    size_t n = 0;
    for (; *cp; cp++) {
        unsigned c = *cp;
        if (c < 0x80) o[n++] = (char)c;
        else if (c < 0x800) { o[n++] = (char)(0xC0 | (c >> 6)); o[n++] = (char)(0x80 | (c & 63)); }
        else if (c < 0x10000) { o[n++] = (char)(0xE0 | (c >> 12)); o[n++] = (char)(0x80 | ((c >> 6) & 63)); o[n++] = (char)(0x80 | (c & 63)); }
        else { o[n++] = (char)(0xF0 | (c >> 18)); o[n++] = (char)(0x80 | ((c >> 12) & 63)); o[n++] = (char)(0x80 | ((c >> 6) & 63)); o[n++] = (char)(0x80 | (c & 63)); }
    }
    return n;
}

static size_t u16(uint16_t *o, const unsigned *cp)
{
    size_t n = 0;
    for (; *cp; cp++) {
        unsigned c = *cp;
        if (c < 0x10000) o[n++] = (uint16_t)c;
        else { c -= 0x10000; o[n++] = (uint16_t)(0xD800 + (c >> 10)); o[n++] = (uint16_t)(0xDC00 + (c & 0x3FF)); }
    }
    return n;
}

/* Scans a code point list and returns the cluster count; first cluster in *c0. Checks UTF-8 == UTF-16 results. */
static size_t scan(const unsigned *cp, tgl_emoji_cluster *c0, size_t *bytes)
{
    char b[512];
    uint16_t w[512];
    tgl_emoji_cluster a[40], v[40];
    size_t nb = u8(b, cp), nw = u16(w, cp), na, nv, i;
    int more;
    na = tgl_emoji_scan_utf8(b, nb, a, 40, &more);
    nv = tgl_emoji_scan_utf16(w, nw, v, 40, &more);
    CHECK(na == nv);
    for (i = 0; i < na && i < nv; i++)
        CHECK(a[i].cls == v[i].cls && a[i].flags == v[i].flags && a[i].page == v[i].page && a[i].cell == v[i].cell);
    if (na) *c0 = a[0];
    if (bytes) *bytes = nb;
    return na;
}

#define S(...) ((const unsigned[]){__VA_ARGS__, 0})

static void test_basic(void)
{
    tgl_emoji_cluster c;
    size_t nb;
    CHECK(scan(S('h', 'e', 'l', 'l', 'o', ' ', '1', '2', '#', '*'), &c, &nb) == 0);
    CHECK(scan(S(0xA9), &c, &nb) == 0);                                  /* text-style (c) stays text */
    CHECK(scan(S(0x2764), &c, &nb) == 0);                                /* text-style heart */
    CHECK(scan(S(0x2764, 0xFE0E), &c, &nb) == 0);                        /* explicit text style */
    CHECK(scan(S(0x231A, 0xFE0E), &c, &nb) == 0);
    CHECK(scan(S(0xA9, 0xFE0F), &c, &nb) == 1 && c.cls == TGL_EMOJI_NATIVE);
    CHECK(scan(S(0x2764, 0xFE0F), &c, &nb) == 1 && c.cls == TGL_EMOJI_NATIVE);
    CHECK(scan(S(0x1F604), &c, &nb) == 1 && c.cls == TGL_EMOJI_NATIVE);  /* grinning with smiling eyes: Unicode 6.0 */
    CHECK(scan(S(0x1F600), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE && (c.flags & TGL_EMOJI_F_PROBE));
    CHECK(scan(S(0x1F923), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE && (c.flags & TGL_EMOJI_F_HAS_IMAGE) && !(c.flags & TGL_EMOJI_F_PROBE));
    CHECK(scan(S('a', 0x1F923, 'b', 0x1F923), &c, &nb) == 2 && c.off == 1 && c.len == 4);
}

static void test_sequences(void)
{
    tgl_emoji_cluster c;
    size_t nb;
    CHECK(scan(S(0x1F44D), &c, &nb) == 1 && c.cls == TGL_EMOJI_NATIVE);
    CHECK(scan(S(0x1F44D, 0x1F3FD), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE && c.len == 8);   /* skin tone */
    CHECK(scan(S(0x261D, 0x1F3FD), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE);                  /* text-default base + tone */
    CHECK(scan(S(0x1F468, 0x200D, 0x1F469, 0x200D, 0x1F467, 0x200D, 0x1F466), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE && c.len == nb);
    CHECK(scan(S(0x1F3F3, 0xFE0F, 0x200D, 0x1F308), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE && c.len == nb);
    CHECK(scan(S(0x1F3F3, 0x200D, 0x1F308), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE);          /* unqualified spelling */
    CHECK(scan(S(0x1F469, 0x1F3FD, 0x200D, 0x2695, 0xFE0F), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE && c.len == nb);
    CHECK(scan(S(0x1F9D1, 0x200D, 0x1F91D, 0x200D, 0x1F9D1), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE);
    /* flags */
    CHECK(scan(S(0x1F1EE, 0x1F1F9), &c, &nb) == 1 && c.cls == TGL_EMOJI_NATIVE);                 /* IT: one of the ten */
    CHECK(scan(S(0x1F1E8, 0x1F1ED), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE);                  /* CH */
    CHECK(scan(S(0x1F1EE), &c, &nb) == 0);                                                      /* lone indicator */
    CHECK(scan(S(0x1F1EE, 0x1F1F9, 0x1F1E8), &c, &nb) == 1 && c.len == 8);                      /* pair + stray */
    CHECK(scan(S(0x1F1FF, 0x1F1FF), &c, &nb) == 0);                                             /* not a real flag */
    CHECK(scan(S(0x1F3F4, 0xE0067, 0xE0062, 0xE0065, 0xE006E, 0xE0067, 0xE007F), &c, &nb) == 1 && c.cls == TGL_EMOJI_IMAGE && c.len == nb);
    CHECK(scan(S(0x1F3F4, 0xE0067, 0xE0062), &c, &nb) == 1 && c.len == 4);                      /* unterminated tags are not taken */
    /* keycaps */
    CHECK(scan(S('1', 0xFE0F, 0x20E3), &c, &nb) == 1 && c.cls == TGL_EMOJI_NATIVE && c.len == 7);
    CHECK(scan(S('#', 0x20E3), &c, &nb) == 1 && c.cls == TGL_EMOJI_NATIVE);
    CHECK(scan(S('1', 0xFE0F), &c, &nb) == 0);
    CHECK(scan(S('1', ' ', 0x20E3), &c, &nb) == 0);
    /* dangling ZWJ is not part of the cluster; a ZWJ after text-style does not make a cluster */
    CHECK(scan(S(0x1F468, 0x200D), &c, &nb) == 1 && c.len == 4);
    CHECK(scan(S(0xA9, 0x200D, 'a'), &c, &nb) == 0);
    CHECK(scan(S(0x1F3FD), &c, &nb) == 1);                                                      /* lone tone swatch */
}

static void test_simplify(void)
{
    tgl_emoji_cluster c;
    size_t nb;
    /* thumbs-up ZWJ rocket does not exist: keep the thumbs up, drawn by the system */
    CHECK(scan(S(0x1F44D, 0x200D, 0x1F680), &c, &nb) == 1 && c.cls == TGL_EMOJI_SIMPLIFIED && c.keep == 4 && c.len == 11 &&
          (c.flags & TGL_EMOJI_F_NATIVE_PREFIX));
    /* toned thumbs up + ZWJ + rocket: keep the toned image */
    CHECK(scan(S(0x1F44D, 0x1F3FD, 0x200D, 0x1F680), &c, &nb) == 1 && c.cls == TGL_EMOJI_SIMPLIFIED && c.keep == 8 && (c.flags & TGL_EMOJI_F_HAS_IMAGE));
    /* a new emoji with a made-up tail keeps the image of the new emoji */
    CHECK(scan(S(0x1F923, 0x200D, 0x1F680), &c, &nb) == 1 && c.cls == TGL_EMOJI_SIMPLIFIED && c.keep == 4 && (c.flags & TGL_EMOJI_F_HAS_IMAGE));
}

/* Every RGI sequence of Unicode's emoji-test.txt must come out as exactly one native or image cluster. */
static void test_unicode_file(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[512];
    int total = 0, nat = 0, img = 0, probe = 0, skipped = 0;
    if (!f) { printf("skip: %s not found\n", path); return; }
    while (fgets(line, sizeof line, f)) {
        unsigned cp[40];
        size_t k = 0;
        char *p = line, *e;
        char status[40], b[400];
        tgl_emoji_cluster c[4];
        size_t n, nb;
        if (line[0] == '#' || line[0] == '\n') continue;
        while (*p && *p != ';') {
            unsigned long v = strtoul(p, &e, 16);
            if (e == p) { p++; continue; }
            cp[k++] = (unsigned)v;
            p = e;
        }
        cp[k] = 0;
        if (sscanf(p, "; %39s", status) != 1) continue;
        if (!strcmp(status, "unqualified") && k == 1) { skipped++; continue; }   /* text-style single: text by design */
        if (!strcmp(status, "unqualified") && k >= 2 && cp[1] != 0x200D && cp[1] != 0x1F3FB) { /* e.g. 1F441 200D 1F5E8 is fine; keep going */ }
        nb = u8(b, cp);
        n = tgl_emoji_scan_utf8(b, nb, c, 4, NULL);
        total++;
        CHECK(n == 1 && c[0].off == 0 && c[0].len == nb && c[0].cls != TGL_EMOJI_SIMPLIFIED);
        if (n == 1) {
            if (c[0].cls == TGL_EMOJI_NATIVE) nat++;
            else { img++; CHECK(c[0].flags & TGL_EMOJI_F_HAS_IMAGE); if (c[0].flags & TGL_EMOJI_F_PROBE) probe++; }
        }
    }
    fclose(f);
    printf("emoji-test: %d sequences (skipped %d text-style): native %d, image %d (of which probe %d)\n", total, skipped, nat, img, probe);
    printf("index: %u images, %u pages\n", tgl_emoji_image_count(), tgl_emoji_page_count());
}

/* Hostile and random inputs: no crash, spans always inside the buffer, ordered, UTF-8 and UTF-16 agree. */
static unsigned long long rs = 88172645463325252ULL;
static unsigned rnd(void) { rs ^= rs << 13; rs ^= rs >> 7; rs ^= rs << 17; return (unsigned)(rs >> 11); }

static void test_hostile(void)
{
    static const unsigned pool[] = {0x1F468, 0x200D, 0x1F469, 0xFE0F, 0xFE0E, 0x1F3FD, 0x1F1EE, 0x1F1F9, '1', '#', 0x20E3, 0x1F3F4,
        0xE0067, 0xE007F, 0xA9, 0x2764, 0x1F923, 0x1F600, 'a', ' ', 0x0301, 0xD7FF, 0xE000, 0x10FFFF, 0x1F680, 0x2695};
    static const unsigned char bad[][6] = {{0xC0, 0x80}, {0xE0, 0x80, 0x80}, {0xED, 0xA0, 0x80}, {0xF4, 0x90, 0x80, 0x80}, {0xFF},
        {0xF0, 0x9F, 0x98}, {0xF0, 0x9F}, {0xE2, 0x9D}, {0x80}, {0xF8, 0x88, 0x80, 0x80, 0x80}};
    int it, i;
    /* explicit hostile cases */
    for (i = 0; i < (int)(sizeof bad / sizeof bad[0]); i++) {
        tgl_emoji_cluster c[4];
        size_t n = strlen((const char *)bad[i]);
        char *heap = malloc(n ? n : 1);      /* exact-size heap block: ASan catches any overread */
        memcpy(heap, bad[i], n);
        (void)tgl_emoji_scan_utf8(heap, n, c, 4, NULL);
        free(heap);
    }
    {   /* a truncated emoji at the very end of an exact-size buffer */
        const char full[] = "a\xF0\x9F\x91\x8D\xF0\x9F\x8F\xBD";
        size_t n;
        for (n = 0; n <= sizeof full - 1; n++) {
            char *heap = malloc(n ? n : 1);
            tgl_emoji_cluster c[4];
            memcpy(heap, full, n);
            (void)tgl_emoji_scan_utf8(heap, n, c, 4, NULL);
            free(heap);
        }
    }
    for (it = 0; it < 20000; it++) {
        unsigned cp[130];
        char b[600];
        uint16_t w[300];
        size_t k, len = rnd() % 100, nb, nw, na, nv, j, prev = 0;
        tgl_emoji_cluster a[200], v[200];
        int more;
        char *heap;
        for (k = 0; k < len; k++) cp[k] = pool[rnd() % (sizeof pool / sizeof pool[0])];
        cp[len] = 0;
        nb = u8(b, cp); nw = u16(w, cp);
        heap = malloc(nb ? nb : 1);
        memcpy(heap, b, nb);
        if (nb && it % 3 == 0) heap[rnd() % nb] = (char)rnd();          /* corrupt one byte */
        na = tgl_emoji_scan_utf8(heap, nb, a, 200, &more);
        for (j = 0; j < na; j++) {
            CHECK(a[j].off >= prev && a[j].len > 0 && (size_t)a[j].off + a[j].len <= nb);
            CHECK(a[j].keep > 0 && a[j].keep <= a[j].len);
            prev = a[j].off + a[j].len;
        }
        free(heap);
        if (it % 3 != 0) {
            nv = tgl_emoji_scan_utf16(w, nw, v, 200, &more);
            CHECK(na == nv);
            prev = 0;
            for (j = 0; j < nv; j++) { CHECK(v[j].off >= prev && (size_t)v[j].off + v[j].len <= nw); prev = v[j].off + v[j].len; }
        }
    }
    {   /* a very long ZWJ chain and long tag runs are cut, not overflowed */
        unsigned long m = 0;
        unsigned *cp = malloc(sizeof(unsigned) * 5001);
        char *b = malloc(5001 * 4);
        tgl_emoji_cluster *a = malloc(sizeof *a * 2000);
        size_t nb, n;
        int more;
        for (m = 0; m < 5000; m += 2) { cp[m] = 0x1F468; cp[m + 1] = 0x200D; }
        cp[5000] = 0; nb = u8(b, cp);
        n = tgl_emoji_scan_utf8(b, nb, a, 2000, &more);
        CHECK(n > 0);
        for (m = 0; m < 4000; m++) cp[m] = (m == 0) ? 0x1F3F4 : 0xE0067;
        cp[4000] = 0; nb = u8(b, cp);
        n = tgl_emoji_scan_utf8(b, nb, a, 2000, &more);
        CHECK(n <= 2000);
        n = tgl_emoji_scan_utf8(b, nb, a, 0, &more);          /* max 0: only the "more" flag */
        CHECK(n == 0);
        n = tgl_emoji_scan_utf8(NULL, 5, a, 4, &more);
        CHECK(n == 0);
        free(cp); free(b); free(a);
    }
    {   /* `more` when the output array is full */
        tgl_emoji_cluster one[1];
        unsigned cp[] = {0x1F923, 0x1F923, 0x1F923, 0};
        char b[32];
        int more = 0;
        size_t nb = u8(b, cp), n = tgl_emoji_scan_utf8(b, nb, one, 1, &more);
        CHECK(n == 1 && more == 1);
    }
}

int main(int argc, char **argv)
{
    test_basic();
    test_sequences();
    test_simplify();
    test_unicode_file(argc > 1 ? argv[1] : "toolchain/dl-unicode/emoji-test.txt");
    test_hostile();
    printf("%d checks, %d failures\n", checks, fails);
    return fails ? 1 : 0;
}
