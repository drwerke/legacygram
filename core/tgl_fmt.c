/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_fmt.h. */
#include "tgl_fmt.h"
#include <stdlib.h>
#include <string.h>

/* Bytes of the UTF-8 character at s (n left): a broken sequence counts as one byte. *units = its UTF-16 length. */
static size_t u8_next(const uint8_t *s, size_t n, unsigned *units)
{
    size_t len = s[0] < 0x80 ? 1 : (s[0] & 0xe0) == 0xc0 ? 2 : (s[0] & 0xf0) == 0xe0 ? 3 : (s[0] & 0xf8) == 0xf0 ? 4 : 1, i;
    for (i = 1; i < len; i++)
        if (i >= n || (s[i] & 0xc0) != 0x80) { len = 1; break; }
    *units = len == 4 ? 2 : 1;
    return len;
}

uint32_t tgl_fmt_units(const char *text, size_t n)
{
    size_t i = 0;
    uint32_t u = 0;
    unsigned k;
    while (i < n) {
        i += u8_next((const uint8_t *)text + i, n - i, &k);
        u += k;
    }
    return u;
}

/* UTF-16 form of text (malloc'ed; never NULL for an empty one unless out of memory). */
static uint16_t *utf16(const char *text, size_t *out_n)
{
    size_t n = strlen(text), i = 0, m = 0, len, j;
    uint16_t *w = (uint16_t *)malloc((n + 1) * sizeof *w);
    unsigned k;
    if (!w)
        return NULL;
    while (i < n) {
        const uint8_t *s = (const uint8_t *)text + i;
        uint32_t cp;
        len = u8_next(s, n - i, &k);
        cp = len == 1 ? s[0] : (uint32_t)(s[0] & (0x7f >> len));
        for (j = 1; j < len; j++)
            cp = (cp << 6) | (s[j] & 0x3f);
        if (k == 2) {
            cp -= 0x10000;
            w[m++] = (uint16_t)(0xd800 + (cp >> 10));
            w[m++] = (uint16_t)(0xdc00 + (cp & 0x3ff));
        } else {
            w[m++] = (uint16_t)cp;
        }
        i += len;
    }
    *out_n = m;
    return w;
}

#define HIGH(c) ((c) >= 0xd800 && (c) < 0xdc00)
#define LOW(c)  ((c) >= 0xdc00 && (c) < 0xe000)

const char *tgl_fmt_str(const tgl_fmt *f, size_t i)
{
    if (!f || i >= f->n || !f->e[i].slen)
        return "";
    return (const char *)(f->e + f->n) + f->e[i].str;
}

tgl_fmt *tgl_fmt_dup(const tgl_fmt *f)
{
    tgl_fmt *d;
    if (!f)
        return NULL;
    d = (tgl_fmt *)malloc(f->bytes);
    if (d)
        memcpy(d, f, f->bytes);
    return d;
}

int tgl_fmt_equal(const tgl_fmt *a, const tgl_fmt *b)
{
    if (!a || !b)
        return a == b;
    return a->bytes == b->bytes && memcmp(a, b, a->bytes) == 0;
}

typedef struct { tgl_fmt_ent e; const char *s; size_t order; } item_t;

static int item_cmp(const void *x, const void *y)
{
    const item_t *a = (const item_t *)x, *b = (const item_t *)y;
    if (a->e.off != b->e.off)
        return a->e.off < b->e.off ? -1 : 1;
    if (a->e.len != b->e.len)
        return a->e.len > b->e.len ? -1 : 1;
    return a->order < b->order ? -1 : a->order > b->order;
}

/* The one place a list is built: every other function goes through it, so its guarantees hold everywhere. */
static tgl_fmt *build(const tgl_fmt_ent *list, const char *const *strs, size_t n, const uint16_t *w, size_t units)
{
    item_t it[TGL_FMT_MAX];
    size_t i, k = 0, pool = 0, at = 0, bytes;
    tgl_fmt *f;
    for (i = 0; i < n && k < TGL_FMT_MAX; i++) {
        tgl_fmt_ent e = list[i];
        uint64_t a = e.off, b = (uint64_t)e.off + e.len;
        const char *s = strs && strs[i] ? strs[i] : "";
        size_t sl = 0;
        if (e.type < TGL_FMT_BOLD || e.type >= TGL_FMT_TYPES || !e.len || a >= units)
            continue;
        if (b > units)
            b = units;
        if (a > 0 && LOW(w[a]) && HIGH(w[a - 1]))
            a--;
        if (b > 0 && b < units && LOW(w[b]) && HIGH(w[b - 1]))
            b++;
        if (b <= a)
            continue;
        if (e.type == TGL_FMT_TEXT_URL || e.type == TGL_FMT_PRE) {
            while (sl < TGL_FMT_MAX_STR && s[sl])
                sl++;
            if (s[sl])                              /* too long: a cut address would be another address */
                continue;
            if (e.type == TGL_FMT_TEXT_URL && !sl)
                continue;
        }
        e.off = (uint32_t)a; e.len = (uint32_t)(b - a); e.slen = (uint16_t)sl; e.str = 0;
        it[k].e = e; it[k].s = s; it[k].order = k;
        pool += sl ? sl + 1 : 0;
        k++;
    }
    if (!k)
        return NULL;
    qsort(it, k, sizeof it[0], item_cmp);
    bytes = sizeof *f + k * sizeof f->e[0] + pool;
    f = (tgl_fmt *)calloc(1, bytes);
    if (!f)
        return NULL;
    f->n = (uint32_t)k; f->bytes = (uint32_t)bytes;
    for (i = 0; i < k; i++) {
        tgl_fmt_ent *d = &f->e[i];                  /* field by field: padding stays zero, so equal lists are equal bytes */
        d->type = it[i].e.type; d->flags = it[i].e.flags; d->slen = it[i].e.slen;
        d->off = it[i].e.off; d->len = it[i].e.len; d->id = it[i].e.id;
        if (d->slen) {
            d->str = (uint32_t)at;
            memcpy((char *)(f->e + k) + at, it[i].s, d->slen);
            at += (size_t)d->slen + 1;
        }
    }
    return f;
}

tgl_fmt *tgl_fmt_make(const tgl_fmt_ent *list, const char *const *strs, size_t n, const char *text)
{
    size_t units = 0;
    uint16_t *w;
    tgl_fmt *f;
    if (!list || !n || !text || !(w = utf16(text, &units)))
        return NULL;
    f = build(list, strs, n, w, units);
    free(w);
    return f;
}

static const char *const names[TGL_FMT_TYPES] = { NULL, "messageEntityBold", "messageEntityItalic", "messageEntityUnderline",
    "messageEntityStrike", "messageEntityCode", "messageEntityPre", "messageEntityBlockquote", "messageEntitySpoiler",
    "messageEntityTextUrl", "messageEntityUrl", "messageEntityEmail", "messageEntityPhone", "messageEntityMention",
    "messageEntityHashtag", "messageEntityMentionName", "messageEntityCustomEmoji", "messageEntityFormattedDate" };

static int64_t num(const tgl_value *o, const char *k)
{
    const tgl_value *v = tgl_get(o, k);
    return v && (v->kind == TGL_V_INT || v->kind == TGL_V_LONG || v->kind == TGL_V_BOOL) ? v->i : 0;
}

static const char *date_flags[] = { "relative", "short_time", "long_time", "short_date", "long_date", "day_of_week" };

tgl_fmt *tgl_fmt_parse(const tgl_value *vec, const char *text)
{
    tgl_fmt_ent list[TGL_FMT_MAX];
    const char *strs[TGL_FMT_MAX];
    size_t i, k = 0, n;
    int t, j;
    if (!vec || vec->kind != TGL_V_VECTOR || !vec->items || !text)
        return NULL;
    n = vec->count < 1024 ? vec->count : 1024;
    for (i = 0; i < n && k < TGL_FMT_MAX; i++) {
        const tgl_value *v = vec->items[i], *s = NULL;
        int64_t off, len;
        if (!v || v->kind != TGL_V_OBJECT || !v->name)
            continue;
        for (t = TGL_FMT_BOLD; t < TGL_FMT_TYPES && strcmp(v->name, names[t]) != 0; t++)
            ;
        off = num(v, "offset"); len = num(v, "length");
        if (t == TGL_FMT_TYPES || off < 0 || len <= 0 || off > 0x7fffffff || len > 0x7fffffff)
            continue;
        memset(&list[k], 0, sizeof list[k]);
        list[k].type = (uint8_t)t; list[k].off = (uint32_t)off; list[k].len = (uint32_t)len;
        if (t == TGL_FMT_TEXT_URL)
            s = tgl_get(v, "url");
        else if (t == TGL_FMT_PRE)
            s = tgl_get(v, "language");
        else if (t == TGL_FMT_MENTION_NAME)
            list[k].id = num(v, "user_id");
        else if (t == TGL_FMT_CUSTOM_EMOJI)
            list[k].id = num(v, "document_id");
        else if (t == TGL_FMT_QUOTE)
            list[k].flags = num(v, "collapsed") != 0;
        else if (t == TGL_FMT_DATE) {
            list[k].id = num(v, "date");
            for (j = 0; j < 6; j++)
                if (num(v, date_flags[j]))
                    list[k].flags |= (uint8_t)(1 << j);
        }
        /* a value with an embedded NUL is not an address */
        strs[k] = s && s->kind == TGL_V_BYTES && s->bytes && strlen((const char *)s->bytes) == s->nbytes
                      ? (const char *)s->bytes : NULL;
        k++;
    }
    return tgl_fmt_make(list, strs, k, text);
}

tgl_value *tgl_fmt_to_tl(const tgl_fmt *f, const tgl_schema *sc, tgl_fmt_user_fn user, void *ctx)
{
    tgl_value *vec, *o, *u;
    size_t i;
    int j, bad, count = 0;
    if (!f || !(vec = tgl_v_vector()))
        return NULL;
    for (i = 0; i < f->n; i++) {
        const tgl_fmt_ent *e = &f->e[i];
        const char *name;
        if (e->type < TGL_FMT_BOLD || e->type >= TGL_FMT_TYPES || (e->type >= TGL_FMT_URL && e->type <= TGL_FMT_HASHTAG))
            continue;                               /* addresses, mentions and hashtags: the server finds them itself */
        name = names[e->type];
        u = NULL;
        if (e->type == TGL_FMT_MENTION_NAME) {
            if (!user || !(u = user(ctx, e->id)))
                continue;
            name = "inputMessageEntityMentionName";
        }
        o = tgl_v_object(sc, name);
        if (!o) {
            tgl_value_free(u);
            continue;
        }
        bad = tgl_v_set(o, "offset", tgl_v_int(e->off)) != TGL_OK || tgl_v_set(o, "length", tgl_v_int(e->len)) != TGL_OK;
        if (u)
            bad |= tgl_v_set(o, "user_id", u) != TGL_OK;
        if (e->type == TGL_FMT_TEXT_URL)
            bad |= tgl_v_set(o, "url", tgl_v_str(tgl_fmt_str(f, i))) != TGL_OK;
        else if (e->type == TGL_FMT_PRE)
            bad |= tgl_v_set(o, "language", tgl_v_str(tgl_fmt_str(f, i))) != TGL_OK;
        else if (e->type == TGL_FMT_CUSTOM_EMOJI)
            bad |= tgl_v_set(o, "document_id", tgl_v_int(e->id)) != TGL_OK;
        else if (e->type == TGL_FMT_QUOTE && e->flags)
            bad |= tgl_v_set(o, "collapsed", tgl_v_bool(1)) != TGL_OK;
        else if (e->type == TGL_FMT_DATE) {
            bad |= tgl_v_set(o, "date", tgl_v_int(e->id)) != TGL_OK;
            for (j = 0; j < 6; j++)
                if (e->flags & (1 << j))
                    bad |= tgl_v_set(o, date_flags[j], tgl_v_bool(1)) != TGL_OK;
        }
        if (bad || tgl_v_push(vec, o) != TGL_OK) {
            if (bad)
                tgl_value_free(o);
            continue;
        }
        count++;
    }
    if (!count) {
        tgl_value_free(vec);
        return NULL;
    }
    return vec;
}

/* ---- markers ---- */

static int before_ok(const char *s, size_t i)          /* may a marker open at byte i? */
{
    return i == 0 || strchr(" \n\t\r([{\"'", s[i - 1]) != NULL || (i >= 2 && memcmp(s + i - 2, "\xc2\xab", 2) == 0);
}
static int after_ok(const char *s, size_t n, size_t i)  /* may a marker close just before byte i? */
{
    if (i < n && (s[i] == '.' || s[i] == ':') && i + 1 < n) {
        unsigned char c = (unsigned char)s[i + 1];
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))
            return 0;                               /* __init__.py */
    }
    return i >= n || strchr(" \n\t\r.,;:!?)]}\"'", s[i]) != NULL || (i + 1 < n && memcmp(s + i, "\xc2\xbb", 2) == 0);
}
static int blank(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r'; }

typedef struct { size_t open, close; int type, m; } span_t;

char *tgl_fmt_markers(const char *text, tgl_fmt **out)
{
    static const struct { const char *mark; int m, type; } K[3] =
        { { "`", 1, TGL_FMT_CODE }, { "**", 2, TGL_FMT_BOLD }, { "__", 2, TGL_FMT_ITALIC } };
    size_t n, i, j, o = 0, ns = 0;
    uint8_t *skip;                  /* 1: a marker byte, not copied; 2: inside code, nothing is read there */
    span_t sp[TGL_FMT_MAX];
    tgl_fmt_ent ent[TGL_FMT_MAX];
    char *plain;
    int k;
    if (out)
        *out = NULL;
    if (!text)
        return NULL;
    n = strlen(text);
    plain = (char *)malloc(n + 1);
    if (!plain)
        return NULL;
    if (!out || (!memchr(text, '`', n) && !strstr(text, "**") && !strstr(text, "__"))) {
        memcpy(plain, text, n + 1);
        return plain;
    }
    skip = (uint8_t *)calloc(n + 1, 1);
    if (!skip) {
        free(plain);
        return NULL;
    }
    for (k = 0; k < 3; k++) {
        size_t m = (size_t)K[k].m, open = 0;
        int have = 0;
        char c = K[k].mark[0];
        for (i = 0; i + m <= n && ns < TGL_FMT_MAX; i++) {
            if (skip[i] || memcmp(text + i, K[k].mark, m) != 0)
                continue;
            if ((i && text[i - 1] == c) || (i + m < n && text[i + m] == c))
                continue;                                /* a run such as ``` or **** is not a marker */
            if (have && i > open + m && !blank(text[i - 1]) && after_ok(text, n, i + m)) {
                if (k == 0 && memchr(text + open, '\n', i - open)) {
                    have = 0;                            /* code markers stay on one line */
                } else {
                    sp[ns].open = open; sp[ns].close = i; sp[ns].type = K[k].type; sp[ns].m = (int)m;
                    ns++;
                    for (j = 0; j < m; j++)
                        skip[open + j] = skip[i + j] = 1;
                    if (k == 0)
                        for (j = open + m; j < i; j++)
                            skip[j] = 2;
                    have = 0;
                    i += m - 1;
                    continue;
                }
            }
            if (before_ok(text, i) && i + m < n && !blank(text[i + m])) {
                open = i;
                have = 1;
            }
        }
    }
    for (i = 0; i < n; i++)
        if (skip[i] != 1)
            plain[o++] = text[i];
    plain[o] = 0;
    for (i = 0; i < ns; i++) {
        size_t a = sp[i].open + (size_t)sp[i].m, pa = 0, pb = 0;
        for (j = 0; j < sp[i].close; j++)
            if (skip[j] != 1) {
                if (j < a)
                    pa++;
                pb++;
            }
        memset(&ent[i], 0, sizeof ent[i]);
        ent[i].type = (uint8_t)sp[i].type;
        ent[i].off = tgl_fmt_units(plain, pa);
        ent[i].len = tgl_fmt_units(plain, pb) - ent[i].off;
    }
    if (ns)
        *out = tgl_fmt_make(ent, NULL, ns, plain);
    free(skip);
    return plain;
}

/* ---- edits ---- */

static size_t find16(const uint16_t *hay, size_t a, size_t b, const uint16_t *needle, size_t len, size_t near)
{
    size_t i, best = (size_t)-1, bd = (size_t)-1;
    for (i = a; len && i + len <= b; i++)
        if (hay[i] == needle[0] && memcmp(hay + i, needle, len * sizeof *hay) == 0) {
            size_t d = i > near ? i - near : near - i;
            if (d < bd) { bd = d; best = i; }
        }
    return best;
}

tgl_fmt *tgl_fmt_adjust(const tgl_fmt *f, const char *old_text, const char *new_text)
{
    uint16_t *o = NULL, *w = NULL;
    size_t n = 0, m = 0, p = 0, s = 0, i, k = 0;
    tgl_fmt_ent list[TGL_FMT_MAX];
    const char *strs[TGL_FMT_MAX];
    tgl_fmt *r = NULL;
    if (!f || !old_text || !new_text || !(o = utf16(old_text, &n)) || !(w = utf16(new_text, &m)))
        goto done;
    while (p < n && p < m && o[p] == w[p])
        p++;
    if (p && HIGH(o[p - 1]))
        p--;
    while (s < n - p && s < m - p && o[n - 1 - s] == w[m - 1 - s])
        s++;
    if (s && LOW(o[n - s]))
        s--;
    if (p + s == m && n > m) {
        /* A deletion that could be read at several places is taken to be whole words: "two " rather than "wo t". */
        size_t len = n - m, q = p;
        while (q && o[q - 1] != ' ' && o[q - 1] != '\n' && o[q - 1] == o[q - 1 + len])
            q--;
        if (!q || o[q - 1] == ' ' || o[q - 1] == '\n') {
            s += p - q;
            p = q;
        }
    }
    for (i = 0; i < f->n && k < TGL_FMT_MAX; i++) {
        size_t a = f->e[i].off, b = a + f->e[i].len, na, nb, ce = n - s;      /* [p, ce) became [p, m - s) */
        if (b > n)
            continue;
        if (b <= p) {
            na = a; nb = b;
        } else if (a >= ce) {
            na = a + m - n; nb = b + m - n;
        } else if (a <= p && b >= ce && (a < p || b > ce)) {
            na = a; nb = b + m - n;                     /* the change is inside the entity */
        } else {
            size_t at = find16(w, p, m - s, o + a, b - a, a);
            if (at != (size_t)-1) {
                na = at; nb = at + (b - a);
            } else if (a < p) {
                na = a; nb = p;
            } else if (b > ce) {
                na = m - s; nb = b + m - n;
            } else {
                continue;
            }
        }
        if (nb <= na)
            continue;
        list[k] = f->e[i];
        list[k].off = (uint32_t)na; list[k].len = (uint32_t)(nb - na);
        strs[k] = tgl_fmt_str(f, i);
        k++;
    }
    r = build(list, strs, k, w, m);
done:
    free(o);
    free(w);
    return r;
}

tgl_fmt *tgl_fmt_merge(const tgl_fmt *a, const tgl_fmt *b, uint32_t shift, const char *text)
{
    tgl_fmt_ent list[2 * TGL_FMT_MAX];
    const char *strs[2 * TGL_FMT_MAX];
    size_t i, k = 0;
    for (i = 0; a && i < a->n && i < TGL_FMT_MAX; i++, k++) {
        list[k] = a->e[i];
        strs[k] = tgl_fmt_str(a, i);
    }
    for (i = 0; b && i < b->n && i < TGL_FMT_MAX; i++, k++) {
        list[k] = b->e[i];
        list[k].off += shift;
        strs[k] = tgl_fmt_str(b, i);
    }
    return tgl_fmt_make(list, strs, k, text);
}

char *tgl_fmt_mask(const char *text, const tgl_fmt *f)
{
    size_t i, n, at = 0, o = 0, j;
    uint32_t u = 0;
    unsigned units;
    char *r;
    if (!text || !f)
        return NULL;
    for (i = 0; i < f->n && f->e[i].type != TGL_FMT_SPOILER; i++)
        ;
    if (i == f->n)
        return NULL;
    n = strlen(text);
    r = (char *)malloc(n * 3 + 1);
    if (!r)
        return NULL;
    while (at < n) {
        size_t len = u8_next((const uint8_t *)text + at, n - at, &units);
        int hide = 0;
        for (j = 0; j < f->n && !hide; j++)
            hide = f->e[j].type == TGL_FMT_SPOILER && u >= f->e[j].off && u < f->e[j].off + f->e[j].len;
        if (hide && !blank(text[at])) {
            memcpy(r + o, "\xe2\x96\x92", 3);
            o += 3;
        } else {
            memcpy(r + o, text + at, len);
            o += len;
        }
        at += len;
        u += units;
    }
    r[o] = 0;
    return r;
}

/* ---- flat form: per entity type, flags, offset, length, id, string length, string ---- */

#define REC 20

size_t tgl_fmt_pack(const tgl_fmt *f, uint8_t *out)
{
    size_t i, at = 0, j;
    for (i = 0; f && i < f->n; i++) {
        const tgl_fmt_ent *e = &f->e[i];
        if (out) {
            uint8_t *d = out + at;
            d[0] = e->type; d[1] = e->flags;
            for (j = 0; j < 4; j++) {
                d[2 + j] = (uint8_t)(e->off >> (8 * j));
                d[6 + j] = (uint8_t)(e->len >> (8 * j));
            }
            for (j = 0; j < 8; j++)
                d[10 + j] = (uint8_t)((uint64_t)e->id >> (8 * j));
            d[18] = (uint8_t)e->slen; d[19] = (uint8_t)(e->slen >> 8);
            memcpy(d + REC, tgl_fmt_str(f, i), e->slen);
        }
        at += REC + e->slen;
    }
    return at;
}

tgl_fmt *tgl_fmt_unpack(const uint8_t *p, size_t n, const char *text, int *bad)
{
    tgl_fmt_ent list[TGL_FMT_MAX];
    const char *strs[TGL_FMT_MAX];
    char *pool;
    size_t at = 0, k = 0, used = 0, j;
    tgl_fmt *f = NULL;
    if (!n)
        return NULL;
    pool = (char *)malloc(n + TGL_FMT_MAX);
    if (!pool || !text)
        goto fail;
    while (at < n) {
        const uint8_t *d = p + at;
        uint64_t id = 0;
        uint32_t off = 0, len = 0;
        size_t sl;
        if (k == TGL_FMT_MAX || n - at < REC)
            goto fail;
        for (j = 0; j < 4; j++) {
            off |= (uint32_t)d[2 + j] << (8 * j);
            len |= (uint32_t)d[6 + j] << (8 * j);
        }
        for (j = 0; j < 8; j++)
            id |= (uint64_t)d[10 + j] << (8 * j);
        sl = (size_t)d[18] | ((size_t)d[19] << 8);
        if (sl > TGL_FMT_MAX_STR || sl > n - at - REC || memchr(d + REC, 0, sl))
            goto fail;
        memset(&list[k], 0, sizeof list[k]);
        list[k].type = d[0]; list[k].flags = d[1]; list[k].off = off; list[k].len = len; list[k].id = (int64_t)id;
        memcpy(pool + used, d + REC, sl);
        pool[used + sl] = 0;
        strs[k] = pool + used;
        used += sl + 1;
        at += REC + sl;
        k++;
    }
    f = tgl_fmt_make(list, strs, k, text);
    /* what was written was already valid and ordered: anything build() had to change is damage */
    if (!f || f->n != k || tgl_fmt_pack(f, NULL) != n)
        goto fail;
    {
        uint8_t *again = (uint8_t *)malloc(n);
        int same = again && (tgl_fmt_pack(f, again), memcmp(again, p, n) == 0);
        free(again);
        if (!same)
            goto fail;
    }
    free(pool);
    return f;
fail:
    free(pool);
    free(f);
    if (bad)
        *bad = 1;
    return NULL;
}
