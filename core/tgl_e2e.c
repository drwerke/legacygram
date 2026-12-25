/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Secret chats: keys, the MTProto 2.0 envelope, sequence numbers, the inner TL objects, re-keying and the state blob.
 * The inner schema is decoded by hand, by constructor id: several layers give one name to different constructors, and
 * every read here is bounded by the tgl_rbuf of one already authenticated plaintext. */
#include <stdlib.h>
#include <string.h>
#include "tgl_e2e.h"
#include "tgl_crypto.h"
#include "tgl_tl.h"
#include "tgl_call.h"      /* tgl_call_key_fingerprint: the same "last 64 bits of SHA1(key)" */

#define ID_VECTOR      0x1cb5c415u
#define ID_LAYER       0x1be31789u
#define ID_MSG73       0x91cc4674u
#define ID_MSG45       0x36b091deu
#define ID_MSG17       0x204d3878u
#define ID_MSG8        0x1f814f1fu
#define ID_SVC17       0x73164160u
#define ID_SVC8        0xaa48327du
#define ACT_TTL        0xa1733aecu
#define ACT_READ       0x0c4f40beu
#define ACT_DELETE     0x65614304u
#define ACT_SCREENSHOT 0x8ac1f475u
#define ACT_FLUSH      0x6719e45cu
#define ACT_RESEND     0x511110b0u
#define ACT_LAYER      0xf3048883u
#define ACT_TYPING     0xccb27641u
#define ACT_REQ_KEY    0xf3c9611bu
#define ACT_ACC_KEY    0x6fe1735bu
#define ACT_ABORT_KEY  0xdd05ec6bu
#define ACT_COMMIT_KEY 0xec2e0b9bu
#define ACT_NOOP       0xa82fdd63u
#define TYPING_CANCEL  0xfd5ec8f5u
#define MEDIA_EMPTY    0x089f5c4au
#define MEDIA_WEBPAGE  0xe50511d8u

#define MAX_IDS 1000               /* random ids in one received action */
#define MAX_TEXT_BYTES_IN (4 * TGL_E2E_MAX_TEXT)   /* a longer received text is cut */
#define MAX_BODY_OUT (48 * 1024)   /* one message of ours, links included */
#define MAX_ENTS 200

static const struct { uint32_t id; uint8_t type; char extra; } ENT[] = {
    { 0xbd610bc9u, TGL_FMT_BOLD, 0 }, { 0x826f8b60u, TGL_FMT_ITALIC, 0 }, { 0x28a20571u, TGL_FMT_CODE, 0 },
    { 0x73924be0u, TGL_FMT_PRE, 's' }, { 0x76a6d327u, TGL_FMT_TEXT_URL, 's' }, { 0x6ed02538u, TGL_FMT_URL, 0 },
    { 0x64e475c2u, TGL_FMT_EMAIL, 0 }, { 0xfa04579du, TGL_FMT_MENTION, 0 }, { 0x6f635b0du, TGL_FMT_HASHTAG, 0 },
    { 0x9c4e7e8bu, TGL_FMT_UNDERLINE, 0 }, { 0xbf0693d4u, TGL_FMT_STRIKE, 0 }, { 0x020df5d0u, TGL_FMT_QUOTE, 0 },
    /* read and dropped */
    { 0x32ca960fu, TGL_FMT_SPOILER, 0 }, { 0xc8cf05f8u, 0, 'l' }, { 0xbb92ba95u, 0, 0 }, { 0x6cef8ac7u, 0, 0 },
};

/* ------------------------------------------------------------------ memory */

static void wfree(void *p, size_t n)
{
    if (p) {
        tgl_wipe(p, n);
        free(p);
    }
}

static uint8_t *bdup(const uint8_t *p, size_t n)
{
    uint8_t *d = (uint8_t *)malloc(n ? n : 1);
    if (d && n)
        memcpy(d, p, n);
    return d;
}

/* Grows *arr by one element; the old block is wiped (it can point to secrets). */
static void *push(void **arr, uint32_t *n, size_t elem, uint32_t at)
{
    uint8_t *a = (uint8_t *)calloc((size_t)*n + 1, elem);
    if (!a)
        return NULL;
    if (*n) {
        memcpy(a, *arr, at * elem);
        memcpy(a + (at + 1) * elem, (uint8_t *)*arr + at * elem, (*n - at) * elem);
    }
    wfree(*arr, *n * elem);             /* an emptied array still has its block */
    *arr = a;
    (*n)++;
    return a + at * elem;
}

static void drop_at(void *arr, uint32_t *n, size_t elem, uint32_t at)
{
    uint8_t *a = (uint8_t *)arr;
    memmove(a + at * elem, a + (at + 1) * elem, (*n - at - 1) * elem);
    tgl_wipe(a + (*n - 1) * elem, elem);
    (*n)--;
}

static void msg_wipe(tgl_e2e_msg *m)
{
    if (m->text)
        wfree(m->text, strlen(m->text));
    if (m->fmt)
        wfree(m->fmt, m->fmt->bytes);
    memset(m, 0, sizeof *m);
}

static void hist_drop(tgl_e2e_chat *c, uint32_t i)
{
    msg_wipe(&c->msg[i]);
    drop_at(c->msg, &c->nmsg, sizeof *c->msg, i);
}

static void items_clear(tgl_e2e_item **a, uint32_t *n)
{
    uint32_t i;
    for (i = 0; i < *n; i++)
        wfree((*a)[i].p, (*a)[i].n);
    wfree(*a, *n * sizeof **a);
    *a = NULL; *n = 0;
}

static void item_drop(tgl_e2e_item *a, uint32_t *n, uint32_t i)
{
    wfree(a[i].p, a[i].n);
    drop_at(a, n, sizeof *a, i);
}

static void wait_clear(tgl_e2e_chat *c)
{
    uint32_t i;
    for (i = 0; i < c->nwq; i++)
        wfree(c->wq[i].p, c->wq[i].n);
    wfree(c->wq, c->nwq * sizeof *c->wq);
    c->wq = NULL; c->nwq = 0;
    c->gap_top = -1;
}

static void chat_free(tgl_e2e_chat *c)
{
    uint32_t i;
    for (i = 0; i < c->nmsg; i++)
        msg_wipe(&c->msg[i]);
    free(c->msg);
    items_clear(&c->log, &c->nlog);
    items_clear(&c->sq, &c->nsq);
    wait_clear(c);
    wfree(c, sizeof *c);
}

tgl_e2e *tgl_e2e_new(void) { return (tgl_e2e *)calloc(1, sizeof(tgl_e2e)); }

void tgl_e2e_free(tgl_e2e *e)
{
    uint32_t i;
    if (!e)
        return;
    for (i = 0; i < e->n; i++)
        chat_free(e->chat[i]);
    free(e->chat);
    wfree(e, sizeof *e);
}

tgl_e2e_chat *tgl_e2e_find(const tgl_e2e *e, int32_t id)
{
    uint32_t i;
    for (i = 0; e && i < e->n; i++)
        if (e->chat[i]->id == id)
            return e->chat[i];
    return NULL;
}

void tgl_e2e_remove(tgl_e2e *e, int32_t id)
{
    uint32_t i;
    for (i = 0; e && i < e->n; i++)
        if (e->chat[i]->id == id) {
            chat_free(e->chat[i]);
            memmove(e->chat + i, e->chat + i + 1, (e->n - i - 1) * sizeof *e->chat);
            e->n--;
            e->rev++;
            return;
        }
}

static tgl_e2e_chat *chat_add(tgl_e2e *e, int32_t id)
{
    tgl_e2e_chat *c, **a;
    uint32_t i;
    if (tgl_e2e_find(e, id))
        return NULL;
    if (e->n >= TGL_E2E_MAX_CHATS) {
        for (i = 0; i < e->n && !(e->chat[i]->state == TGL_E2E_ENDED && !e->chat[i]->discard_pending); i++)
            ;
        if (i == e->n)
            return NULL;
        tgl_e2e_remove(e, e->chat[i]->id);
    }
    c = (tgl_e2e_chat *)calloc(1, sizeof *c);
    a = (tgl_e2e_chat **)realloc(e->chat, (e->n + 1) * sizeof *a);
    if (a)
        e->chat = a;
    if (!c || !a) {
        free(c);
        return NULL;
    }
    c->id = id;
    c->gap_top = -1;
    e->chat[e->n++] = c;
    e->rev++;
    return c;
}

/* ------------------------------------------------------------------ keys */

int tgl_e2e_dh_make(const uint8_t p[256], int g, const uint8_t *rnd, size_t rnd_len, uint8_t x[256], uint8_t gx[256])
{
    uint8_t gb = (uint8_t)g;
    int rc, tries;
    size_t i;
    rc = tgl_dh_check_params(p, g);
    if (rc != TGL_OK)
        return rc;
    for (tries = 0; tries < 4; tries++) {
        rc = tgl_random(x, 256);
        if (rc != TGL_OK)
            break;
        for (i = 0; rnd && i < rnd_len && i < 256; i++)
            x[i] ^= rnd[i];                 /* mixed into our own randomness, never used by itself */
        rc = tgl_modexp(&gb, 1, x, p, gx);
        if (rc == TGL_OK)
            rc = tgl_dh_check_public(p, gx);
        if (rc == TGL_OK)
            return TGL_OK;
    }
    tgl_wipe(x, 256);
    return rc;
}

/* key = base^x mod p, with the range check of the other side's value. */
static int dh_key(const uint8_t p[256], const uint8_t *base, size_t n, const uint8_t x[256], uint8_t key[256], uint64_t *fp)
{
    uint8_t b[256];
    int rc;
    if (!n || n > 256)
        return TGL_ERR_SECURITY;
    memset(b, 0, sizeof b);
    memcpy(b + 256 - n, base, n);
    rc = tgl_dh_check_public(p, b);
    if (rc == TGL_OK)
        rc = tgl_modexp(b, 256, x, p, key);
    if (rc == TGL_OK)
        rc = tgl_call_key_fingerprint(key, fp);
    return rc;
}

static int first_key(tgl_e2e_chat *c, int64_t now)
{
    uint8_t h1[20], h2[32];
    tgl_slice s;
    s.p = c->key; s.n = 256;
    if (tgl_sha1(&s, 1, h1) != TGL_OK || tgl_sha256(&s, 1, h2) != TGL_OK)
        return TGL_ERR_CRYPTO;
    memcpy(c->vis, h1, 16);
    memcpy(c->vis + 16, h2, 20);
    c->key_date = now;
    c->key_uses = 0;
    return TGL_OK;
}

tgl_e2e_chat *tgl_e2e_add_waiting(tgl_e2e *e, int32_t id, int64_t hash, int64_t peer, int32_t date, const uint8_t p[256], int g,
                                  const uint8_t x[256])
{
    tgl_e2e_chat *c = chat_add(e, id);
    if (!c)
        return NULL;
    c->access_hash = hash; c->peer_id = peer; c->date = date;
    c->originator = 1;
    c->state = TGL_E2E_WAITING;
    memcpy(c->p, p, 256); c->g = g;
    memcpy(c->x, x, 256);
    return c;
}

tgl_e2e_chat *tgl_e2e_add_requested(tgl_e2e *e, int32_t id, int64_t hash, int64_t peer, int32_t date, const uint8_t *g_a, size_t n)
{
    tgl_e2e_chat *c;
    uint32_t i, req = 0;
    if (!g_a || !n || n > 256)
        return NULL;
    for (i = 0; i < e->n; i++)
        req += e->chat[i]->state == TGL_E2E_REQUESTED;
    if (req >= TGL_E2E_MAX_REQUESTS || !(c = chat_add(e, id)))
        return NULL;
    c->access_hash = hash; c->peer_id = peer; c->date = date;
    c->state = TGL_E2E_REQUESTED;
    memcpy(c->peer_g + 256 - n, g_a, n);
    return c;
}

void tgl_e2e_end(tgl_e2e *e, tgl_e2e_chat *c, tgl_e2e_end_reason why, int tell_server)
{
    if (c->state == TGL_E2E_ENDED)
        return;
    c->state = TGL_E2E_ENDED;
    c->end = (uint8_t)why;
    c->discard_pending = tell_server != 0;
    tgl_wipe(c->x, sizeof c->x); tgl_wipe(c->peer_g, sizeof c->peer_g); tgl_wipe(c->my_g, sizeof c->my_g);
    tgl_wipe(c->key, sizeof c->key); tgl_wipe(c->old_key, sizeof c->old_key);
    tgl_wipe(c->rk_x, sizeof c->rk_x); tgl_wipe(c->rk_g, sizeof c->rk_g); tgl_wipe(c->rk_key, sizeof c->rk_key);
    c->key_fp = c->old_fp = c->rk_fp = 0;
    c->have_old = 0; c->rk = TGL_E2E_RK_NONE;
    c->read_pending = 0; c->typing_until = 0;
    items_clear(&c->log, &c->nlog);
    items_clear(&c->sq, &c->nsq);
    wait_clear(c);
    if (why != TGL_E2E_END_US && why != TGL_E2E_END_PEER)
        e->stat[TGL_E2E_STAT_ABORTED]++;
    if (why == TGL_E2E_END_SERVER)
        e->stat[TGL_E2E_STAT_END_SERVER]++;
    e->rev++;
}

/* ------------------------------------------------------------------ the envelope */

/* int32 length | decryptedMessageLayer | 12..1024 random bytes, under msg_key and AES-IGE of MTProto 2.0. */
static int seal(const tgl_e2e_chat *c, const uint8_t *body, size_t n, int32_t out_seq, int32_t in_seq, uint8_t **out, uint32_t *outn)
{
    tgl_wbuf w;
    uint8_t rnd[15], pad[64 + 16], mk[16], key[32], iv[32], *box = NULL;
    size_t padn, len;
    int x = c->originator ? 0 : 8, rc;
    /* the layer of this wrapper is one the peer can read; our own is told by NotifyLayer */
    int32_t layer = c->peer_layer < TGL_E2E_MIN_LAYER ? TGL_E2E_MIN_LAYER : c->peer_layer < TGL_E2E_LAYER ? c->peer_layer : TGL_E2E_LAYER;
    if (tgl_random(rnd, sizeof rnd) != TGL_OK || tgl_random(pad, sizeof pad) != TGL_OK)
        return TGL_ERR_CRYPTO;
    tgl_w_init(&w);
    tgl_w_u32(&w, 0);
    tgl_w_u32(&w, ID_LAYER);
    tgl_w_bytes(&w, rnd, sizeof rnd);
    tgl_w_u32(&w, (uint32_t)layer);
    tgl_w_u32(&w, (uint32_t)(2 * (int64_t)in_seq + (c->originator ? 0 : 1)));
    tgl_w_u32(&w, (uint32_t)(2 * (int64_t)out_seq + (c->originator ? 1 : 0)));
    tgl_w_raw(&w, body, n);
    if (w.err) {
        rc = w.err;
        goto done;
    }
    len = w.len - 4;
    w.data[0] = (uint8_t)len; w.data[1] = (uint8_t)(len >> 8); w.data[2] = (uint8_t)(len >> 16); w.data[3] = (uint8_t)(len >> 24);
    padn = 12 + (16 - (w.len + 12) % 16) % 16 + 16 * (pad[0] & 3);
    tgl_w_raw(&w, pad + 1, padn);
    rc = w.err;
    if (rc != TGL_OK)
        goto done;
    box = (uint8_t *)malloc(24 + w.len);
    if (!box) {
        rc = TGL_ERR_MEM;
        goto done;
    }
    rc = tgl_msg_key(c->key, w.data, w.len, x, mk);
    if (rc == TGL_OK)
        rc = tgl_msg_aes(c->key, mk, x, key, iv);
    if (rc == TGL_OK)
        rc = tgl_aes_ige_encrypt(w.data, box + 24, w.len, key, iv);
    if (rc == TGL_OK) {
        int i;
        for (i = 0; i < 8; i++)
            box[i] = (uint8_t)(c->key_fp >> (8 * i));
        memcpy(box + 8, mk, 16);
        *out = box; *outn = (uint32_t)(24 + w.len);
        box = NULL;
    }
    tgl_wipe(key, sizeof key); tgl_wipe(iv, sizeof iv);
done:
    free(box);
    tgl_w_free(&w);
    return rc;
}

/* Only to say in the counters that a peer used MTProto 1.0: nothing of such a message is ever used. */
static int is_mtproto1(const uint8_t key[256], const uint8_t *mk, const uint8_t *enc, size_t n)
{
    uint8_t a[20], b[20], cc[20], d[20], k[32], iv[32], h[20], *plain;
    tgl_slice s[3];
    uint32_t len;
    int hit = 0;
    if (!(plain = (uint8_t *)malloc(n)))
        return 0;
    s[0].p = mk; s[0].n = 16; s[1].p = key; s[1].n = 32;
    tgl_sha1(s, 2, a);
    s[0].p = key + 32; s[0].n = 16; s[1].p = mk; s[1].n = 16; s[2].p = key + 48; s[2].n = 16;
    tgl_sha1(s, 3, b);
    s[0].p = key + 64; s[0].n = 32; s[1].p = mk; s[1].n = 16;
    tgl_sha1(s, 2, cc);
    s[0].p = mk; s[0].n = 16; s[1].p = key + 96; s[1].n = 32;
    tgl_sha1(s, 2, d);
    memcpy(k, a, 8); memcpy(k + 8, b + 8, 12); memcpy(k + 20, cc + 4, 12);
    memcpy(iv, a + 8, 12); memcpy(iv + 12, b, 8); memcpy(iv + 20, cc + 16, 4); memcpy(iv + 24, d, 8);
    if (tgl_aes_ige_decrypt(enc, plain, n, k, iv) == TGL_OK) {
        len = (uint32_t)plain[0] | (uint32_t)plain[1] << 8 | (uint32_t)plain[2] << 16 | (uint32_t)plain[3] << 24;
        if (len <= n - 4 && n - 4 - len < 16) {
            s[0].p = plain; s[0].n = 4 + (size_t)len;
            hit = tgl_sha1(s, 1, h) == TGL_OK && tgl_ct_equal(h + 4, mk, 16);
        }
    }
    wfree(plain, n);
    tgl_wipe(k, sizeof k); tgl_wipe(iv, sizeof iv); tgl_wipe(a, 20); tgl_wipe(b, 20); tgl_wipe(cc, 20); tgl_wipe(d, 20);
    return hit;
}

/* ------------------------------------------------------------------ creating our messages */

static const tgl_e2e_item *sq_find(const tgl_e2e_chat *c, int32_t out_seq)
{
    uint32_t i;
    for (i = 0; i < c->nsq; i++)
        if (c->sq[i].out_seq == out_seq)
            return &c->sq[i];
    return NULL;
}

/* Encrypts `body` under the current key with the given numbers and puts it in the queue at its place (ascending out_seq). */
static int enqueue(tgl_e2e *e, tgl_e2e_chat *c, int64_t rid, int32_t out_seq, int32_t in_seq, int service, const uint8_t *body, size_t n)
{
    tgl_e2e_item *it;
    uint8_t *box = NULL;
    uint32_t boxn = 0, i, at;
    size_t total = 0;
    int rc;
    for (i = 0; i < c->nsq; i++)
        total += c->sq[i].n;
    if (c->nsq >= TGL_E2E_MAX_SENDQ || total + n > TGL_E2E_SENDQ_BYTES) {
        tgl_e2e_end(e, c, TGL_E2E_END_OVERFLOW, 1);
        return TGL_ERR_ARG;
    }
    rc = seal(c, body, n, out_seq, in_seq, &box, &boxn);
    if (rc != TGL_OK)
        return rc;
    for (at = c->nsq; at > 0 && c->sq[at - 1].out_seq > out_seq; at--)
        ;
    it = (tgl_e2e_item *)push((void **)&c->sq, &c->nsq, sizeof *c->sq, at);
    if (!it) {
        free(box);
        return TGL_ERR_MEM;
    }
    it->rid = rid; it->out_seq = out_seq; it->in_seq = in_seq; it->service = (uint8_t)service;
    it->p = box; it->n = boxn;
    return TGL_OK;
}

static void log_trim(tgl_e2e_chat *c)
{
    size_t total = 0;
    uint32_t i;
    for (i = 0; i < c->nlog; i++)
        total += c->log[i].n;
    while (c->nlog > 1 && (c->nlog > TGL_E2E_MAX_LOG || total > TGL_E2E_LOG_BYTES)) {
        total -= c->log[0].n;
        item_drop(c->log, &c->nlog, 0);
    }
}

/* A new message of ours: its numbers are fixed here and never change. */
static int create(tgl_e2e *e, tgl_e2e_chat *c, int64_t rid, int service, const uint8_t *body, size_t n)
{
    tgl_e2e_item *it;
    uint8_t *copy;
    int rc;
    if (c->state != TGL_E2E_READY && c->state != TGL_E2E_ACCEPTING)
        return TGL_ERR_ARG;
    if (c->out_next >= INT32_MAX / 2 - 1)
        return TGL_ERR_ARG;
    if (!(copy = bdup(body, n)))
        return TGL_ERR_MEM;
    rc = enqueue(e, c, rid, c->out_next, c->in_next, service, body, n);
    if (rc != TGL_OK) {
        wfree(copy, n);
        return rc;
    }
    it = (tgl_e2e_item *)push((void **)&c->log, &c->nlog, sizeof *c->log, c->nlog);
    if (!it) {
        uint32_t k;
        for (k = c->nsq; k > 0; k--)            /* its number was not used up: it must not go out */
            if (c->sq[k - 1].out_seq == c->out_next)
                item_drop(c->sq, &c->nsq, k - 1);
        wfree(copy, n);
        return TGL_ERR_MEM;
    }
    it->rid = rid; it->out_seq = c->out_next; it->in_seq = c->in_next; it->service = (uint8_t)service;
    it->p = copy; it->n = (uint32_t)n;
    c->out_next++;
    c->key_uses++;
    log_trim(c);
    e->rev++;
    return TGL_OK;
}

static int64_t new_rid(void)
{
    int64_t r = 0;
    while (!r)
        if (tgl_random(&r, sizeof r) != TGL_OK)
            return 0;
    return r;
}

static void svc_head(tgl_wbuf *w, int64_t rid, uint32_t action)
{
    tgl_w_u32(w, ID_SVC17);
    tgl_w_u64(w, (uint64_t)rid);
    tgl_w_u32(w, action);
}

/* Queues the service message built in w (after svc_head) and frees w. */
static int svc_send(tgl_e2e *e, tgl_e2e_chat *c, tgl_wbuf *w, int64_t rid)
{
    int rc = w->err ? w->err : !rid ? TGL_ERR_CRYPTO : create(e, c, rid, 1, w->data, w->len);
    tgl_w_free(w);
    return rc;
}

static int svc_plain(tgl_e2e *e, tgl_e2e_chat *c, uint32_t action)
{
    tgl_wbuf w;
    int64_t rid = new_rid();
    tgl_w_init(&w);
    svc_head(&w, rid, action);
    return svc_send(e, c, &w, rid);
}

static int svc_int(tgl_e2e *e, tgl_e2e_chat *c, uint32_t action, int32_t v)
{
    tgl_wbuf w;
    int64_t rid = new_rid();
    tgl_w_init(&w);
    svc_head(&w, rid, action);
    tgl_w_u32(&w, (uint32_t)v);
    return svc_send(e, c, &w, rid);
}

static int svc_long(tgl_e2e *e, tgl_e2e_chat *c, uint32_t action, int64_t v)
{
    tgl_wbuf w;
    int64_t rid = new_rid();
    tgl_w_init(&w);
    svc_head(&w, rid, action);
    tgl_w_u64(&w, (uint64_t)v);
    return svc_send(e, c, &w, rid);
}

static void w_ids(tgl_wbuf *w, const int64_t *ids, size_t n)
{
    size_t i;
    tgl_w_u32(w, ID_VECTOR);
    tgl_w_u32(w, (uint32_t)n);
    for (i = 0; i < n; i++)
        tgl_w_u64(w, (uint64_t)ids[i]);
}

int tgl_e2e_accept(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t p[256], int g, const uint8_t *rnd, size_t rnd_len, int64_t now)
{
    uint8_t b[256], gb[256], key[256];
    uint64_t fp = 0;
    int rc;
    if (c->state != TGL_E2E_REQUESTED)
        return TGL_ERR_ARG;
    rc = tgl_e2e_dh_make(p, g, rnd, rnd_len, b, gb);
    if (rc != TGL_OK)
        return rc;
    rc = dh_key(p, c->peer_g, 256, b, key, &fp);
    if (rc == TGL_OK) {
        memcpy(c->p, p, 256); c->g = g;
        memcpy(c->my_g, gb, 256);
        memcpy(c->key, key, 256);
        c->key_fp = fp;
        rc = first_key(c, now);
    }
    tgl_wipe(b, sizeof b); tgl_wipe(key, sizeof key);
    if (rc == TGL_OK) {
        tgl_wipe(c->peer_g, sizeof c->peer_g);
        c->state = TGL_E2E_ACCEPTING;
        e->rev++;
    } else if (rc == TGL_ERR_SECURITY) {
        tgl_e2e_end(e, c, TGL_E2E_END_DH, 1);
    }
    return rc;
}

int tgl_e2e_accepted(tgl_e2e *e, tgl_e2e_chat *c, int64_t now)
{
    (void)now;
    if (c->state != TGL_E2E_ACCEPTING)
        return TGL_ERR_ARG;
    c->state = TGL_E2E_READY;
    tgl_wipe(c->my_g, sizeof c->my_g);
    e->rev++;
    return svc_int(e, c, ACT_LAYER, TGL_E2E_LAYER);
}

int tgl_e2e_confirm(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *g_b, size_t n, uint64_t fingerprint, int64_t now)
{
    uint8_t key[256];
    uint64_t fp = 0;
    int rc;
    if (c->state != TGL_E2E_WAITING)
        return TGL_ERR_ARG;
    rc = dh_key(c->p, g_b, n, c->x, key, &fp);
    if (rc == TGL_ERR_SECURITY) {
        tgl_e2e_end(e, c, TGL_E2E_END_DH, 1);
        return rc;
    }
    if (rc == TGL_OK && fp != fingerprint) {
        tgl_wipe(key, sizeof key);
        tgl_e2e_end(e, c, TGL_E2E_END_FINGERPRINT, 1);
        return TGL_ERR_SECURITY;
    }
    if (rc == TGL_OK) {
        memcpy(c->key, key, 256);
        c->key_fp = fp;
        rc = first_key(c, now);
    }
    tgl_wipe(key, sizeof key);
    if (rc != TGL_OK)
        return rc;
    tgl_wipe(c->x, sizeof c->x);
    c->state = TGL_E2E_READY;
    e->rev++;
    return svc_int(e, c, ACT_LAYER, TGL_E2E_LAYER);
}

/* ------------------------------------------------------------------ history */

static int msg_index(const tgl_e2e_chat *c, int64_t rid)
{
    uint32_t i;
    for (i = c->nmsg; i > 0; i--)
        if (c->msg[i - 1].random_id == rid)
            return (int)(i - 1);
    return -1;
}

const tgl_e2e_msg *tgl_e2e_msg_find(const tgl_e2e_chat *c, int64_t rid)
{
    int i = msg_index(c, rid);
    return i < 0 ? NULL : &c->msg[i];
}

static size_t msg_bytes(const tgl_e2e_msg *m)
{
    return (m->text ? strlen(m->text) : 0) + (m->fmt ? m->fmt->bytes : 0);
}

static void hist_trim(tgl_e2e_chat *c)
{
    size_t total = 0;
    uint32_t i;
    for (i = 0; i < c->nmsg; i++)
        total += msg_bytes(&c->msg[i]);
    while (c->nmsg > 1 && (c->nmsg > TGL_E2E_MAX_HIST || total > TGL_E2E_HIST_BYTES)) {
        total -= msg_bytes(&c->msg[0]);
        hist_drop(c, 0);
    }
}

/* Takes over text and fmt of *m. */
static int hist_add(tgl_e2e_chat *c, tgl_e2e_msg *m)
{
    tgl_e2e_msg *d;
    if (!m->text)
        m->text = (char *)calloc(1, 1);
    if (!m->text || !(d = (tgl_e2e_msg *)push((void **)&c->msg, &c->nmsg, sizeof *c->msg, c->nmsg))) {
        msg_wipe(m);
        return TGL_ERR_MEM;
    }
    *d = *m;
    memset(m, 0, sizeof *m);
    hist_trim(c);
    return TGL_OK;
}

static void hist_note(tgl_e2e_chat *c, int kind, int out, int32_t ttl, int32_t date)
{
    tgl_e2e_msg m;
    memset(&m, 0, sizeof m);
    m.kind = (uint8_t)kind; m.out = (uint8_t)out; m.ttl = ttl; m.date = date; m.sent = 1;
    m.random_id = new_rid();
    hist_add(c, &m);
}

/* The text of one of our unacknowledged messages must not be sent again: it becomes the deletion of itself, under the same
 * numbers ("Deleting unacknowledged messages"). */
static void neutralise(tgl_e2e_chat *c, int64_t rid)
{
    uint32_t i;
    for (i = 0; i < c->nlog; i++) {
        tgl_e2e_item *it = &c->log[i];
        tgl_wbuf w;
        uint32_t k;
        if (it->rid != rid || it->service)
            continue;
        tgl_w_init(&w);
        svc_head(&w, rid, ACT_DELETE);
        w_ids(&w, &rid, 1);
        if (!w.err) {
            wfree(it->p, it->n);
            it->p = bdup(w.data, w.len);
            it->n = it->p ? (uint32_t)w.len : 0;
            it->service = 1;
            for (k = 0; k < c->nsq; k++)
                if (c->sq[k].out_seq == it->out_seq) {
                    uint8_t *box = NULL;
                    uint32_t bn = 0;
                    if (seal(c, w.data, w.len, it->out_seq, it->in_seq, &box, &bn) == TGL_OK) {
                        wfree(c->sq[k].p, c->sq[k].n);
                        c->sq[k].p = box; c->sq[k].n = bn; c->sq[k].service = 1;
                    }
                }
        }
        tgl_w_free(&w);
    }
}

static void remove_message(tgl_e2e_chat *c, int64_t rid)
{
    int i;
    while ((i = msg_index(c, rid)) >= 0)
        hist_drop(c, (uint32_t)i);
    neutralise(c, rid);
}

static void remove_all(tgl_e2e_chat *c)
{
    uint32_t i;
    for (i = 0; i < c->nlog; i++)
        if (!c->log[i].service)
            neutralise(c, c->log[i].rid);
    while (c->nmsg)
        hist_drop(c, c->nmsg - 1);
}

void tgl_e2e_forget_history(tgl_e2e *e, tgl_e2e_chat *c)
{
    remove_all(c);
    e->rev++;
}

/* ------------------------------------------------------------------ user actions */

static void w_entities(tgl_wbuf *w, const tgl_fmt *f, int layer)
{
    size_t i, k, pass;
    uint32_t count = 0;
    for (pass = 0; pass < 2; pass++) {
        if (pass) {
            tgl_w_u32(w, ID_VECTOR);
            tgl_w_u32(w, count);
        }
        for (i = 0; f && i < f->n; i++) {
            const tgl_fmt_ent *x = &f->e[i];
            int t = x->type;
            if (layer < 101 && (t == TGL_FMT_UNDERLINE || t == TGL_FMT_STRIKE || t == TGL_FMT_QUOTE))
                continue;
            if (t == TGL_FMT_SPOILER)
                continue;                     /* layer 144: above what we announce */
            for (k = 0; k < sizeof ENT / sizeof *ENT && ENT[k].type != t; k++)
                ;
            if (k == sizeof ENT / sizeof *ENT)
                continue;
            if (!pass) {
                count++;
                continue;
            }
            tgl_w_u32(w, ENT[k].id);
            tgl_w_u32(w, x->off);
            tgl_w_u32(w, x->len);
            if (ENT[k].extra == 's')
                tgl_w_str(w, tgl_fmt_str(f, i));
        }
    }
}

int tgl_e2e_send_text(tgl_e2e *e, tgl_e2e_chat *c, const char *text, const tgl_fmt *fmt, int64_t reply_to, int64_t now, int64_t *rid_out)
{
    tgl_wbuf w;
    tgl_e2e_msg m;
    int64_t rid;
    uint32_t units, flags = 0, i, pending = 0;
    size_t len;
    int rc, layer;
    if (!text || c->state != TGL_E2E_READY)
        return TGL_ERR_ARG;
    len = strlen(text);
    if (!len || len > 4 * TGL_E2E_MAX_TEXT)
        return TGL_ERR_ARG;
    units = tgl_fmt_units(text, len);
    for (i = 0; i < c->nsq; i++)
        pending += !c->sq[i].service;
    if (units > TGL_E2E_MAX_TEXT || pending >= TGL_E2E_MAX_PENDING)
        return TGL_ERR_ARG;
    if (!(rid = new_rid()))
        return TGL_ERR_CRYPTO;
    layer = c->peer_layer > TGL_E2E_MIN_LAYER ? c->peer_layer : TGL_E2E_MIN_LAYER;
    if (fmt && fmt->n)
        flags |= 1u << 7;
    if (reply_to)
        flags |= 1u << 3;
    tgl_w_init(&w);
    tgl_w_u32(&w, ID_MSG73);
    tgl_w_u32(&w, flags);
    tgl_w_u64(&w, (uint64_t)rid);
    tgl_w_u32(&w, (uint32_t)c->ttl);
    tgl_w_str(&w, text);
    if (flags & (1u << 7))
        w_entities(&w, fmt, layer);
    if (reply_to)
        tgl_w_u64(&w, (uint64_t)reply_to);
    rc = w.err ? w.err : w.len > MAX_BODY_OUT ? TGL_ERR_ARG : create(e, c, rid, 0, w.data, w.len);
    tgl_w_free(&w);
    if (rc != TGL_OK)
        return rc;
    memset(&m, 0, sizeof m);
    m.random_id = rid; m.reply_to = reply_to; m.date = (int32_t)now; m.ttl = c->ttl; m.out = 1;
    m.text = (char *)bdup((const uint8_t *)text, len + 1);
    m.fmt = tgl_fmt_dup(fmt);
    rc = hist_add(c, &m);
    if (rid_out)
        *rid_out = rid;
    return rc;
}

int tgl_e2e_set_ttl(tgl_e2e *e, tgl_e2e_chat *c, int32_t ttl, int64_t now)
{
    int rc;
    if (ttl < 0 || c->state != TGL_E2E_READY)
        return TGL_ERR_ARG;
    rc = svc_int(e, c, ACT_TTL, ttl);
    if (rc == TGL_OK) {
        c->ttl = ttl;
        hist_note(c, TGL_E2E_MSG_TIMER, 1, ttl, (int32_t)now);
    }
    return rc;
}

int tgl_e2e_delete(tgl_e2e *e, tgl_e2e_chat *c, const int64_t *ids, size_t n, int64_t now)
{
    tgl_wbuf w;
    int64_t rid;
    size_t i;
    (void)now;
    if (!n || n > 100 || c->state != TGL_E2E_READY)
        return TGL_ERR_ARG;
    for (i = 0; i < n; i++)
        remove_message(c, ids[i]);
    rid = new_rid();
    tgl_w_init(&w);
    svc_head(&w, rid, ACT_DELETE);
    w_ids(&w, ids, n);
    e->rev++;
    return svc_send(e, c, &w, rid);
}

int tgl_e2e_flush(tgl_e2e *e, tgl_e2e_chat *c, int64_t now)
{
    (void)now;
    if (c->state != TGL_E2E_READY)
        return TGL_ERR_ARG;
    remove_all(c);
    e->rev++;
    return svc_plain(e, c, ACT_FLUSH);
}

void tgl_e2e_read(tgl_e2e *e, tgl_e2e_chat *c, int64_t now)
{
    uint32_t i;
    for (i = 0; i < c->nmsg; i++) {
        tgl_e2e_msg *m = &c->msg[i];
        if (m->out || m->read)
            continue;
        m->read = 1;
        if (m->ttl > 0 && m->kind != TGL_E2E_MSG_TIMER)
            m->expire_at = now + m->ttl;
        if (m->date >= c->read_date) {           /* also a second message of the same second */
            c->read_date = m->date;
            c->read_pending = c->state == TGL_E2E_READY;
        }
        e->rev++;
    }
}

static void start_own_timer(tgl_e2e_msg *m, int64_t now)
{
    m->read = 1;
    if (m->ttl > 0 && m->kind != TGL_E2E_MSG_TIMER && !m->expire_at)
        m->expire_at = now + m->ttl;
}

void tgl_e2e_peer_read(tgl_e2e *e, tgl_e2e_chat *c, int32_t max_date, int64_t now)
{
    uint32_t i;
    for (i = 0; i < c->nmsg; i++)
        if (c->msg[i].out && c->msg[i].sent && !c->msg[i].read && c->msg[i].date <= max_date) {
            start_own_timer(&c->msg[i], now);
            e->rev++;
        }
}

void tgl_e2e_tick(tgl_e2e *e, int64_t now)
{
    uint32_t k, i;
    for (k = 0; k < e->n; k++) {
        tgl_e2e_chat *c = e->chat[k];
        for (i = c->nmsg; i > 0; i--)
            if (c->msg[i - 1].expire_at && c->msg[i - 1].expire_at <= now) {
                neutralise(c, c->msg[i - 1].random_id);
                hist_drop(c, i - 1);
                e->rev++;
            }
    }
}

int64_t tgl_e2e_next_expiry(const tgl_e2e *e)
{
    int64_t best = 0;
    uint32_t k, i;
    for (k = 0; k < e->n; k++)
        for (i = 0; i < e->chat[k]->nmsg; i++) {
            int64_t t = e->chat[k]->msg[i].expire_at;
            if (t && (!best || t < best))
                best = t;
        }
    return best;
}

/* ------------------------------------------------------------------ the queue */

const tgl_e2e_item *tgl_e2e_next_out(const tgl_e2e_chat *c)
{
    return c->state == TGL_E2E_READY && c->nsq ? &c->sq[0] : NULL;
}

void tgl_e2e_sent(tgl_e2e *e, tgl_e2e_chat *c, int64_t rid, int32_t date)
{
    int i;
    uint32_t k;
    for (k = 0; k < c->nsq; k++)
        if (c->sq[k].rid == rid) {
            int service = c->sq[k].service;
            item_drop(c->sq, &c->nsq, k);
            if (!service && (i = msg_index(c, rid)) >= 0 && c->msg[i].out && !c->msg[i].sent) {
                c->msg[i].sent = 1;
                if (date > 0)
                    c->msg[i].date = date;
            }
            e->rev++;
            return;
        }
}

/* ------------------------------------------------------------------ re-keying */

static void rk_clear(tgl_e2e_chat *c)
{
    c->rk = TGL_E2E_RK_NONE;
    c->rk_id = 0; c->rk_fp = 0;
    tgl_wipe(c->rk_x, sizeof c->rk_x); tgl_wipe(c->rk_g, sizeof c->rk_g); tgl_wipe(c->rk_key, sizeof c->rk_key);
}

static void switch_key(tgl_e2e_chat *c, const uint8_t key[256], uint64_t fp, int64_t now)
{
    memcpy(c->old_key, c->key, 256);
    c->old_fp = c->key_fp;
    c->have_old = 1;
    c->peer_uses_new = 0;
    memcpy(c->key, key, 256);
    c->key_fp = fp;
    c->key_date = now;
    c->key_uses = 0;
}

/* The previous key stays only while a message under it can still be needed. */
static void old_key_check(tgl_e2e_chat *c)
{
    if (c->have_old && c->peer_uses_new && !c->nwq && c->rk != TGL_E2E_RK_ACCEPTED) {
        tgl_wipe(c->old_key, sizeof c->old_key);
        c->old_fp = 0;
        c->have_old = 0;
    }
}

int tgl_e2e_wants_dh(const tgl_e2e_chat *c, int64_t now)
{
    if (c->state != TGL_E2E_READY || c->nwq)
        return TGL_E2E_DH_NONE;
    if (c->rk == TGL_E2E_RK_WANT_ACCEPT)
        return TGL_E2E_DH_ANSWER;
    if (c->rk == TGL_E2E_RK_NONE && !c->have_old && c->peer_layer >= TGL_E2E_MIN_LAYER &&
        (c->key_uses > TGL_E2E_REKEY_USES || (c->key_uses >= 1 && now - c->key_date >= TGL_E2E_REKEY_AGE)))
        return TGL_E2E_DH_START;
    return TGL_E2E_DH_NONE;
}

int tgl_e2e_rekey_start(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *rnd, size_t rnd_len, int64_t now)
{
    uint8_t gx[256];
    tgl_wbuf w;
    int64_t id, rid;
    int rc;
    (void)now;
    if (c->state != TGL_E2E_READY || c->rk != TGL_E2E_RK_NONE)
        return TGL_ERR_ARG;
    id = new_rid(); rid = new_rid();
    if (!id || !rid)
        return TGL_ERR_CRYPTO;
    rc = tgl_e2e_dh_make(c->p, c->g, rnd, rnd_len, c->rk_x, gx);
    if (rc != TGL_OK)
        return rc;
    c->rk = TGL_E2E_RK_REQUESTED;
    c->rk_id = id;
    tgl_w_init(&w);
    svc_head(&w, rid, ACT_REQ_KEY);
    tgl_w_u64(&w, (uint64_t)id);
    tgl_w_bytes(&w, gx, 256);
    rc = svc_send(e, c, &w, rid);
    if (rc != TGL_OK && c->state == TGL_E2E_READY)
        rk_clear(c);
    return rc;
}

int tgl_e2e_rekey_answer(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *rnd, size_t rnd_len, int64_t now)
{
    uint8_t b[256], gb[256];
    tgl_wbuf w;
    int64_t rid;
    uint64_t fp = 0;
    int rc;
    (void)now;
    if (c->state != TGL_E2E_READY || c->rk != TGL_E2E_RK_WANT_ACCEPT)
        return TGL_ERR_ARG;
    if (!(rid = new_rid()))
        return TGL_ERR_CRYPTO;
    rc = tgl_e2e_dh_make(c->p, c->g, rnd, rnd_len, b, gb);
    if (rc != TGL_OK)
        return rc;
    rc = dh_key(c->p, c->rk_g, 256, b, c->rk_key, &fp);
    tgl_wipe(b, sizeof b);
    if (rc != TGL_OK)
        return rc;
    c->rk_fp = fp;
    c->rk = TGL_E2E_RK_ACCEPTED;
    tgl_w_init(&w);
    svc_head(&w, rid, ACT_ACC_KEY);
    tgl_w_u64(&w, (uint64_t)c->rk_id);
    tgl_w_bytes(&w, gb, 256);
    tgl_w_u64(&w, fp);
    return svc_send(e, c, &w, rid);
}

static void rekey_action(tgl_e2e *e, tgl_e2e_chat *c, uint32_t act, tgl_rbuf *r, int64_t now)
{
    int64_t id = (int64_t)tgl_r_u64(r);
    const uint8_t *g = NULL;
    uint64_t fp = 0, mine = 0;
    size_t n = 0;
    uint8_t key[256];
    if (act == ACT_REQ_KEY || act == ACT_ACC_KEY)
        g = tgl_r_bytes(r, &n);
    if (act == ACT_ACC_KEY || act == ACT_COMMIT_KEY)
        fp = tgl_r_u64(r);
    if (r->err) {
        e->stat[TGL_E2E_STAT_BAD_TL]++;
        return;
    }
    if (act == ACT_REQ_KEY) {
        uint8_t b[256];
        if (c->rk == TGL_E2E_RK_REQUESTED) {       /* both started: the smaller exchange_id gives way */
            if (c->rk_id > id)
                return;
            if (c->rk_id == id) {
                rk_clear(c);
                return;
            }
            rk_clear(c);
        } else if (c->rk != TGL_E2E_RK_NONE) {
            if (c->rk_id != id)
                svc_long(e, c, ACT_ABORT_KEY, id);
            return;
        }
        memset(b, 0, sizeof b);
        if (n && n <= 256)
            memcpy(b + 256 - n, g, n);
        if (!n || n > 256 || tgl_dh_check_public(c->p, b) != TGL_OK) {
            tgl_e2e_end(e, c, TGL_E2E_END_DH, 1);
            return;
        }
        memcpy(c->rk_g, b, 256);
        c->rk_id = id;
        c->rk = TGL_E2E_RK_WANT_ACCEPT;
    } else if (act == ACT_ACC_KEY) {
        tgl_wbuf w;
        int64_t rid;
        int rc;
        if (c->rk != TGL_E2E_RK_REQUESTED || c->rk_id != id) {
            if (c->rk_id != id)
                svc_long(e, c, ACT_ABORT_KEY, id);
            return;
        }
        rc = dh_key(c->p, g, n, c->rk_x, key, &mine);
        if (rc != TGL_OK || mine != fp) {
            if (rc == TGL_OK || rc == TGL_ERR_SECURITY)
                tgl_e2e_end(e, c, rc == TGL_OK ? TGL_E2E_END_FINGERPRINT : TGL_E2E_END_DH, 1);
        } else if ((rid = new_rid()) != 0) {
            tgl_w_init(&w);                        /* the commit still goes under the old key */
            svc_head(&w, rid, ACT_COMMIT_KEY);
            tgl_w_u64(&w, (uint64_t)id);
            tgl_w_u64(&w, fp);
            if (svc_send(e, c, &w, rid) == TGL_OK) {
                switch_key(c, key, fp, now);
                rk_clear(c);
            }
        }
        tgl_wipe(key, sizeof key);
    } else if (act == ACT_COMMIT_KEY) {
        if (c->rk != TGL_E2E_RK_ACCEPTED || c->rk_id != id)
            return;
        if (fp != c->rk_fp) {
            tgl_e2e_end(e, c, TGL_E2E_END_FINGERPRINT, 1);
            return;
        }
        if (c->key_fp != c->rk_fp)
            switch_key(c, c->rk_key, c->rk_fp, now);
        c->peer_uses_new = 1;
        rk_clear(c);
        /* the other side drops the old key when it sees the new one, and whatever is queued is still under the old one */
        svc_plain(e, c, ACT_NOOP);
    } else if (act == ACT_ABORT_KEY) {
        if (c->rk != TGL_E2E_RK_NONE && c->rk_id == id && !(c->rk == TGL_E2E_RK_ACCEPTED && c->key_fp == c->rk_fp))
            rk_clear(c);
    }
}

/* ------------------------------------------------------------------ inner objects */

/* f: b string/bytes, i int, l long/double, S PhotoSize, V Vector<DocumentAttribute>. */
static int skip(tgl_rbuf *r, const char *f);

static int skip_attribute(tgl_rbuf *r)
{
    uint32_t id = tgl_r_u32(r), fl, t;
    switch (id) {
    case 0x6c37c15cu: return skip(r, "ii");
    case 0x11b58939u: return 1;
    case 0xfb0a5727u: return 1;
    case 0x3a556302u:
        skip(r, "b");
        t = tgl_r_u32(r);
        return t == 0x861cc8a0u ? skip(r, "b") : t == 0xffb62b95u;
    case 0x5910cccbu: return skip(r, "iii");
    case 0x0ef02ce6u: return skip(r, "iiii");
    case 0x051448e5u: return skip(r, "i");
    case 0xded218e0u: return skip(r, "ibb");
    case 0x9852f9c6u:
        fl = tgl_r_u32(r);
        tgl_r_u32(r);
        for (t = 0; t < 3; t++)
            if (fl & (1u << t))
                skip(r, "b");
        return !r->err;
    case 0x15590068u: return skip(r, "b");
    default: return 0;
    }
}

static int skip(tgl_rbuf *r, const char *f)
{
    size_t n;
    uint32_t i, k, t;
    for (; *f && !r->err; f++) {
        if (*f == 'b')
            tgl_r_bytes(r, &n);
        else if (*f == 'i')
            tgl_r_u32(r);
        else if (*f == 'l')
            tgl_r_u64(r);
        else if (*f == 'S') {
            t = tgl_r_u32(r);
            tgl_r_bytes(r, &n);
            if (t == 0x77bfb61bu || t == 0xe9a734fau) {
                uint32_t loc = tgl_r_u32(r);
                if (loc == 0x53d69076u)
                    tgl_r_u32(r);
                else if (loc != 0x7c596b46u)
                    return 0;
                skip(r, "lil");
                skip(r, t == 0x77bfb61bu ? "iii" : "iib");
            } else if (t != 0x0e17e23cu) {
                return 0;
            }
        } else if (*f == 'V') {
            if (tgl_r_u32(r) != ID_VECTOR)
                return 0;
            k = tgl_r_u32(r);
            if (k > tgl_r_left(r) / 4)
                return 0;
            for (i = 0; i < k; i++)
                if (!skip_attribute(r))
                    return 0;
        }
    }
    return !r->err;
}

static int skip_media(tgl_rbuf *r, uint32_t id)
{
    static const struct { uint32_t id; const char *f; } M[] = {
        { MEDIA_EMPTY, "" }, { MEDIA_WEBPAGE, "b" }, { 0x32798a8cu, "biiiiibb" }, { 0x4cee6ef3u, "biiiiiibb" },
        { 0x35480a59u, "ll" }, { 0x588a0a97u, "bbbi" }, { 0xb095434bu, "biibbibb" }, { 0x6080758fu, "iibb" },
        { 0x524a415du, "biiibiiibb" }, { 0x57e0a9cbu, "ibibb" }, { 0xfa95b0ddu, "llibiSiV" }, { 0xf1fa8d78u, "biiiiibbb" },
        { 0x970c8c0eu, "biiibiiibbb" }, { 0x7afe8ae2u, "biibibbVb" }, { 0x8a0df56fu, "llbbbb" }, { 0x6abd9782u, "biiblbbVb" },
    };
    size_t i;
    for (i = 0; i < sizeof M / sizeof *M; i++)
        if (M[i].id == id)
            return skip(r, M[i].f);
    return 0;
}

static char *text_dup(const uint8_t *p, size_t n)
{
    size_t i = 0;
    char *d = (char *)malloc(n + 1);
    if (!d)
        return NULL;
    memcpy(d, p, n);
    d[n] = 0;
    /* valid UTF-8 only: a bad sequence becomes '?' byte by byte */
    while (i < n) {
        unsigned char ch = (unsigned char)d[i];
        size_t need = ch < 0x80 ? 0 : ch >= 0xc2 && ch <= 0xdf ? 1 : ch >= 0xe0 && ch <= 0xef ? 2 : ch >= 0xf0 && ch <= 0xf4 ? 3 : 4, k;
        int ok = need < 4 && ch && i + need < n;
        for (k = 1; ok && k <= need; k++)
            ok = ((unsigned char)d[i + k] & 0xc0) == 0x80;
        if (ok && need == 2)
            ok = !(ch == 0xe0 && (unsigned char)d[i + 1] < 0xa0) && !(ch == 0xed && (unsigned char)d[i + 1] > 0x9f);
        if (ok && need == 3)
            ok = !(ch == 0xf0 && (unsigned char)d[i + 1] < 0x90) && !(ch == 0xf4 && (unsigned char)d[i + 1] > 0x8f);
        if (ok) {
            i += need + 1;
        } else {
            d[i++] = '?';
        }
    }
    return d;
}

static tgl_fmt *read_entities(tgl_rbuf *r, const char *text)
{
    tgl_fmt_ent list[MAX_ENTS];
    const char *strs[MAX_ENTS];
    char *own[MAX_ENTS];
    tgl_fmt *f = NULL;
    uint32_t k, i, n = 0, j;
    if (tgl_r_u32(r) != ID_VECTOR)
        return NULL;
    k = tgl_r_u32(r);
    if (k > tgl_r_left(r) / 12) {
        r->err = TGL_ERR_PROTO;
        return NULL;
    }
    for (i = 0; i < k && !r->err; i++) {
        uint32_t id = tgl_r_u32(r), off, len;
        const uint8_t *s = NULL;
        size_t sn = 0;
        for (j = 0; j < sizeof ENT / sizeof *ENT && ENT[j].id != id; j++)
            ;
        if (j == sizeof ENT / sizeof *ENT) {
            r->err = TGL_ERR_PROTO;         /* unknown size: nothing after it can be read */
            break;
        }
        off = tgl_r_u32(r);
        len = tgl_r_u32(r);
        if (ENT[j].extra == 's')
            s = tgl_r_bytes(r, &sn);
        else if (ENT[j].extra == 'l')
            tgl_r_u64(r);
        if (r->err || !ENT[j].type || n == MAX_ENTS || sn > TGL_FMT_MAX_STR)
            continue;
        memset(&list[n], 0, sizeof list[n]);
        list[n].type = ENT[j].type;
        list[n].off = off;
        list[n].len = len;
        own[n] = s ? text_dup(s, sn) : NULL;
        strs[n] = own[n];
        n++;
    }
    if (n)
        f = tgl_fmt_make(list, strs, n, text);
    for (i = 0; i < n; i++)
        if (own[i])
            wfree(own[i], strlen(own[i]));
    return f;
}

/* Reads a Vector<long> of ids and calls what the action means for each. */
static void ids_action(tgl_e2e_chat *c, uint32_t act, tgl_rbuf *r, int64_t now)
{
    uint32_t k, i;
    if (tgl_r_u32(r) != ID_VECTOR)
        return;
    k = tgl_r_u32(r);
    if (k > tgl_r_left(r) / 8 || k > MAX_IDS)
        return;
    for (i = 0; i < k; i++) {
        int64_t rid = (int64_t)tgl_r_u64(r);
        int j = msg_index(c, rid);
        if (act == ACT_DELETE)
            remove_message(c, rid);
        else if (act == ACT_READ && j >= 0 && c->msg[j].out)
            start_own_timer(&c->msg[j], now);
    }
}

static void action(tgl_e2e *e, tgl_e2e_chat *c, tgl_rbuf *r, int32_t date, int64_t now)
{
    uint32_t act = tgl_r_u32(r), v;
    if (r->err)
        return;
    switch (act) {
    case ACT_LAYER:
        v = tgl_r_u32(r);
        if (!r->err && v <= INT32_MAX) {
            if ((int32_t)v > c->peer_layer)
                c->peer_layer = (int32_t)v;
            if (c->peer_layer < TGL_E2E_MIN_LAYER)
                tgl_e2e_end(e, c, TGL_E2E_END_PEER_OLD, 1);
        }
        break;
    case ACT_TTL:
        v = tgl_r_u32(r);
        if (!r->err) {
            c->ttl = v > INT32_MAX ? 0 : (int32_t)v;
            hist_note(c, TGL_E2E_MSG_TIMER, 0, c->ttl, date);
        }
        break;
    case ACT_READ: case ACT_DELETE:
        ids_action(c, act, r, now);
        break;
    case ACT_SCREENSHOT:
        c->screenshot_date = date;
        hist_note(c, TGL_E2E_MSG_SCREENSHOT, 0, 0, date);
        break;
    case ACT_FLUSH:
        remove_all(c);
        break;
    case ACT_TYPING:
        c->typing_until = tgl_r_u32(r) == TYPING_CANCEL ? 0 : now + 6;
        break;
    case ACT_REQ_KEY: case ACT_ACC_KEY: case ACT_ABORT_KEY: case ACT_COMMIT_KEY:
        rekey_action(e, c, act, r, now);
        break;
    default:
        break;          /* Noop, Resend (served on arrival) and anything unknown: only the number counts */
    }
}

/* One inner message, in its order. */
static void interpret(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *p, size_t n, int32_t layer, int32_t date, int64_t now, int *fresh)
{
    tgl_rbuf r;
    uint32_t id, flags = 0, media = MEDIA_EMPTY;
    const uint8_t *s;
    size_t sn = 0;
    tgl_e2e_msg m;
    int readable = 1;
    tgl_r_init(&r, p, n);
    id = tgl_r_u32(&r);
    if (id == ID_SVC17 || id == ID_SVC8) {
        tgl_r_u64(&r);
        if (id == ID_SVC8)
            tgl_r_bytes(&r, &sn);
        action(e, c, &r, date, now);
        return;
    }
    memset(&m, 0, sizeof m);
    m.date = date;
    if (id == ID_MSG73 || id == ID_MSG45) {
        flags = tgl_r_u32(&r);
        m.random_id = (int64_t)tgl_r_u64(&r);
        m.ttl = (int32_t)tgl_r_u32(&r);
    } else if (id == ID_MSG17) {
        m.random_id = (int64_t)tgl_r_u64(&r);
        m.ttl = (int32_t)tgl_r_u32(&r);
        flags = 1u << 9;
    } else if (id == ID_MSG8) {
        m.random_id = (int64_t)tgl_r_u64(&r);
        tgl_r_bytes(&r, &sn);
        flags = 1u << 9;
    } else {
        readable = 0;
    }
    if (m.ttl < 0)
        m.ttl = 0;
    if (!readable) {
        e->stat[TGL_E2E_STAT_BAD_TL]++;
        if (layer > TGL_E2E_LAYER)
            c->newer_layer = 1;
        m.kind = TGL_E2E_MSG_UNSUPPORTED;
        m.media = id;
        m.random_id = new_rid();
        if (hist_add(c, &m) == TGL_OK && fresh)
            (*fresh)++;
        return;
    }
    s = tgl_r_bytes(&r, &sn);
    if (r.err) {
        e->stat[TGL_E2E_STAT_BAD_TL]++;
        return;
    }
    if (sn > MAX_TEXT_BYTES_IN) {
        for (sn = MAX_TEXT_BYTES_IN; sn && (s[sn] & 0xc0) == 0x80; sn--)
            ;                                   /* never in the middle of a character */
    }
    if (!(m.text = text_dup(s, sn)))
        return;
    if (flags & (1u << 9)) {
        media = tgl_r_u32(&r);
        if (!skip_media(&r, media))
            r.err = TGL_ERR_PROTO;
    }
    if ((flags & (1u << 7)) && !r.err)
        m.fmt = read_entities(&r, m.text);
    if (flags & (1u << 11))
        tgl_r_bytes(&r, &sn);
    if (flags & (1u << 3)) {
        m.reply_to = (int64_t)tgl_r_u64(&r);
        if (r.err)
            m.reply_to = 0;
    }
    if (media != MEDIA_EMPTY && media != MEDIA_WEBPAGE) {
        m.kind = TGL_E2E_MSG_UNSUPPORTED;
        m.media = media;
    }
    if ((m.kind == TGL_E2E_MSG_TEXT && !m.text[0]) || msg_index(c, m.random_id) >= 0) {
        msg_wipe(&m);
        return;
    }
    if (hist_add(c, &m) == TGL_OK && fresh)
        (*fresh)++;
}

/* ------------------------------------------------------------------ receiving */

/* decryptedMessageActionResend: handled the moment it arrives, and only then. start/end are wire numbers of our messages. */
static void serve_resend(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *body, size_t n)
{
    tgl_rbuf r;
    uint32_t id, i;
    size_t sn;
    int32_t a, b, k, parity = c->originator ? 1 : 0;
    tgl_r_init(&r, body, n);
    id = tgl_r_u32(&r);
    if (id != ID_SVC17 && id != ID_SVC8)
        return;
    tgl_r_u64(&r);
    if (id == ID_SVC8)
        tgl_r_bytes(&r, &sn);
    if (tgl_r_u32(&r) != ACT_RESEND)
        return;
    a = (int32_t)tgl_r_u32(&r);
    b = (int32_t)tgl_r_u32(&r);
    if (r.err || a < 0 || b < a || (a & 1) != parity || (b & 1) != parity || (b >> 1) >= c->out_next) {
        tgl_e2e_end(e, c, TGL_E2E_END_RESEND, 1);
        return;
    }
    a >>= 1; b >>= 1;
    if (b - a >= TGL_E2E_MAX_SENDQ) {
        tgl_e2e_end(e, c, TGL_E2E_END_RESEND, 1);
        return;
    }
    for (k = a; k <= b && c->state != TGL_E2E_ENDED; k++) {
        if (sq_find(c, k))
            continue;                                  /* still waiting to go out */
        for (i = 0; i < c->nlog && c->log[i].out_seq != k; i++)
            ;
        if (i == c->nlog || !c->log[i].n) {
            tgl_e2e_end(e, c, TGL_E2E_END_RESEND, 1);
            return;
        }
        enqueue(e, c, c->log[i].rid, k, c->log[i].in_seq, c->log[i].service, c->log[i].p, c->log[i].n);
    }
}

/* The next message of the peer in order. */
static void consume(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *p, size_t n, int32_t in_seq, int32_t layer, int32_t date, int64_t now,
                    int *fresh)
{
    uint32_t i;
    if (in_seq < c->peer_in) {
        tgl_e2e_end(e, c, TGL_E2E_END_IN_SEQ, 1);
        return;
    }
    c->peer_in = in_seq;
    for (i = c->nlog; i > 0; i--)                       /* acknowledged: never needed again */
        if (c->log[i - 1].out_seq < in_seq)
            item_drop(c->log, &c->nlog, i - 1);
    c->in_next++;
    interpret(e, c, p, n, layer, date, now, fresh);
}

static int wait_add(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *p, size_t n, int32_t out_seq, int32_t in_seq, int32_t layer, int32_t date)
{
    tgl_e2e_wait *w;
    size_t total = n;
    uint32_t i;
    for (i = 0; i < c->nwq; i++)
        total += c->wq[i].n;
    if (c->nwq >= TGL_E2E_MAX_WAIT || total > TGL_E2E_WAIT_BYTES) {
        tgl_e2e_end(e, c, TGL_E2E_END_GAP, 1);
        return TGL_OK;
    }
    for (i = c->nwq; i > 0 && c->wq[i - 1].out_seq > out_seq; i--)
        ;
    w = (tgl_e2e_wait *)push((void **)&c->wq, &c->nwq, sizeof *c->wq, i);
    if (!w)
        return TGL_ERR_MEM;
    w->out_seq = out_seq; w->in_seq = in_seq; w->layer = layer; w->date = date;
    w->n = (uint32_t)n;
    if (!(w->p = bdup(p, n))) {
        drop_at(c->wq, &c->nwq, sizeof *c->wq, i);      /* it was not kept: it must be fetched again */
        return TGL_ERR_MEM;
    }
    return TGL_OK;
}

/* An authenticated plaintext: decryptedMessageLayer and the order of the messages. */
static int layered(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *p, size_t n, int32_t date, int64_t now, int *fresh)
{
    tgl_rbuf r;
    size_t rn = 0, bn;
    int32_t layer, in_wire, out_wire, in_seq, out_seq;
    const uint8_t *body;
    uint32_t id, i;
    tgl_r_init(&r, p, n);
    id = tgl_r_u32(&r);
    if (id != ID_LAYER) {
        /* without sequence numbers: only a client below layer 17 does this, or one telling its layer the old way */
        if (id == ID_SVC8) {
            tgl_r_u64(&r);
            tgl_r_bytes(&r, &rn);
            if (tgl_r_u32(&r) == ACT_LAYER) {
                layer = (int32_t)tgl_r_u32(&r);
                if (!r.err && layer > c->peer_layer)
                    c->peer_layer = layer;
                if (!r.err && c->peer_layer < TGL_E2E_MIN_LAYER)
                    tgl_e2e_end(e, c, TGL_E2E_END_PEER_OLD, 1);
                return TGL_OK;
            }
        }
        e->stat[TGL_E2E_STAT_BAD_TL]++;
        return TGL_OK;
    }
    tgl_r_bytes(&r, &rn);
    layer = (int32_t)tgl_r_u32(&r);
    in_wire = (int32_t)tgl_r_u32(&r);
    out_wire = (int32_t)tgl_r_u32(&r);
    if (r.err || tgl_r_left(&r) < 4) {
        e->stat[TGL_E2E_STAT_BAD_TL]++;
        return TGL_OK;
    }
    bn = tgl_r_left(&r);
    body = tgl_r_raw(&r, bn);
    if (in_wire < 0 || out_wire < 0 || (in_wire & 1) != (c->originator ? 1 : 0) || (out_wire & 1) != (c->originator ? 0 : 1)) {
        tgl_e2e_end(e, c, TGL_E2E_END_PARITY, 1);
        return TGL_OK;
    }
    in_seq = in_wire >> 1;
    out_seq = out_wire >> 1;
    if (in_seq > c->out_next) {
        tgl_e2e_end(e, c, TGL_E2E_END_IN_SEQ, 1);
        return TGL_OK;
    }
    if (layer > c->peer_layer)
        c->peer_layer = layer;
    /* A low layer here proves nothing: by the specification both sides start from 46 and learn the real one from NotifyLayer,
     * which can itself come in such a wrapper. The message was MTProto 2.0, or it would not be here. */
    if (out_seq < c->in_next) {
        e->stat[TGL_E2E_STAT_DUPLICATE]++;
        return TGL_OK;
    }
    for (i = 0; i < c->nwq; i++)
        if (c->wq[i].out_seq == out_seq) {
            e->stat[TGL_E2E_STAT_DUPLICATE]++;
            return TGL_OK;
        }
    if (c->gap_top >= 0 && out_seq > c->gap_top + 1) {
        tgl_e2e_end(e, c, TGL_E2E_END_GAP, 1);
        return TGL_OK;
    }
    serve_resend(e, c, body, bn);
    if (c->state == TGL_E2E_ENDED)
        return TGL_OK;
    if (out_seq > c->in_next) {
        int first = c->gap_top < 0, rc;
        rc = wait_add(e, c, body, bn, out_seq, in_seq, layer, date);
        if (rc != TGL_OK || c->state == TGL_E2E_ENDED)
            return rc;
        if (out_seq > c->gap_top)
            c->gap_top = out_seq;
        if (first) {                                    /* ask once for what is missing */
            tgl_wbuf w;
            int64_t rid = new_rid();
            int peer_parity = c->originator ? 0 : 1;
            e->stat[TGL_E2E_STAT_GAP]++;
            tgl_w_init(&w);
            svc_head(&w, rid, ACT_RESEND);
            tgl_w_u32(&w, (uint32_t)(2 * c->in_next + peer_parity));
            tgl_w_u32(&w, (uint32_t)(2 * (out_seq - 1) + peer_parity));
            svc_send(e, c, &w, rid);
        }
        return TGL_OK;
    }
    consume(e, c, body, bn, in_seq, layer, date, now, fresh);
    while (c->state != TGL_E2E_ENDED && c->nwq && c->wq[0].out_seq == c->in_next) {
        tgl_e2e_wait w = c->wq[0];
        drop_at(c->wq, &c->nwq, sizeof *c->wq, 0);      /* first out of the queue: ending the chat frees the queue */
        consume(e, c, w.p, w.n, w.in_seq, w.layer, w.date, now, fresh);
        wfree(w.p, w.n);
    }
    if (c->state != TGL_E2E_ENDED && c->in_next > c->gap_top)
        c->gap_top = -1;
    return TGL_OK;
}

int tgl_e2e_receive(tgl_e2e *e, tgl_e2e_chat *c, const uint8_t *data, size_t n, int32_t date, int64_t now, int *fresh)
{
    const uint8_t *key = NULL, *mk;
    uint8_t k[32], iv[32], want[16], *plain;
    uint64_t fp = 0;
    uint32_t len;
    size_t en;
    int x, rc, i, which = 0;
    if (c->state != TGL_E2E_READY && c->state != TGL_E2E_ACCEPTING) {
        e->stat[TGL_E2E_STAT_UNKNOWN_KEY]++;
        return TGL_OK;
    }
    if (!data || n < 24 + 16 || n > TGL_E2E_MAX_DATA || (n - 24) % 16) {
        e->stat[TGL_E2E_STAT_BAD_LENGTH]++;
        return TGL_OK;
    }
    for (i = 0; i < 8; i++)
        fp |= (uint64_t)data[i] << (8 * i);
    if (fp == c->key_fp) {
        key = c->key;
    } else if (c->have_old && fp == c->old_fp) {
        key = c->old_key;
        which = 1;
    } else if (c->rk == TGL_E2E_RK_ACCEPTED && fp == c->rk_fp) {
        key = c->rk_key;
        which = 2;
    } else {
        e->stat[TGL_E2E_STAT_UNKNOWN_KEY]++;
        return TGL_OK;
    }
    mk = data + 8;
    en = n - 24;
    x = c->originator ? 8 : 0;
    if (!(plain = (uint8_t *)malloc(en)))
        return TGL_ERR_MEM;
    rc = tgl_msg_aes(key, mk, x, k, iv);
    if (rc == TGL_OK)
        rc = tgl_aes_ige_decrypt(data + 24, plain, en, k, iv);
    if (rc == TGL_OK)
        rc = tgl_msg_key(key, plain, en, x, want);      /* over everything, padding included, before anything is read */
    if (rc != TGL_OK)
        goto done;
    if (!tgl_ct_equal(want, mk, 16)) {
        e->stat[is_mtproto1(key, mk, data + 24, en) ? TGL_E2E_STAT_MTPROTO1 : TGL_E2E_STAT_BAD_MSG_KEY]++;
        goto done;
    }
    len = (uint32_t)plain[0] | (uint32_t)plain[1] << 8 | (uint32_t)plain[2] << 16 | (uint32_t)plain[3] << 24;
    if (len > en - 4 || len % 4) {
        e->stat[TGL_E2E_STAT_BAD_INNER]++;
        goto done;
    }
    if (en - 4 - len < 12 || en - 4 - len > 1024) {
        e->stat[TGL_E2E_STAT_BAD_PADDING]++;
        goto done;
    }
    /* the message is genuine: what it says about the keys counts */
    c->key_uses += which == 0;
    if (which == 2) {
        switch_key(c, c->rk_key, c->rk_fp, now);        /* the peer already uses the new key: the commit will follow */
        c->peer_uses_new = 1;
        c->key_uses = 1;
    } else if (which == 0 && c->have_old) {
        c->peer_uses_new = 1;
    }
    rc = layered(e, c, plain + 4, len, date, now, fresh);
    if (c->state != TGL_E2E_ENDED)
        old_key_check(c);
    e->rev++;
done:
    tgl_wipe(k, sizeof k); tgl_wipe(iv, sizeof iv); tgl_wipe(want, sizeof want);
    wfree(plain, en);
    return rc;
}

/* ------------------------------------------------------------------ state blob */

#define MAGIC 0x32454c47u      /* "GLE2" */
#define VERSION 1

static void w_items(tgl_wbuf *w, const tgl_e2e_item *a, uint32_t n)
{
    uint32_t i;
    tgl_w_u32(w, n);
    for (i = 0; i < n; i++) {
        tgl_w_u64(w, (uint64_t)a[i].rid);
        tgl_w_u32(w, (uint32_t)a[i].out_seq);
        tgl_w_u32(w, (uint32_t)a[i].in_seq);
        tgl_w_u32(w, a[i].service);
        tgl_w_bytes(w, a[i].p, a[i].n);
    }
}

/* Every fixed field, in one place for both directions. */
#define SECRETS(F) F(p) F(x) F(peer_g) F(my_g) F(key) F(old_key) F(vis) F(rk_x) F(rk_g) F(rk_key)
#define BYTES(F) F(originator) F(state) F(end) F(discard_pending) F(discard_history) F(remove_after) F(have_old) \
    F(peer_uses_new) F(accept_tried) F(rk) F(read_pending) F(newer_layer)
#define INTS(F) F(id) F(date) F(g) F(key_uses) F(in_next) F(out_next) F(peer_in) F(gap_top) F(peer_layer) F(ttl) F(read_date) F(screenshot_date)
#define LONGS(F) F(access_hash) F(peer_id) F(key_fp) F(key_date) F(old_fp) F(rk_id) F(rk_fp)

int tgl_e2e_export(const tgl_e2e *e, uint8_t **out, size_t *n)
{
    tgl_wbuf w;
    uint32_t i, k;
    *out = NULL; *n = 0;
    tgl_w_init(&w);
    tgl_w_u32(&w, MAGIC);
    tgl_w_u32(&w, VERSION);
    tgl_w_u32(&w, (uint32_t)e->qts);
    tgl_w_u32(&w, (uint32_t)e->date);
    tgl_w_u32(&w, (uint32_t)e->have_qts);
    tgl_w_u32(&w, e->n);
    for (i = 0; i < e->n; i++) {
        const tgl_e2e_chat *c = e->chat[i];
#define PUT_S(f) tgl_w_raw(&w, c->f, sizeof c->f);
#define PUT_B(f) tgl_w_u32(&w, c->f);
#define PUT_I(f) tgl_w_u32(&w, (uint32_t)c->f);
#define PUT_L(f) tgl_w_u64(&w, (uint64_t)c->f);
        SECRETS(PUT_S) BYTES(PUT_B) INTS(PUT_I) LONGS(PUT_L)
        tgl_w_u32(&w, c->nmsg);
        for (k = 0; k < c->nmsg; k++) {
            const tgl_e2e_msg *m = &c->msg[k];
            size_t fn = m->fmt ? tgl_fmt_pack(m->fmt, NULL) : 0;
            uint8_t *fb = fn ? (uint8_t *)malloc(fn) : NULL;
            tgl_w_u64(&w, (uint64_t)m->random_id);
            tgl_w_u64(&w, (uint64_t)m->reply_to);
            tgl_w_u64(&w, (uint64_t)m->expire_at);
            tgl_w_u32(&w, (uint32_t)m->date);
            tgl_w_u32(&w, (uint32_t)m->ttl);
            tgl_w_u32(&w, m->media);
            tgl_w_u32(&w, (uint32_t)m->out | (uint32_t)m->kind << 8 | (uint32_t)m->sent << 16 | (uint32_t)m->read << 24);
            tgl_w_str(&w, m->text);
            if (fb)
                tgl_fmt_pack(m->fmt, fb);
            tgl_w_bytes(&w, fb, fb ? fn : 0);
            wfree(fb, fb ? fn : 0);
        }
        w_items(&w, c->log, c->nlog);
        w_items(&w, c->sq, c->nsq);
        tgl_w_u32(&w, c->nwq);
        for (k = 0; k < c->nwq; k++) {
            tgl_w_u32(&w, (uint32_t)c->wq[k].out_seq);
            tgl_w_u32(&w, (uint32_t)c->wq[k].in_seq);
            tgl_w_u32(&w, (uint32_t)c->wq[k].layer);
            tgl_w_u32(&w, (uint32_t)c->wq[k].date);
            tgl_w_bytes(&w, c->wq[k].p, c->wq[k].n);
        }
    }
    if (w.err) {
        int rc = w.err;
        tgl_w_free(&w);
        return rc;
    }
    *out = w.data;
    *n = w.len;
    return TGL_OK;
}

static int r_blob(tgl_rbuf *r, uint8_t **p, uint32_t *n, size_t cap)
{
    size_t k = 0;
    const uint8_t *s = tgl_r_bytes(r, &k);
    if (r->err || k > cap || !(*p = bdup(s, k)))
        return 0;
    *n = (uint32_t)k;
    return 1;
}

static int r_items(tgl_rbuf *r, tgl_e2e_item **a, uint32_t *n, uint32_t max)
{
    uint32_t k = tgl_r_u32(r), i;
    if (r->err || k > max)
        return 0;
    if (k && !(*a = (tgl_e2e_item *)calloc(k, sizeof **a)))
        return 0;
    *n = k;
    for (i = 0; i < k; i++) {
        tgl_e2e_item *it = &(*a)[i];
        it->rid = (int64_t)tgl_r_u64(r);
        it->out_seq = (int32_t)tgl_r_u32(r);
        it->in_seq = (int32_t)tgl_r_u32(r);
        it->service = tgl_r_u32(r) != 0;
        if (!r_blob(r, &it->p, &it->n, TGL_E2E_MAX_DATA) || it->out_seq < 0 || it->in_seq < 0)
            return 0;
    }
    return 1;
}

static int r_chat(tgl_rbuf *r, tgl_e2e_chat *c)
{
    uint32_t i, k, v;
    const uint8_t *s;
    size_t sn;
#define GET_S(f) if ((s = tgl_r_raw(r, sizeof c->f)) == NULL) return 0; memcpy(c->f, s, sizeof c->f);
#define GET_B(f) v = tgl_r_u32(r); if (v > 255) return 0; c->f = (uint8_t)v;
#define GET_I(f) c->f = (int32_t)tgl_r_u32(r);
#define GET_L(f) c->f = (int64_t)tgl_r_u64(r);
    SECRETS(GET_S) BYTES(GET_B) INTS(GET_I) LONGS(GET_L)
    if (r->err || c->state < TGL_E2E_WAITING || c->state > TGL_E2E_ENDED || c->end > TGL_E2E_END_OVERFLOW ||
        c->rk > TGL_E2E_RK_ACCEPTED || c->in_next < 0 || c->out_next < 0 || c->out_next > INT32_MAX / 2 || c->in_next > INT32_MAX / 2 ||
        c->peer_in < 0 || c->peer_in > c->out_next || c->gap_top < -1 || c->ttl < 0)
        return 0;
    k = tgl_r_u32(r);
    if (r->err || k > TGL_E2E_MAX_HIST || (k && !(c->msg = (tgl_e2e_msg *)calloc(k, sizeof *c->msg))))
        return 0;
    c->nmsg = k;
    for (i = 0; i < k; i++) {
        tgl_e2e_msg *m = &c->msg[i];
        int bad = 0;
        m->random_id = (int64_t)tgl_r_u64(r);
        m->reply_to = (int64_t)tgl_r_u64(r);
        m->expire_at = (int64_t)tgl_r_u64(r);
        m->date = (int32_t)tgl_r_u32(r);
        m->ttl = (int32_t)tgl_r_u32(r);
        m->media = tgl_r_u32(r);
        v = tgl_r_u32(r);
        m->out = v & 1; m->kind = (v >> 8) & 255; m->sent = (v >> 16) & 1; m->read = (v >> 24) & 1;
        s = tgl_r_bytes(r, &sn);
        if (r->err || m->kind > TGL_E2E_MSG_SCREENSHOT || sn > TGL_E2E_HIST_BYTES || memchr(s, 0, sn) || !(m->text = (char *)malloc(sn + 1)))
            return 0;
        memcpy(m->text, s, sn);
        m->text[sn] = 0;
        s = tgl_r_bytes(r, &sn);
        if (r->err)
            return 0;
        if (sn && (!(m->fmt = tgl_fmt_unpack(s, sn, m->text, &bad)) && bad))
            return 0;
    }
    if (!r_items(r, &c->log, &c->nlog, TGL_E2E_MAX_LOG) || !r_items(r, &c->sq, &c->nsq, TGL_E2E_MAX_SENDQ))
        return 0;
    k = tgl_r_u32(r);
    if (r->err || k > TGL_E2E_MAX_WAIT || (k && !(c->wq = (tgl_e2e_wait *)calloc(k, sizeof *c->wq))))
        return 0;
    c->nwq = k;
    for (i = 0; i < k; i++) {
        tgl_e2e_wait *q = &c->wq[i];
        q->out_seq = (int32_t)tgl_r_u32(r);
        q->in_seq = (int32_t)tgl_r_u32(r);
        q->layer = (int32_t)tgl_r_u32(r);
        q->date = (int32_t)tgl_r_u32(r);
        if (!r_blob(r, &q->p, &q->n, TGL_E2E_MAX_DATA) || q->out_seq < 0 || q->in_seq < 0)
            return 0;
    }
    return !r->err;
}

tgl_e2e *tgl_e2e_import(const uint8_t *p, size_t n)
{
    tgl_e2e *e = tgl_e2e_new();
    tgl_rbuf r;
    uint32_t i, k;
    if (!e)
        return NULL;
    tgl_r_init(&r, p, n);
    if (tgl_r_u32(&r) != MAGIC || tgl_r_u32(&r) != VERSION)
        goto bad;
    e->qts = (int32_t)tgl_r_u32(&r);
    e->date = (int32_t)tgl_r_u32(&r);
    e->have_qts = tgl_r_u32(&r) != 0;
    k = tgl_r_u32(&r);
    if (r.err || k > TGL_E2E_MAX_CHATS || !(e->chat = (tgl_e2e_chat **)calloc(TGL_E2E_MAX_CHATS, sizeof *e->chat)))
        goto bad;
    for (i = 0; i < k; i++) {
        tgl_e2e_chat *c = (tgl_e2e_chat *)calloc(1, sizeof *c);
        if (!c)
            goto bad;
        e->chat[e->n++] = c;
        if (!r_chat(&r, c))
            goto bad;
    }
    if (r.err || tgl_r_left(&r))
        goto bad;
    return e;
bad:
    tgl_e2e_free(e);
    return NULL;
}
