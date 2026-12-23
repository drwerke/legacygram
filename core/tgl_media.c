/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Photo downloads: see tgl_media.h for the contract. One network action per step, one queue, one media connection. */
#include "tgl_media.h"
#include "tgl_webp.h"
#include "tgl_heif.h"
#include "tgl_chats.h"
#include "tgl_voice.h"
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CALL_MS        20000
#define BUF_TOTAL_MAX  (16 << 20)         /* partial data kept for all files together */
#define MAX_NET_FAILS  3
#define MAX_MIGRATES   2
#define MAX_FLOOD_FILE 60                 /* seconds a single file is willing to wait */
#define MAX_FLOOD_ALL  3600
#define MAX_AUTH_BYTES 4096

enum { X_ACTIVE = 0, X_DONE };
enum { N_FETCH = 0, N_AUTH, N_REFRESH };

typedef struct { int64_t id; int prio; } req_t;
typedef struct {
    tgl_media_ref ref;
    int dc, cap_bytes, state, need;
    req_t req[TGL_MEDIA_MAX_MERGED]; int nreq, emitted;
    uint8_t *buf; size_t len, cap;
    int result; char detail[48];
    char *path; int fd;                  /* a transfer to disk: its file, open until complete (buf stays NULL) */
    int net_fail, migrates, refreshed, authed, floods;
    unsigned seq;
} xfer_t;

struct tgl_media {
    tgl_client *c;
    struct tgl_chats *chats;
    xfer_t *x[TGL_MEDIA_MAX_QUEUE]; int nx;
    tgl_client *mc; int mc_dc, mc_ready;
    int64_t mc_last_use, wait_until;
    int idle_ms;
    int64_t next_id;
    unsigned seq, epoch;
};

/* ---------- pure helpers ---------- */

/* Fixed JPEG header of Telegram's stripped thumbnails (standard Huffman tables, fixed quantization tables); height at 164,
 * width at 166. */
static const uint8_t JPEG_HEAD[623] = {
    0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01, 0x01, 0x00, 0x00, 0x01,
    0x00, 0x01, 0x00, 0x00, 0xff, 0xdb, 0x00, 0x43, 0x00, 0x28, 0x1c, 0x1e, 0x23, 0x1e, 0x19, 0x28,
    0x23, 0x21, 0x23, 0x2d, 0x2b, 0x28, 0x30, 0x3c, 0x64, 0x41, 0x3c, 0x37, 0x37, 0x3c, 0x7b, 0x58,
    0x5d, 0x49, 0x64, 0x91, 0x80, 0x99, 0x96, 0x8f, 0x80, 0x8c, 0x8a, 0xa0, 0xb4, 0xe6, 0xc3, 0xa0,
    0xaa, 0xda, 0xad, 0x8a, 0x8c, 0xc8, 0xff, 0xcb, 0xda, 0xee, 0xf5, 0xff, 0xff, 0xff, 0x9b, 0xc1,
    0xff, 0xff, 0xff, 0xfa, 0xff, 0xe6, 0xfd, 0xff, 0xf8, 0xff, 0xdb, 0x00, 0x43, 0x01, 0x2b, 0x2d,
    0x2d, 0x3c, 0x35, 0x3c, 0x76, 0x41, 0x41, 0x76, 0xf8, 0xa5, 0x8c, 0xa5, 0xf8, 0xf8, 0xf8, 0xf8,
    0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8,
    0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8,
    0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xf8, 0xff, 0xc0,
    0x00, 0x11, 0x08, 0x00, 0x00, 0x00, 0x00, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x01, 0x03, 0x11,
    0x01, 0xff, 0xc4, 0x00, 0x1f, 0x00, 0x00, 0x01, 0x05, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09,
    0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x10, 0x00, 0x02, 0x01, 0x03, 0x03, 0x02, 0x04, 0x03, 0x05,
    0x05, 0x04, 0x04, 0x00, 0x00, 0x01, 0x7d, 0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21,
    0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23,
    0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0, 0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17,
    0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a,
    0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a,
    0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a,
    0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99,
    0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7,
    0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5,
    0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1,
    0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9, 0xfa, 0xff, 0xc4, 0x00, 0x1f, 0x01, 0x00, 0x03,
    0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0xff, 0xc4, 0x00, 0xb5, 0x11, 0x00,
    0x02, 0x01, 0x02, 0x04, 0x04, 0x03, 0x04, 0x07, 0x05, 0x04, 0x04, 0x00, 0x01, 0x02, 0x77, 0x00,
    0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13,
    0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0, 0x15,
    0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27,
    0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69,
    0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88,
    0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6,
    0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4,
    0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2,
    0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8, 0xf9,
    0xfa, 0xff, 0xda, 0x00, 0x0c, 0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3f, 0x00,};
#define HEAD_H 164
#define HEAD_W 166

int tgl_photo_expand_stripped(const uint8_t *st, size_t n, uint8_t **out, size_t *out_n)
{
    uint8_t *d;
    size_t body;
    if (out) *out = NULL;
    if (out_n) *out_n = 0;
    if (!st || !out || !out_n || n < 4 || n > 1024 || st[0] != 1)
        return TGL_ERR_PROTO;
    body = n - 3;
    d = (uint8_t *)malloc(sizeof JPEG_HEAD + body + 2);
    if (!d)
        return TGL_ERR_MEM;
    memcpy(d, JPEG_HEAD, sizeof JPEG_HEAD);
    d[HEAD_H] = st[1];
    d[HEAD_W] = st[2];
    memcpy(d + sizeof JPEG_HEAD, st + 3, body);
    d[sizeof JPEG_HEAD + body] = 0xff;
    d[sizeof JPEG_HEAD + body + 1] = 0xd9;
    *out = d;
    *out_n = sizeof JPEG_HEAD + body + 2;
    return TGL_OK;
}

int tgl_photo_pick_size(const tgl_photo_size *sz, size_t n, int box_w, int box_h, int max_px)
{
    int best = -1, big = -1;
    size_t i;
    if (!sz)
        return -1;
    if (max_px <= 0 || max_px > TGL_MEDIA_MAX_PIXELS)
        max_px = TGL_MEDIA_MAX_PIXELS;
    for (i = 0; i < n; i++) {
        int64_t a = (int64_t)sz[i].w * sz[i].h;
        if (sz[i].w <= 0 || sz[i].h <= 0 || sz[i].w > max_px || sz[i].h > max_px)
            continue;
        if (big < 0 || a > (int64_t)sz[big].w * sz[big].h)
            big = (int)i;
        if ((sz[i].w >= box_w || sz[i].h >= box_h) && (best < 0 || a < (int64_t)sz[best].w * sz[best].h))
            best = (int)i;
    }
    return best >= 0 ? best : big;
}

/* A complete JPEG: SOI first, EOI last (optional zero padding after it). */
static int jpeg_complete(const uint8_t *p, size_t n)
{
    size_t k = 0;
    if (n < 4 || p[0] != 0xff || p[1] != 0xd8)
        return 0;
    while (n > 2 && p[n - 1] == 0 && k < 16) { n--; k++; }
    return p[n - 2] == 0xff && p[n - 1] == 0xd9;
}

/* ---------- queue ---------- */

static int xprio(const xfer_t *x)
{
    int i, p = x->req[0].prio;
    for (i = 1; i < x->nreq; i++)
        if (x->req[i].prio > p)
            p = x->req[i].prio;
    return p;
}

/* Closes the file of a transfer to disk; an unfinished or failed one is removed. */
static void drop_file(xfer_t *x, int keep)
{
    if (!x->path)
        return;
    if (x->fd >= 0) {
        close(x->fd);
        x->fd = -1;
        if (!keep)
            unlink(x->path);
    }
}

/* Drops the bytes received so far; a disappearing picture's are overwritten first. */
static void x_drop(xfer_t *x)
{
    if (x->buf && x->ref.secret)
        tgl_wipe(x->buf, x->cap);
    free(x->buf);
    x->buf = NULL;
}

static void x_free(xfer_t *x)
{
    if (!x)
        return;
    drop_file(x, 0);
    free(x->path);
    x_drop(x);
    memset(x, 0, sizeof *x);
    free(x);
}

static void x_remove(tgl_media *m, int i)
{
    x_free(m->x[i]);
    memmove(&m->x[i], &m->x[i + 1], (size_t)(m->nx - i - 1) * sizeof m->x[0]);
    m->nx--;
}

static int same_pic(const tgl_media_ref *a, const tgl_media_ref *b)
{
    if (a->secret || b->secret)
        return 0;
    if (a->kind != b->kind || a->id != b->id || a->kind == TGL_MREF_DOC)       /* each request for a file has its own */
        return 0;
    if (a->kind == TGL_MREF_VOICE || a->kind == TGL_MREF_VIDEO || a->kind == TGL_MREF_STICKER || a->kind == TGL_MREF_IMAGE ||
        a->kind == TGL_MREF_SET_THUMB)
        return 1;
    if (a->kind == TGL_MREF_VIDEO_THUMB || a->kind == TGL_MREF_STICKER_THUMB)
        return strncmp(a->thumb_type, b->thumb_type, sizeof a->thumb_type) == 0;
    if (a->kind == TGL_MREF_PHOTO)
        return strncmp(a->thumb_type, b->thumb_type, sizeof a->thumb_type) == 0;
    return a->big == b->big && a->peer_type == b->peer_type && a->peer_id == b->peer_id;
}

tgl_media *tgl_media_new(tgl_client *c, struct tgl_chats *chats)
{
    tgl_media *m;
    if (!c)
        return NULL;
    m = (tgl_media *)calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->c = c; m->chats = chats; m->next_id = 1; m->idle_ms = TGL_MEDIA_IDLE_MS; m->epoch = tgl_client_epoch(c);
    return m;
}

static void close_mc(tgl_media *m)
{
    if (m->mc) {
        tgl_client_free(m->mc);            /* saves the salt and unlinks it from the home client */
        m->mc = NULL;
    }
    m->mc_ready = 0;
}

void tgl_media_close_connection(tgl_media *m)
{
    if (m)
        close_mc(m);
}

int tgl_media_connected(const tgl_media *m) { return m && m->mc ? 1 : 0; }
void tgl_media_set_idle_ms(tgl_media *m, int ms) { if (m && ms > 0) m->idle_ms = ms; }

void tgl_media_free(tgl_media *m)
{
    int i;
    if (!m)
        return;
    close_mc(m);
    for (i = 0; i < m->nx; i++)
        x_free(m->x[i]);
    free(m);
}

int tgl_image_max_bytes(int kind)
{
    return kind == TGL_IMAGE_WEBP ? TGL_WEBP_MAX_BYTES : TGL_MEDIA_MAX_IMAGE;
}

int tgl_image_decode_ok(int kind, int w, int h, int progressive)
{
    int64_t px = (int64_t)w * h, max;
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || kind <= TGL_IMAGE_NONE || kind == TGL_IMAGE_OTHER || kind > TGL_IMAGE_BMP)
        return 0;
    if (kind == TGL_IMAGE_HEIC)                       /* read tile by tile (tgl_heic) */
        return px <= TGL_HEIF_MAX_PIXELS;
    if (kind == TGL_IMAGE_WEBP)
        return w <= TGL_WEBP_MAX_DIM && h <= TGL_WEBP_MAX_DIM;
    max = kind != TGL_IMAGE_JPEG ? 4096 * 3072 : progressive ? 16 * 1000 * 1000 : 40 * 1000 * 1000;
    return px <= max;
}

static int ref_ok(const tgl_media_ref *r)
{
    if (!r || r->id == 0 || r->dc_id < 0 || r->dc_id > 15 || r->size_hint < 0)
        return 0;
    if (r->kind == TGL_MREF_PHOTO)
        return r->file_ref_len >= 0 && r->file_ref_len <= TGL_MEDIA_MAX_FILEREF && r->thumb_type[0] &&
               memchr(r->thumb_type, 0, sizeof r->thumb_type) != NULL;
    if (r->kind == TGL_MREF_VOICE || r->kind == TGL_MREF_VIDEO || r->kind == TGL_MREF_STICKER || r->kind == TGL_MREF_IMAGE ||
        r->kind == TGL_MREF_DOC)
        return r->file_ref_len >= 0 && r->file_ref_len <= TGL_MEDIA_MAX_FILEREF;
    if (r->kind == TGL_MREF_VIDEO_THUMB || r->kind == TGL_MREF_STICKER_THUMB)
        return r->file_ref_len >= 0 && r->file_ref_len <= TGL_MEDIA_MAX_FILEREF && r->thumb_type[0] &&
               memchr(r->thumb_type, 0, sizeof r->thumb_type) != NULL;
    if (r->kind == TGL_MREF_SET_THUMB)
        return 1;
    if (r->kind == TGL_MREF_AVATAR)
        return r->peer_type >= -1 && r->peer_type <= TGL_PEER_CHANNEL && (r->peer_type == -1 || r->peer_id > 0);
    return 0;
}

int64_t tgl_media_request(tgl_media *m, const tgl_media_ref *ref, int prio)
{
    xfer_t *x;
    int i;
    if (!m || !ref_ok(ref))
        return TGL_ERR_ARG;
    for (i = 0; i < m->nx; i++) {
        xfer_t *y = m->x[i];
        if (y->state == X_ACTIVE && same_pic(&y->ref, ref)) {
            if (y->nreq >= TGL_MEDIA_MAX_MERGED)
                return TGL_MEDIA_ERR_QUEUE_FULL;
            y->req[y->nreq].id = m->next_id++;
            y->req[y->nreq].prio = prio;
            return y->req[y->nreq++].id;
        }
    }
    if (m->nx >= TGL_MEDIA_MAX_QUEUE)
        return TGL_MEDIA_ERR_QUEUE_FULL;
    x = (xfer_t *)calloc(1, sizeof *x);
    if (!x)
        return TGL_ERR_MEM;
    x->ref = *ref;
    x->fd = -1;
    x->dc = ref->dc_id;
    x->cap_bytes = ref->kind == TGL_MREF_AVATAR ? TGL_MEDIA_MAX_AVATAR :
                   ref->kind == TGL_MREF_VOICE ? TGL_MEDIA_MAX_VOICE :
                   ref->kind == TGL_MREF_VIDEO ? (ref->round ? TGL_MEDIA_MAX_ROUND : TGL_MEDIA_MAX_VIDEO) :
                   ref->kind == TGL_MREF_VIDEO_THUMB ? TGL_MEDIA_MAX_VTHUMB :
                   ref->kind == TGL_MREF_STICKER ? TGL_MEDIA_MAX_STICKER :
                   ref->kind == TGL_MREF_IMAGE ? TGL_MEDIA_MAX_IMAGE :
                   ref->kind == TGL_MREF_DOC ? TGL_MEDIA_MAX_DOC :
                   ref->kind == TGL_MREF_STICKER_THUMB || ref->kind == TGL_MREF_SET_THUMB ? TGL_MEDIA_MAX_STHUMB : TGL_MEDIA_MAX_PHOTO;
    x->req[0].id = m->next_id++; x->req[0].prio = prio; x->nreq = 1;
    x->seq = m->seq++;
    if (ref->size_hint > x->cap_bytes) {          /* refused at once, delivered by the next step */
        x->state = X_DONE; x->result = TGL_MEDIA_ERR_TOO_BIG;
    }
    m->x[m->nx++] = x;
    return x->req[0].id;
}

int64_t tgl_media_request_file(tgl_media *m, const tgl_media_ref *ref, int prio, const char *path)
{
    xfer_t *x;
    char *copy;
    int64_t id;
    int fd;
    if (!m || !ref || ref->kind != TGL_MREF_DOC || !path || !*path)
        return TGL_ERR_ARG;
    copy = (char *)malloc(strlen(path) + 1);
    if (!copy)
        return TGL_ERR_MEM;
    strcpy(copy, path);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    if (fd < 0) {
        free(copy);
        return TGL_MEDIA_ERR_DISK;
    }
    id = tgl_media_request(m, ref, prio);
    if (id <= 0) {
        close(fd);
        unlink(path);
        free(copy);
        return id;
    }
    x = m->x[m->nx - 1];                       /* never merged: the new one is last */
    x->path = copy;
    x->fd = fd;
    if (x->state == X_DONE)                    /* refused at once: nothing to keep */
        drop_file(x, 0);
    return id;
}

static xfer_t *find_req(const tgl_media *m, int64_t id, int *xi, int *ri)
{
    int i, j;
    for (i = 0; i < m->nx; i++)
        for (j = 0; j < m->x[i]->nreq; j++)
            if (m->x[i]->req[j].id == id) {
                if (xi) *xi = i;
                if (ri) *ri = j;
                return m->x[i];
            }
    return NULL;
}

int tgl_media_prioritize(tgl_media *m, int64_t id, int prio)
{
    int ri;
    xfer_t *x = m ? find_req(m, id, NULL, &ri) : NULL;
    if (!x || x->state != X_ACTIVE)
        return 0;
    x->req[ri].prio = prio;
    return 1;
}

int tgl_media_cancel(tgl_media *m, int64_t id)
{
    int xi, ri;
    xfer_t *x = m ? find_req(m, id, &xi, &ri) : NULL;
    if (!x)
        return 0;
    memmove(&x->req[ri], &x->req[ri + 1], (size_t)(x->nreq - ri - 1) * sizeof x->req[0]);
    x->nreq--;
    if (x->state == X_DONE && ri < x->emitted)
        x->emitted--;
    if (x->nreq == 0)
        x_remove(m, xi);
    return 1;
}

void tgl_media_cancel_all(tgl_media *m)
{
    if (!m)
        return;
    while (m->nx)
        x_remove(m, m->nx - 1);
}

int tgl_media_progress(const tgl_media *m, int64_t id, size_t *got, size_t *total)
{
    xfer_t *x = m ? find_req(m, id, NULL, NULL) : NULL;
    if (!x)
        return 0;
    if (got) *got = x->len;
    if (total) *total = (size_t)x->ref.size_hint;
    return 1;
}

int tgl_media_pending(const tgl_media *m)
{
    int i, n = 0;
    for (i = 0; m && i < m->nx; i++)
        n += m->x[i]->nreq - (m->x[i]->state == X_DONE ? m->x[i]->emitted : 0);
    return n;
}

/* ---------- scheduling ---------- */

static int cur_dc_match(const tgl_media *m, const xfer_t *x)
{
    return x->dc <= 0 || x->dc == tgl_client_dc(m->c) || (m->mc && x->dc == m->mc_dc);
}

static xfer_t *pick(const tgl_media *m)
{
    xfer_t *b = NULL;
    int i;
    for (i = 0; i < m->nx; i++) {
        xfer_t *x = m->x[i];
        if (x->state != X_ACTIVE)
            continue;
        if (!b || xprio(x) > xprio(b) ||
            (xprio(x) == xprio(b) && ((cur_dc_match(m, x) && !cur_dc_match(m, b)) ||
                                      (cur_dc_match(m, x) == cur_dc_match(m, b) && x->seq < b->seq))))
            b = x;
    }
    return b;
}

static int has_done(const tgl_media *m)
{
    int i;
    for (i = 0; i < m->nx; i++)
        if (m->x[i]->state == X_DONE)
            return 1;
    return 0;
}

static void idle_check(tgl_media *m)
{
    if (m->mc && tgl_client_now_ms() - m->mc_last_use >= m->idle_ms)
        close_mc(m);
}

int tgl_media_next_ms(tgl_media *m)
{
    int64_t now, w;
    int i, active = 0;
    if (!m)
        return -1;
    idle_check(m);
    for (i = 0; i < m->nx; i++)
        if (m->x[i]->state == X_ACTIVE)
            active = 1;
    if (has_done(m))
        return 0;
    if (!active)
        return -1;
    now = tgl_client_now_ms();
    w = m->wait_until - now;
    return w > 0 ? (int)(w > 0x7fffffff ? 0x7fffffff : w) : 0;
}

/* ---------- finishing ---------- */

static void finish(xfer_t *x, int result, const char *detail)
{
    x->state = X_DONE;
    x->result = result;
    x->emitted = 0;
    if (detail)
        snprintf(x->detail, sizeof x->detail, "%s", detail);
    if (result != TGL_OK) {
        drop_file(x, 0);
        x_drop(x);
        x->len = x->cap = 0;
    }
}

static void fail_all(tgl_media *m, int result)
{
    int i;
    for (i = 0; i < m->nx; i++)
        if (m->x[i]->state == X_ACTIVE)
            finish(m->x[i], result, NULL);
}

static int emit(tgl_media *m, tgl_media_result *res)
{
    int i;
    for (i = 0; i < m->nx; i++) {
        xfer_t *x = m->x[i];
        int last;
        if (x->state != X_DONE)
            continue;
        last = x->emitted == x->nreq - 1;
        res->id = x->req[x->emitted].id;
        res->result = x->result;
        snprintf(res->detail, sizeof res->detail, "%s", x->detail);
        if (x->result == TGL_OK && x->path) {
            res->data = NULL; res->len = x->len;           /* it is in the file */
        } else if (x->result == TGL_OK) {
            if (last) {
                res->data = x->buf; res->len = x->len;
                x->buf = NULL;
            } else {
                res->data = (uint8_t *)malloc(x->len ? x->len : 1);
                if (res->data) { memcpy(res->data, x->buf, x->len); res->len = x->len; }
                else res->result = TGL_ERR_MEM;
            }
        }
        x->emitted++;
        if (last)
            x_remove(m, i);
        return 1;
    }
    return 0;
}

/* ---------- network actions ---------- */

static tgl_value *vobj(tgl_client *c, const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(tgl_client_schema(c), name);
    int bad = o == NULL;
    const char *k;
    va_start(ap, name);
    while ((k = va_arg(ap, const char *)) != NULL) {
        tgl_value *v = va_arg(ap, tgl_value *);
        if (bad)
            tgl_value_free(v);
        else if (!v)
            bad = 1;
        else if (tgl_v_set(o, k, v) != TGL_OK)
            bad = 1;
    }
    va_end(ap);
    if (bad) {
        tgl_value_free(o);
        return NULL;
    }
    return o;
}
#define END ((const char *)NULL)

static tgl_value *location(tgl_client *c, const tgl_media_ref *r)
{
    char tt[8];
    if (r->kind == TGL_MREF_VOICE || r->kind == TGL_MREF_VIDEO || r->kind == TGL_MREF_STICKER ||
        r->kind == TGL_MREF_IMAGE || r->kind == TGL_MREF_DOC)                                        /* the document itself: an empty thumb_size means the file, not a thumbnail */
        return vobj(c, "inputDocumentFileLocation", "id", tgl_v_int(r->id), "access_hash", tgl_v_int(r->access_hash),
                    "file_reference", tgl_v_bytes(r->file_ref, (size_t)r->file_ref_len), "thumb_size", tgl_v_str(""), END);
    if (r->kind == TGL_MREF_VIDEO_THUMB || r->kind == TGL_MREF_STICKER_THUMB) {
        memcpy(tt, r->thumb_type, sizeof tt);
        tt[sizeof tt - 1] = 0;
        return vobj(c, "inputDocumentFileLocation", "id", tgl_v_int(r->id), "access_hash", tgl_v_int(r->access_hash),
                    "file_reference", tgl_v_bytes(r->file_ref, (size_t)r->file_ref_len), "thumb_size", tgl_v_str(tt), END);
    }
    if (r->kind == TGL_MREF_SET_THUMB)
        return vobj(c, "inputStickerSetThumb", "stickerset", vobj(c, "inputStickerSetID", "id", tgl_v_int(r->id), "access_hash",
                    tgl_v_int(r->access_hash), END), "thumb_version", tgl_v_int(r->thumb_version), END);
    if (r->kind == TGL_MREF_PHOTO) {
        memcpy(tt, r->thumb_type, sizeof tt);
        tt[sizeof tt - 1] = 0;
        return vobj(c, "inputPhotoFileLocation", "id", tgl_v_int(r->id), "access_hash", tgl_v_int(r->access_hash),
                    "file_reference", tgl_v_bytes(r->file_ref, (size_t)r->file_ref_len), "thumb_size", tgl_v_str(tt), END);
    } else {
        tgl_value *ip;
        if (r->peer_type == -1)
            ip = vobj(c, "inputPeerSelf", END);
        else if (r->peer_type == TGL_PEER_USER)
            ip = vobj(c, "inputPeerUser", "user_id", tgl_v_int(r->peer_id), "access_hash", tgl_v_int(r->peer_hash), END);
        else if (r->peer_type == TGL_PEER_GROUP)
            ip = vobj(c, "inputPeerChat", "chat_id", tgl_v_int(r->peer_id), END);
        else
            ip = vobj(c, "inputPeerChannel", "channel_id", tgl_v_int(r->peer_id), "access_hash", tgl_v_int(r->peer_hash), END);
        if (r->big)
            return vobj(c, "inputPeerPhotoFileLocation", "big", tgl_v_bool(1), "peer", ip, "photo_id", tgl_v_int(r->id), END);
        return vobj(c, "inputPeerPhotoFileLocation", "peer", ip, "photo_id", tgl_v_int(r->id), END);
    }
}

static int flood_seconds(const tgl_rpc_error *e)
{
    const char *u = strrchr(e->message, '_');
    long v = u ? strtol(u + 1, NULL, 10) : 0;
    return v < 0 ? 0 : v > MAX_FLOOD_ALL ? MAX_FLOOD_ALL : (int)v;
}

static int migrate_dc(const tgl_rpc_error *e)
{
    static const char P[] = "FILE_MIGRATE_";
    const char *p;
    int v = 0;
    if (e->code != 303 || strncmp(e->message, P, sizeof P - 1) != 0)
        return 0;
    p = e->message + sizeof P - 1;
    if (!*p)
        return 0;
    for (; *p; p++) {
        if (*p < '0' || *p > '9' || v > 100)
            return 0;
        v = v * 10 + (*p - '0');
    }
    return v;
}

/* Handles a failed network action. Returns 1 when the step is over with *ret as its return value. */
static int handle_err(tgl_media *m, xfer_t *x, tgl_client *cl, int rc, int *ret)
{
    *ret = 0;
    if (rc == TGL_ERR_INTERRUPTED || rc == TGL_ERR_MEM || rc == TGL_ERR_KEY_REJECTED) {
        if (cl != m->c) m->mc_ready = 0;
        *ret = rc;
        return 1;
    }
    if (rc == TGL_ERR_LOGGED_OUT) {
        close_mc(m);
        m->epoch = tgl_client_epoch(m->c);
        fail_all(m, TGL_ERR_LOGGED_OUT);
        *ret = rc;
        return 1;
    }
    if (rc == TGL_ERR_PROTO) {                        /* an answer that cannot be decoded */
        finish(x, TGL_MEDIA_ERR_BAD_DATA, "undecodable answer");
        return 1;
    }
    /* TGL_ERR_NET, TIMEOUT, TRANSPORT, SECURITY: the connection, not the file */
    if (cl != m->c) m->mc_ready = 0;
    if (++x->net_fail >= MAX_NET_FAILS)
        finish(x, TGL_MEDIA_ERR_NET, NULL);
    *ret = rc;
    return 1;
}

static int total_buffered(const tgl_media *m)
{
    size_t t = 0;
    int i;
    for (i = 0; i < m->nx; i++)
        if (!m->x[i]->path)
            t += m->x[i]->len;
    return t > 0x7fffffff ? 0x7fffffff : (int)t;
}

static void make_room(tgl_media *m, const xfer_t *keep)
{
    while (total_buffered(m) + TGL_MEDIA_CHUNK > BUF_TOTAL_MAX) {
        xfer_t *v = NULL;
        int i;
        for (i = 0; i < m->nx; i++) {
            xfer_t *x = m->x[i];
            if (x != keep && !x->path && x->state == X_ACTIVE && x->len > 0 && (!v || xprio(x) < xprio(v)))
                v = x;
        }
        if (!v)
            return;
        x_drop(v);                                      /* restarts from the beginning later */
        v->len = v->cap = 0;
    }
}

/* Writes a chunk of a transfer to disk at its place; 0 when it cannot (disk full). */
static int write_chunk(xfer_t *x, const uint8_t *p, size_t n)
{
    size_t done = 0;
    while (done < n) {
        ssize_t w = pwrite(x->fd, p + done, n - done, (off_t)(x->len + done));
        if (w <= 0)
            return 0;
        done += (size_t)w;
    }
    x->len += n;
    return 1;
}

static int append(xfer_t *x, const uint8_t *p, size_t n)
{
    if (x->len + n > x->cap) {
        size_t nc = x->cap ? x->cap * 2 : TGL_MEDIA_CHUNK;
        uint8_t *nb;
        while (nc < x->len + n) nc *= 2;
        if (nc > (size_t)x->cap_bytes + TGL_MEDIA_CHUNK) nc = (size_t)x->cap_bytes + TGL_MEDIA_CHUNK;
        if (x->ref.secret) {                        /* realloc would leave a copy behind */
            nb = (uint8_t *)malloc(nc);
            if (!nb)
                return 0;
            if (x->len)
                memcpy(nb, x->buf, x->len);
            x_drop(x);
        } else {
            nb = (uint8_t *)realloc(x->buf, nc);
            if (!nb)
                return 0;
        }
        x->buf = nb; x->cap = nc;
    }
    if (n)
        memcpy(x->buf + x->len, p, n);
    x->len += n;
    return 1;
}

/* MTProto already guarantees the bytes; this only catches a wrong or truncated file. The announced size is a hint: a JPEG
 * with its end marker is accepted with another size, and one without the marker when the size matches or is unknown. */
static void complete(xfer_t *x)
{
    if (x->ref.kind == TGL_MREF_DOC) {
        /* Any file at all: only its size can be checked. */
        if (x->ref.size_hint > 0 && x->len != (size_t)x->ref.size_hint) {
            finish(x, TGL_MEDIA_ERR_BAD_DATA, "wrong file size");
        } else if (ftruncate(x->fd, (off_t)x->len) != 0) {      /* a restarted transfer may have written further */
            finish(x, TGL_MEDIA_ERR_DISK, NULL);
        } else {
            drop_file(x, 1);
            finish(x, TGL_OK, NULL);
        }
        return;
    }
    if (x->ref.kind == TGL_MREF_VOICE) {
        /* A voice file must be a whole, well formed OGG/Opus stream (every CRC checked), and have the announced size when the
         * server announced one. This is also what keeps a truncated or hostile file away from the player. */
        tgl_voice_dec *d = NULL;
        int rc = x->len ? tgl_voice_dec_open(x->buf, x->len, 8000, &d) : TGL_VOICE_ERR_EMPTY;
        tgl_voice_dec_free(d);
        if (rc == TGL_ERR_MEM)
            finish(x, TGL_ERR_MEM, NULL);
        else if (rc != TGL_OK || (x->ref.size_hint > 0 && x->len != (size_t)x->ref.size_hint))
            finish(x, TGL_MEDIA_ERR_BAD_DATA, x->len ? "not a complete OGG/Opus file" : "empty file");
        else
            finish(x, TGL_OK, NULL);
        return;
    }
    int ok;
    if (x->ref.kind == TGL_MREF_VIDEO) {
        /* Only the size is checked here: whether the container and codec are playable is decided by tgl_mp4_probe on the finished
         * file, before any player sees it. */
        if (x->len < 16 || (x->ref.size_hint > 0 && x->len != (size_t)x->ref.size_hint))
            finish(x, TGL_MEDIA_ERR_BAD_DATA, x->len ? "wrong video size" : "empty file");
        else
            finish(x, TGL_OK, NULL);
        return;
    }
    if (x->ref.kind == TGL_MREF_IMAGE) {
        /* An original: it must start like one of the pictures we read and have the announced size. Which one it really is, and
         * whether its dimensions are safe, is for the decoder to check before decoding. */
        const uint8_t *b = x->buf;
        int known = x->len > 16 && ((b[0] == 0xff && b[1] == 0xd8) || memcmp(b, "\x89PNG\r\n\x1a\n", 8) == 0 ||
                                    memcmp(b, "GIF8", 4) == 0 || tgl_webp_sniff(b, x->len) || tgl_heif_sniff(b, x->len) ||
                                    memcmp(b, "II*\0", 4) == 0 || memcmp(b, "MM\0*", 4) == 0 || memcmp(b, "BM", 2) == 0);
        if (!known || (x->ref.size_hint > 0 && x->len != (size_t)x->ref.size_hint))
            finish(x, TGL_MEDIA_ERR_BAD_DATA, x->len ? "not a complete picture" : "empty file");
        else
            finish(x, TGL_OK, NULL);
        return;
    }
    if (x->ref.kind == TGL_MREF_STICKER || x->ref.kind == TGL_MREF_STICKER_THUMB || x->ref.kind == TGL_MREF_SET_THUMB) {
        /* A sticker must be a WebP container; the size must match when announced. A thumbnail may also be a complete JPEG (older
         * sets). Whether it decodes within the picture limits is decided by tgl_webp_decode before anything is drawn. */
        int webp = tgl_webp_sniff(x->buf, x->len);
        int jpg = x->ref.kind != TGL_MREF_STICKER && x->len > 4 && x->buf[0] == 0xff && x->buf[1] == 0xd8 && jpeg_complete(x->buf, x->len);
        if ((!webp && !jpg) || (webp && x->ref.size_hint > 0 && x->len != (size_t)x->ref.size_hint))
            finish(x, TGL_MEDIA_ERR_BAD_DATA, x->len ? "not a WebP sticker" : "empty file");
        else
            finish(x, TGL_OK, NULL);
        return;
    }
    ok = x->len > 4 && x->buf[0] == 0xff && x->buf[1] == 0xd8 &&
             (x->ref.size_hint <= 0 || x->len == (size_t)x->ref.size_hint || jpeg_complete(x->buf, x->len));
    if (!ok)
        finish(x, TGL_MEDIA_ERR_BAD_DATA, x->len ? "incomplete or not a JPEG" : "empty file");
    else
        finish(x, TGL_OK, NULL);
}

/* Returns the client for x's DC, creating the media connection when needed; NULL + *err on failure. */
static tgl_client *client_for(tgl_media *m, xfer_t *x, int *err)
{
    *err = TGL_OK;
    if (x->dc <= 0 || x->dc == tgl_client_dc(m->c))
        return m->c;
    if (m->mc && m->mc_dc != x->dc)
        close_mc(m);
    if (!m->mc) {
        m->mc = tgl_client_new_media(m->c, x->dc);
        if (!m->mc) {
            *err = TGL_ERR_ARG;
            return NULL;
        }
        m->mc_dc = x->dc;
        m->mc_ready = 0;
    }
    return m->mc;
}

static int step_fetch(tgl_media *m, xfer_t *x, tgl_client *cl)
{
    tgl_value *q, *res = NULL, *loc;
    const tgl_value *b;
    const tgl_rpc_error *e;
    size_t got;
    int rc, ret, limit = TGL_MEDIA_CHUNK;
    if (cl != m->c && !m->mc_ready) {                       /* connecting is a step of its own */
        rc = tgl_client_connect(cl);
        if (rc != TGL_OK) {
            if (handle_err(m, x, cl, rc, &ret))
                return ret;
        }
        m->mc_ready = 1;
        m->mc_last_use = tgl_client_now_ms();
        return 0;
    }
    make_room(m, x);
    loc = location(cl, &x->ref);
    q = loc ? vobj(cl, "upload.getFile", "precise", tgl_v_bool(1), "location", loc, "offset", tgl_v_int((int64_t)x->len),
                   "limit", tgl_v_int(limit), END) : NULL;
    if (!q)
        return TGL_ERR_MEM;
    rc = tgl_client_call(cl, q, CALL_MS, &res);
    tgl_value_free(q);
    if (cl != m->c)
        m->mc_last_use = tgl_client_now_ms();
    if (rc == TGL_ERR_RPC) {
        int mig, flood;
        e = tgl_client_last_rpc_error(cl);
        mig = migrate_dc(e);
        if (mig) {
            if (x->migrates++ >= MAX_MIGRATES || mig < 1 || mig > 15) {
                finish(x, TGL_MEDIA_ERR_REJECTED, "migration loop");
                return 0;
            }
            x->dc = mig; x->len = 0; x->need = N_FETCH; x->authed = 0;
            return 0;
        }
        if (e->code == 401) {
            if (cl == m->c) { finish(x, TGL_MEDIA_ERR_AUTH, e->message); return 0; }
            if (x->authed) {                                 /* the imported authorization did not help: start over later */
                tgl_client_media_forget_key(cl);
                m->mc_ready = 0;
                finish(x, TGL_MEDIA_ERR_AUTH, e->message);
            } else {
                x->need = N_AUTH;
            }
            return 0;
        }
        if (strncmp(e->message, "FILE_REFERENCE_", 15) == 0) {
            if (!x->refreshed && (x->ref.kind == TGL_MREF_PHOTO || x->ref.kind == TGL_MREF_VOICE || x->ref.kind == TGL_MREF_VIDEO ||
                                x->ref.kind == TGL_MREF_VIDEO_THUMB ||
                                x->ref.kind == TGL_MREF_STICKER || x->ref.kind == TGL_MREF_STICKER_THUMB ||
                                x->ref.kind == TGL_MREF_IMAGE || x->ref.kind == TGL_MREF_DOC) && m->chats &&
                (x->ref.msg_id > 0 || x->ref.kind == TGL_MREF_STICKER || x->ref.kind == TGL_MREF_STICKER_THUMB))
                x->need = N_REFRESH;
            else
                finish(x, TGL_MEDIA_ERR_EXPIRED, e->message);
            return 0;
        }
        flood = e->code == 420 ? flood_seconds(e) : 0;
        if (e->code == 420) {
            m->wait_until = tgl_client_now_ms() + (int64_t)flood * 1000;
            if (flood > MAX_FLOOD_FILE || ++x->floods > 3)
                finish(x, TGL_MEDIA_ERR_FLOOD, e->message);
            return 0;
        }
        if (e->code >= 500) {                                /* the server has a problem: same as a lost connection */
            if (++x->net_fail >= MAX_NET_FAILS)
                finish(x, TGL_MEDIA_ERR_NET, e->message);
            return TGL_ERR_NET;
        }
        finish(x, TGL_MEDIA_ERR_REJECTED, e->message);
        return 0;
    }
    if (rc != TGL_OK) {
        if (handle_err(m, x, cl, rc, &ret))
            return ret;
        return 0;
    }
    if (res && res->name && strcmp(res->name, "upload.fileCdnRedirect") == 0) {
        tgl_value_free(res);
        finish(x, TGL_ERR_UNSUPPORTED, "cdn redirect");
        return 0;
    }
    b = res && res->name && strcmp(res->name, "upload.file") == 0 ? tgl_get(res, "bytes") : NULL;
    if (!b || b->kind != TGL_V_BYTES || b->nbytes > (size_t)limit) {
        tgl_value_free(res);
        finish(x, TGL_MEDIA_ERR_BAD_DATA, "bad chunk");
        return 0;
    }
    got = b->nbytes;
    if (x->len + got > (size_t)x->cap_bytes) {
        tgl_value_free(res);
        finish(x, TGL_MEDIA_ERR_TOO_BIG, NULL);
        return 0;
    }
    if (x->path) {
        rc = 1;
        if (!write_chunk(x, b->bytes, got)) {
            tgl_value_free(res);
            finish(x, TGL_MEDIA_ERR_DISK, NULL);
            return 0;
        }
        x->refreshed = x->floods = 0;           /* a long download may meet each of these more than once */
    } else {
        rc = append(x, b->bytes, got);
    }
    if (x->ref.secret && got)
        tgl_wipe((void *)b->bytes, got);
    if (!rc) {
        tgl_value_free(res);
        return TGL_ERR_MEM;
    }
    tgl_value_free(res);
    x->net_fail = 0;
    if (got < (size_t)limit || (x->ref.size_hint > 0 && x->len == (size_t)x->ref.size_hint))
        complete(x);
    return 0;
}

static int step_auth(tgl_media *m, xfer_t *x, tgl_client *cl)
{
    tgl_value *q, *res = NULL, *ires = NULL;
    const tgl_value *id, *by;
    int rc, ret;
    if (cl == m->c) {                                       /* cannot happen: the home DC is always authorized */
        finish(x, TGL_MEDIA_ERR_AUTH, NULL);
        return 0;
    }
    q = vobj(m->c, "auth.exportAuthorization", "dc_id", tgl_v_int(x->dc), END);
    if (!q)
        return TGL_ERR_MEM;
    rc = tgl_client_call(m->c, q, CALL_MS, &res);
    tgl_value_free(q);
    if (rc == TGL_ERR_RPC) {
        finish(x, TGL_MEDIA_ERR_AUTH, tgl_client_last_rpc_error(m->c)->message);
        return 0;
    }
    if (rc != TGL_OK) {
        if (handle_err(m, x, m->c, rc, &ret))
            return ret;
        return 0;
    }
    id = tgl_get(res, "id"); by = tgl_get(res, "bytes");
    if (!id || id->kind != TGL_V_INT || !by || by->kind != TGL_V_BYTES || by->nbytes == 0 || by->nbytes > MAX_AUTH_BYTES) {
        tgl_value_free(res);
        finish(x, TGL_MEDIA_ERR_AUTH, "bad export");
        return 0;
    }
    q = vobj(cl, "auth.importAuthorization", "id", tgl_v_int(id->i), "bytes", tgl_v_bytes(by->bytes, by->nbytes), END);
    tgl_value_free(res);
    if (!q)
        return TGL_ERR_MEM;
    rc = tgl_client_call(cl, q, CALL_MS, &ires);
    tgl_value_free(q);
    m->mc_last_use = tgl_client_now_ms();
    if (rc == TGL_ERR_RPC) {
        finish(x, TGL_MEDIA_ERR_AUTH, tgl_client_last_rpc_error(cl)->message);
        return 0;
    }
    if (rc != TGL_OK) {
        if (handle_err(m, x, cl, rc, &ret))
            return ret;
        return 0;
    }
    tgl_value_free(ires);
    x->authed = 1;
    x->need = N_FETCH;
    return 0;
}

static int step_refresh(tgl_media *m, xfer_t *x)
{
    int rc, ret;
    x->refreshed = 1;
    rc = tgl_chats_photo_refresh(m->chats, &x->ref);
    if (rc == TGL_OK) {
        x->need = N_FETCH;
        if (!x->path)
            x->len = 0;                      /* the same document: a file on disk goes on where it was */
        return 0;
    }
    if (rc == TGL_ERR_RPC || rc == TGL_ERR_ARG || rc == TGL_ERR_PROTO) {
        finish(x, TGL_MEDIA_ERR_EXPIRED, NULL);
        return 0;
    }
    x->refreshed = 0;                                      /* connection trouble: try the refresh again */
    if (handle_err(m, x, m->c, rc, &ret))
        return ret;
    return 0;
}

int tgl_media_step(tgl_media *m, tgl_media_result *res)
{
    xfer_t *x;
    tgl_client *cl;
    int err, rc;
    if (!m || !res)
        return TGL_ERR_ARG;
    memset(res, 0, sizeof *res);
    if (tgl_client_epoch(m->c) != m->epoch) {               /* login lost or reset: the media keys are gone */
        close_mc(m);
        m->epoch = tgl_client_epoch(m->c);
    }
    idle_check(m);
    if (emit(m, res))
        return 1;
    x = pick(m);
    if (!x || tgl_client_now_ms() < m->wait_until)
        return 0;
    if (x->need == N_REFRESH) {
        rc = step_refresh(m, x);
    } else {
        cl = client_for(m, x, &err);
        if (!cl) {
            finish(x, TGL_MEDIA_ERR_REJECTED, "unknown DC");
            rc = 0;
        } else if (x->need == N_AUTH) {
            rc = step_auth(m, x, cl);
        } else {
            rc = step_fetch(m, x, cl);
        }
    }
    if (rc < 0)
        return rc;
    return emit(m, res) ? 1 : 0;
}
