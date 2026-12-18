/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Encrypted MTProto 2.0 session (blocking, a single thread). */
#include "tgl_session.h"
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/time.h>
#ifdef __APPLE__
#include <mach/mach_time.h>
#endif

#define CTOR_MSG_CONTAINER   0x73f1f8dcu
#define CTOR_RPC_RESULT      0xf35c6d01u
#define CTOR_RPC_ERROR       0x2144ca19u
#define CTOR_GZIP_PACKED     0x3072cfa1u
#define CTOR_NEW_SESSION     0x9ec20908u
#define CTOR_BAD_MSG         0xa7eff811u
#define CTOR_BAD_SALT        0xedab447bu
#define CTOR_PONG            0x347773c5u
#define CTOR_PING_DELAY      0xf3427b8cu
#define CTOR_MSGS_ACK        0x62d6b459u
#define CTOR_DETAILED_INFO   0x276d3ec6u
#define CTOR_NEW_DETAILED    0x809db6dfu
#define CTOR_STATE_REQ       0xda69fb52u
#define CTOR_STATE_INFO      0x04deb57du
#define CTOR_RESEND_REQ      0x7d861a08u
#define CTOR_VECTOR          0x1cb5c415u

#define SEEN_N        512     /* server msg_ids remembered for duplicate detection */
#define RING_N        32      /* recently sent msg_ids (to validate bad_msg/bad_salt) */
#define MAX_ACKS      512
#define MAX_OUTBOX    8
#define MAX_RESENDS   6
#define MAX_MSG       (1u << 20)       /* maximum body of a sent message */
#define MAX_PACKET    (16u * 1024u * 1024u)
#define MAX_GUNZIP    (32u * 1024u * 1024u)
#define MAX_CONTAINER 1024
#define MAX_DEPTH     4
#define TIME_PAST_S   300
#define TIME_FUTURE_S 30
#define FLUSH_TIMEOUT_MS 10000
#define PING_TIMEOUT_MS  15000

enum { OP_NONE = 0, OP_QUERY = 1, OP_PING = 2 };

typedef struct { uint8_t *b; size_t n; } outbuf;

struct tgl_session {
    tgl_conn *conn;
    tgl_auth_key auth;
    uint64_t session_id, prev_session_id;
    int have_prev;
    tgl_update_cb cb;
    void *ctx;
    uint64_t last_msg_id;
    uint32_t n_content;

    uint64_t seen[SEEN_N];
    int seen_count, seen_pos;
    uint64_t acks[MAX_ACKS];
    int n_acks;
    struct { uint64_t id; int kind; } ring[RING_N];
    int ring_pos;
    outbuf outbox[MAX_OUTBOX];
    int n_outbox;

    int op_kind, op_done, op_rc, need_resend, resends;
    const uint8_t *op_body;
    size_t op_len;
    uint64_t op_id, ping_id;
    int ping_delay;                  /* ping_delay_disconnect seconds: how long the server keeps an idle connection */
    uint8_t ping_body[16];
    uint8_t *res;
    size_t res_n;
    tgl_rpc_error op_err;
};

/* ---------- utilities ---------- */

static int64_t mono_ms(void)
{
#ifdef __APPLE__
    static mach_timebase_info_data_t tb;
    uint64_t t;
    if (tb.denom == 0)
        mach_timebase_info(&tb);
    t = mach_absolute_time();
    return (int64_t)(((t / tb.denom) * tb.numer + (t % tb.denom) * tb.numer / tb.denom) / 1000000u);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}

typedef struct { int infinite; int64_t end; } dl_t;
static dl_t dl_start(int ms) { dl_t d; d.infinite = ms < 0; d.end = d.infinite ? 0 : mono_ms() + ms; return d; }
static int dl_left(const dl_t *d)
{
    int64_t l;
    if (d->infinite)
        return -1;
    l = d->end - mono_ms();
    if (l < 0)
        return 0;
    return l > 0x7fffffff ? 0x7fffffff : (int)l;
}
static int dl_expired(const dl_t *d) { return !d->infinite && mono_ms() >= d->end; }

static uint32_t ld32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t ld64(const uint8_t *p) { return (uint64_t)ld32(p) | ((uint64_t)ld32(p + 4) << 32); }

static int64_t corrected_now(const tgl_session *s) { return (int64_t)time(NULL) + s->auth.time_offset; }

static uint64_t new_msg_id(tgl_session *s)
{
    struct timeval tv;
    uint64_t id;
    int64_t sec;
    gettimeofday(&tv, NULL);
    sec = (int64_t)tv.tv_sec + s->auth.time_offset;
    id = ((uint64_t)(uint32_t)sec << 32) | (((uint64_t)tv.tv_usec * 4294967296ull / 1000000ull) & 0xfffffffcull);
    if (id <= s->last_msg_id)
        id = s->last_msg_id + 4;
    s->last_msg_id = id;
    return id;
}

static uint32_t next_seq(tgl_session *s, int content)
{
    uint32_t v = s->n_content * 2;
    if (content) {
        v |= 1;
        s->n_content++;
    }
    return v;
}

static void ring_add(tgl_session *s, uint64_t id, int kind)
{
    s->ring[s->ring_pos].id = id;
    s->ring[s->ring_pos].kind = kind;
    s->ring_pos = (s->ring_pos + 1) % RING_N;
}

/* kind of the message sent with this id, -1 if it is not a recent request of ours. */
static int ring_find(const tgl_session *s, uint64_t id)
{
    int i;
    if (id == 0)
        return -1;
    for (i = 0; i < RING_N; i++)
        if (s->ring[i].id == id)
            return s->ring[i].kind;
    return -1;
}

/* 0 new (recorded), 1 duplicate, 2 too old. */
static int seen_test_add(tgl_session *s, uint64_t id)
{
    int i;
    for (i = 0; i < s->seen_count; i++)
        if (s->seen[i] == id)
            return 1;
    if (s->seen_count == SEEN_N) {
        uint64_t mn = s->seen[0];
        for (i = 1; i < SEEN_N; i++)
            if (s->seen[i] < mn)
                mn = s->seen[i];
        if (id < mn)
            return 2;
        s->seen[s->seen_pos] = id;
        s->seen_pos = (s->seen_pos + 1) % SEEN_N;
    } else {
        s->seen[s->seen_count++] = id;
    }
    return 0;
}

static int seen_has(const tgl_session *s, uint64_t id)
{
    int i;
    for (i = 0; i < s->seen_count; i++)
        if (s->seen[i] == id)
            return 1;
    return 0;
}

static void queue_ack(tgl_session *s, uint64_t id)
{
    if (s->n_acks < MAX_ACKS)
        s->acks[s->n_acks++] = id;
}

/* Takes ownership of b (malloc). */
static void queue_out(tgl_session *s, uint8_t *b, size_t n)
{
    if (s->n_outbox >= MAX_OUTBOX) {
        free(b);
        return;
    }
    s->outbox[s->n_outbox].b = b;
    s->outbox[s->n_outbox].n = n;
    s->n_outbox++;
}

static void new_session_id(tgl_session *s)
{
    uint64_t id;
    s->prev_session_id = s->session_id;
    s->have_prev = 1;
    do {
        if (tgl_random(&id, sizeof id) != TGL_OK)
            return;
    } while (id == 0 || id == s->session_id);
    s->session_id = id;
    s->n_content = 0;
}

/* ---------- pacchetto cifrato ---------- */

static void st32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void st64(uint8_t *p, uint64_t v) { st32(p, (uint32_t)v); st32(p + 4, (uint32_t)(v >> 32)); }

int tgl_packet_seal(const tgl_auth_key *a, int x, uint64_t session_id, uint64_t msg_id, uint32_t seq,
                    const uint8_t *body, size_t n, tgl_wbuf *out)
{
    size_t plain_len, pmin, pmax, choices, pad, total;
    uint8_t *plain;
    uint8_t mk[16], key[32], iv[32], rnd[2];
    int rc;

    if (!a || !out || (n && !body) || (n & 3) || n > MAX_PACKET - 2048 || (x != 0 && x != 8))
        return TGL_ERR_ARG;
    plain_len = 32 + n;
    pmin = 12;
    while ((plain_len + pmin) & 15)
        pmin++;
    pmax = 1024;
    while ((plain_len + pmax) & 15)
        pmax--;
    choices = (pmax - pmin) / 16 + 1;
    rc = tgl_random(rnd, 2);
    if (rc != TGL_OK)
        return rc;
    pad = pmin + 16 * (((size_t)rnd[0] | ((size_t)rnd[1] << 8)) % choices);
    total = plain_len + pad;
    plain = malloc(total);
    if (!plain)
        return TGL_ERR_MEM;
    st64(plain, a->server_salt);
    st64(plain + 8, session_id);
    st64(plain + 16, msg_id);
    st32(plain + 24, seq);
    st32(plain + 28, (uint32_t)n);
    if (n)
        memcpy(plain + 32, body, n);
    rc = tgl_random(plain + plain_len, pad);
    if (rc == TGL_OK)
        rc = tgl_msg_key(a->key, plain, total, x, mk);
    if (rc == TGL_OK)
        rc = tgl_msg_aes(a->key, mk, x, key, iv);
    if (rc == TGL_OK)
        rc = tgl_aes_ige_encrypt(plain, plain, total, key, iv);
    if (rc == TGL_OK) {
        uint8_t kid[8];
        st64(kid, a->key_id);
        tgl_w_raw(out, kid, 8);
        tgl_w_raw(out, mk, 16);
        tgl_w_raw(out, plain, total);
        if (out->err)
            rc = TGL_ERR_MEM;
    }
    tgl_wipe(plain, total);
    free(plain);
    tgl_wipe(key, sizeof key);
    tgl_wipe(iv, sizeof iv);
    return rc;
}

int tgl_packet_open(const tgl_auth_key *a, int x, const uint8_t *pkt, size_t n, uint8_t **plain, size_t *plain_n)
{
    uint8_t mk[16], key[32], iv[32];
    uint8_t *p;
    size_t pn, len, pad;
    int rc;

    if (!a || !pkt || !plain || !plain_n || (x != 0 && x != 8))
        return TGL_ERR_ARG;
    *plain = NULL;
    *plain_n = 0;
    if (n < 24 + 48 || n > MAX_PACKET || ((n - 24) & 15))
        return TGL_ERR_SECURITY;
    if (ld64(pkt) != a->key_id)
        return TGL_ERR_SECURITY;
    pn = n - 24;
    p = malloc(pn);
    if (!p)
        return TGL_ERR_MEM;
    rc = tgl_msg_aes(a->key, pkt + 8, x, key, iv);
    if (rc == TGL_OK)
        rc = tgl_aes_ige_decrypt(pkt + 24, p, pn, key, iv);
    tgl_wipe(key, sizeof key);
    tgl_wipe(iv, sizeof iv);
    if (rc == TGL_OK)
        rc = tgl_msg_key(a->key, p, pn, x, mk);   /* over ALL the plaintext, padding included */
    if (rc != TGL_OK) {
        tgl_wipe(p, pn);
        free(p);
        return rc;
    }
    if (!tgl_ct_equal(mk, pkt + 8, 16)) {
        tgl_wipe(p, pn);
        free(p);
        return TGL_ERR_SECURITY;
    }
    len = ld32(p + 28);
    if ((len & 3) || len > pn - 32) {
        tgl_wipe(p, pn);
        free(p);
        return TGL_ERR_SECURITY;
    }
    pad = pn - 32 - len;
    if (pad < 12 || pad > 1024) {
        tgl_wipe(p, pn);
        free(p);
        return TGL_ERR_SECURITY;
    }
    *plain = p;
    *plain_n = 32 + len;
    return TGL_OK;
}

/* ---------- life cycle ---------- */

tgl_session *tgl_session_new(tgl_conn *conn, const tgl_auth_key *auth, tgl_update_cb cb, void *ctx)
{
    tgl_session *s;
    if (!conn || !auth)
        return NULL;
    s = calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->conn = conn;
    s->auth = *auth;
    s->cb = cb;
    s->ctx = ctx;
    do {
        if (tgl_random(&s->session_id, sizeof s->session_id) != TGL_OK) {
            free(s);
            return NULL;
        }
    } while (s->session_id == 0);
    return s;
}

void tgl_session_free(tgl_session *s)
{
    int i;
    if (!s)
        return;
    for (i = 0; i < s->n_outbox; i++)
        free(s->outbox[i].b);
    if (s->res) {
        tgl_wipe(s->res, s->res_n);
        free(s->res);
    }
    tgl_wipe(s, sizeof *s);
    free(s);
}

const tgl_auth_key *tgl_session_auth(const tgl_session *s) { return s ? &s->auth : NULL; }

/* ---------- invio ---------- */

typedef struct {
    uint64_t id;
    uint32_t seq;
    int content, kind;
    const uint8_t *body;
    size_t n;
} omsg;

static int send_one(tgl_session *s, uint64_t id, uint32_t seq, const uint8_t *body, size_t n, int timeout_ms)
{
    tgl_wbuf w;
    int rc;
    tgl_w_init(&w);
    rc = tgl_packet_seal(&s->auth, 0, s->session_id, id, seq, body, n, &w);
    if (rc == TGL_OK)
        rc = tgl_conn_send(s->conn, w.data, w.len, timeout_ms);
    tgl_w_free(&w);
    return rc;
}

/* Assigns id/seq to the messages and sends them: alone or in a msg_container. */
static int send_group(tgl_session *s, omsg *m, int count, int timeout_ms)
{
    int i, rc, kind = 0;
    if (count == 1) {
        m[0].id = new_msg_id(s);
        m[0].seq = next_seq(s, m[0].content);
        ring_add(s, m[0].id, m[0].kind);
        return send_one(s, m[0].id, m[0].seq, m[0].body, m[0].n, timeout_ms);
    } else {
        tgl_wbuf w;
        uint64_t cid;
        uint32_t cseq;
        tgl_w_init(&w);
        tgl_w_u32(&w, CTOR_MSG_CONTAINER);
        tgl_w_u32(&w, (uint32_t)count);
        for (i = 0; i < count; i++) {
            m[i].id = new_msg_id(s);
            m[i].seq = next_seq(s, m[i].content);
            ring_add(s, m[i].id, m[i].kind);
            if (m[i].kind > kind)
                kind = m[i].kind;
            tgl_w_u64(&w, m[i].id);
            tgl_w_u32(&w, m[i].seq);
            tgl_w_u32(&w, (uint32_t)m[i].n);
            tgl_w_raw(&w, m[i].body, m[i].n);
        }
        cid = new_msg_id(s);            /* larger than all the inner messages */
        cseq = next_seq(s, 0);
        ring_add(s, cid, kind);
        if (w.err) {
            tgl_w_free(&w);
            return TGL_ERR_MEM;
        }
        rc = send_one(s, cid, cseq, w.data, w.len, timeout_ms);
        tgl_w_free(&w);
        return rc;
    }
}

/* Sends (if any) acks and service messages, with an optional op. Empties the queues. */
static int send_pending(tgl_session *s, int with_op, int timeout_ms)
{
    omsg m[2 + MAX_OUTBOX];
    tgl_wbuf ack;
    uint8_t *ob[MAX_OUTBOX];
    size_t on[MAX_OUTBOX];
    int count = 0, i, nob, rc;

    tgl_w_init(&ack);
    if (s->n_acks > 0) {
        tgl_w_u32(&ack, CTOR_MSGS_ACK);
        tgl_w_u32(&ack, CTOR_VECTOR);
        tgl_w_u32(&ack, (uint32_t)s->n_acks);
        for (i = 0; i < s->n_acks; i++)
            tgl_w_u64(&ack, s->acks[i]);
        if (ack.err) {
            tgl_w_free(&ack);
            return TGL_ERR_MEM;
        }
        memset(&m[count], 0, sizeof m[count]);
        m[count].body = ack.data; m[count].n = ack.len;
        count++;
        s->n_acks = 0;
    }
    nob = s->n_outbox;
    for (i = 0; i < nob; i++) {
        ob[i] = s->outbox[i].b; on[i] = s->outbox[i].n;
        memset(&m[count], 0, sizeof m[count]);
        m[count].body = ob[i]; m[count].n = on[i];
        count++;
    }
    s->n_outbox = 0;
    if (with_op) {
        memset(&m[count], 0, sizeof m[count]);
        m[count].body = s->op_body; m[count].n = s->op_len;
        m[count].content = 1;   /* the spec excludes only containers and acks: the ping is content-related too */
        m[count].kind = s->op_kind;
        count++;
    }
    if (count == 0) {
        tgl_w_free(&ack);
        return TGL_OK;
    }
    rc = send_group(s, m, count, timeout_ms);
    if (with_op && rc == TGL_OK)
        s->op_id = m[count - 1].id;
    for (i = 0; i < nob; i++)
        free(ob[i]);
    tgl_w_free(&ack);
    return rc;
}

/* ---------- ricezione ---------- */

static void set_offset_from(tgl_session *s, uint64_t server_msg_id)
{
    s->auth.time_offset = (int32_t)((int64_t)(server_msg_id >> 32) - (int64_t)time(NULL));
    s->last_msg_id = 0;     /* the clock changed: monotonicity restarts from the corrected time */
}

static int handle_msg(tgl_session *s, uint64_t id, uint32_t seq, const uint8_t *body, size_t n,
                      int restricted, int depth, int in_container);

static int op_active(const tgl_session *s, int kind)
{
    return s->op_kind == kind && !s->op_done;
}

static int dispatch(tgl_session *s, uint64_t id, uint32_t seq, uint32_t ctor, const uint8_t *body, size_t n,
                    int restricted, int depth, int in_container)
{
    tgl_rbuf r;

    if (depth > MAX_DEPTH)
        return TGL_ERR_PROTO;
    switch (ctor) {
    case CTOR_MSG_CONTAINER: {
        uint32_t cnt, i;
        if (in_container)
            return TGL_ERR_PROTO;               /* niente container annidati */
        tgl_r_init(&r, body + 4, n - 4);
        cnt = tgl_r_u32(&r);
        if (r.err || cnt == 0 || cnt > MAX_CONTAINER || cnt > tgl_r_left(&r) / 16)
            return TGL_ERR_PROTO;
        /* first pass: validate the whole structure before processing any inner message */
        for (i = 0; i < cnt; i++) {
            uint64_t mid = tgl_r_u64(&r);
            uint32_t mlen;
            (void)tgl_r_u32(&r);
            mlen = tgl_r_u32(&r);
            if (r.err || mlen < 4 || (mlen & 3) || mlen > tgl_r_left(&r))
                return TGL_ERR_PROTO;
            if (!tgl_r_raw(&r, mlen))
                return TGL_ERR_PROTO;
            if ((mid & 1) == 0 || mid > id)
                return TGL_ERR_SECURITY;
        }
        if (tgl_r_left(&r) != 0)
            return TGL_ERR_PROTO;
        tgl_r_init(&r, body + 8, n - 8);
        for (i = 0; i < cnt; i++) {
            uint64_t mid = tgl_r_u64(&r);
            uint32_t mseq = tgl_r_u32(&r);
            uint32_t mlen = tgl_r_u32(&r);
            const uint8_t *mb = tgl_r_raw(&r, mlen);
            int rc;
            if (!mb)
                return TGL_ERR_PROTO;
            rc = handle_msg(s, mid, mseq, mb, mlen, restricted, depth + 1, 1);
            if (rc != TGL_OK)
                return rc;
        }
        return TGL_OK;
    }
    case CTOR_GZIP_PACKED: {
        const uint8_t *z;
        size_t zn = 0, un = 0;
        uint8_t *u = NULL;
        int rc;
        tgl_r_init(&r, body + 4, n - 4);
        z = tgl_r_bytes(&r, &zn);
        if (r.err)
            return TGL_ERR_PROTO;
        rc = tgl_gunzip(z, zn, MAX_GUNZIP, &u, &un);
        if (rc != TGL_OK)
            return rc;
        if (un < 4) {
            free(u);
            return TGL_ERR_PROTO;
        }
        rc = dispatch(s, id, seq, ld32(u), u, un, restricted, depth + 1, in_container);
        tgl_wipe(u, un);
        free(u);
        return rc;
    }
    case CTOR_RPC_RESULT: {
        uint64_t req;
        const uint8_t *res;
        size_t rn;
        uint32_t c2;
        if (n < 16)
            return TGL_ERR_PROTO;
        req = ld64(body + 4);
        res = body + 12;
        rn = n - 12;
        if (!(op_active(s, OP_QUERY) && req == s->op_id))
            return TGL_OK;                     /* answer to a request we no longer wait for */
        c2 = ld32(res);
        if (c2 == CTOR_RPC_ERROR) {
            const uint8_t *m;
            size_t mn = 0;
            tgl_r_init(&r, res + 4, rn - 4);
            s->op_err.code = (int)(int32_t)tgl_r_u32(&r);
            m = tgl_r_bytes(&r, &mn);
            if (r.err)
                return TGL_ERR_PROTO;
            if (mn > sizeof s->op_err.message - 1)
                mn = sizeof s->op_err.message - 1;
            memcpy(s->op_err.message, m, mn);
            s->op_err.message[mn] = 0;
            s->op_rc = TGL_ERR_RPC;
        } else if (c2 == CTOR_GZIP_PACKED) {
            const uint8_t *z;
            size_t zn = 0;
            int rc;
            tgl_r_init(&r, res + 4, rn - 4);
            z = tgl_r_bytes(&r, &zn);
            if (r.err)
                return TGL_ERR_PROTO;
            rc = tgl_gunzip(z, zn, MAX_GUNZIP, &s->res, &s->res_n);
            if (rc != TGL_OK)
                return rc;
            s->op_rc = TGL_OK;
        } else {
            s->res = malloc(rn);
            if (!s->res)
                return TGL_ERR_MEM;
            memcpy(s->res, res, rn);
            s->res_n = rn;
            s->op_rc = TGL_OK;
        }
        s->op_done = 1;
        return TGL_OK;
    }
    case CTOR_NEW_SESSION: {
        uint64_t first;
        if (n < 28)
            return TGL_ERR_PROTO;
        first = ld64(body + 4);
        if (restricted && ring_find(s, first) < 0)
            return TGL_OK;
        if (restricted)
            set_offset_from(s, id);
        s->auth.server_salt = ld64(body + 20);
        if (op_active(s, OP_QUERY) && s->op_id < first)
            s->need_resend = 1;                /* the server never saw the request */
        return TGL_OK;
    }
    case CTOR_BAD_MSG: {
        uint64_t bad;
        uint32_t code;
        int kind;
        if (n < 20)
            return TGL_ERR_PROTO;
        bad = ld64(body + 4);
        code = ld32(body + 16);
        kind = ring_find(s, bad);
        if (kind < 0)
            return TGL_OK;                     /* not about a request of ours */
        switch (code) {
        case 16: case 17:
            set_offset_from(s, id);
            if (kind > 0 && op_active(s, kind))
                s->need_resend = 1;
            break;
        case 32: case 33:
            new_session_id(s);
            if (kind > 0 && op_active(s, kind))
                s->need_resend = 1;
            break;
        case 20: case 64:
            if (kind > 0 && op_active(s, kind))
                s->need_resend = 1;
            break;
        case 48:
            break;                             /* bad_server_salt will follow */
        default:
            if (kind > 0 && op_active(s, kind)) {
                s->op_rc = TGL_ERR_PROTO;
                s->op_done = 1;
            }
            break;
        }
        return TGL_OK;
    }
    case CTOR_BAD_SALT: {
        uint64_t bad;
        int kind;
        if (n < 28)
            return TGL_ERR_PROTO;
        bad = ld64(body + 4);
        kind = ring_find(s, bad);
        if (kind < 0)
            return TGL_OK;
        s->auth.server_salt = ld64(body + 20);
        if (kind > 0 && op_active(s, kind))
            s->need_resend = 1;
        return TGL_OK;
    }
    case CTOR_PONG: {
        if (n < 20)
            return TGL_ERR_PROTO;
        if (op_active(s, OP_PING) && ld64(body + 12) == s->ping_id) {
            s->op_rc = TGL_OK;
            s->op_done = 1;
        }
        return TGL_OK;
    }
    case CTOR_STATE_REQ: {
        uint32_t cnt, i;
        uint64_t mn = 0, mx = 0;
        tgl_wbuf w;
        uint8_t *info;
        if (n < 12)
            return TGL_ERR_PROTO;
        tgl_r_init(&r, body + 4, n - 4);
        if (tgl_r_u32(&r) != CTOR_VECTOR)
            return TGL_ERR_PROTO;
        cnt = tgl_r_u32(&r);
        if (r.err || cnt > 1024 || cnt > tgl_r_left(&r) / 8)
            return TGL_ERR_PROTO;
        for (i = 0; i < (uint32_t)s->seen_count; i++) {
            if (i == 0 || s->seen[i] < mn) mn = s->seen[i];
            if (i == 0 || s->seen[i] > mx) mx = s->seen[i];
        }
        info = malloc(cnt ? cnt : 1);
        if (!info)
            return TGL_ERR_MEM;
        for (i = 0; i < cnt; i++) {
            uint64_t q = tgl_r_u64(&r);
            if (seen_has(s, q))
                info[i] = 4;                  /* ricevuto */
            else if (s->seen_count == 0 || q < mn)
                info[i] = 1;                  /* nothing known */
            else if (q > mx)
                info[i] = 3;                  /* not received yet */
            else
                info[i] = 2;                  /* not received, within the known range */
        }
        tgl_w_init(&w);
        tgl_w_u32(&w, CTOR_STATE_INFO);
        tgl_w_u64(&w, id);
        tgl_w_bytes(&w, info, cnt);
        free(info);
        if (w.err) {
            tgl_w_free(&w);
            return TGL_ERR_MEM;
        }
        queue_out(s, w.data, w.len);          /* ownership passed to the queue */
        return TGL_OK;
    }
    case CTOR_DETAILED_INFO:
    case CTOR_NEW_DETAILED: {
        uint64_t ans;
        size_t off = ctor == CTOR_DETAILED_INFO ? 12 : 4;
        if (n < off + 8)
            return TGL_ERR_PROTO;
        ans = ld64(body + off);
        if (seen_has(s, ans)) {
            queue_ack(s, ans);
        } else {
            tgl_wbuf w;
            tgl_w_init(&w);
            tgl_w_u32(&w, CTOR_RESEND_REQ);
            tgl_w_u32(&w, CTOR_VECTOR);
            tgl_w_u32(&w, 1);
            tgl_w_u64(&w, ans);
            if (w.err) {
                tgl_w_free(&w);
                return TGL_ERR_MEM;
            }
            queue_out(s, w.data, w.len);
        }
        return TGL_OK;
    }
    case CTOR_RESEND_REQ: {
        /* We do not keep sent messages, except the request in progress: we resend it. */
        uint32_t cnt, i;
        tgl_r_init(&r, body + 4, n - 4);
        if (tgl_r_u32(&r) != CTOR_VECTOR)
            return TGL_ERR_PROTO;
        cnt = tgl_r_u32(&r);
        if (r.err || cnt > tgl_r_left(&r) / 8)
            return TGL_ERR_PROTO;
        for (i = 0; i < cnt; i++) {
            uint64_t q = tgl_r_u64(&r);
            int kind = ring_find(s, q);
            if (kind > 0 && op_active(s, kind))
                s->need_resend = 1;
        }
        return TGL_OK;
    }
    case CTOR_MSGS_ACK:
    case CTOR_PING_DELAY:
        return TGL_OK;
    default:
        break;
    }
    /* Unrecognised object: if content-related it is an update for the application. */
    if ((seq & 1) && s->cb)
        s->cb(s->ctx, body, n);
    return TGL_OK;
}

static int handle_msg(tgl_session *s, uint64_t id, uint32_t seq, const uint8_t *body, size_t n,
                      int restricted, int depth, int in_container)
{
    uint32_t ctor;
    int d;

    if (n < 4)
        return TGL_ERR_PROTO;
    ctor = ld32(body);
    if (ctor == CTOR_MSG_CONTAINER && in_container)
        return TGL_ERR_PROTO;
    if (restricted && ctor != CTOR_MSG_CONTAINER && ctor != CTOR_NEW_SESSION &&
        ctor != CTOR_BAD_MSG && ctor != CTOR_BAD_SALT)
        return TGL_OK;                         /* wrong time: only the correction messages */
    d = seen_test_add(s, id);
    if (d == 1) {
        if (seq & 1)
            queue_ack(s, id);                  /* content-related duplicate: ack again, do not process again */
        return TGL_OK;
    }
    if (d == 2)
        return TGL_OK;
    if ((seq & 1) && ctor != CTOR_MSG_CONTAINER)
        queue_ack(s, id);
    return dispatch(s, id, seq, ctor, body, n, restricted, depth, in_container);
}

static int process_packet(tgl_session *s, const uint8_t *pkt, size_t n)
{
    uint8_t *plain = NULL;
    size_t pn = 0;
    uint64_t sid, mid;
    uint32_t seq, len;
    int64_t diff;
    int rc, restricted;

    rc = tgl_packet_open(&s->auth, 8, pkt, n, &plain, &pn);
    if (rc != TGL_OK)
        return rc;
    sid = ld64(plain + 8);
    mid = ld64(plain + 16);
    seq = ld32(plain + 24);
    len = ld32(plain + 28);
    if (sid != s->session_id && !(s->have_prev && sid == s->prev_session_id)) {
        rc = TGL_ERR_SECURITY;
        goto out;
    }
    if ((mid & 1) == 0) {                      /* server msg_ids are odd (mod 4 = 1 or 3) */
        rc = TGL_ERR_SECURITY;
        goto out;
    }
    diff = (int64_t)(mid >> 32) - corrected_now(s);
    restricted = diff < -TIME_PAST_S || diff > TIME_FUTURE_S;
    rc = handle_msg(s, mid, seq, plain + 32, len, restricted, 0, 0);
out:
    tgl_wipe(plain, pn);
    free(plain);
    return rc;
}

static int recv_one(tgl_session *s, int timeout_ms)
{
    uint8_t *pkt = NULL;
    size_t n = 0;
    int rc = tgl_conn_recv(s->conn, &pkt, &n, timeout_ms);
    if (rc != TGL_OK)
        return rc;
    rc = process_packet(s, pkt, n);
    free(pkt);
    return rc;
}

/* ---------- API ---------- */

static int run_op(tgl_session *s, const dl_t *dl)
{
    int rc;
    s->op_done = 0;
    s->op_rc = TGL_OK;
    s->need_resend = 0;
    s->resends = 0;
    rc = send_pending(s, 1, dl_left(dl));
    while (rc == TGL_OK && !s->op_done) {
        if (s->need_resend) {
            s->need_resend = 0;
            if (++s->resends > MAX_RESENDS) {
                rc = TGL_ERR_PROTO;
                break;
            }
            rc = send_pending(s, 1, dl_left(dl));
            continue;
        }
        if (dl_expired(dl)) {
            rc = TGL_ERR_TIMEOUT;
            break;
        }
        rc = recv_one(s, dl_left(dl));
    }
    if (rc == TGL_OK)
        rc = s->op_rc;
    s->op_kind = OP_NONE;
    s->op_body = NULL;
    s->op_len = 0;
    s->op_done = 0;
    return rc;
}

int tgl_session_invoke(tgl_session *s, const uint8_t *q, size_t n, int timeout_ms,
                       uint8_t **out, size_t *out_n, tgl_rpc_error *err)
{
    dl_t dl;
    int rc;
    if (!s || !q || n == 0 || (n & 3) || n > MAX_MSG || !out || !out_n)
        return TGL_ERR_ARG;
    *out = NULL;
    *out_n = 0;
    if (err)
        memset(err, 0, sizeof *err);
    dl = dl_start(timeout_ms);
    memset(&s->op_err, 0, sizeof s->op_err);
    s->res = NULL;
    s->res_n = 0;
    s->op_kind = OP_QUERY;
    s->op_body = q;
    s->op_len = n;
    rc = run_op(s, &dl);
    if (rc == TGL_OK) {
        *out = s->res;
        *out_n = s->res_n;
        s->res = NULL;
        s->res_n = 0;
        send_pending(s, 0, FLUSH_TIMEOUT_MS);    /* acks alone; an error will surface at the next call */
    } else {
        if (rc == TGL_ERR_RPC && err)
            *err = s->op_err;
        if (s->res) {
            tgl_wipe(s->res, s->res_n);
            free(s->res);
            s->res = NULL;
            s->res_n = 0;
        }
        if (rc == TGL_ERR_RPC)
            send_pending(s, 0, FLUSH_TIMEOUT_MS);
    }
    return rc;
}

int tgl_session_poll(tgl_session *s, int timeout_ms)
{
    dl_t dl;
    int rc = TGL_OK;
    if (!s)
        return TGL_ERR_ARG;
    dl = dl_start(timeout_ms);
    s->op_kind = OP_NONE;
    for (;;) {
        rc = recv_one(s, dl_left(&dl));
        if (rc == TGL_ERR_TIMEOUT) {
            rc = TGL_OK;
            break;
        }
        if (rc != TGL_OK)
            return rc;
        if (s->n_acks > 0 || s->n_outbox > 0) {
            rc = send_pending(s, 0, FLUSH_TIMEOUT_MS);
            if (rc != TGL_OK)
                return rc;
        }
        if (dl_expired(&dl))
            break;
    }
    return send_pending(s, 0, FLUSH_TIMEOUT_MS) == TGL_OK ? rc : TGL_ERR_NET;
}

void tgl_session_set_disconnect_delay(tgl_session *s, int seconds)
{
    if (s && seconds >= 10 && seconds <= 3600)
        s->ping_delay = seconds;
}

int tgl_session_ping(tgl_session *s) { return tgl_session_ping_wait(s, PING_TIMEOUT_MS); }

int tgl_session_ping_wait(tgl_session *s, int timeout_ms)
{
    dl_t dl;
    int rc;
    if (!s || timeout_ms <= 0)
        return TGL_ERR_ARG;
    dl = dl_start(timeout_ms);
    do {
        rc = tgl_random(&s->ping_id, sizeof s->ping_id);
        if (rc != TGL_OK)
            return rc;
    } while (s->ping_id == 0);
    st32(s->ping_body, CTOR_PING_DELAY);
    st64(s->ping_body + 4, s->ping_id);
    st32(s->ping_body + 12, (uint32_t)(s->ping_delay > 0 ? s->ping_delay : 75));
    s->op_kind = OP_PING;
    s->op_body = s->ping_body;
    s->op_len = sizeof s->ping_body;
    rc = run_op(s, &dl);
    if (rc == TGL_OK)
        send_pending(s, 0, FLUSH_TIMEOUT_MS);
    return rc;
}
