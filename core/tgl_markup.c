/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_markup.h.
 * Block: kind, flags, rows, placeholder length, bot id (8, LE), placeholder; per row: button count, then per button: type,
 * flags, label length, data length (2, LE), label, NUL, data, NUL. */
#include "tgl_markup.h"
#include <stdlib.h>
#include <string.h>

#define HEAD 12
#define BHEAD 5

static const tgl_value *field(const tgl_value *v, const char *name) { return tgl_get(v, name); }
static int flag(const tgl_value *v, const char *name) { const tgl_value *x = field(v, name); return x && x->i; }
static const char *name_of(const tgl_value *v) { return v && v->kind == TGL_V_OBJECT && v->name ? v->name : ""; }
static size_t items(const tgl_value *v, size_t cap)
{
    return v && v->kind == TGL_V_VECTOR && v->items ? (v->count < cap ? v->count : cap) : 0;
}

/* Valid UTF-8, no control characters, at most cap bytes without cutting a character. Returns the length written. */
static size_t clean(uint8_t *out, size_t cap, const tgl_value *v)
{
    size_t i = 0, n = 0, len, k;
    const uint8_t *p;
    if (!v || v->kind != TGL_V_BYTES)
        return 0;
    p = v->bytes; len = v->nbytes;
    while (i < len) {
        uint8_t c = p[i];
        size_t m = c < 0x80 ? 1 : (c & 0xe0) == 0xc0 && c >= 0xc2 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 && c <= 0xf4 ? 4 : 0;
        if (m && i + m <= len)
            for (k = 1; k < m; k++)
                if ((p[i + k] & 0xc0) != 0x80) { m = 0; break; }
        if (m == 3 && i + m <= len && ((c == 0xe0 && p[i + 1] < 0xa0) || (c == 0xed && p[i + 1] > 0x9f))) m = 0;
        if (m == 4 && i + m <= len && ((c == 0xf0 && p[i + 1] < 0x90) || (c == 0xf4 && p[i + 1] > 0x8f))) m = 0;
        if (!m || i + m > len) {
            if (n + 1 > cap) break;
            out[n++] = '?'; i++;
            continue;
        }
        if (n + m > cap) break;
        if (m == 1 && (c < 32 || c == 127)) out[n++] = ' ';
        else { memcpy(out + n, p + i, m); n += m; }
        i += m;
    }
    return n;
}

typedef struct { int type, flags; const uint8_t *data; size_t len; uint8_t id[8]; } act_t;

/* The data of an action, or TGL_BTN_UNSUPPORTED when it cannot be carried whole: a cut address or payload is another one. */
static void take(act_t *a, int type, const tgl_value *v, size_t cap, int text_like)
{
    if (!v || v->kind != TGL_V_BYTES || !v->nbytes || v->nbytes > cap || (text_like && memchr(v->bytes, 0, v->nbytes)))
        return;
    a->type = type; a->data = v->bytes; a->len = v->nbytes;
}

static void action(act_t *a, const tgl_value *t, int inline_kb)
{
    const char *n = name_of(t);
    memset(a, 0, sizeof *a);
    a->type = TGL_BTN_UNSUPPORTED;
    if (!inline_kb) {
        if (!strcmp(n, "buttonTypeDefault")) a->type = TGL_BTN_TEXT;
        else if (!strcmp(n, "buttonTypeRequestPhone")) a->type = TGL_BTN_PHONE;
        return;
    }
    if (!strcmp(n, "inlineButtonTypeCallback")) {
        if (!flag(t, "requires_password")) take(a, TGL_BTN_CALLBACK, field(t, "data"), TGL_MK_MAX_CALLBACK, 0);
    } else if (!strcmp(n, "inlineButtonTypeUrl")) {
        take(a, TGL_BTN_URL, field(t, "url"), TGL_MK_MAX_URL, 1);
    } else if (!strcmp(n, "inlineButtonTypeUrlAuth")) {
        take(a, TGL_BTN_URL_AUTH, field(t, "url"), TGL_MK_MAX_URL, 1);
    } else if (!strcmp(n, "inlineButtonTypeCopy")) {
        take(a, TGL_BTN_COPY, field(t, "copy_text"), TGL_MK_MAX_COPY, 1);
    } else if (!strcmp(n, "inlineButtonTypeSwitchInline")) {
        const tgl_value *q = field(t, "query");
        if (q && q->kind == TGL_V_BYTES && q->nbytes <= TGL_MK_MAX_QUERY && (!q->nbytes || !memchr(q->bytes, 0, q->nbytes))) {
            a->type = TGL_BTN_SWITCH; a->data = q->bytes; a->len = q->nbytes;      /* an empty query is a normal one */
            a->flags = flag(t, "same_peer") ? TGL_BTNF_SAME_PEER : 0;
        }
    } else if (!strcmp(n, "inlineButtonTypeUserProfile")) {
        const tgl_value *u = field(t, "user_id");
        if (u && u->i > 0) {
            int i;
            for (i = 0; i < 8; i++) a->id[i] = (uint8_t)((uint64_t)u->i >> (8 * i));
            a->type = TGL_BTN_PROFILE; a->data = a->id; a->len = 8;
        }
    } else if (!strcmp(n, "inlineButtonTypeDisabled")) {
        a->type = TGL_BTN_DISABLED;
    }
}

tgl_markup *tgl_markup_parse(const tgl_value *rm, int64_t bot_id, int mentioned)
{
    const char *n = name_of(rm);
    const tgl_value *rows;
    int kind, flags = 0, inl;
    size_t pos, i, j, nr, total = 0;
    uint8_t *b;
    tgl_markup *out;
    if (!strcmp(n, "replyInlineMarkup")) kind = TGL_MK_INLINE;
    else if (!strcmp(n, "replyKeyboardMarkup")) kind = TGL_MK_KEYBOARD;
    else if (!strcmp(n, "replyKeyboardHide")) kind = TGL_MK_HIDE;
    else if (!strcmp(n, "replyKeyboardForceReply")) kind = TGL_MK_FORCE;
    else return NULL;
    inl = kind == TGL_MK_INLINE;
    if (kind == TGL_MK_KEYBOARD) {
        if (flag(rm, "resize")) flags |= TGL_MKF_RESIZE;
        if (flag(rm, "single_use")) flags |= TGL_MKF_SINGLE_USE;
        if (flag(rm, "persistent")) flags |= TGL_MKF_PERSISTENT;
    }
    if (kind == TGL_MK_FORCE && flag(rm, "single_use")) flags |= TGL_MKF_SINGLE_USE;
    if (!inl && flag(rm, "selective")) flags |= TGL_MKF_SELECTIVE;
    if (kind == TGL_MK_FORCE || flag(rm, "force_reply")) flags |= TGL_MKF_FORCE_REPLY;
    if (mentioned) flags |= TGL_MKF_FOR_ME;
    if (!(b = (uint8_t *)calloc(1, TGL_MK_MAX_BYTES)))
        return NULL;
    b[0] = (uint8_t)kind; b[1] = (uint8_t)flags;
    for (i = 0; i < 8; i++) b[4 + i] = (uint8_t)((uint64_t)(bot_id > 0 ? bot_id : 0) >> (8 * i));
    b[3] = (uint8_t)clean(b + HEAD, TGL_MK_MAX_TEXT, field(rm, "placeholder"));
    pos = HEAD + b[3];
    rows = kind == TGL_MK_INLINE || kind == TGL_MK_KEYBOARD ? field(rm, "rows") : NULL;
    nr = items(rows, TGL_MK_MAX_ROWS);
    for (i = 0; i < nr; i++) {
        const tgl_value *bs = field(rows->items[i], "buttons");
        size_t nb = items(bs, TGL_MK_MAX_PER_ROW), at = pos++, count = 0;
        if (at >= TGL_MK_MAX_BYTES)
            break;
        for (j = 0; j < nb && total < TGL_MK_MAX_BUTTONS; j++) {
            const tgl_value *bt = bs->items[j], *st = field(bt, "style");
            uint8_t label[TGL_MK_MAX_TEXT];
            size_t tl = clean(label, sizeof label, field(bt, "text"));
            act_t a;
            action(&a, field(bt, "type"), inl);
            if (st) {
                if (flag(st, "bg_primary")) a.flags |= TGL_BTNF_PRIMARY;
                if (flag(st, "bg_danger")) a.flags |= TGL_BTNF_DANGER;
                if (flag(st, "bg_success")) a.flags |= TGL_BTNF_SUCCESS;
            }
            if (pos + BHEAD + tl + a.len + 2 > TGL_MK_MAX_BYTES) { total = TGL_MK_MAX_BUTTONS; break; }
            b[pos] = (uint8_t)a.type; b[pos + 1] = (uint8_t)a.flags; b[pos + 2] = (uint8_t)tl;
            b[pos + 3] = (uint8_t)a.len; b[pos + 4] = (uint8_t)(a.len >> 8);
            pos += BHEAD;
            memcpy(b + pos, label, tl); pos += tl; b[pos++] = 0;
            if (a.len) memcpy(b + pos, a.data, a.len);
            pos += a.len; b[pos++] = 0;
            count++; total++;
        }
        if (!count) { pos = at; continue; }
        b[at] = (uint8_t)count;
        b[2]++;
    }
    if ((inl || kind == TGL_MK_KEYBOARD) && !b[2] && !(flags & TGL_MKF_FORCE_REPLY)) {
        free(b);
        return NULL;
    }
    out = (tgl_markup *)malloc(sizeof *out + pos);
    if (out) {
        out->len = (uint16_t)pos;
        memcpy(out->d, b, pos);
    }
    free(b);
    return out;
}

size_t tgl_markup_size(const tgl_markup *m) { return m ? sizeof *m + m->len : 0; }

tgl_markup *tgl_markup_dup(const tgl_markup *m)
{
    tgl_markup *d = m ? (tgl_markup *)malloc(sizeof *m + m->len) : NULL;
    if (d)
        memcpy(d, m, sizeof *m + m->len);
    return d;
}

int tgl_markup_equal(const tgl_markup *a, const tgl_markup *b)
{
    if (!a || !b)
        return a == b;
    return a->len == b->len && memcmp(a->d, b->d, a->len) == 0;
}

int tgl_markup_kind(const tgl_markup *m) { return m ? m->d[0] : 0; }
int tgl_markup_flags(const tgl_markup *m) { return m ? m->d[1] : 0; }
int tgl_markup_rows(const tgl_markup *m) { return m ? m->d[2] : 0; }

int64_t tgl_markup_bot(const tgl_markup *m)
{
    uint64_t v = 0;
    int i;
    if (m)
        for (i = 0; i < 8; i++) v |= (uint64_t)m->d[4 + i] << (8 * i);
    return (int64_t)v;
}

void tgl_markup_placeholder(const tgl_markup *m, char out[TGL_MK_MAX_TEXT + 1])
{
    size_t n = m ? m->d[3] : 0;
    if (n)
        memcpy(out, m->d + HEAD, n);
    out[n] = 0;
}

/* The blocks that exist were built by parse or checked by unpack: the walk needs no checks. */
static size_t button_size(const uint8_t *p) { return BHEAD + p[2] + 1 + (size_t)(p[3] | p[4] << 8) + 1; }

int tgl_markup_row_count(const tgl_markup *m, int row)
{
    size_t pos;
    int r, j;
    if (row < 0 || row >= tgl_markup_rows(m))
        return 0;
    pos = HEAD + m->d[3];
    for (r = 0; r < row; r++) {
        int n = m->d[pos++];
        for (j = 0; j < n; j++) pos += button_size(m->d + pos);
    }
    return m->d[pos];
}

int tgl_markup_button(const tgl_markup *m, int row, int col, tgl_button *out)
{
    size_t pos;
    int r, j;
    if (row < 0 || row >= tgl_markup_rows(m) || col < 0)
        return 0;
    pos = HEAD + m->d[3];
    for (r = 0; r <= row; r++) {
        int n = m->d[pos++];
        for (j = 0; j < n; j++) {
            const uint8_t *p = m->d + pos;
            if (r == row && j == col) {
                out->type = p[0]; out->flags = p[1];
                out->text = (const char *)p + BHEAD;
                out->data = p + BHEAD + p[2] + 1;
                out->len = (size_t)(p[3] | p[4] << 8);
                return 1;
            }
            pos += button_size(p);
        }
    }
    return 0;
}

size_t tgl_markup_pack(const tgl_markup *m, uint8_t *out)
{
    if (!m)
        return 0;
    if (out)
        memcpy(out, m->d, m->len);
    return m->len;
}

static int valid(const uint8_t *p, size_t n)
{
    static const size_t cap[] = { 0, 0, TGL_MK_MAX_CALLBACK, TGL_MK_MAX_URL, TGL_MK_MAX_URL, TGL_MK_MAX_COPY, TGL_MK_MAX_QUERY, 0, 8, 0, 0 };
    size_t pos, r, j, total = 0;
    if (n < HEAD || n > TGL_MK_MAX_BYTES || p[0] < TGL_MK_INLINE || p[0] > TGL_MK_FORCE || p[1] > 63 || p[2] > TGL_MK_MAX_ROWS ||
        p[3] > TGL_MK_MAX_TEXT || (p[11] & 0x80) || HEAD + (size_t)p[3] > n || memchr(p + HEAD, 0, p[3]))
        return 0;
    pos = HEAD + p[3];
    for (r = 0; r < p[2]; r++) {
        size_t nb;
        if (pos >= n)
            return 0;
        nb = p[pos++];
        if (!nb || nb > TGL_MK_MAX_PER_ROW || (total += nb) > TGL_MK_MAX_BUTTONS)
            return 0;
        for (j = 0; j < nb; j++) {
            const uint8_t *b = p + pos, *text, *data;
            size_t tl, dl;
            if (pos + BHEAD > n || b[0] < TGL_BTN_TEXT || b[0] > TGL_BTN_UNSUPPORTED || b[1] > 15)
                return 0;
            tl = b[2]; dl = (size_t)(b[3] | b[4] << 8);
            if (tl > TGL_MK_MAX_TEXT || dl > cap[b[0]] || (b[0] == TGL_BTN_PROFILE && dl != 8) || pos + button_size(b) > n)
                return 0;
            text = b + BHEAD; data = text + tl + 1;
            if (text[tl] || data[dl] || memchr(text, 0, tl))
                return 0;
            if ((b[0] == TGL_BTN_URL || b[0] == TGL_BTN_URL_AUTH || b[0] == TGL_BTN_COPY || b[0] == TGL_BTN_SWITCH) &&
                memchr(data, 0, dl))
                return 0;
            pos += button_size(b);
        }
    }
    return pos == n;
}

tgl_markup *tgl_markup_unpack(const uint8_t *p, size_t n, int *bad)
{
    tgl_markup *m;
    if (!n)
        return NULL;
    if (!p || !valid(p, n) || !(m = (tgl_markup *)malloc(sizeof *m + n))) {
        if (bad)
            *bad = 1;
        return NULL;
    }
    m->len = (uint16_t)n;
    memcpy(m->d, p, n);
    return m;
}

static int prefix(const char *s, const char *pre)          /* ASCII, case ignored */
{
    for (; *pre; s++, pre++)
        if (((*s >= 'A' && *s <= 'Z') ? *s + 32 : *s) != *pre)
            return 0;
    return 1;
}

int tgl_markup_url_ok(const char *url, char name[33])
{
    const char *p;
    size_t n;
    if (name)
        name[0] = 0;
    if (!url)
        return 0;
    for (p = url; *p; p++)
        if ((uint8_t)*p <= 32 || *p == 127)
            return 0;
    if (p - url > TGL_MK_MAX_URL)
        return 0;
    if (prefix(url, "http://") || prefix(url, "https://")) {
        p = strchr(url, ':') + 3;
        return *p && *p != '/' ? 1 : 0;
    }
    if (!prefix(url, "tg://resolve?domain="))
        return 0;
    p = url + strlen("tg://resolve?domain=");
    for (n = 0; p[n]; n++)
        if (n >= 32 || !((p[n] >= 'a' && p[n] <= 'z') || (p[n] >= 'A' && p[n] <= 'Z') || (p[n] >= '0' && p[n] <= '9') || p[n] == '_'))
            return 0;
    if (!n || !name)
        return 0;
    memcpy(name, p, n);
    name[n] = 0;
    return 2;
}

void tgl_markup_scan(tgl_markup_msg_fn msg, void *ctx, size_t n, int group, tgl_markup_state *out)
{
    size_t i;
    int answered = 0, force_seen = 0;
    out->kb_id = out->force_id = 0;
    for (i = n; i > 0; i--) {
        int id = 0, mine = 0, kind, flags;
        const tgl_markup *m = msg(ctx, i - 1, &id, &mine);
        if (mine)
            answered = 1;
        kind = tgl_markup_kind(m);
        flags = tgl_markup_flags(m);
        if (!kind || id <= 0)
            continue;
        if (group && (flags & TGL_MKF_SELECTIVE) && !(flags & TGL_MKF_FOR_ME))
            continue;
        if ((flags & TGL_MKF_FORCE_REPLY) && !force_seen) {
            force_seen = 1;
            if (!answered)
                out->force_id = id;
        }
        if (kind == TGL_MK_HIDE)
            return;
        if (kind == TGL_MK_KEYBOARD && tgl_markup_rows(m)) {
            out->kb_id = id;
            return;
        }
    }
}
