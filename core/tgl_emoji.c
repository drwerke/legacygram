/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* tgl_emoji.c: emoji cluster segmentation and classification. See tgl_emoji.h. */
#include "tgl_emoji.h"
#include "tgl_emoji_data.h"

#include <string.h>

#define MAXCP 64          /* a cluster longer than this is cut: bounds work and memory on hostile input */
#define CP_FE0E 0xFE0Eu
#define CP_FE0F 0xFE0Fu
#define CP_ZWJ 0x200Du
#define CP_KEYCAP 0x20E3u

typedef struct { const void *p; size_t n; int wide; } src_t;

/* Decodes the character at unit i. Returns its length in units (0 at the end). Anything invalid is U+FFFD of
 * length 1 so that a hostile string can never make the scanner skip or re-read bytes. */
static size_t dec(const src_t *s, size_t i, uint32_t *cp)
{
    if (i >= s->n) { *cp = 0; return 0; }
    if (s->wide) {
        const uint16_t *u = (const uint16_t *)s->p;
        uint32_t a = u[i];
        if (a >= 0xD800 && a < 0xDC00 && i + 1 < s->n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000) {
            *cp = 0x10000u + ((a - 0xD800u) << 10) + (u[i + 1] - 0xDC00u);
            return 2;
        }
        *cp = (a >= 0xD800 && a < 0xE000) ? 0xFFFDu : a;
        return 1;
    } else {
        const unsigned char *b = (const unsigned char *)s->p;
        uint32_t c = b[i], v;
        size_t k, len;
        if (c < 0x80) { *cp = c; return 1; }
        if (c >= 0xC2 && c <= 0xDF) { len = 2; v = c & 0x1F; }
        else if (c >= 0xE0 && c <= 0xEF) { len = 3; v = c & 0x0F; }
        else if (c >= 0xF0 && c <= 0xF4) { len = 4; v = c & 0x07; }
        else { *cp = 0xFFFDu; return 1; }
        if (i + len > s->n) { *cp = 0xFFFDu; return 1; }
        for (k = 1; k < len; k++) {
            if ((b[i + k] & 0xC0) != 0x80) { *cp = 0xFFFDu; return 1; }
            v = (v << 6) | (b[i + k] & 0x3F);
        }
        if ((len == 3 && (v < 0x800 || (v >= 0xD800 && v < 0xE000))) || (len == 4 && (v < 0x10000 || v > 0x10FFFF))) {
            *cp = 0xFFFDu;      /* overlong, surrogate or out of range */
            return 1;
        }
        *cp = v;
        return len;
    }
}

static int in_ranges(const tgl_emoji_range *r, unsigned n, uint32_t c)
{
    unsigned lo = 0, hi = n;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (c < r[mid].lo) hi = mid;
        else if (c > r[mid].hi) lo = mid + 1;
        else return 1;
    }
    return 0;
}

static int is_ri(uint32_t c) { return c >= 0x1F1E6 && c <= 0x1F1FF; }
static int is_mod(uint32_t c) { return c >= 0x1F3FB && c <= 0x1F3FF; }
static int is_tag(uint32_t c) { return c >= 0xE0020 && c <= 0xE007E; }
static int is_keybase(uint32_t c) { return (c >= '0' && c <= '9') || c == '#' || c == '*'; }
static int is_emoji(uint32_t c) { return c >= 0xA9 && in_ranges(tgl_emoji_t_emoji, tgl_emoji_t_emoji_count, c); }
static int is_pres(uint32_t c) { return in_ranges(tgl_emoji_t_pres, tgl_emoji_t_pres_count, c); }

static uint64_t hash_cps(const uint32_t *cp, size_t n)
{
    uint64_t h = 0xCBF29CE484222325ULL;
    size_t i;
    int k;
    for (i = 0; i < n; i++) {
        if (cp[i] == CP_FE0F) continue;        /* qualified and unqualified spellings share one image */
        for (k = 0; k < 4; k++) {
            h ^= (cp[i] >> (8 * k)) & 0xFF;
            h *= 0x100000001B3ULL;
        }
    }
    return h;
}

static const tgl_emoji_entry *find_image(const uint32_t *cp, size_t n)
{
    uint64_t h = hash_cps(cp, n);
    unsigned lo = 0, hi = tgl_emoji_index_count;
    while (lo < hi) {
        unsigned mid = lo + (hi - lo) / 2;
        if (h < tgl_emoji_index[mid].hash) hi = mid;
        else if (h > tgl_emoji_index[mid].hash) lo = mid + 1;
        else return &tgl_emoji_index[mid];
    }
    return NULL;
}

/* The sequence without VS16, as the tables see it. */
static size_t strip(const uint32_t *cp, size_t n, uint32_t *o)
{
    size_t i, m = 0;
    for (i = 0; i < n; i++) if (cp[i] != CP_FE0F) o[m++] = cp[i];
    return m;
}

/* Is this exact sequence drawn by the system font of iOS 6? Only the Unicode 6.0 set: single emoji, 12 keycaps,
 * 10 flags. Everything else (including every ZWJ sequence and every modifier sequence) is not. */
static int is_native(const uint32_t *k, size_t n)
{
    unsigned i;
    if (n == 1) return in_ranges(tgl_emoji_t_native, tgl_emoji_t_native_count, k[0]);
    if (n == 2 && k[1] == CP_KEYCAP) return is_keybase(k[0]);
    if (n == 2 && is_ri(k[0]) && is_ri(k[1])) {
        for (i = 0; i < tgl_emoji_native_flags_count; i++)
            if (tgl_emoji_native_flags[i][0] == k[0] && tgl_emoji_native_flags[i][1] == k[1]) return 1;
    }
    return 0;
}

/* Classifies one sequence (with or without VS16). Returns 1 and fills the class, flags and image when it can be shown. */
static int classify_exact(const uint32_t *cp, size_t n, tgl_emoji_cluster *o)
{
    uint32_t k[MAXCP];
    size_t m = strip(cp, n, k);
    const tgl_emoji_entry *e;
    if (m == 0) return 0;
    if (is_native(k, m)) { o->cls = TGL_EMOJI_NATIVE; o->flags = 0; return 1; }
    e = find_image(k, m);
    if (!e) return 0;
    o->cls = TGL_EMOJI_IMAGE;
    o->flags = TGL_EMOJI_F_HAS_IMAGE | ((e->flags & 1) ? TGL_EMOJI_F_PROBE : 0);
    o->page = e->page;
    o->cell = e->cell;
    return 1;
}

/* Parses an emoji cluster at unit i. Fills cp[] (with its unit offsets in off[], off[ncp] = end) and returns the
 * code point count, or 0 when the character at i does not start an emoji cluster. */
static size_t parse(const src_t *s, size_t i, uint32_t *cp, size_t *off)
{
    size_t pos = i, l, n = 0;
    uint32_t c, c2;

    l = dec(s, pos, &c);
    if (!l) return 0;
    /* flag: exactly two regional indicators */
    if (is_ri(c)) {
        size_t l2 = dec(s, pos + l, &c2);
        if (!l2 || !is_ri(c2)) return 0;
        cp[0] = c; cp[1] = c2; off[0] = i; off[1] = pos + l; off[2] = pos + l + l2;
        return 2;
    }
    /* keycap: [0-9#*] VS16? U+20E3 */
    if (is_keybase(c)) {
        size_t p2 = pos + l, l2 = dec(s, p2, &c2);
        if (!l2) return 0;
        cp[0] = c; off[0] = i; n = 1;
        if (c2 == CP_FE0F) { cp[1] = c2; off[1] = p2; n = 2; p2 += l2; l2 = dec(s, p2, &c2); }
        if (!l2 || c2 != CP_KEYCAP) return 0;
        cp[n] = c2; off[n] = p2; n++;
        off[n] = p2 + l2;
        return n;
    }
    if (!is_emoji(c)) return 0;

    /* one or more elements joined by ZWJ */
    for (;;) {
        int pictographic_tail = 0;
        size_t el_start = n;
        cp[n] = c; off[n] = pos; n++; pos += l;
        l = dec(s, pos, &c);
        if (l && c == CP_FE0E) {                 /* explicit text style: leave it to the font */
            if (n == 1) return 0;
            off[n] = pos;                        /* an earlier ZWJ element keeps its place; the FE0E is plain text */
            return n;
        }
        if (l && c == CP_FE0F && n < MAXCP - 8) { cp[n] = c; off[n] = pos; n++; pos += l; l = dec(s, pos, &c); pictographic_tail = 1; }
        else if (l && is_mod(c) && !is_mod(cp[el_start]) && n < MAXCP - 8) { cp[n] = c; off[n] = pos; n++; pos += l; l = dec(s, pos, &c); pictographic_tail = 1; }
        /* tag sequence: base TAG+ U+E007F (England, Scotland, Wales flags). Only taken when properly closed. */
        if (l && is_tag(c)) {
            size_t p2 = pos, k = 0, t = n;
            uint32_t ct = c;
            size_t lt = l;
            while (lt && is_tag(ct) && t < MAXCP - 2) { cp[t] = ct; off[t] = p2; t++; p2 += lt; k++; lt = dec(s, p2, &ct); }
            if (lt && ct == 0xE007F && k) {
                cp[t] = ct; off[t] = p2; t++; p2 += lt;
                n = t; pos = p2; l = dec(s, pos, &c); pictographic_tail = 1;
            }
        }
        {
            int join = 0;
            size_t p2 = pos + l, l3 = 0;
            uint32_t c3 = 0;
            if (l && c == CP_ZWJ && n < MAXCP - 12) { l3 = dec(s, p2, &c3); join = l3 && is_emoji(c3); }
            /* A text-style base alone (U+00A9 without VS16) stays text, unless a ZWJ really continues it. */
            if (n == 1 && !pictographic_tail && !join && !is_pres(cp[0])) return 0;
            if (!join) break;
            cp[n] = c; off[n] = pos; n++;
            pos = p2; c = c3; l = l3;
        }
    }
    off[n] = pos;
    return n;
}

/* Turns the parsed sequence into a cluster record: exact class, or the longest displayable prefix. */
static int classify(const uint32_t *cp, const size_t *off, size_t n, tgl_emoji_cluster *o)
{
    size_t k;
    o->page = 0; o->cell = 0; o->reserved[0] = o->reserved[1] = o->reserved[2] = 0;
    if (classify_exact(cp, n, o)) { o->keep = o->len; return 1; }
    /* Simplify: cut before a ZWJ, a skin tone or a tag, longest prefix first. A prefix that ends before a ZWJ
     * drops the "tail" of a ZWJ sequence (the family keeps its first member); one that ends before a modifier
     * drops the skin tone. */
    for (k = n - 1; k >= 1; k--) {
        if (cp[k] != CP_ZWJ && !is_mod(cp[k]) && !is_tag(cp[k])) continue;
        if (classify_exact(cp, k, o)) {
            o->keep = (uint32_t)(off[k] - off[0]);
            if (o->cls == TGL_EMOJI_NATIVE) o->flags |= TGL_EMOJI_F_NATIVE_PREFIX;
            o->cls = TGL_EMOJI_SIMPLIFIED;
            return 1;
        }
    }
    return 0;
}

static size_t scan(const src_t *s, tgl_emoji_cluster *out, size_t max, int *more)
{
    size_t i = 0, cnt = 0;
    uint32_t cp[MAXCP + 4];
    size_t off[MAXCP + 5];
    if (more) *more = 0;
    while (i < s->n) {
        size_t n = parse(s, i, cp, off);
        uint32_t dummy;
        if (n) {
            tgl_emoji_cluster c;
            memset(&c, 0, sizeof c);
            c.off = (uint32_t)i;
            c.len = (uint32_t)(off[n] - i);
            if (classify(cp, off, n, &c)) {
                if (cnt == max) { if (more) *more = 1; return cnt; }
                out[cnt++] = c;
            }
            i = off[n];
            continue;
        }
        i += dec(s, i, &dummy);
    }
    return cnt;
}

size_t tgl_emoji_scan_utf8(const char *s, size_t n, tgl_emoji_cluster *out, size_t max, int *more)
{
    src_t src;
    if (more) *more = 0;
    if (!s || !n || (!out && max)) return 0;
    if (n > 0x7FFFFFF0u) n = 0x7FFFFFF0u;     /* offsets are 32 bit */
    src.p = s; src.n = n; src.wide = 0;
    return scan(&src, out, max, more);
}

size_t tgl_emoji_scan_utf16(const uint16_t *s, size_t n, tgl_emoji_cluster *out, size_t max, int *more)
{
    src_t src;
    if (more) *more = 0;
    if (!s || !n || (!out && max)) return 0;
    if (n > 0x7FFFFFF0u) n = 0x7FFFFFF0u;
    src.p = s; src.n = n; src.wide = 1;
    return scan(&src, out, max, more);
}

unsigned tgl_emoji_page_count(void) { return tgl_emoji_t_pages; }
unsigned tgl_emoji_image_count(void) { return tgl_emoji_index_count; }
