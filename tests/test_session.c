/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Transport and session tests. A fake server in a child process (fork) connected by a socketpair,
 * with a fixed test auth_key. The first failure ends the program with exit(1). */
#include "tgl_session.h"
#include "tgl_tl.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <zlib.h>

#define C_CONTAINER   0x73f1f8dcu
#define C_RPC_RESULT  0xf35c6d01u
#define C_RPC_ERROR   0x2144ca19u
#define C_GZIP        0x3072cfa1u
#define C_NEW_SESSION 0x9ec20908u
#define C_BAD_MSG     0xa7eff811u
#define C_BAD_SALT    0xedab447bu
#define C_PONG        0x347773c5u
#define C_PING_DELAY  0xf3427b8cu
#define C_ACK         0x62d6b459u
#define C_DETAILED    0x276d3ec6u
#define C_STATE_REQ   0xda69fb52u
#define C_STATE_INFO  0x04deb57du
#define C_RESEND_REQ  0x7d861a08u
#define C_VECTOR      0x1cb5c415u
#define C_QUERY       0xdeadbe01u
#define C_UPDATE      0x74ae4240u
#define C_RESULT      0xaabbccddu

static pid_t g_child;

static void check_fail(const char *file, int line, const char *expr)
{
    fprintf(stderr, "FAIL %s:%d: %s\n", file, line, expr);
    if (g_child > 0)
        kill(g_child, SIGKILL);
    exit(1);
}
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)
#define SCHECK(c) do { if (!(c)) { fprintf(stderr, "SERVER FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); _exit(3); } } while (0)

static uint32_t ld32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t ld64(const uint8_t *p) { return (uint64_t)ld32(p) | ((uint64_t)ld32(p + 4) << 32); }
static void st32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

static void nonblock(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }

static void mk_auth(tgl_auth_key *a)
{
    uint8_t h[20];
    int i;
    tgl_slice sl;
    memset(a, 0, sizeof *a);
    for (i = 0; i < 256; i++)
        a->key[i] = (uint8_t)(i * 31 + 7 + (i >> 3));
    sl.p = a->key; sl.n = 256;
    CHECK(tgl_sha1(&sl, 1, h) == TGL_OK);
    a->key_id = ld64(h + 12);
    a->server_salt = 0x1122334455667788ull;
    a->time_offset = 0;
}

/* ---------- gzip ---------- */
static void gz(const uint8_t *in, size_t n, uint8_t **out, size_t *on)
{
    z_stream z;
    uLong cap;
    memset(&z, 0, sizeof z);
    CHECK(deflateInit2(&z, 6, Z_DEFLATED, 15 + 16, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    cap = deflateBound(&z, (uLong)n) + 64;
    *out = malloc(cap);
    z.next_in = (Bytef *)in; z.avail_in = (uInt)n;
    z.next_out = *out; z.avail_out = (uInt)cap;
    CHECK(deflate(&z, Z_FINISH) == Z_STREAM_END);
    *on = z.total_out;
    deflateEnd(&z);
}

/* ---------- server finto ---------- */
typedef struct { uint64_t id; uint32_t seq; const uint8_t *body; size_t n; uint32_t ctor; } cmsg;
typedef struct {
    tgl_conn c;
    tgl_auth_key a;
    uint64_t sid, salt_seen;
    int first;
    uint32_t scont, idc;
    uint8_t *plain;
    cmsg msgs[16];
    int nmsgs, was_container;
    uint64_t cont_id;
} srv;

static void srv_init(srv *v, int fd)
{
    memset(v, 0, sizeof *v);
    nonblock(fd);
    v->c.fd = fd; v->c.sent_init = 1;
    mk_auth(&v->a);
}

static int srv_recv(srv *v, int timeout)
{
    uint8_t *pkt, *pl;
    size_t n, pn;
    int rc;
    if (!v->first) {
        uint8_t b;
        struct pollfd pf;
        pf.fd = v->c.fd; pf.events = POLLIN; pf.revents = 0;
        if (poll(&pf, 1, timeout < 0 ? -1 : timeout) <= 0)
            return TGL_ERR_TIMEOUT;
        if (read(v->c.fd, &b, 1) != 1)
            return TGL_ERR_NET;
        SCHECK(b == 0xef);
        v->first = 1;
    }
    rc = tgl_conn_recv(&v->c, &pkt, &n, timeout);
    if (rc != TGL_OK)
        return rc;
    rc = tgl_packet_open(&v->a, 0, pkt, n, &pl, &pn);
    free(pkt);
    if (rc != TGL_OK)
        return rc;
    free(v->plain);
    v->plain = pl;
    v->salt_seen = ld64(pl);
    v->sid = ld64(pl + 8);
    v->nmsgs = 0;
    v->was_container = 0;
    if (ld32(pl + 32) == C_CONTAINER) {
        uint32_t cnt = ld32(pl + 36), i;
        size_t off = 40;
        v->was_container = 1;
        v->cont_id = ld64(pl + 16);
        SCHECK(ld32(pl + 24) % 2 == 0);
        SCHECK(cnt >= 1 && cnt <= 16);
        for (i = 0; i < cnt; i++) {
            cmsg *m = &v->msgs[v->nmsgs++];
            uint32_t l;
            SCHECK(off + 16 <= pn);
            m->id = ld64(pl + off); m->seq = ld32(pl + off + 8); l = ld32(pl + off + 12);
            off += 16;
            SCHECK(l >= 4 && (l & 3) == 0 && off + l <= pn);
            m->body = pl + off; m->n = l; m->ctor = ld32(pl + off);
            SCHECK(m->id < v->cont_id);
            off += l;
        }
        SCHECK(off == pn);
    } else {
        cmsg *m = &v->msgs[v->nmsgs++];
        m->id = ld64(pl + 16); m->seq = ld32(pl + 24); m->n = pn - 32; m->body = pl + 32;
        m->ctor = ld32(pl + 32);
    }
    return TGL_OK;
}

static uint64_t srv_nextid(srv *v)
{
    v->idc++;
    return ((uint64_t)time(NULL) << 32) + (uint64_t)v->idc * 8 + 1;
}

static void srv_raw(srv *v, uint64_t mid, uint64_t sid, uint32_t seq, const uint8_t *b, size_t n)
{
    tgl_wbuf w;
    tgl_w_init(&w);
    SCHECK(tgl_packet_seal(&v->a, 8, sid, mid, seq, b, n, &w) == TGL_OK);
    SCHECK(tgl_conn_send(&v->c, w.data, w.len, 5000) == TGL_OK);
    tgl_w_free(&w);
}

static uint64_t srv_content(srv *v, const uint8_t *b, size_t n)
{
    uint64_t id = srv_nextid(v);
    srv_raw(v, id, v->sid, v->scont * 2 + 1, b, n);
    v->scont++;
    return id;
}

static uint64_t srv_service(srv *v, const uint8_t *b, size_t n)
{
    uint64_t id = srv_nextid(v);
    srv_raw(v, id, v->sid, v->scont * 2, b, n);
    return id;
}

static void w_update(tgl_wbuf *w, uint32_t tag) { tgl_w_u32(w, C_UPDATE); tgl_w_u32(w, tag); }
static void w_result(tgl_wbuf *w, uint64_t req)
{
    tgl_w_u32(w, C_RPC_RESULT); tgl_w_u64(w, req); tgl_w_u32(w, C_RESULT); tgl_w_u32(w, 0x01020304);
}
static uint64_t srv_reply(srv *v, uint64_t req)
{
    tgl_wbuf w;
    uint64_t id;
    tgl_w_init(&w);
    w_result(&w, req);
    id = srv_content(v, w.data, w.len);
    tgl_w_free(&w);
    return id;
}
static uint64_t srv_update(srv *v, uint32_t tag)
{
    tgl_wbuf w;
    uint64_t id;
    tgl_w_init(&w);
    w_update(&w, tag);
    id = srv_content(v, w.data, w.len);
    tgl_w_free(&w);
    return id;
}

/* Waits for a lone msgs_ack with exactly these ids (in the same order). */
static void srv_expect_ack(srv *v, int count, const uint64_t *ids)
{
    int i;
    SCHECK(srv_recv(v, 5000) == TGL_OK);
    SCHECK(v->nmsgs == 1 && !v->was_container);
    SCHECK(v->msgs[0].ctor == C_ACK && (v->msgs[0].seq & 1) == 0);
    SCHECK(ld32(v->msgs[0].body + 4) == C_VECTOR && ld32(v->msgs[0].body + 8) == (uint32_t)count);
    SCHECK(v->msgs[0].n == 12 + 8 * (size_t)count);
    for (i = 0; i < count; i++)
        SCHECK(ld64(v->msgs[0].body + 12 + 8 * i) == ids[i]);
}
static void srv_expect_ack1(srv *v, uint64_t id) { srv_expect_ack(v, 1, &id); }

static void srv_expect_query(srv *v, uint32_t seq)
{
    SCHECK(srv_recv(v, 5000) == TGL_OK);
    SCHECK(v->nmsgs == 1);
    SCHECK(v->msgs[0].ctor == C_QUERY && v->msgs[0].seq == seq && (v->msgs[0].id & 3) == 0);
    SCHECK(v->msgs[0].n == 8 && ld32(v->msgs[0].body + 4) == 0x11);
}

static void srv_reveal(srv *v)
{
    srv_expect_query(v, 1);
    usleep(350000);
}

/* ---------- client ---------- */
static int cb_n;
static uint32_t cb_tag[64];
static void ucb(void *ctx, const uint8_t *p, size_t n)
{
    (void)ctx;
    if (n >= 8 && cb_n < 64)
        cb_tag[cb_n] = ld32(p) == C_UPDATE ? ld32(p + 4) : 0xffffffffu;
    cb_n++;
}

static tgl_session *mk_session(tgl_conn *c, int32_t offset)
{
    tgl_auth_key a;
    tgl_session *s;
    mk_auth(&a);
    a.time_offset = offset;
    s = tgl_session_new(c, &a, ucb, NULL);
    CHECK(s != NULL);
    return s;
}

static int do_invoke(tgl_session *s, uint8_t **out, size_t *on, tgl_rpc_error *e, int timeout)
{
    uint8_t q[8];
    st32(q, C_QUERY); st32(q + 4, 0x11);
    return tgl_session_invoke(s, q, 8, timeout, out, on, e);
}

static void check_result(const uint8_t *r, size_t n)
{
    CHECK(r && n == 8 && ld32(r) == C_RESULT && ld32(r + 4) == 0x01020304);
}

/* Server side of reveal(): receives the query and lets the client time out before answering. */
static void srv_reveal(srv *v);
/* ---------- casi sessione: coppie server/client ---------- */
static int g_variant;

/* The client reveals its own session_id to the server with a query that times out at once. */
static void reveal(tgl_session *s)
{
    uint8_t q[8], *o = NULL;
    size_t on = 0;
    st32(q, C_QUERY); st32(q + 4, 0x11);
    CHECK(tgl_session_invoke(s, q, 8, 150, &o, &on, NULL) == TGL_ERR_TIMEOUT);
}

static void sv_basic(srv *v)
{
    uint64_t req1, r1, req2, r2;
    srv_expect_query(v, 1);
    SCHECK(v->salt_seen == v->a.server_salt);
    SCHECK(v->sid != 0);
    req1 = v->msgs[0].id;
    r1 = srv_reply(v, req1);
    srv_expect_ack1(v, r1);
    srv_expect_query(v, 3);
    req2 = v->msgs[0].id;
    SCHECK(req2 > req1);
    r2 = srv_reply(v, req2);
    srv_expect_ack1(v, r2);
}
static int cl_basic(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    uint8_t *out; size_t on; tgl_rpc_error e;
    CHECK(do_invoke(s, &out, &on, &e, 5000) == TGL_OK);
    check_result(out, on); free(out);
    CHECK(do_invoke(s, &out, &on, &e, 5000) == TGL_OK);
    check_result(out, on); free(out);
    tgl_session_free(s);
    return 0;
}

static void sv_rpc_error(srv *v)
{
    tgl_wbuf w;
    uint64_t id;
    srv_expect_query(v, 1);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_RPC_RESULT); tgl_w_u64(&w, v->msgs[0].id);
    tgl_w_u32(&w, C_RPC_ERROR); tgl_w_u32(&w, 420); tgl_w_str(&w, "FLOOD_WAIT_3");
    id = srv_content(v, w.data, w.len);
    tgl_w_free(&w);
    srv_expect_ack1(v, id);
}
static int cl_rpc_error(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    uint8_t *out = NULL; size_t on; tgl_rpc_error e;
    CHECK(do_invoke(s, &out, &on, &e, 5000) == TGL_ERR_RPC);
    CHECK(out == NULL && e.code == 420 && strcmp(e.message, "FLOOD_WAIT_3") == 0);
    tgl_session_free(s);
    return 0;
}

/* gzip inside rpc_result and a top-level gzip update */
static void sv_gzip(srv *v)
{
    tgl_wbuf w, in;
    uint8_t *z; size_t zn;
    uint64_t id, u;
    srv_expect_query(v, 1);
    tgl_w_init(&in);
    tgl_w_u32(&in, C_RESULT); tgl_w_u32(&in, 0x01020304);
    gz(in.data, in.len, &z, &zn);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_RPC_RESULT); tgl_w_u64(&w, v->msgs[0].id);
    tgl_w_u32(&w, C_GZIP); tgl_w_bytes(&w, z, zn);
    id = srv_content(v, w.data, w.len);
    tgl_w_free(&w); tgl_w_free(&in); free(z);
    srv_expect_ack1(v, id);
    tgl_w_init(&in);
    w_update(&in, 77);
    gz(in.data, in.len, &z, &zn);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_GZIP); tgl_w_bytes(&w, z, zn);
    u = srv_content(v, w.data, w.len);
    tgl_w_free(&w); tgl_w_free(&in); free(z);
    srv_expect_ack1(v, u);
}
static int cl_gzip(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    uint8_t *out; size_t on; tgl_rpc_error e;
    CHECK(do_invoke(s, &out, &on, &e, 5000) == TGL_OK);
    check_result(out, on); free(out);
    cb_n = 0;
    CHECK(tgl_session_poll(s, 400) == TGL_OK);
    CHECK(cb_n == 1 && cb_tag[0] == 77);
    tgl_session_free(s);
    return 0;
}

/* container server->client: [update, rpc_result]; ack di entrambi */
static void cont_add(tgl_wbuf *w, uint64_t id, uint32_t seq, const uint8_t *b, size_t n)
{
    tgl_w_u64(w, id); tgl_w_u32(w, seq); tgl_w_u32(w, (uint32_t)n); tgl_w_raw(w, b, n);
}
static void sv_container(srv *v)
{
    tgl_wbuf w, a, b;
    uint64_t ids[2], cid;
    srv_expect_query(v, 1);
    tgl_w_init(&a); w_update(&a, 5);
    tgl_w_init(&b); w_result(&b, v->msgs[0].id);
    ids[0] = srv_nextid(v); ids[1] = srv_nextid(v);
    cid = srv_nextid(v);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_CONTAINER); tgl_w_u32(&w, 2);
    cont_add(&w, ids[0], 1, a.data, a.len);
    cont_add(&w, ids[1], 3, b.data, b.len);
    srv_raw(v, cid, v->sid, 0, w.data, w.len);
    tgl_w_free(&w); tgl_w_free(&a); tgl_w_free(&b);
    srv_expect_ack(v, 2, ids);
}
static int cl_container(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    uint8_t *out; size_t on; tgl_rpc_error e;
    cb_n = 0;
    CHECK(do_invoke(s, &out, &on, &e, 5000) == TGL_OK);
    check_result(out, on); free(out);
    CHECK(cb_n == 1 && cb_tag[0] == 5);
    tgl_session_free(s);
    return 0;
}

/* malformed containers: 1 nested, 2 length past the end, 3 even inner id, 4 inner id > container,
 * 5 leftover bytes after the last message */
static void sv_bad_container(srv *v)
{
    tgl_wbuf w, a, in;
    uint64_t i1, cid;
    srv_reveal(v);
    tgl_w_init(&a); w_update(&a, 1);
    i1 = srv_nextid(v);
    cid = srv_nextid(v);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_CONTAINER);
    tgl_w_u32(&w, 1);
    if (g_variant == 1) {
        tgl_w_init(&in);
        tgl_w_u32(&in, C_CONTAINER); tgl_w_u32(&in, 1);
        cont_add(&in, i1 - 8, 1, a.data, a.len);
        cont_add(&w, i1, 1, in.data, in.len);
        tgl_w_free(&in);
    } else if (g_variant == 2) {
        tgl_w_u64(&w, i1); tgl_w_u32(&w, 1); tgl_w_u32(&w, 4000); tgl_w_raw(&w, a.data, a.len);
    } else if (g_variant == 3) {
        cont_add(&w, i1 + 1, 1, a.data, a.len);
    } else if (g_variant == 4) {
        cont_add(&w, cid + 8, 1, a.data, a.len);
    } else {
        cont_add(&w, i1, 1, a.data, a.len);
        tgl_w_u32(&w, 0);
    }
    srv_raw(v, cid, v->sid, 0, w.data, w.len);
    tgl_w_free(&w); tgl_w_free(&a);
}
static int cl_bad_container(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    int rc;
    cb_n = 0;
    reveal(s);
    rc = tgl_session_poll(s, 1000);
    CHECK(rc == ((g_variant == 3 || g_variant == 4) ? TGL_ERR_SECURITY : TGL_ERR_PROTO));
    CHECK(cb_n == 0);
    tgl_session_free(s);
    return 0;
}

/* bad_server_salt: update received (ack pending) then bad_server_salt -> resent in a container [ack, query] with the new salt */
static void sv_bad_salt(srv *v)
{
    tgl_wbuf w;
    uint64_t u, r1, r2;
    const uint64_t new_salt = 0xa1b2c3d4e5f60718ull;
    srv_expect_query(v, 1);
    r1 = v->msgs[0].id;
    u = srv_update(v, 9);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_BAD_SALT); tgl_w_u64(&w, r1); tgl_w_u32(&w, 1); tgl_w_u32(&w, 48); tgl_w_u64(&w, new_salt);
    srv_service(v, w.data, w.len);
    tgl_w_free(&w);
    SCHECK(srv_recv(v, 5000) == TGL_OK);
    SCHECK(v->was_container && v->nmsgs == 2);
    SCHECK(v->salt_seen == new_salt);
    SCHECK(v->msgs[0].ctor == C_ACK && ld32(v->msgs[0].body + 8) == 1 && ld64(v->msgs[0].body + 12) == u);
    SCHECK(v->msgs[0].seq % 2 == 0);
    SCHECK(v->msgs[1].ctor == C_QUERY && v->msgs[1].id > r1 && v->msgs[1].seq == 3);
    r2 = srv_reply(v, v->msgs[1].id);
    srv_expect_ack1(v, r2);
}
static int cl_bad_salt(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    uint8_t *out; size_t on; tgl_rpc_error e;
    cb_n = 0;
    /* the update and the salt arrive while waiting: the update is delivered */
    CHECK(do_invoke(s, &out, &on, &e, 5000) == TGL_OK);
    check_result(out, on); free(out);
    CHECK(cb_n == 1 && cb_tag[0] == 9);
    CHECK(tgl_session_auth(s)->server_salt == 0xa1b2c3d4e5f60718ull);
    tgl_session_free(s);
    return 0;
}

/* client clock wrong (5000 s behind): bad_msg_notification 16 corrects and resends */
static void sv_time(srv *v)
{
    tgl_wbuf w;
    int64_t d;
    uint64_t r2;
    srv_expect_query(v, 1);
    d = (int64_t)(v->msgs[0].id >> 32) - (int64_t)time(NULL);
    SCHECK(d >= -5003 && d <= -4997);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_BAD_MSG); tgl_w_u64(&w, v->msgs[0].id); tgl_w_u32(&w, 1); tgl_w_u32(&w, 16);
    srv_service(v, w.data, w.len);
    tgl_w_free(&w);
    srv_expect_query(v, 3);
    d = (int64_t)(v->msgs[0].id >> 32) - (int64_t)time(NULL);
    SCHECK(d >= -3 && d <= 3);
    r2 = srv_reply(v, v->msgs[0].id);
    srv_expect_ack1(v, r2);
}
static int cl_time(tgl_conn *c)
{
    tgl_session *s = mk_session(c, -5000);
    uint8_t *out; size_t on; tgl_rpc_error e;
    CHECK(do_invoke(s, &out, &on, &e, 5000) == TGL_OK);
    check_result(out, on); free(out);
    CHECK(abs(tgl_session_auth(s)->time_offset) <= 3);
    tgl_session_free(s);
    return 0;
}

/* wrong time with no matching pending request: no correction, messages dropped without ack */
static void sv_time_ignored(srv *v)
{
    tgl_wbuf w;
    uint64_t stale, ok;
    srv_reveal(v);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_BAD_MSG); tgl_w_u64(&w, 0x1234); tgl_w_u32(&w, 1); tgl_w_u32(&w, 16);
    srv_service(v, w.data, w.len);                /* real time: outside the client's window (offset -5000) */
    tgl_w_free(&w);
    tgl_w_init(&w);
    w_update(&w, 1);
    stale = ((uint64_t)((int64_t)time(NULL) - 6000) << 32) + 1;
    srv_raw(v, stale, v->sid, 1, w.data, w.len);  /* old for the client's clock too */
    tgl_w_free(&w);
    tgl_w_init(&w);
    w_update(&w, 2);
    ok = ((uint64_t)((int64_t)time(NULL) - 5000) << 32) + 5;
    srv_raw(v, ok, v->sid, 3, w.data, w.len);     /* inside the client's window */
    tgl_w_free(&w);
    srv_expect_ack1(v, ok);
    SCHECK(srv_recv(v, 300) == TGL_ERR_TIMEOUT);
}
static int cl_time_ignored(tgl_conn *c)
{
    tgl_session *s = mk_session(c, -5000);
    cb_n = 0;
    reveal(s);
    CHECK(tgl_session_poll(s, 700) == TGL_OK);
    CHECK(cb_n == 1 && cb_tag[0] == 2);
    CHECK(tgl_session_auth(s)->time_offset == -5000);
    tgl_session_free(s);
    return 0;
}

static void sv_ping(srv *v)
{
    tgl_wbuf w;
    SCHECK(srv_recv(v, 5000) == TGL_OK);
    SCHECK(v->nmsgs == 1 && v->msgs[0].ctor == C_PING_DELAY && v->msgs[0].n == 16);
    SCHECK(ld32(v->msgs[0].body + 12) == 75 && (v->msgs[0].seq & 1) == 1);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_PONG); tgl_w_u64(&w, v->msgs[0].id); tgl_w_u64(&w, ld64(v->msgs[0].body + 4));
    srv_service(v, w.data, w.len);
    tgl_w_free(&w);
}
static int cl_ping(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    CHECK(tgl_session_ping(s) == TGL_OK);
    tgl_session_free(s);
    return 0;
}

/* variante: sid sbagliato (1), id pari (2), pacchetto manomesso (3), troncato (4), codice -404 (5) */
static void sv_violation(srv *v)
{
    tgl_wbuf w, p;
    uint64_t id = srv_nextid(v);
    srv_expect_query(v, 1);
    tgl_w_init(&w); w_update(&w, 1);
    if (g_variant == 1) {
        srv_raw(v, id, v->sid ^ 0x5555, 1, w.data, w.len);
    } else if (g_variant == 2) {
        srv_raw(v, id + 1, v->sid, 1, w.data, w.len);   /* pari */
    } else if (g_variant == 3 || g_variant == 4) {
        tgl_w_init(&p);
        SCHECK(tgl_packet_seal(&v->a, 8, v->sid, id, 1, w.data, w.len, &p) == TGL_OK);
        if (g_variant == 3)
            p.data[p.len - 1] ^= 1;
        else
            p.len -= 16;
        SCHECK(tgl_conn_send(&v->c, p.data, p.len, 5000) == TGL_OK);
        tgl_w_free(&p);
    } else {
        static const uint8_t e404[4] = { 0x6c, 0xfe, 0xff, 0xff };
        SCHECK(tgl_conn_send(&v->c, e404, 4, 5000) == TGL_OK);
    }
    tgl_w_free(&w);
}
static int cl_violation(tgl_conn *c)
{
    static const int exp[] = { 0, TGL_ERR_SECURITY, TGL_ERR_SECURITY, TGL_ERR_SECURITY, TGL_ERR_SECURITY, TGL_ERR_TRANSPORT };
    tgl_session *s = mk_session(c, 0);
    uint8_t *out = NULL; size_t on; tgl_rpc_error e;
    cb_n = 0;
    CHECK(do_invoke(s, &out, &on, &e, 3000) == exp[g_variant]);
    if (g_variant == 5)
        CHECK(c->last_error == -404);
    CHECK(cb_n == 0 && out == NULL);
    tgl_session_free(s);
    return 0;
}

/* duplicates: content-related is acked again but not reprocessed; non-content dropped silently; too old dropped */
static void sv_dup(srv *v)
{
    tgl_wbuf w, w2;
    uint64_t u, nc, old;
    uint32_t i;
    srv_reveal(v);
    u = srv_nextid(v);
    tgl_w_init(&w); w_update(&w, 3);
    srv_raw(v, u, v->sid, 1, w.data, w.len);
    srv_expect_ack1(v, u);
    srv_raw(v, u, v->sid, 1, w.data, w.len);     /* exact duplicate: same ack, no reprocessing */
    srv_expect_ack1(v, u);
    tgl_w_free(&w);
    tgl_w_init(&w); tgl_w_u32(&w, C_ACK); tgl_w_u32(&w, C_VECTOR); tgl_w_u32(&w, 0);
    nc = srv_nextid(v);
    srv_raw(v, nc, v->sid, 0, w.data, w.len);
    srv_raw(v, nc, v->sid, 0, w.data, w.len);    /* non-content-related duplicate: no ack */
    for (i = 0; i < 520; i++)                    /* fills the duplicate registry */
        srv_raw(v, srv_nextid(v), v->sid, 0, w.data, w.len);
    tgl_w_free(&w);
    old = u - 40;                                 /* inside the time window, but lower than all the remembered ones */
    tgl_w_init(&w2); w_update(&w2, 4);
    srv_raw(v, old, v->sid, 1, w2.data, w2.len);
    SCHECK(srv_recv(v, 400) == TGL_ERR_TIMEOUT);  /* dropped, no ack */
    tgl_w_free(&w2);
    tgl_w_init(&w2); w_update(&w2, 5);
    nc = srv_nextid(v);
    srv_raw(v, nc, v->sid, 1, w2.data, w2.len);
    tgl_w_free(&w2);
    srv_expect_ack1(v, nc);
    SCHECK(srv_recv(v, 300) == TGL_ERR_TIMEOUT);
}
static int cl_dup(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    cb_n = 0;
    reveal(s);
    CHECK(tgl_session_poll(s, 3000) == TGL_OK);
    CHECK(cb_n == 2 && cb_tag[0] == 3 && cb_tag[1] == 5);
    tgl_session_free(s);
    return 0;
}

/* errors 32/33: new session_id, seq restarts, resend */
static void sv_newsession(srv *v)
{
    uint64_t s1, r2;
    tgl_wbuf w;
    srv_expect_query(v, 1);
    s1 = v->sid;
    tgl_w_init(&w);
    tgl_w_u32(&w, C_BAD_MSG); tgl_w_u64(&w, v->msgs[0].id); tgl_w_u32(&w, 1); tgl_w_u32(&w, 32);
    srv_service(v, w.data, w.len);
    tgl_w_free(&w);
    srv_expect_query(v, 1);
    SCHECK(v->sid != s1);
    r2 = srv_reply(v, v->msgs[0].id);
    srv_expect_ack1(v, r2);
}
static int cl_newsession(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    uint8_t *out; size_t on; tgl_rpc_error e;
    CHECK(do_invoke(s, &out, &on, &e, 5000) == TGL_OK);
    check_result(out, on); free(out);
    tgl_session_free(s);
    return 0;
}

/* reinvii limitati */
static void sv_resend_limit(srv *v)
{
    int count = 0;
    tgl_wbuf w;
    while (srv_recv(v, 5000) == TGL_OK) {
        count++;
        tgl_w_init(&w);
        tgl_w_u32(&w, C_BAD_SALT); tgl_w_u64(&w, v->msgs[v->nmsgs - 1].id); tgl_w_u32(&w, 1); tgl_w_u32(&w, 48);
        tgl_w_u64(&w, 0x0102030405060708ull + (uint64_t)count);
        srv_service(v, w.data, w.len);
        tgl_w_free(&w);
        SCHECK(count < 20);
    }
    SCHECK(count >= 2 && count <= 10);
}
static int cl_resend_limit(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    uint8_t *out; size_t on; tgl_rpc_error e;
    CHECK(do_invoke(s, &out, &on, &e, 5000) == TGL_ERR_PROTO);
    tgl_session_free(s);
    return 0;
}

static void sv_silent(srv *v) { srv_recv(v, 2000); }
static int cl_timeout(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    uint8_t *out; size_t on; tgl_rpc_error e;
    time_t t0 = time(NULL);
    CHECK(do_invoke(s, &out, &on, &e, 300) == TGL_ERR_TIMEOUT);
    CHECK(time(NULL) - t0 <= 3);
    tgl_session_free(s);
    return 0;
}

/* new_session_created with a first_msg_id after the request: resent in a container [ack, query]; salt updated */
static void sv_new_session2(srv *v)
{
    tgl_wbuf w;
    uint64_t ns, r2;
    srv_expect_query(v, 1);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_NEW_SESSION); tgl_w_u64(&w, v->msgs[0].id + 400); tgl_w_u64(&w, 99); tgl_w_u64(&w, 0x7777777777777777ull);
    ns = srv_content(v, w.data, w.len);
    tgl_w_free(&w);
    SCHECK(srv_recv(v, 5000) == TGL_OK);          /* resend with the new_session ack in a container */
    SCHECK(v->was_container && v->nmsgs == 2 && v->msgs[0].ctor == C_ACK && ld64(v->msgs[0].body + 12) == ns);
    SCHECK(v->salt_seen == 0x7777777777777777ull);
    SCHECK(v->msgs[1].ctor == C_QUERY);
    r2 = srv_reply(v, v->msgs[1].id);
    srv_expect_ack1(v, r2);
}

/* msgs_state_req -> msgs_state_info; msg_detailed_info -> msg_resend_req */
static void sv_state(srv *v)
{
    tgl_wbuf w;
    uint64_t u, rq;
    srv_reveal(v);
    u = srv_update(v, 1);
    srv_expect_ack1(v, u);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_STATE_REQ); tgl_w_u32(&w, C_VECTOR); tgl_w_u32(&w, 3);
    tgl_w_u64(&w, u); tgl_w_u64(&w, u - 800); tgl_w_u64(&w, u + 80000);
    rq = srv_service(v, w.data, w.len);
    tgl_w_free(&w);
    SCHECK(srv_recv(v, 3000) == TGL_OK && v->nmsgs == 1);
    SCHECK(v->msgs[0].ctor == C_STATE_INFO && (v->msgs[0].seq & 1) == 0);
    SCHECK(ld64(v->msgs[0].body + 4) == rq);
    SCHECK(v->msgs[0].body[12] == 3 && memcmp(v->msgs[0].body + 13, "\x04\x01\x03", 3) == 0);
    tgl_w_init(&w);
    tgl_w_u32(&w, C_DETAILED); tgl_w_u64(&w, 0x55); tgl_w_u64(&w, u + 40000); tgl_w_u32(&w, 12); tgl_w_u32(&w, 0);
    srv_service(v, w.data, w.len);
    tgl_w_free(&w);
    SCHECK(srv_recv(v, 3000) == TGL_OK && v->nmsgs == 1);
    SCHECK(v->msgs[0].ctor == C_RESEND_REQ && ld32(v->msgs[0].body + 8) == 1 && ld64(v->msgs[0].body + 12) == u + 40000);
}
static int cl_state(tgl_conn *c)
{
    tgl_session *s = mk_session(c, 0);
    cb_n = 0;
    reveal(s);
    CHECK(tgl_session_poll(s, 800) == TGL_OK);
    tgl_session_free(s);
    return 0;
}

/* ---------- esecuzione ---------- */
typedef void (*srv_fn)(srv *);
typedef int (*cl_fn)(tgl_conn *);

static void run_case(const char *name, srv_fn sf, cl_fn cf)
{
    int sp[2], status = 0;
    pid_t pid;
    tgl_conn c;
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        srv v;
        close(sp[0]);
        alarm(60);
        srv_init(&v, sp[1]);
        sf(&v);
        while (srv_recv(&v, 3000) == TGL_OK) {}   /* keeps the connection open until the client closes */
        close(sp[1]);
        _exit(0);
    }
    g_child = pid;
    close(sp[1]);
    nonblock(sp[0]);
    memset(&c, 0, sizeof c);
    c.fd = sp[0];
    if (cf(&c) != 0) {
        fprintf(stderr, "FAIL case %s\n", name);
        kill(pid, SIGKILL);
        exit(1);
    }
    close(sp[0]);
    CHECK(waitpid(pid, &status, 0) == pid);
    g_child = 0;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "FAIL case %s: server status %d\n", name, status);
        exit(1);
    }
    printf("ok  %s\n", name);
    fflush(stdout);
}

/* ---------- test pacchetto (in processo) ---------- */
static int craft(const tgl_auth_key *a, int x, size_t body_n, size_t pad, uint32_t len_field, tgl_wbuf *out)
{
    size_t total = 32 + body_n + pad;
    uint8_t *pl = calloc(1, total);
    uint8_t mk[16], key[32], iv[32];
    uint8_t kid[8];
    size_t i;
    if (total & 15) { free(pl); return -1; }
    for (i = 0; i < body_n; i++)
        pl[32 + i] = (uint8_t)i;
    st32(pl + 28, len_field);
    st32(pl + 24, 1);
    if (tgl_random(pl + 32 + body_n, pad) != TGL_OK) return -1;
    if (tgl_msg_key(a->key, pl, total, x, mk) != TGL_OK) return -1;
    if (tgl_msg_aes(a->key, mk, x, key, iv) != TGL_OK) return -1;
    if (tgl_aes_ige_encrypt(pl, pl, total, key, iv) != TGL_OK) return -1;
    st32(kid, (uint32_t)a->key_id); st32(kid + 4, (uint32_t)(a->key_id >> 32));
    tgl_w_raw(out, kid, 8); tgl_w_raw(out, mk, 16); tgl_w_raw(out, pl, total);
    free(pl);
    return 0;
}

static void test_packet(void)
{
    tgl_auth_key a;
    static const size_t sizes[] = { 0, 4, 8, 52, 100, 1000, 4096 };
    size_t si, i, k;
    int x;
    mk_auth(&a);
    for (x = 0; x <= 8; x += 8) {
        for (si = 0; si < sizeof sizes / sizeof *sizes; si++) {
            size_t n = sizes[si];
            uint8_t *body = malloc(n + 1), *pl;
            size_t pn, minpad = 9999, maxpad = 0;
            tgl_wbuf w;
            for (i = 0; i < n; i++)
                body[i] = (uint8_t)(i * 5 + 1);
            for (k = 0; k < 64; k++) {
                size_t pad;
                tgl_w_init(&w);
                CHECK(tgl_packet_seal(&a, x, 0x0102030405060708ull, 0x1111111111111100ull + 1, 7, body, n, &w) == TGL_OK);
                CHECK(w.len >= 24 + 48 && ((w.len - 24) % 16) == 0 && (w.len & 3) == 0);
                pad = w.len - 24 - 32 - n;
                CHECK(pad >= 12 && pad <= 1024);
                if (pad < minpad) minpad = pad;
                if (pad > maxpad) maxpad = pad;
                if (k == 0) {
                    CHECK(tgl_packet_open(&a, x, w.data, w.len, &pl, &pn) == TGL_OK);
                    CHECK(pn == 32 + n);
                    CHECK(ld64(pl) == a.server_salt && ld64(pl + 8) == 0x0102030405060708ull);
                    CHECK(ld64(pl + 16) == 0x1111111111111101ull && ld32(pl + 24) == 7 && ld32(pl + 28) == n);
                    CHECK(n == 0 || memcmp(pl + 32, body, n) == 0);
                    free(pl);
                    /* direzione sbagliata */
                    CHECK(tgl_packet_open(&a, 8 - x, w.data, w.len, &pl, &pn) == TGL_ERR_SECURITY);
                    /* tampering with every byte */
                    for (i = 0; i < w.len; i++) {
                        w.data[i] ^= 0x01;
                        CHECK(tgl_packet_open(&a, x, w.data, w.len, &pl, &pn) == TGL_ERR_SECURITY);
                        w.data[i] ^= 0x01;
                    }
                    /* troncamenti e estensioni */
                    for (i = 0; i < w.len; i++)
                        CHECK(tgl_packet_open(&a, x, w.data, i, &pl, &pn) != TGL_OK);
                    {
                        uint8_t *big = calloc(1, w.len + 16);
                        memcpy(big, w.data, w.len);
                        CHECK(tgl_packet_open(&a, x, big, w.len + 16, &pl, &pn) == TGL_ERR_SECURITY);
                        free(big);
                    }
                }
                tgl_w_free(&w);
            }
            CHECK(maxpad > minpad);       /* the padding is not always the minimum */
            free(body);
        }
    }
    /* padding scorretto e campo lunghezza incoerente, costruiti a mano */
    {
        tgl_wbuf w;
        uint8_t *pl;
        size_t pn;
        static const size_t pads_ok[] = { 24, 1016 };
        static const size_t pads_bad[] = { 8, 1032 };
        for (i = 0; i < 2; i++) {
            tgl_w_init(&w);
            CHECK(craft(&a, 8, 8, pads_ok[i], 8, &w) == 0);
            CHECK(tgl_packet_open(&a, 8, w.data, w.len, &pl, &pn) == TGL_OK);
            free(pl);
            tgl_w_free(&w);
        }
        for (i = 0; i < 2; i++) {
            tgl_w_init(&w);
            CHECK(craft(&a, 8, 8, pads_bad[i], 8, &w) == 0);
            CHECK(tgl_packet_open(&a, 8, w.data, w.len, &pl, &pn) == TGL_ERR_SECURITY);
            tgl_w_free(&w);
        }
        tgl_w_init(&w);    /* len not a multiple of 4 */
        CHECK(craft(&a, 8, 8, 24, 6, &w) == 0);
        CHECK(tgl_packet_open(&a, 8, w.data, w.len, &pl, &pn) == TGL_ERR_SECURITY);
        tgl_w_free(&w);
        tgl_w_init(&w);    /* len beyond the plaintext */
        CHECK(craft(&a, 8, 8, 24, 4000, &w) == 0);
        CHECK(tgl_packet_open(&a, 8, w.data, w.len, &pl, &pn) == TGL_ERR_SECURITY);
        tgl_w_free(&w);
        tgl_w_init(&w);    /* len molto grande (wraparound) */
        CHECK(craft(&a, 8, 8, 24, 0xfffffff8u, &w) == 0);
        CHECK(tgl_packet_open(&a, 8, w.data, w.len, &pl, &pn) == TGL_ERR_SECURITY);
        tgl_w_free(&w);
    }
    puts("ok  packet seal/open");
}

/* ---------- test trasporto ---------- */
static void rd_exact(int fd, uint8_t *p, size_t n)
{
    size_t got = 0;
    while (got < n) {
        ssize_t r = read(fd, p + got, n - got);
        CHECK(r > 0);
        got += (size_t)r;
    }
}

static void test_transport(void)
{
    int sp[2], i;
    tgl_conn c;
    uint8_t buf[600], *p;
    size_t n;
    memset(&c, 0, sizeof c);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
    nonblock(sp[0]);
    c.fd = sp[0];
    for (i = 0; i < 600; i++) buf[i] = (uint8_t)i;
    CHECK(tgl_conn_send(&c, buf, 0, 100) == TGL_ERR_ARG);
    CHECK(tgl_conn_send(&c, buf, 6, 100) == TGL_ERR_ARG);
    CHECK(tgl_conn_send(&c, buf, 8, 1000) == TGL_OK);
    { uint8_t r[10]; rd_exact(sp[1], r, 10); CHECK(r[0] == 0xef && r[1] == 2 && memcmp(r + 2, buf, 8) == 0); }
    CHECK(tgl_conn_send(&c, buf, 504, 1000) == TGL_OK);   /* 126 words: still 1 byte */
    { uint8_t r[505]; rd_exact(sp[1], r, 505); CHECK(r[0] == 126 && memcmp(r + 1, buf, 504) == 0); }
    CHECK(tgl_conn_send(&c, buf, 508, 1000) == TGL_OK);   /* 127 words: 0x7f + 3 bytes */
    { uint8_t r[512]; rd_exact(sp[1], r, 512); CHECK(r[0] == 0x7f && r[1] == 127 && r[2] == 0 && r[3] == 0 && memcmp(r + 4, buf, 508) == 0); }

    /* ricezione */
    CHECK(tgl_conn_recv(&c, &p, &n, 50) == TGL_ERR_TIMEOUT);
    { uint8_t w[9] = { 2, 1, 2, 3, 4, 5, 6, 7, 8 }; CHECK(write(sp[1], w, 9) == 9); }
    CHECK(tgl_conn_recv(&c, &p, &n, 500) == TGL_OK && n == 8 && p[7] == 8); free(p);
    { uint8_t w[5] = { 1, 0x6c, 0xfe, 0xff, 0xff }; CHECK(write(sp[1], w, 5) == 5); }
    CHECK(tgl_conn_recv(&c, &p, &n, 500) == TGL_ERR_TRANSPORT && c.last_error == -404);
    { uint8_t w[5] = { 1, 0x95, 0xfe, 0xff, 0xff }; CHECK(write(sp[1], w, 5) == 5); }
    CHECK(tgl_conn_recv(&c, &p, &n, 500) == TGL_ERR_TRANSPORT && c.last_error == -363);
    { uint8_t w[4] = { 0x7f, 0, 0, 0 }; CHECK(write(sp[1], w, 4) == 4); }
    CHECK(tgl_conn_recv(&c, &p, &n, 500) == TGL_ERR_PROTO);   /* lunghezza 0 */
    { uint8_t w[4] = { 0x7f, 0xff, 0xff, 0xff }; CHECK(write(sp[1], w, 4) == 4); }
    CHECK(tgl_conn_recv(&c, &p, &n, 500) == TGL_ERR_PROTO);   /* beyond 16 MiB */
    /* timeout in the middle of a packet -> NET */
    { uint8_t w[3] = { 4, 1, 2 }; CHECK(write(sp[1], w, 3) == 3); }
    CHECK(tgl_conn_recv(&c, &p, &n, 100) == TGL_ERR_NET);
    /* with stall_ms a started packet outlives the caller's timeout while bytes keep coming; a stalled one still fails */
    c.stall_ms = 2000;
    {
        pid_t kid;
        uint8_t w[3] = { 2, 1, 2 }, rest[6] = { 3, 4, 5, 6, 7, 8 };
        CHECK(write(sp[1], w, 3) == 3);
        kid = fork();
        CHECK(kid >= 0);
        if (kid == 0) {
            usleep(300000);
            _exit(write(sp[1], rest, 6) == 6 ? 0 : 1);
        }
        CHECK(tgl_conn_recv(&c, &p, &n, 50) == TGL_OK && n == 8 && p[7] == 8); free(p);
        CHECK(waitpid(kid, NULL, 0) == kid);
        c.stall_ms = 100;
        CHECK(write(sp[1], w, 3) == 3);
        CHECK(tgl_conn_recv(&c, &p, &n, 50) == TGL_ERR_NET);
        c.stall_ms = 0;
    }
    close(sp[1]);
    CHECK(tgl_conn_recv(&c, &p, &n, 100) == TGL_ERR_NET);     /* EOF */
    close(sp[0]);
    puts("ok  transport framing");
}

/* large fragmented packet echoed through a child process */
static void test_transport_big(void)
{
    int sp[2];
    pid_t pid;
    tgl_conn c;
    size_t big = 300000, i;
    uint8_t *b = malloc(big), *p;
    size_t n;
    for (i = 0; i < big; i++) b[i] = (uint8_t)(i * 7);
    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, sp) == 0);
    pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        tgl_conn s;
        uint8_t *q; size_t qn; uint8_t ef;
        close(sp[0]);
        alarm(30);
        nonblock(sp[1]);
        memset(&s, 0, sizeof s);
        s.fd = sp[1]; s.sent_init = 1;
        {   /* initial byte 0xef */
            int t;
            ssize_t r = -1;
            for (t = 0; t < 500 && r != 1; t++) { r = read(sp[1], &ef, 1); if (r != 1) usleep(2000); }
            SCHECK(r == 1 && ef == 0xef);
        }
        SCHECK(tgl_conn_recv(&s, &q, &qn, 5000) == TGL_OK && qn == 300000);
        SCHECK(tgl_conn_send(&s, q, qn, 5000) == TGL_OK);
        free(q);
        SCHECK(tgl_conn_recv(&s, &q, &qn, 5000) == TGL_OK && qn == 12);
        free(q);
        {   /* fragmented answer: header byte by byte, then pieces of 199 */
            uint8_t pkt[4 + 600];
            size_t k = 0;
            pkt[0] = 0x7f; pkt[1] = 150; pkt[2] = 0; pkt[3] = 0;
            for (k = 0; k < 600; k++) pkt[4 + k] = (uint8_t)(k + 3);
            k = 0;
            while (k < 604) {
                size_t l = k < 6 ? 1 : (604 - k < 199 ? 604 - k : 199);
                SCHECK(write(sp[1], pkt + k, l) == (ssize_t)l);
                k += l;
                usleep(5000);
            }
        }
        _exit(0);
    }
    close(sp[1]);
    nonblock(sp[0]);
    memset(&c, 0, sizeof c);
    c.fd = sp[0];
    g_child = pid;
    CHECK(tgl_conn_send(&c, b, big, 5000) == TGL_OK);
    CHECK(tgl_conn_recv(&c, &p, &n, 5000) == TGL_OK && n == big && memcmp(p, b, big) == 0);
    free(p);
    CHECK(tgl_conn_send(&c, b, 12, 5000) == TGL_OK);
    CHECK(tgl_conn_recv(&c, &p, &n, 5000) == TGL_OK && n == 600);
    for (i = 0; i < 600; i++) CHECK(p[i] == (uint8_t)(i + 3));
    free(p);
    close(sp[0]);
    {
        int st;
        CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    g_child = 0;
    free(b);
    puts("ok  transport big/fragmented");
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    alarm(180);
    test_packet();
    test_transport();
    test_transport_big();
    run_case("invoke + ack + seq_no", sv_basic, cl_basic);
    run_case("rpc_error", sv_rpc_error, cl_rpc_error);
    run_case("gzip", sv_gzip, cl_gzip);
    run_case("container + ack", sv_container, cl_container);
    for (g_variant = 1; g_variant <= 5; g_variant++)
        run_case("container malformato", sv_bad_container, cl_bad_container);
    run_case("bad_server_salt + reinvio in container", sv_bad_salt, cl_bad_salt);
    run_case("wrong time corrected", sv_time, cl_time);
    run_case("wrong time ignored", sv_time_ignored, cl_time_ignored);
    run_case("ping/pong", sv_ping, cl_ping);
    for (g_variant = 1; g_variant <= 5; g_variant++)
        run_case("violazione (sid/id pari/manomesso/troncato/-404)", sv_violation, cl_violation);
    run_case("duplicati", sv_dup, cl_dup);
    run_case("new session 32/33", sv_newsession, cl_newsession);
    run_case("reinvii limitati", sv_resend_limit, cl_resend_limit);
    run_case("timeout", sv_silent, cl_timeout);
    run_case("new_session_created + reinvio", sv_new_session2, cl_newsession);
    run_case("msgs_state_req / detailed_info", sv_state, cl_state);
    puts("ALL OK");
    return 0;
}
