/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* High-level client: DC selection, persistent keys, schema-driven calls and the login state machine.
 * Blocking, one client thread; only tgl_client_interrupt() may be called from another thread. */
#include "tgl_client.h"
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/types.h>
#ifdef __APPLE__
#include <mach/mach_time.h>
#endif

#define MAX_DC              15
#define CALL_TIMEOUT_MS     30000
#define CONNECT_TIMEOUT_MS  10000
#define HANDSHAKE_TIMEOUT_MS 30000
#define PING_INTERVAL_MS    60000
#define PACKET_STALL_MS     15000
#define SETTLE_MS           50           /* after the first message, a moment for the rest of a burst */
#define BG_PING_INTERVAL_MS 600000       /* background: iOS wakes us no more often than every 10 minutes */
#define BG_DISCONNECT_DELAY 900          /* seconds: longer than the background ping interval plus a late wake-up */
#define FG_DISCONNECT_DELAY 75
#define AUTH_BLOB_LEN       288
#define STATE_BLOB_LEN      24
#define BLOB_CAP            512
#define MAX_PASSWORD        4096
#define ALGO_SRP "passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow"
#define END ((const char *)NULL)

static const char *const PROD_IP[6] = { NULL, "149.154.175.53", "149.154.167.51", "149.154.175.100",
                                        "149.154.167.91", "91.108.56.130" };
static const char *const TEST_IP[4] = { NULL, "149.154.175.10", "149.154.167.40", "149.154.175.117" };

struct tgl_client {
    tgl_client_config cfg;               /* string members point to the owned copies below */
    char *s_api_hash, *s_model, *s_sysver, *s_appver, *s_lang, *s_host;
    tgl_schema *schema;
    int layer;

    pthread_mutex_t mu;                  /* protects interrupted and conn.fd (writes) */
    int interrupted;

    tgl_conn conn;
    tgl_session *sess;
    int connected, conn_dc;
    uint64_t key_id;
    int64_t ping_due;
    int background;                      /* see tgl_client_set_background */
    int hook_fd, hook_on;                /* the fd announced with on_socket(up = 1), while hook_on */

    int state_loaded, home_dc, logged_in, state_dirty;
    int64_t state_uid;

    tgl_client_limits limits;            /* from help.getConfig; defaults until the first answer */
    char dc_host[MAX_DC + 1][48];        /* learned from help.getConfig, IPv4 only */
    int dc_port[MAX_DC + 1];

    tgl_login_info info;
    char code_hash[160];
    tgl_rpc_error last_rpc;
    int decode_failed;                   /* last call_raw failed while decoding: the session is still fine */

    int strikes;                         /* -404 in a row while logged in, see reject_strikes */
    int64_t first_strike_ms;
    int wake_fd;                         /* see tgl_client_set_wake_fd */
    int connecting;                      /* inside the first request of a new connection */
    unsigned rejects[TGL_REJECT_COUNT];

    /* media connections (tgl_client_new_media): a media client shares the home schema, has no login state of its own and
     * keeps its keys under "media.dc<N>"; the home client knows at most one child to interrupt it. */
    int is_media;
    tgl_client *home;                    /* media client: its home client (NULL once the home was freed) */
    tgl_client *child;                   /* home client: the live media client, protected by mu */
    unsigned epoch;                      /* home client: bumped by every logout / reset */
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

static char *dupstr(const char *s)
{
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1);
    if (p)
        memcpy(p, s, n + 1);
    return p;
}

static void put_err(char *err, size_t errn, const char *msg)
{
    if (err && errn) {
        size_t n = strlen(msg);
        if (n >= errn)
            n = errn - 1;
        memcpy(err, msg, n);
        err[n] = 0;
    }
}

static void le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void le64(uint8_t *p, uint64_t v) { le32(p, (uint32_t)v); le32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

/* Copies UTF-8 into dst (capacity cap incl. NUL), cutting only on a character boundary.
 * Invalid sequences, overlong forms, surrogates and NUL bytes become '?'. Returns the length written.
 * Not static: used by tests/test_client.c. */
size_t tgl_client_copy_utf8(char *dst, size_t cap, const uint8_t *src, size_t n)
{
    size_t i = 0, o = 0;
    if (!dst || cap == 0)
        return 0;
    while (src && i < n) {
        uint8_t b = src[i];
        size_t len = 0, k;
        int ok;
        if (b < 0x80) len = b ? 1 : 0;
        else if (b >= 0xc2 && b <= 0xdf) len = 2;
        else if (b >= 0xe0 && b <= 0xef) len = 3;
        else if (b >= 0xf0 && b <= 0xf4) len = 4;
        ok = len > 0 && i + len <= n;
        for (k = 1; ok && k < len; k++)
            if ((src[i + k] & 0xc0) != 0x80)
                ok = 0;
        if (ok && len == 3 && ((b == 0xe0 && src[i + 1] < 0xa0) || (b == 0xed && src[i + 1] > 0x9f)))
            ok = 0;
        if (ok && len == 4 && ((b == 0xf0 && src[i + 1] < 0x90) || (b == 0xf4 && src[i + 1] > 0x8f)))
            ok = 0;
        if (!ok) {
            if (o + 1 > cap - 1)
                break;
            dst[o++] = '?';
            i++;
            continue;
        }
        if (o + len > cap - 1)
            break;
        memcpy(dst + o, src + i, len);
        o += len;
        i += len;
    }
    dst[o] = 0;
    return o;
}

static void copy_val(char *dst, size_t cap, const tgl_value *v)
{
    if (v && v->kind == TGL_V_BYTES)
        tgl_client_copy_utf8(dst, cap, v->bytes, v->nbytes);
    else if (cap)
        dst[0] = 0;
}

/* ---------- blobs (fixed little-endian layouts) ---------- */

/* auth.dc<N>: "TGLA" | u32 version=1 | u32 dc | key[256] | u64 key_id | u64 salt | i32 time_offset = 288 bytes */
int tgl_client_blob_pack_auth(int dc, const tgl_auth_key *a, uint8_t out[AUTH_BLOB_LEN])
{
    if (!a || !out || dc < 1 || dc > MAX_DC)
        return TGL_ERR_ARG;
    memcpy(out, "TGLA", 4);
    le32(out + 4, 1);
    le32(out + 8, (uint32_t)dc);
    memcpy(out + 12, a->key, 256);
    le64(out + 268, a->key_id);
    le64(out + 276, a->server_salt);
    le32(out + 284, (uint32_t)a->time_offset);
    return TGL_OK;
}

/* Verifies size, magic, version, dc and key_id == last 8 bytes of SHA1(key), little-endian. */
int tgl_client_blob_unpack_auth(const uint8_t *b, size_t n, int dc, tgl_auth_key *a)
{
    uint8_t h[20];
    tgl_slice sl;
    static const uint8_t zero[256];
    if (!b || !a)
        return TGL_ERR_ARG;
    if (n != AUTH_BLOB_LEN || memcmp(b, "TGLA", 4) != 0 || rd32(b + 4) != 1 || rd32(b + 8) != (uint32_t)dc)
        return TGL_ERR_PROTO;
    if (tgl_ct_equal(b + 12, zero, 256))
        return TGL_ERR_PROTO;
    sl.p = b + 12; sl.n = 256;
    if (tgl_sha1(&sl, 1, h) != TGL_OK)
        return TGL_ERR_CRYPTO;
    if (rd64(h + 12) != rd64(b + 268))
        return TGL_ERR_SECURITY;
    memcpy(a->key, b + 12, 256);
    a->key_id = rd64(b + 268);
    a->server_salt = rd64(b + 276);
    a->time_offset = (int32_t)rd32(b + 284);
    return TGL_OK;
}

/* state: "TGLS" | u32 version=1 | u32 home_dc | u32 logged_in | i64 user_id = 24 bytes */
int tgl_client_blob_pack_state(int dc, int logged_in, int64_t uid, uint8_t out[STATE_BLOB_LEN])
{
    if (!out || dc < 1 || dc > MAX_DC)
        return TGL_ERR_ARG;
    memcpy(out, "TGLS", 4);
    le32(out + 4, 1);
    le32(out + 8, (uint32_t)dc);
    le32(out + 12, logged_in ? 1u : 0u);
    le64(out + 16, (uint64_t)uid);
    return TGL_OK;
}

int tgl_client_blob_unpack_state(const uint8_t *b, size_t n, int *dc, int *logged_in, int64_t *uid)
{
    uint32_t d, l;
    if (!b || !dc || !logged_in || !uid)
        return TGL_ERR_ARG;
    if (n != STATE_BLOB_LEN || memcmp(b, "TGLS", 4) != 0 || rd32(b + 4) != 1)
        return TGL_ERR_PROTO;
    d = rd32(b + 8);
    l = rd32(b + 12);
    if (d < 1 || d > MAX_DC || l > 1)
        return TGL_ERR_PROTO;
    *dc = (int)d;
    *logged_in = (int)l;
    *uid = (int64_t)rd64(b + 16);
    return TGL_OK;
}

/* ---------- storage ---------- */

static void blob_name(const tgl_client *c, char *out, size_t n, const char *base)
{
    snprintf(out, n, "%s%s", c->cfg.test_env ? "test." : "", base);
}

/* 1 found, 0 absent, <0 failure. */
static int st_load(const tgl_client *c, const char *base, uint8_t *buf, size_t cap, size_t *n)
{
    char nm[48];
    int r;
    *n = 0;
    if (!c->cfg.storage.load)
        return 0;
    blob_name(c, nm, sizeof nm, base);
    r = c->cfg.storage.load(c->cfg.storage.ctx, nm, buf, cap, n);
    if (r == 1 && *n > cap)
        return -1;
    return r > 1 ? 1 : r;
}

static int st_save(const tgl_client *c, const char *base, const uint8_t *buf, size_t n)
{
    char nm[48];
    if (!c->cfg.storage.save)
        return 1;
    blob_name(c, nm, sizeof nm, base);
    return c->cfg.storage.save(c->cfg.storage.ctx, nm, buf, n) == 1;
}

/* 1 on success. A false return from remove is accepted when the blob is in fact absent. */
static int st_remove(const tgl_client *c, const char *base)
{
    char nm[48];
    uint8_t tmp[BLOB_CAP];
    size_t n;
    int r;
    if (!c->cfg.storage.remove)
        return 1;
    blob_name(c, nm, sizeof nm, base);
    if (c->cfg.storage.remove(c->cfg.storage.ctx, nm) == 1)
        return 1;
    r = c->cfg.storage.load ? c->cfg.storage.load(c->cfg.storage.ctx, nm, tmp, sizeof tmp, &n) : 0;
    tgl_wipe(tmp, sizeof tmp);
    return r == 0;
}

int tgl_client_blob_load(const tgl_client *c, const char *name, uint8_t *buf, size_t cap, size_t *n) { return st_load(c, name, buf, cap, n); }
int tgl_client_blob_save(const tgl_client *c, const char *name, const uint8_t *buf, size_t n) { return st_save(c, name, buf, n); }
void tgl_client_blob_remove(const tgl_client *c, const char *name) { (void)st_remove(c, name); }

static void auth_base(const tgl_client *c, int dc, char *out, size_t n)
{
    snprintf(out, n, "%s.dc%d", c->is_media ? "media" : "auth", dc);
}

static int save_auth(const tgl_client *c, int dc, const tgl_auth_key *a)
{
    uint8_t b[AUTH_BLOB_LEN];
    char base[24];
    int ok;
    if (tgl_client_blob_pack_auth(dc, a, b) != TGL_OK)
        return 0;
    auth_base(c, dc, base, sizeof base);
    ok = st_save(c, base, b, sizeof b);
    tgl_wipe(b, sizeof b);
    return ok;
}

static int remove_auth(const tgl_client *c, int dc)
{
    char base[24];
    auth_base(c, dc, base, sizeof base);
    return st_remove(c, base);
}

static void save_state(tgl_client *c)
{
    uint8_t b[STATE_BLOB_LEN];
    if (c->is_media)
        return;                          /* a media client never touches the login state */
    if (tgl_client_blob_pack_state(c->home_dc, c->logged_in, c->state_uid, b) != TGL_OK ||
        !st_save(c, "state", b, sizeof b))
        c->state_dirty = 1;
    else
        c->state_dirty = 0;
}

static void set_msg(tgl_client *c, const char *msg)
{
    memset(&c->last_rpc, 0, sizeof c->last_rpc);
    snprintf(c->last_rpc.message, sizeof c->last_rpc.message, "%s", msg);
}

/* ---------- interrupt ---------- */

static int is_intr(tgl_client *c)
{
    int v;
    pthread_mutex_lock(&c->mu);
    v = c->interrupted;
    pthread_mutex_unlock(&c->mu);
    return v;
}

void tgl_client_interrupt(tgl_client *c)
{
    if (!c)
        return;
    pthread_mutex_lock(&c->mu);
    c->interrupted = 1;
    if (c->conn.fd >= 0)
        shutdown(c->conn.fd, SHUT_RDWR);       /* wakes any poll/recv/send of the client thread */
    if (c->child)
        tgl_client_interrupt(c->child);        /* lock order: home, then child; the child unlinks itself under c->mu */
    pthread_mutex_unlock(&c->mu);
}

void tgl_client_clear_interrupt(tgl_client *c)
{
    if (!c)
        return;
    pthread_mutex_lock(&c->mu);
    c->interrupted = 0;
    if (c->child)
        tgl_client_clear_interrupt(c->child);
    pthread_mutex_unlock(&c->mu);
}

/* ---------- connect job: tgl_conn_open runs in a helper thread so that it can be abandoned within ~10 ms ---------- */

typedef struct {
    pthread_mutex_t m;
    int done, abandoned, rc;
    tgl_conn conn;
    char host[64];
    int port, timeout_ms;
} cjob;

static void *cjob_main(void *arg)
{
    cjob *j = (cjob *)arg;
    tgl_conn cn;
    int rc, ab;
    memset(&cn, 0, sizeof cn);
    cn.fd = -1;
    rc = tgl_conn_open(&cn, j->host, j->port, j->timeout_ms);
    pthread_mutex_lock(&j->m);
    j->rc = rc;
    if (rc == TGL_OK)
        j->conn = cn;
    j->done = 1;
    ab = j->abandoned;
    pthread_mutex_unlock(&j->m);
    if (ab) {                                   /* nobody waits for us any more: clean up */
        if (rc == TGL_OK)
            tgl_conn_close(&cn);
        pthread_mutex_destroy(&j->m);
        free(j);
    }
    return NULL;
}

static int open_conn(tgl_client *c, const char *host, int port, tgl_conn *out)
{
    cjob *j;
    pthread_t th;
    pthread_attr_t at;
    int rc;
    j = (cjob *)calloc(1, sizeof *j);
    if (!j)
        return TGL_ERR_MEM;
    if (strlen(host) >= sizeof j->host) {
        free(j);
        return TGL_ERR_ARG;
    }
    pthread_mutex_init(&j->m, NULL);
    memcpy(j->host, host, strlen(host) + 1);
    j->port = port;
    j->timeout_ms = CONNECT_TIMEOUT_MS;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &at, cjob_main, j) != 0) {
        pthread_attr_destroy(&at);
        pthread_mutex_destroy(&j->m);
        free(j);
        return tgl_conn_open(out, host, port, CONNECT_TIMEOUT_MS);   /* no thread: not interruptible */
    }
    pthread_attr_destroy(&at);
    for (;;) {
        int done;
        pthread_mutex_lock(&j->m);
        done = j->done;
        pthread_mutex_unlock(&j->m);
        if (done)
            break;
        if (is_intr(c)) {
            pthread_mutex_lock(&j->m);
            done = j->done;
            if (!done)
                j->abandoned = 1;
            pthread_mutex_unlock(&j->m);
            if (!done)
                return TGL_ERR_INTERRUPTED;
            break;
        }
        poll(NULL, 0, 10);
    }
    rc = j->rc;
    if (rc == TGL_OK)
        *out = j->conn;
    pthread_mutex_destroy(&j->m);
    free(j);
    if (rc == TGL_OK && is_intr(c)) {
        tgl_conn_close(out);
        return TGL_ERR_INTERRUPTED;
    }
    return rc;
}

static void publish_conn(tgl_client *c, const tgl_conn *cn)
{
    pthread_mutex_lock(&c->mu);
    c->conn = *cn;
    c->conn.stall_ms = PACKET_STALL_MS;
    if (c->interrupted && c->conn.fd >= 0)
        shutdown(c->conn.fd, SHUT_RDWR);
    pthread_mutex_unlock(&c->mu);
}

static int64_t ping_every(const tgl_client *c) { return c->background ? BG_PING_INTERVAL_MS : PING_INTERVAL_MS; }

/* on_socket bookkeeping: one up = 0 for every up = 1, with the same fd, before that fd is closed (see tgl_client.h). */
static void sock_hook(tgl_client *c, int up)
{
    if (c->is_media || !c->cfg.on_socket)
        return;
    if (up) {
        sock_hook(c, 0);                        /* never two live announcements */
        if (c->conn.fd < 0)
            return;
        c->hook_fd = c->conn.fd; c->hook_on = 1;
        c->cfg.on_socket(c->cfg.cb_ctx, c->hook_fd, 1);
    } else if (c->hook_on) {
        c->hook_on = 0;
        c->cfg.on_socket(c->cfg.cb_ctx, c->hook_fd, 0);
    }
}

static void close_conn(tgl_client *c)
{
    sock_hook(c, 0);                            /* the fd is still open here */
    pthread_mutex_lock(&c->mu);
    tgl_conn_close(&c->conn);
    pthread_mutex_unlock(&c->mu);
}

/* Drops the connection. save: write salt/time_offset back (clean disconnect only). */
static void drop_connection(tgl_client *c, int save)
{
    if (c->sess) {
        if (save && c->connected)
            save_auth(c, c->conn_dc, tgl_session_auth(c->sess));
        tgl_session_free(c->sess);
        c->sess = NULL;
    }
    close_conn(c);
    c->connected = 0;
}

/* 0 when the peer has closed or reset the connection. */
static int conn_alive(tgl_client *c)
{
    struct pollfd p;
    int r;
    if (c->conn.fd < 0)
        return 0;
    p.fd = c->conn.fd; p.events = POLLIN; p.revents = 0;
    r = poll(&p, 1, 0);
    if (r < 0)
        return errno == EINTR;
    if (r == 0)
        return 1;
    if (p.revents & (POLLERR | POLLHUP | POLLNVAL))
        return 0;
    {
        uint8_t b;
        ssize_t k = recv(c->conn.fd, &b, 1, MSG_PEEK | MSG_DONTWAIT);
        if (k == 0)
            return 0;
        if (k < 0)
            return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    }
    return 1;
}

/* ---------- DC addresses ---------- */

/* idx 0: preferred address, idx 1: bootstrap fallback. Returns 1 if the endpoint exists. */
static int dc_endpoint(const tgl_client *c, int dc, int idx, char *host, size_t n, int *port)
{
    const char *boot = NULL;
    if (dc < 1 || dc > MAX_DC)
        return 0;
    if (c->cfg.override_host) {
        if (idx != 0 || strlen(c->cfg.override_host) >= n)
            return 0;
        memcpy(host, c->cfg.override_host, strlen(c->cfg.override_host) + 1);
        *port = c->cfg.override_port + dc;
        return 1;
    }
    if (c->cfg.test_env) {
        if (dc <= 3) boot = TEST_IP[dc];
    } else if (dc <= 5) {
        boot = PROD_IP[dc];
    }
    if (c->dc_host[dc][0]) {
        if (idx == 0) {
            snprintf(host, n, "%s", c->dc_host[dc]);
            *port = c->dc_port[dc];
            return 1;
        }
        if (boot && strcmp(boot, c->dc_host[dc]) != 0) {
            snprintf(host, n, "%s", boot);
            *port = 443;
            return 1;
        }
        return 0;
    }
    if (idx != 0 || !boot)
        return 0;
    snprintf(host, n, "%s", boot);
    *port = 443;
    return 1;
}

static int valid_dc(const tgl_client *c, int dc)
{
    char h[48];
    int p;
    return dc_endpoint(c, dc, 0, h, sizeof h, &p);
}

static int flag_set(const tgl_value *o, const char *k)
{
    const tgl_value *v = tgl_get(o, k);
    return v && v->i != 0;
}

/* Filter for one help.getConfig DcOption: IPv4, not media_only/cdn/tcpo_only, no secret, sane id and port.
 * Returns 1 and fills id/host/port when usable. Not static: used by tests/test_client.c. */
int tgl_client_dcoption_ok(const tgl_value *o, int *id, char *host, size_t hcap, int *port)
{
    const tgl_value *vid, *ip, *vp;
    struct in_addr a;
    if (!o || o->kind != TGL_V_OBJECT)
        return 0;
    if (flag_set(o, "ipv6") || flag_set(o, "media_only") || flag_set(o, "cdn") || flag_set(o, "tcpo_only") ||
        tgl_get(o, "secret"))
        return 0;
    vid = tgl_get(o, "id"); ip = tgl_get(o, "ip_address"); vp = tgl_get(o, "port");
    if (!vid || !ip || !vp || ip->kind != TGL_V_BYTES || ip->nbytes == 0 || ip->nbytes >= hcap)
        return 0;
    if (vid->i < 1 || vid->i > MAX_DC || vp->i < 1 || vp->i > 65535)
        return 0;
    memcpy(host, ip->bytes, ip->nbytes);
    host[ip->nbytes] = 0;
    if (strlen(host) != ip->nbytes || inet_pton(AF_INET, host, &a) != 1)
        return 0;
    *id = (int)vid->i;
    *port = (int)vp->i;
    return 1;
}

/* Prefers help.getConfig dc_options; the bootstrap address stays as fallback. */
static void learn_dcs(tgl_client *c, const tgl_value *cfg)
{
    const tgl_value *opts = tgl_get(cfg, "dc_options");
    size_t i;
    if (c->cfg.override_host || !opts || opts->kind != TGL_V_VECTOR)
        return;
    memset(c->dc_host, 0, sizeof c->dc_host);
    memset(c->dc_port, 0, sizeof c->dc_port);
    for (i = 0; i < opts->count; i++) {
        char host[48];
        int id, port;
        if (!tgl_client_dcoption_ok(opts->items[i], &id, host, sizeof host, &port) || c->dc_host[id][0])
            continue;
        memcpy(c->dc_host[id], host, strlen(host) + 1);
        c->dc_port[id] = port;
    }
}

/* Message limits of help.getConfig. Values outside a sane range are ignored (hostile or broken answers keep the defaults). */
static void limits_default(tgl_client_limits *l)
{
    l->edit_time = 172800; l->revoke_time = INT_MAX; l->revoke_pm_time = INT_MAX; l->revoke_pm_inbox = 1;
    l->forwarded_max = 100; l->from_server = 0;
    memset(l->gif_bot, 0, sizeof l->gif_bot);
}

static int limit_val(const tgl_value *cfg, const char *name, int *out, int lo)
{
    const tgl_value *v = tgl_get(cfg, name);
    if (!v || v->kind != TGL_V_INT || v->i < lo || v->i > INT_MAX)
        return 0;
    *out = (int)v->i;
    return 1;
}

static void learn_limits(tgl_client *c, const tgl_value *cfg)
{
    tgl_client_limits l;
    const tgl_value *inbox = tgl_get(cfg, "revoke_pm_inbox");
    limits_default(&l);
    {
        const tgl_value *bot = tgl_get(cfg, "gif_search_username");       /* a public name: checked again before use */
        if (bot && bot->kind == TGL_V_BYTES && bot->nbytes < sizeof l.gif_bot)
            memcpy(l.gif_bot, bot->bytes, bot->nbytes);
    }
    limit_val(cfg, "edit_time_limit", &l.edit_time, 0);
    limit_val(cfg, "revoke_time_limit", &l.revoke_time, 0);
    limit_val(cfg, "revoke_pm_time_limit", &l.revoke_pm_time, 0);
    limit_val(cfg, "forwarded_count_max", &l.forwarded_max, 1);
    if (l.forwarded_max > 100)
        l.forwarded_max = 100;
    if (inbox && (inbox->kind == TGL_V_BOOL || inbox->kind == TGL_V_INT))
        l.revoke_pm_inbox = inbox->i != 0;
    else
        l.revoke_pm_inbox = 0;                 /* a Config without the flag means false */
    l.from_server = 1;
    c->limits = l;
}

void tgl_client_get_limits(const tgl_client *c, tgl_client_limits *out)
{
    if (!out)
        return;
    if (c)
        *out = c->limits;
    else
        limits_default(out);
}

/* ---------- value builders ---------- */

/* Object from (key, value) pairs, END-terminated. Takes ownership of every value; NULL on any failure. */
static tgl_value *vobj(const tgl_client *c, const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(c->schema, name);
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

/* invokeWithLayer(initConnection(inner)). Takes ownership of inner. */
static tgl_value *build_init(const tgl_client *c, tgl_value *inner)
{
    return vobj(c, "invokeWithLayer",
                "layer", tgl_v_int(c->layer),
                "query", vobj(c, "initConnection",
                              "api_id", tgl_v_int(c->cfg.api_id),
                              "device_model", tgl_v_str(c->cfg.device_model),
                              "system_version", tgl_v_str(c->cfg.system_version),
                              "app_version", tgl_v_str(c->cfg.app_version),
                              "system_lang_code", tgl_v_str(c->cfg.lang_code),
                              "lang_pack", tgl_v_str(""),
                              "lang_code", tgl_v_str(c->cfg.lang_code),
                              "query", inner, END),
                END);
}

/* Result type of the innermost method of a (possibly wrapped) query. */
static const char *result_type_for(const tgl_client *c, const tgl_value *q)
{
    const tgl_value *m = q;
    int depth;
    for (depth = 0; depth < 8; depth++) {
        const char *rt;
        if (!m || m->kind != TGL_V_OBJECT || !m->name)
            return NULL;
        rt = tgl_schema_result_type(c->schema, m->name);
        if (!rt)
            return NULL;
        if (strcmp(rt, "X") != 0)
            return rt;
        m = tgl_get(m, "query");
    }
    return NULL;
}

/* ---------- raw call on the current session ---------- */

/* Encodes q, invokes it, decodes the result. TGL_ERR_RPC fills c->last_rpc. No connection management. */
static int call_raw(tgl_client *c, const tgl_value *q, int timeout_ms, tgl_value **out)
{
    const char *rt = result_type_for(c, q);
    tgl_wbuf w;
    uint8_t *res = NULL;
    size_t rn = 0;
    tgl_rpc_error err;
    tgl_rbuf r;
    int rc;
    *out = NULL;
    c->decode_failed = 0;
    if (!rt)
        return TGL_ERR_ARG;
    tgl_w_init(&w);
    rc = tgl_schema_encode(c->schema, q, &w);
    if (rc != TGL_OK) {
        tgl_w_free(&w);
        return rc == TGL_ERR_MEM ? rc : TGL_ERR_ARG;
    }
    memset(&err, 0, sizeof err);
    rc = tgl_session_invoke(c->sess, w.data, w.len, timeout_ms, &res, &rn, &err);
    tgl_w_free(&w);                                    /* wipes the serialized query */
    if (rc == TGL_ERR_RPC) {
        c->last_rpc = err;
        return rc;
    }
    if (rc != TGL_OK)
        return rc;
    tgl_r_init(&r, res, rn);
    rc = tgl_schema_decode(c->schema, &r, rt, out);
    if (rc == TGL_OK && (r.err || tgl_r_left(&r) != 0)) {
        tgl_value_free(*out);
        *out = NULL;
        rc = TGL_ERR_PROTO;
    }
    if (rc != TGL_OK) {
        c->decode_failed = 1;
        if (rc != TGL_ERR_MEM)
            rc = TGL_ERR_PROTO;
    }
    tgl_wipe(res, rn);
    free(res);
    return rc;
}

static void status(const tgl_client *c, const char *s)
{
    if (c->cfg.on_status)
        c->cfg.on_status(c->cfg.cb_ctx, s);
}

static void session_cb(void *ctx, const uint8_t *p, size_t n)
{
    tgl_client *c = (tgl_client *)ctx;
    tgl_rbuf r;
    tgl_value *v = NULL;
    if (!c->cfg.on_update)
        return;
    tgl_r_init(&r, p, n);
    if (tgl_schema_decode(c->schema, &r, "Updates", &v) == TGL_OK && !r.err && tgl_r_left(&r) == 0)
        c->cfg.on_update(c->cfg.cb_ctx, v);
    tgl_value_free(v);
}

/* Errors that, inside the encrypted session, mean the server really dropped this authorization:
 * a few 401s plus 406 AUTH_KEY_DUPLICATED (key used from two places: the server has invalidated it). */
static int is_session_dead(const tgl_rpc_error *e)
{
    const char *m = e->message;
    static const char *const set[] = { "AUTH_KEY_UNREGISTERED", "AUTH_KEY_INVALID", "USER_DEACTIVATED",
                                       "USER_DEACTIVATED_BAN", "SESSION_REVOKED", "SESSION_EXPIRED" };
    size_t i;
    if (e->code == 406)
        return strcmp(m, "AUTH_KEY_DUPLICATED") == 0;
    if (e->code != 401)
        return 0;
    for (i = 0; i < sizeof set / sizeof set[0]; i++)
        if (strcmp(m, set[i]) == 0)
            return 1;
    return 0;
}

static void clear_user(tgl_client *c)
{
    c->info.user_id = 0;
    c->info.first_name[0] = c->info.last_name[0] = c->info.username[0] = c->info.user_phone[0] = 0;
}

static void clear_code(tgl_client *c)
{
    c->info.code_type = TGL_CODE_APP;
    c->info.code_length = 0;
    c->info.code_hint[0] = 0;
    c->info.next_type_available = c->info.resend_timeout = 0;
    c->info.password_hint[0] = 0;
    tgl_wipe(c->code_hash, sizeof c->code_hash);
}

/* Removes the keys of the media DC connections of a home client and tells the media loader (epoch). */
static int forget_media_keys(tgl_client *c)
{
    int dc, rc = TGL_OK;
    char base[24];
    c->epoch++;
    for (dc = 1; dc <= MAX_DC; dc++) {
        snprintf(base, sizeof base, "media.dc%d", dc);
        if (!st_remove(c, base))
            rc = TGL_ERR_NET;
    }
    return rc;
}

/* Authenticated logout (401) or explicit logout: clears the login state and every local key. */
static int local_logout(tgl_client *c)
{
    int dc, rc = TGL_OK;
    drop_connection(c, 0);
    c->logged_in = 0;
    c->state_uid = 0;
    save_state(c);
    for (dc = 1; dc <= MAX_DC; dc++)
        if (!remove_auth(c, dc))
            rc = TGL_ERR_NET;
    if (forget_media_keys(c) != TGL_OK)
        rc = TGL_ERR_NET;
    c->key_id = 0;
    c->strikes = 0;
    c->info.state = TGL_LOGIN_PHONE;
    clear_user(c);
    clear_code(c);
    return rc;
}

static void count_reject(tgl_client *c)
{
    if (c->is_media) {
        if (c->home)
            c->home->rejects[TGL_REJECT_MEDIA]++;
    } else {
        c->rejects[c->connecting ? TGL_REJECT_CONNECT : TGL_REJECT_SESSION]++;
    }
}

/* -404 on the key of a logged-in account: pass it off as a network fault until it has lasted (see reject_strikes). */
static int strike(tgl_client *c)
{
    int64_t now = mono_ms();
    if (c->strikes == 0)
        c->first_strike_ms = now;
    c->strikes++;
    if (c->strikes < c->cfg.reject_strikes || (c->cfg.reject_strikes > 1 && now - c->first_strike_ms < c->cfg.reject_window_ms))
        return TGL_ERR_TRANSPORT;
    c->strikes = 0;
    c->rejects[TGL_REJECT_SHOWN]++;
    return TGL_ERR_KEY_REJECTED;
}

void tgl_client_reject_stats_take(tgl_client *c, unsigned out[TGL_REJECT_COUNT])
{
    if (!c || !out)
        return;
    memcpy(out, c->rejects, sizeof c->rejects);
    memset(c->rejects, 0, sizeof c->rejects);
}

/* The transport said -404. Not authenticated: with a login on record the key is kept. */
static int key_rejected(tgl_client *c)
{
    int dc = c->conn_dc;
    drop_connection(c, 0);
    count_reject(c);
    if (c->logged_in)
        return strike(c);
    remove_auth(c, dc);                 /* no account on this key: nothing to lose */
    c->key_id = 0;
    clear_code(c);
    c->info.state = TGL_LOGIN_PHONE;
    return TGL_ERR_TRANSPORT;
}

/* Maps an I/O failure of the session and drops the connection when it cannot be reused. */
static int io_fail(tgl_client *c, int rc)
{
    if (is_intr(c)) {
        drop_connection(c, 0);
        return TGL_ERR_INTERRUPTED;
    }
    if (rc == TGL_ERR_TIMEOUT || rc == TGL_ERR_ARG)
        return rc;
    if (rc == TGL_ERR_TRANSPORT && c->conn.last_error == -404)
        return key_rejected(c);
    drop_connection(c, 0);
    return rc;
}

/* ---------- connection ---------- */

static int ensure_state(tgl_client *c)
{
    uint8_t b[BLOB_CAP];
    size_t n;
    int r, dc, li;
    int64_t uid;
    if (c->state_loaded || c->is_media)
        return TGL_OK;
    r = st_load(c, "state", b, sizeof b, &n);
    if (r < 0) {
        set_msg(c, "secure storage unavailable (state)");
        return TGL_ERR_NET;
    }
    if (r == 1) {
        if (tgl_client_blob_unpack_state(b, n, &dc, &li, &uid) != TGL_OK) {
            tgl_wipe(b, sizeof b);
            set_msg(c, "stored login state is invalid; reset required");
            return TGL_ERR_PROTO;
        }
        c->home_dc = dc;
        c->logged_in = li;
        c->state_uid = uid;
        if (li) {
            c->info.state = TGL_LOGIN_READY;
            c->info.user_id = uid;
        }
    }
    tgl_wipe(b, sizeof b);
    c->state_loaded = 1;
    return TGL_OK;
}

int tgl_client_is_test(const tgl_client *c)         /* internal (tgl_chats.c), not in the header */
{
    return c && c->cfg.test_env ? 1 : 0;
}

int tgl_client_stored_login(const tgl_storage *st, int test_env)
{
    uint8_t b[BLOB_CAP];
    size_t n = 0;
    int r, dc = 0, li = 0;
    int64_t uid = 0;
    if (!st || !st->load)
        return 0;
    r = st->load(st->ctx, test_env ? "test.state" : "state", b, sizeof b, &n);
    if (r < 0)
        return -1;
    if (r == 0 || n > sizeof b) {
        tgl_wipe(b, sizeof b);
        return 0;
    }
    r = tgl_client_blob_unpack_state(b, n, &dc, &li, &uid);
    tgl_wipe(b, sizeof b);
    return r == TGL_OK && li ? 1 : 0;
}

int tgl_client_restore(tgl_client *c)
{
    return c ? ensure_state(c) : TGL_ERR_ARG;
}

/* *have: 1 key loaded. Returns TGL_OK or an error; never removes or replaces a key because of a load failure. */
static int load_auth(tgl_client *c, int dc, tgl_auth_key *a, int *have)
{
    uint8_t b[BLOB_CAP];
    size_t n;
    char base[24];
    int r, rc;
    *have = 0;
    auth_base(c, dc, base, sizeof base);
    r = st_load(c, base, b, sizeof b, &n);
    if (r < 0) {
        tgl_wipe(b, sizeof b);
        set_msg(c, "secure storage unavailable (auth key)");
        return TGL_ERR_NET;
    }
    if (r == 0) {
        if (c->logged_in && dc == c->home_dc) {      /* login without key: it is already lost */
            c->logged_in = 0;
            c->state_uid = 0;
            c->info.state = TGL_LOGIN_PHONE;
            clear_user(c);
            save_state(c);
        }
        return TGL_OK;
    }
    rc = tgl_client_blob_unpack_auth(b, n, dc, a);
    tgl_wipe(b, sizeof b);
    if (rc == TGL_OK) {
        *have = 1;
        return TGL_OK;
    }
    if (c->logged_in) {
        set_msg(c, "stored auth key is corrupt; reset required");
        return TGL_ERR_PROTO;
    }
    remove_auth(c, dc);                 /* unusable and without a login: start over */
    return TGL_OK;
}

static int open_dc(tgl_client *c, int dc)
{
    int idx, rc = TGL_ERR_NET;
    for (idx = 0; idx < 2; idx++) {
        char host[48];
        int port;
        tgl_conn cn;
        if (!dc_endpoint(c, dc, idx, host, sizeof host, &port))
            continue;
        memset(&cn, 0, sizeof cn);
        cn.fd = -1;
        rc = open_conn(c, host, port, &cn);
        if (rc == TGL_OK) {
            publish_conn(c, &cn);
            return TGL_OK;
        }
        if (rc == TGL_ERR_INTERRUPTED)
            return rc;
    }
    return rc;
}

/* help.getConfig wrapped in invokeWithLayer(initConnection(...)): first call of every session. */
static int init_session(tgl_client *c)
{
    tgl_value *q, *cfg = NULL;
    int rc;
    q = build_init(c, vobj(c, "help.getConfig", END));
    if (!q)
        return TGL_ERR_MEM;
    rc = call_raw(c, q, CALL_TIMEOUT_MS, &cfg);
    tgl_value_free(q);
    if (rc == TGL_OK) {
        learn_dcs(c, cfg);
        learn_limits(c, cfg);
        tgl_value_free(cfg);
    }
    return rc;
}

static int do_connect(tgl_client *c)
{
    int rc, attempt, dc, key_bad;
    tgl_auth_key ak;
    const tgl_rsa_key *key;
    if (c->connected)
        return TGL_OK;
    if (is_intr(c))
        return TGL_ERR_INTERRUPTED;
    rc = ensure_state(c);
    if (rc != TGL_OK)
        return rc;
    key = c->cfg.override_key ? c->cfg.override_key : &tgl_telegram_keys[c->cfg.test_env ? 1 : 0];
    dc = c->home_dc;
    for (attempt = 0; attempt < 2; attempt++) {
        int have = 0;
        memset(&ak, 0, sizeof ak);
        rc = load_auth(c, dc, &ak, &have);
        if (rc != TGL_OK)
            return rc;
        status(c, "connecting");
        rc = open_dc(c, dc);
        if (rc != TGL_OK) {
            tgl_wipe(&ak, sizeof ak);
            return rc;
        }
        if (!have) {
            status(c, "handshake");
            rc = tgl_auth_create(&c->conn, c->cfg.test_env ? 10000 + dc : dc, key, 1, HANDSHAKE_TIMEOUT_MS, &ak, NULL);
            if (rc != TGL_OK) {
                close_conn(c);
                tgl_wipe(&ak, sizeof ak);
                if (is_intr(c))
                    return TGL_ERR_INTERRUPTED;
                return rc;
            }
            if (!save_auth(c, dc, &ak)) {      /* never use a key that could not be persisted */
                close_conn(c);
                tgl_wipe(&ak, sizeof ak);
                set_msg(c, "cannot store the new auth key");
                return TGL_ERR_NET;
            }
        }
        c->sess = tgl_session_new(&c->conn, &ak, session_cb, c);
        tgl_wipe(&ak, sizeof ak);
        if (!c->sess) {
            close_conn(c);
            return TGL_ERR_MEM;
        }
        tgl_session_set_disconnect_delay(c->sess, c->background ? BG_DISCONNECT_DELAY : FG_DISCONNECT_DELAY);
        c->connected = 1;
        c->conn_dc = dc;
        c->key_id = tgl_session_auth(c->sess)->key_id;
        c->connecting = 1;
        rc = init_session(c);
        c->connecting = 0;
        if (rc == TGL_OK) {
            c->strikes = 0;                 /* an authenticated answer: the server knows the key */
            break;
        }
        if (is_intr(c)) {
            drop_connection(c, 0);
            return TGL_ERR_INTERRUPTED;
        }
        /* -404 (transport) or an authenticated 401 on a key the server dropped */
        key_bad = (rc == TGL_ERR_TRANSPORT && c->conn.last_error == -404) ||
                  (rc == TGL_ERR_RPC && is_session_dead(&c->last_rpc));
        if (key_bad) {
            int forged_404 = rc == TGL_ERR_TRANSPORT;
            if (forged_404) {
                c->connecting = 1;
                count_reject(c);
                c->connecting = 0;
            }
            if (c->logged_in) {
                if (forged_404) {               /* not authenticated: keep every key */
                    drop_connection(c, 0);
                    return strike(c);
                }
                local_logout(c);
                return TGL_ERR_LOGGED_OUT;
            }
            drop_connection(c, 0);
            remove_auth(c, dc);                 /* nobody is logged in on this key */
            c->key_id = 0;
            if (attempt == 0 && have)
                continue;                       /* one new handshake */
            return TGL_ERR_TRANSPORT;
        }
        if (rc == TGL_ERR_RPC || rc == TGL_ERR_TIMEOUT)
            drop_connection(c, 0);              /* invariant: connected implies initialised */
        else
            rc = io_fail(c, rc);
        return rc;
    }
    /* the first call proved the key: persist the (possibly corrected) salt and time offset */
    save_auth(c, dc, tgl_session_auth(c->sess));
    c->ping_due = mono_ms() + ping_every(c);
    if (c->state_dirty)
        save_state(c);
    sock_hook(c, 1);
    status(c, "ready");
    return TGL_OK;
}

/* ---------- public: lifecycle ---------- */

tgl_client *tgl_client_new(const tgl_client_config *cfg, const char *schema_text, size_t schema_len, char *err, size_t errn)
{
    static const char *const needed[] = { "help.getConfig", "auth.sendCode", "auth.signIn", "auth.signUp",
        "auth.resendCode", "auth.cancelCode", "auth.logOut", "auth.checkPassword", "account.getPassword",
        "users.getUsers", "invokeWithLayer", "initConnection", "codeSettings", "emailVerificationCode",
        "inputCheckPasswordSRP", "inputUserSelf" };
    tgl_client *c;
    size_t i;
    if (!cfg || !schema_text) {
        put_err(err, errn, "bad arguments");
        return NULL;
    }
    c = (tgl_client *)calloc(1, sizeof *c);
    if (!c) {
        put_err(err, errn, "out of memory");
        return NULL;
    }
    pthread_mutex_init(&c->mu, NULL);
    limits_default(&c->limits);
    c->conn.fd = -1;
    c->wake_fd = -1;
    c->cfg = *cfg;
    c->s_api_hash = dupstr(cfg->api_hash ? cfg->api_hash : "");
    c->s_model = dupstr(cfg->device_model ? cfg->device_model : "iPhone");
    c->s_sysver = dupstr(cfg->system_version ? cfg->system_version : "6.1");
    c->s_appver = dupstr(cfg->app_version ? cfg->app_version : "0.1");
    c->s_lang = dupstr(cfg->lang_code ? cfg->lang_code : "en");
    c->s_host = cfg->override_host ? dupstr(cfg->override_host) : NULL;
    if (!c->s_api_hash || !c->s_model || !c->s_sysver || !c->s_appver || !c->s_lang ||
        (cfg->override_host && !c->s_host)) {
        put_err(err, errn, "out of memory");
        tgl_client_free(c);
        return NULL;
    }
    c->cfg.api_hash = c->s_api_hash;
    c->cfg.device_model = c->s_model;
    c->cfg.system_version = c->s_sysver;
    c->cfg.app_version = c->s_appver;
    c->cfg.lang_code = c->s_lang;
    c->cfg.override_host = c->s_host;
    c->schema = tgl_schema_parse(schema_text, schema_len, err, errn);
    if (!c->schema) {
        tgl_client_free(c);
        return NULL;
    }
    c->layer = tgl_schema_layer(c->schema);
    if (c->layer <= 0) {
        put_err(err, errn, "schema has no layer");
        tgl_client_free(c);
        return NULL;
    }
    for (i = 0; i < sizeof needed / sizeof needed[0]; i++) {
        tgl_value *t = tgl_v_object(c->schema, needed[i]);
        if (!t) {
            char m[160];
            snprintf(m, sizeof m, "schema lacks %s", needed[i]);
            put_err(err, errn, m);
            tgl_client_free(c);
            return NULL;
        }
        tgl_value_free(t);
    }
    c->home_dc = 2;
    c->info.state = TGL_LOGIN_PHONE;
    return c;
}

void tgl_client_disconnect(tgl_client *c)
{
    if (!c)
        return;
    drop_connection(c, 1);
    if (c->state_dirty && c->state_loaded)
        save_state(c);
}

void tgl_client_free(tgl_client *c)
{
    if (!c)
        return;
    tgl_client_disconnect(c);
    if (c->is_media && c->home) {
        pthread_mutex_lock(&c->home->mu);
        if (c->home->child == c)
            c->home->child = NULL;
        pthread_mutex_unlock(&c->home->mu);
    }
    if (c->child) {                      /* the owner should have freed it first: never leave a dangling link */
        c->child->home = NULL;
        c->child = NULL;
    }
    pthread_mutex_destroy(&c->mu);
    if (!c->is_media)
        tgl_schema_free(c->schema);
    if (c->s_api_hash) {
        tgl_wipe(c->s_api_hash, strlen(c->s_api_hash));
        free(c->s_api_hash);
    }
    free(c->s_model); free(c->s_sysver); free(c->s_appver); free(c->s_lang); free(c->s_host);
    tgl_wipe(c, sizeof *c);
    free(c);
}

const tgl_schema *tgl_client_schema(const tgl_client *c) { return c ? c->schema : NULL; }

/* ---------- the api_id / api_hash pair ---------- */

int tgl_api_pair_valid(int api_id, const char *api_hash)
{
    size_t i;
    if (api_id <= 0 || !api_hash || strlen(api_hash) != TGL_API_HASH_LEN)
        return 0;
    for (i = 0; i < TGL_API_HASH_LEN; i++) {
        char ch = api_hash[i];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F')))
            return 0;
    }
    return 1;
}

/* The three answers that mean "Telegram does not accept this pair". Only the answer text decides: nothing else is read. */
int tgl_rpc_is_api_invalid(const char *message)
{
    return message && (strcmp(message, "API_ID_INVALID") == 0 || strcmp(message, "CONNECTION_API_ID_INVALID") == 0 ||
                       strcmp(message, "API_ID_PUBLISHED_FLOOD") == 0);
}

/* Replaces the pair of one client. The hash lives in an owned copy that is wiped before it is freed. */
static int api_replace(tgl_client *c, int api_id, const char *api_hash)
{
    char *h = dupstr(api_hash);
    if (!h)
        return TGL_ERR_MEM;
    if (c->s_api_hash) {
        tgl_wipe(c->s_api_hash, strlen(c->s_api_hash));
        free(c->s_api_hash);
    }
    c->s_api_hash = h;
    c->cfg.api_hash = h;
    c->cfg.api_id = api_id;
    return TGL_OK;
}

int tgl_client_set_api(tgl_client *c, int api_id, const char *api_hash)
{
    tgl_client *m;
    int rc;
    if (!c || c->is_media || !tgl_api_pair_valid(api_id, api_hash))
        return TGL_ERR_ARG;
    if (api_id == c->cfg.api_id && c->s_api_hash && strcmp(c->s_api_hash, api_hash) == 0)
        return TGL_OK;                   /* nothing changes: keep the live connection */
    rc = api_replace(c, api_id, api_hash);
    if (rc != TGL_OK)
        return rc;
    /* initConnection is the first call of every session and carries the pair, so the live session (if any) is closed: the
     * keys stay, the next call reconnects without a new handshake and introduces itself with the new pair. Login state and
     * auth keys are not touched. */
    if (c->connected)
        drop_connection(c, 1);
    /* A media connection (same thread) has its own copy: it must not go on with the old pair either. */
    pthread_mutex_lock(&c->mu);
    m = c->child;
    pthread_mutex_unlock(&c->mu);
    if (m) {
        if (api_replace(m, api_id, api_hash) != TGL_OK) {
            tgl_client_media_forget_key(m);      /* cannot be updated: never leave it with the old pair (also drops the key) */
            return TGL_ERR_MEM;
        }
        if (m->connected)
            drop_connection(m, 1);
    }
    return TGL_OK;
}

/* ---------- media connections ---------- */

tgl_client *tgl_client_new_media(tgl_client *home, int dc)
{
    tgl_client *c;
    if (!home || home->is_media || dc < 1 || dc > MAX_DC || !valid_dc(home, dc))
        return NULL;
    c = (tgl_client *)calloc(1, sizeof *c);
    if (!c)
        return NULL;
    pthread_mutex_init(&c->mu, NULL);
    limits_default(&c->limits);
    c->conn.fd = -1;
    c->wake_fd = -1;
    c->cfg = home->cfg;
    c->cfg.on_status = NULL; c->cfg.on_update = NULL; c->cfg.cb_ctx = NULL; c->cfg.on_socket = NULL;     /* no updates from a media DC */
    c->s_api_hash = dupstr(home->s_api_hash);
    c->s_model = dupstr(home->s_model); c->s_sysver = dupstr(home->s_sysver);
    c->s_appver = dupstr(home->s_appver); c->s_lang = dupstr(home->s_lang);
    c->s_host = home->s_host ? dupstr(home->s_host) : NULL;
    if (!c->s_api_hash || !c->s_model || !c->s_sysver || !c->s_appver || !c->s_lang || (home->s_host && !c->s_host)) {
        c->is_media = 1;
        tgl_client_free(c);
        return NULL;
    }
    c->cfg.api_hash = c->s_api_hash; c->cfg.device_model = c->s_model; c->cfg.system_version = c->s_sysver;
    c->cfg.app_version = c->s_appver; c->cfg.lang_code = c->s_lang; c->cfg.override_host = c->s_host;
    c->schema = home->schema;                              /* shared, owned by the home client */
    c->layer = home->layer;
    c->is_media = 1;
    c->home = home;
    c->home_dc = dc;
    c->state_loaded = 1;
    c->info.state = TGL_LOGIN_PHONE;
    memcpy(c->dc_host, home->dc_host, sizeof c->dc_host);
    memcpy(c->dc_port, home->dc_port, sizeof c->dc_port);
    pthread_mutex_lock(&home->mu);
    if (home->child) {                                     /* one at a time: the caller must free the old one first */
        pthread_mutex_unlock(&home->mu);
        c->home = NULL;
        tgl_client_free(c);
        return NULL;
    }
    home->child = c;
    c->interrupted = home->interrupted;
    pthread_mutex_unlock(&home->mu);
    return c;
}

unsigned tgl_client_epoch(const tgl_client *c) { return c ? c->epoch : 0; }
int64_t tgl_client_now_ms(void) { return mono_ms(); }

void tgl_client_media_forget_key(tgl_client *c)
{
    if (!c || !c->is_media)
        return;
    drop_connection(c, 0);
    remove_auth(c, c->home_dc);
    c->key_id = 0;
}

int tgl_client_connect(tgl_client *c)
{
    if (!c)
        return TGL_ERR_ARG;
    if (is_intr(c))
        return TGL_ERR_INTERRUPTED;
    if (c->connected && !conn_alive(c))
        drop_connection(c, 0);
    return do_connect(c);
}

int tgl_client_call(tgl_client *c, const tgl_value *q, int timeout_ms, tgl_value **out)
{
    int rc;
    if (!c || !q || !out)
        return TGL_ERR_ARG;
    *out = NULL;
    memset(&c->last_rpc, 0, sizeof c->last_rpc);
    if (is_intr(c))
        return TGL_ERR_INTERRUPTED;
    if (!result_type_for(c, q))
        return TGL_ERR_ARG;
    /* A connection found dead BEFORE sending is re-established; after sending a request is never repeated. */
    if (c->connected && !conn_alive(c))
        drop_connection(c, 0);
    rc = do_connect(c);
    if (rc != TGL_OK)
        return rc;
    rc = call_raw(c, q, timeout_ms, out);
    if (rc == TGL_ERR_RPC) {
        if (c->logged_in && is_session_dead(&c->last_rpc)) {
            local_logout(c);
            return TGL_ERR_LOGGED_OUT;
        }
        return rc;
    }
    if (rc == TGL_OK) {
        c->ping_due = mono_ms() + ping_every(c);
        return rc;
    }
    if (rc == TGL_ERR_PROTO && c->decode_failed && !is_intr(c))
        return rc;                      /* undecodable answer: the session itself is intact */
    return io_fail(c, rc);
}

const tgl_rpc_error *tgl_client_last_rpc_error(const tgl_client *c) { return c ? &c->last_rpc : NULL; }

void tgl_client_set_wake_fd(tgl_client *c, int fd)
{
    if (c)
        c->wake_fd = fd;
}

/* Sleeps until the server or the front end has something, at most ms. */
static void wait_either(tgl_client *c, int ms, int *data, int *woken)
{
    struct pollfd p[2];
    uint8_t junk[64];
    *data = *woken = 0;
    p[0].fd = c->conn.fd; p[0].events = POLLIN; p[0].revents = 0;
    p[1].fd = c->wake_fd; p[1].events = POLLIN; p[1].revents = 0;
    if (poll(p, 2, ms) <= 0)
        return;                         /* time is up, or EINTR: the caller's clock decides */
    *data = p[0].revents != 0;
    if (p[1].revents & POLLIN) {
        *woken = 1;
        while (read(c->wake_fd, junk, sizeof junk) == (ssize_t)sizeof junk)
            ;
    } else if (p[1].revents) {
        c->wake_fd = -1;                /* closed under our feet: never spin on it */
    }
}

int tgl_client_poll(tgl_client *c, int timeout_ms)
{
    int64_t end;
    int settling = 0;
    if (!c)
        return TGL_ERR_ARG;
    if (is_intr(c))
        return TGL_ERR_INTERRUPTED;
    if (!c->connected || !c->sess)
        return TGL_ERR_NET;
    if (!conn_alive(c)) {
        drop_connection(c, 0);
        return TGL_ERR_NET;
    }
    end = timeout_ms < 0 ? INT64_MAX : mono_ms() + timeout_ms;
    for (;;) {
        int64_t now = mono_ms(), left = end - now, until_ping = c->ping_due - now;
        int slice, rc = TGL_OK, woken = 0;
        if (left < 0) left = 0;
        if (until_ping < 0) until_ping = 0;
        if (left > until_ping) left = until_ping;
        slice = left > 0x7fffffff ? 0x7fffffff : (int)left;
        if (c->wake_fd < 0) {
            rc = tgl_session_poll(c->sess, slice);
        } else {
            int data;
            wait_either(c, slice, &data, &woken);
            if (data) {
                rc = tgl_session_poll(c->sess, 0);              /* one packet, whole */
                if (!settling && end > mono_ms() + SETTLE_MS)
                    end = mono_ms() + SETTLE_MS;
                settling = 1;
            }
        }
        if (rc != TGL_OK)
            return io_fail(c, rc);
        now = mono_ms();
        if (now >= c->ping_due) {
            rc = tgl_session_ping(c->sess);
            if (rc == TGL_ERR_TIMEOUT)
                rc = TGL_ERR_NET;               /* an unanswered ping: the connection is dead */
            if (rc != TGL_OK)
                return io_fail(c, rc);
            c->ping_due = mono_ms() + ping_every(c);
        }
        if (woken || mono_ms() >= end)
            break;
    }
    return TGL_OK;
}

void tgl_client_set_background(tgl_client *c, int on)
{
    if (!c)
        return;
    c->background = on ? 1 : 0;
    if (c->sess)
        tgl_session_set_disconnect_delay(c->sess, c->background ? BG_DISCONNECT_DELAY : FG_DISCONNECT_DELAY);
    c->ping_due = 0;                            /* ping soon: the server learns the new delay, and a dead link shows up */
}

int tgl_client_keepalive(tgl_client *c, int timeout_ms)
{
    int rc;
    if (!c)
        return TGL_ERR_ARG;
    if (is_intr(c))
        return TGL_ERR_INTERRUPTED;
    if (!c->connected || !c->sess)
        return TGL_ERR_NET;
    if (!conn_alive(c)) {
        drop_connection(c, 0);
        return TGL_ERR_NET;
    }
    rc = tgl_session_poll(c->sess, 0);          /* updates that arrived while we were suspended; acks go out */
    if (rc != TGL_OK)
        return io_fail(c, rc);
    rc = tgl_session_ping_wait(c->sess, timeout_ms > 0 ? timeout_ms : 10000);
    if (rc == TGL_ERR_TIMEOUT)
        rc = TGL_ERR_NET;
    if (rc != TGL_OK)
        return io_fail(c, rc);
    c->ping_due = mono_ms() + ping_every(c);
    return TGL_OK;
}

int64_t tgl_client_server_time(const tgl_client *c)
{
    return (int64_t)time(NULL) + (c && c->sess ? tgl_session_auth(c->sess)->time_offset : 0);
}

int tgl_client_dc(const tgl_client *c) { return c ? c->home_dc : 0; }
uint64_t tgl_client_key_id(const tgl_client *c) { return c ? c->key_id : 0; }

int tgl_client_reset(tgl_client *c)
{
    int dc, rc = TGL_OK;
    if (!c)
        return TGL_ERR_ARG;
    drop_connection(c, 0);
    if (!st_remove(c, "state"))
        rc = TGL_ERR_NET;
    for (dc = 1; dc <= MAX_DC; dc++)
        if (!remove_auth(c, dc))
            rc = TGL_ERR_NET;
    if (forget_media_keys(c) != TGL_OK)
        rc = TGL_ERR_NET;
    c->state_loaded = 1;
    c->state_dirty = 0;
    c->logged_in = 0;
    c->state_uid = 0;
    c->home_dc = 2;
    c->key_id = 0;
    c->strikes = 0;
    memset(c->dc_host, 0, sizeof c->dc_host);
    memset(c->dc_port, 0, sizeof c->dc_port);
    memset(&c->info, 0, sizeof c->info);
    c->info.state = TGL_LOGIN_PHONE;
    tgl_wipe(c->code_hash, sizeof c->code_hash);
    return rc;
}

/* ---------- login ---------- */

const tgl_login_info *tgl_login_get(const tgl_client *c) { return c ? &c->info : NULL; }

/* PHONE_MIGRATE_X / NETWORK_MIGRATE_X / USER_MIGRATE_X -> X, else 0. */
static int migrate_target(const tgl_rpc_error *e)
{
    static const char *const pre[] = { "PHONE_MIGRATE_", "NETWORK_MIGRATE_", "USER_MIGRATE_" };
    size_t i;
    if (e->code != 303)
        return 0;
    for (i = 0; i < 3; i++) {
        size_t l = strlen(pre[i]);
        if (strncmp(e->message, pre[i], l) == 0) {
            const char *p = e->message + l;
            int v = 0;
            if (!*p)
                return 0;
            for (; *p; p++) {
                if (*p < '0' || *p > '9' || v > 1000)
                    return 0;
                v = v * 10 + (*p - '0');
            }
            return v;
        }
    }
    return 0;
}

static int migrate_to(tgl_client *c, int dc)
{
    int old = c->home_dc, rc;
    drop_connection(c, 1);
    c->home_dc = dc;
    rc = do_connect(c);
    if (rc != TGL_OK) {
        c->home_dc = old;
        return rc;
    }
    save_state(c);
    return TGL_OK;
}

/* tgl_client_call that follows 303 migrations; every DC is visited at most once per call. */
static int login_call(tgl_client *c, const tgl_value *q, tgl_value **out)
{
    unsigned visited;
    int er = ensure_state(c);
    if (er != TGL_OK)
        return er;
    visited = 1u << c->home_dc;
    for (;;) {
        int rc = tgl_client_call(c, q, CALL_TIMEOUT_MS, out), dc;
        if (rc != TGL_ERR_RPC)
            return rc;
        dc = migrate_target(&c->last_rpc);
        if (dc == 0)
            return rc;
        if (!valid_dc(c, dc) || (visited & (1u << dc))) {
            set_msg(c, "DC migration loop or unknown DC");
            return TGL_ERR_PROTO;
        }
        visited |= 1u << dc;
        rc = migrate_to(c, dc);
        if (rc != TGL_OK)
            return rc;
    }
}

static int unsupported(tgl_client *c, const char *msg)
{
    set_msg(c, msg);
    return TGL_ERR_UNSUPPORTED;
}

static int fill_user(tgl_client *c, const tgl_value *u)
{
    const tgl_value *id = tgl_get(u, "id"), *un;
    if (!u || u->kind != TGL_V_OBJECT || !id || id->kind != TGL_V_INT)
        return TGL_ERR_PROTO;
    clear_user(c);
    c->info.user_id = id->i;
    copy_val(c->info.first_name, sizeof c->info.first_name, tgl_get(u, "first_name"));
    copy_val(c->info.last_name, sizeof c->info.last_name, tgl_get(u, "last_name"));
    copy_val(c->info.user_phone, sizeof c->info.user_phone, tgl_get(u, "phone"));
    un = tgl_get(u, "username");
    if (!un)
        un = tgl_get(u, "usernames.0.username");
    copy_val(c->info.username, sizeof c->info.username, un);
    return TGL_OK;
}

static int finish_auth(tgl_client *c, const tgl_value *a)
{
    int rc;
    if (!a || a->kind != TGL_V_OBJECT || !a->name)
        return TGL_ERR_PROTO;
    if (strcmp(a->name, "auth.authorizationSignUpRequired") == 0) {
        c->info.state = TGL_LOGIN_SIGNUP;
        return TGL_OK;
    }
    if (strcmp(a->name, "auth.authorization") != 0)
        return TGL_ERR_PROTO;
    rc = fill_user(c, tgl_get(a, "user"));
    if (rc != TGL_OK)
        return rc;
    c->logged_in = 1;
    c->state_uid = c->info.user_id;
    c->info.state = TGL_LOGIN_READY;
    clear_code(c);
    save_state(c);               /* on failure state_dirty is set and saving is retried later */
    return TGL_OK;
}

static int resend_internal(tgl_client *c, int allow_retry);

static int apply_sent_code(tgl_client *c, const tgl_value *sc, int allow_retry)
{
    const tgl_value *type, *hash, *nt, *to;
    const char *tn;
    tgl_code_type ct = TGL_CODE_SMS;
    int len = 0;
    char hint[128];
    hint[0] = 0;
    if (!sc || sc->kind != TGL_V_OBJECT || !sc->name)
        return TGL_ERR_PROTO;
    if (strcmp(sc->name, "auth.sentCodeSuccess") == 0)
        return finish_auth(c, tgl_get(sc, "authorization"));
    if (strcmp(sc->name, "auth.sentCodePaymentRequired") == 0)
        return unsupported(c, "this number requires a paid verification, which is not supported");
    if (strcmp(sc->name, "auth.sentCode") != 0)
        return TGL_ERR_PROTO;
    type = tgl_get(sc, "type");
    hash = tgl_get(sc, "phone_code_hash");
    nt = tgl_get(sc, "next_type");
    to = tgl_get(sc, "timeout");
    if (!type || type->kind != TGL_V_OBJECT || !type->name || !hash || hash->kind != TGL_V_BYTES ||
        hash->nbytes == 0 || hash->nbytes >= sizeof c->code_hash || memchr(hash->bytes, 0, hash->nbytes))
        return TGL_ERR_PROTO;
    tn = type->name;
    if (strcmp(tn, "auth.sentCodeTypeSetUpEmailRequired") == 0)
        return unsupported(c, "Telegram asks to set up a login e-mail for this account; not supported by this client");
    if (strcmp(tn, "auth.sentCodeTypeFirebaseSms") == 0) {
        if (!allow_retry)
            return unsupported(c, "the code is delivered through Firebase/Play Integrity SMS, which is not supported");
        memset(c->code_hash, 0, sizeof c->code_hash);
        memcpy(c->code_hash, hash->bytes, hash->nbytes);
        return resend_internal(c, 0);
    }
    if (strcmp(tn, "auth.sentCodeTypeApp") == 0) { ct = TGL_CODE_APP; }
    else if (strcmp(tn, "auth.sentCodeTypeSms") == 0) { ct = TGL_CODE_SMS; }
    else if (strcmp(tn, "auth.sentCodeTypeCall") == 0) { ct = TGL_CODE_CALL; }
    else if (strcmp(tn, "auth.sentCodeTypeFlashCall") == 0) {
        ct = TGL_CODE_FLASH_CALL;
        copy_val(hint, sizeof hint, tgl_get(type, "pattern"));
    } else if (strcmp(tn, "auth.sentCodeTypeMissedCall") == 0) {
        ct = TGL_CODE_MISSED_CALL;
        copy_val(hint, sizeof hint, tgl_get(type, "prefix"));
    } else if (strcmp(tn, "auth.sentCodeTypeEmailCode") == 0) {
        ct = TGL_CODE_EMAIL;
        copy_val(hint, sizeof hint, tgl_get(type, "email_pattern"));
    } else if (strcmp(tn, "auth.sentCodeTypeFragmentSms") == 0) {
        ct = TGL_CODE_FRAGMENT;
        copy_val(hint, sizeof hint, tgl_get(type, "url"));
    } else if (strcmp(tn, "auth.sentCodeTypeSmsWord") == 0 || strcmp(tn, "auth.sentCodeTypeSmsPhrase") == 0) {
        ct = TGL_CODE_WORD;
        copy_val(hint, sizeof hint, tgl_get(type, "beginning"));
    } else {
        return unsupported(c, "unknown code delivery type");
    }
    {
        const tgl_value *l = tgl_get(type, "length");
        if (l && l->kind == TGL_V_INT && l->i > 0 && l->i < 100)
            len = (int)l->i;
    }
    memset(c->code_hash, 0, sizeof c->code_hash);
    memcpy(c->code_hash, hash->bytes, hash->nbytes);
    c->info.code_type = ct;
    c->info.code_length = len;
    memcpy(c->info.code_hint, hint, sizeof hint);
    c->info.next_type_available = nt != NULL;
    c->info.resend_timeout = (to && to->kind == TGL_V_INT && to->i > 0 && to->i < 1000000) ? (int)to->i : 0;
    c->info.password_hint[0] = 0;
    c->info.state = TGL_LOGIN_CODE;
    return TGL_OK;
}

static int resend_internal(tgl_client *c, int allow_retry)
{
    tgl_value *q, *out = NULL;
    int rc;
    q = vobj(c, "auth.resendCode", "phone_number", tgl_v_str(c->info.phone),
             "phone_code_hash", tgl_v_str(c->code_hash), END);
    if (!q)
        return TGL_ERR_MEM;
    rc = login_call(c, q, &out);
    tgl_value_free(q);
    if (rc != TGL_OK)
        return rc;
    rc = apply_sent_code(c, out, allow_retry);
    tgl_value_free(out);
    return rc;
}

int tgl_login_send_code(tgl_client *c, const char *phone)
{
    char digits[32];
    size_t n = 0;
    tgl_value *q, *out = NULL;
    int rc;
    if (!c || !phone)
        return TGL_ERR_ARG;
    rc = ensure_state(c);
    if (rc != TGL_OK)
        return rc;
    if (c->info.state == TGL_LOGIN_READY)
        return TGL_ERR_ARG;
    for (; *phone; phone++)
        if (*phone >= '0' && *phone <= '9') {
            if (n + 1 >= sizeof digits)
                return TGL_ERR_ARG;
            digits[n++] = *phone;
        }
    digits[n] = 0;
    if (n == 0)
        return TGL_ERR_ARG;
    q = vobj(c, "auth.sendCode", "phone_number", tgl_v_str(digits), "api_id", tgl_v_int(c->cfg.api_id),
             "api_hash", tgl_v_str(c->cfg.api_hash), "settings", vobj(c, "codeSettings", END), END);
    if (!q)
        return TGL_ERR_MEM;
    rc = login_call(c, q, &out);
    tgl_value_free(q);
    if (rc != TGL_OK)
        return rc;
    memcpy(c->info.phone, digits, n + 1);
    clear_code(c);
    rc = apply_sent_code(c, out, 1);
    tgl_value_free(out);
    if (rc != TGL_OK && c->info.state != TGL_LOGIN_READY) {
        tgl_wipe(c->code_hash, sizeof c->code_hash);
        c->info.state = TGL_LOGIN_PHONE;
    }
    return rc;
}

int tgl_login_resend_code(tgl_client *c)
{
    int rc;
    if (!c || c->info.state != TGL_LOGIN_CODE)
        return TGL_ERR_ARG;
    rc = resend_internal(c, 1);
    if (rc == TGL_ERR_RPC && strcmp(c->last_rpc.message, "PHONE_CODE_EXPIRED") == 0) {
        clear_code(c);
        c->info.state = TGL_LOGIN_PHONE;
    }
    return rc;
}

/* Reads the password parameters and notes the hint. *out: account.password. */
static int fetch_password(tgl_client *c, tgl_value **out)
{
    tgl_value *q = vobj(c, "account.getPassword", END);
    int rc;
    if (!q)
        return TGL_ERR_MEM;
    rc = login_call(c, q, out);
    tgl_value_free(q);
    if (rc == TGL_OK)
        copy_val(c->info.password_hint, sizeof c->info.password_hint, tgl_get(*out, "hint"));
    return rc;
}

int tgl_login_sign_in(tgl_client *c, const char *code)
{
    char buf[256];
    size_t b = 0, e;
    tgl_value *q, *out = NULL;
    int rc, email, dc_before;
    if (!c || !code)
        return TGL_ERR_ARG;
    if (c->info.state != TGL_LOGIN_CODE)
        return TGL_ERR_ARG;
    while (code[b] == ' ' || code[b] == '\t' || code[b] == '\r' || code[b] == '\n')
        b++;
    e = strlen(code);
    while (e > b && (code[e - 1] == ' ' || code[e - 1] == '\t' || code[e - 1] == '\r' || code[e - 1] == '\n'))
        e--;
    if (e == b || e - b >= sizeof buf)
        return TGL_ERR_ARG;
    memcpy(buf, code + b, e - b);
    buf[e - b] = 0;
    email = c->info.code_type == TGL_CODE_EMAIL;
    q = vobj(c, "auth.signIn", "phone_number", tgl_v_str(c->info.phone),
             "phone_code_hash", tgl_v_str(c->code_hash),
             email ? "email_verification" : "phone_code",
             email ? vobj(c, "emailVerificationCode", "code", tgl_v_str(buf), END) : tgl_v_str(buf), END);
    tgl_wipe(buf, sizeof buf);
    if (!q)
        return TGL_ERR_MEM;
    dc_before = c->home_dc;
    rc = login_call(c, q, &out);
    tgl_value_free(q);                  /* wipes the code copy */
    if (rc == TGL_ERR_RPC && c->home_dc != dc_before &&
        (strcmp(c->last_rpc.message, "PHONE_CODE_EXPIRED") == 0 || strcmp(c->last_rpc.message, "PHONE_CODE_INVALID") == 0)) {
        /* USER_MIGRATE: codes are bound to the DC that sent them. Ask the new DC for a fresh one; the state stays CODE. */
        char phone[sizeof c->info.phone];
        memcpy(phone, c->info.phone, sizeof phone);
        return tgl_login_send_code(c, phone);
    }
    if (rc == TGL_ERR_RPC) {
        if (c->last_rpc.code == 401 && strcmp(c->last_rpc.message, "SESSION_PASSWORD_NEEDED") == 0) {
            tgl_value *pw = NULL;
            c->info.state = TGL_LOGIN_PASSWORD;
            c->info.password_hint[0] = 0;
            if (fetch_password(c, &pw) == TGL_OK)
                tgl_value_free(pw);
            else if (is_intr(c))
                return TGL_ERR_INTERRUPTED;
            return TGL_OK;
        }
        if (strcmp(c->last_rpc.message, "PHONE_CODE_EXPIRED") == 0) {
            clear_code(c);
            c->info.state = TGL_LOGIN_PHONE;
        } else if (strcmp(c->last_rpc.message, "PHONE_NUMBER_UNOCCUPIED") == 0) {
            c->info.state = TGL_LOGIN_SIGNUP;
            return TGL_OK;
        }
        return rc;
    }
    if (rc != TGL_OK)
        return rc;
    rc = finish_auth(c, out);
    tgl_value_free(out);
    return rc;
}

int tgl_login_check_password(tgl_client *c, const char *password)
{
    size_t pwlen;
    int attempt, rc = TGL_ERR_PROTO;
    if (!c || !password)
        return TGL_ERR_ARG;
    if (c->info.state != TGL_LOGIN_PASSWORD)
        return TGL_ERR_ARG;
    pwlen = strlen(password);
    if (pwlen > MAX_PASSWORD)
        return TGL_ERR_ARG;
    for (attempt = 0; attempt < 2; attempt++) {
        tgl_value *pv = NULL, *q, *out = NULL;
        const tgl_value *algo, *s1, *s2, *g, *p, *B, *sid;
        uint8_t A[256], M1[32];
        rc = fetch_password(c, &pv);
        if (rc != TGL_OK)
            return rc;
        algo = tgl_get(pv, "current_algo");
        if (!algo || algo->kind != TGL_V_OBJECT) {
            tgl_value_free(pv);
            return TGL_ERR_PROTO;
        }
        if (strcmp(algo->name, ALGO_SRP) != 0) {
            tgl_value_free(pv);
            return unsupported(c, "unsupported two-step verification algorithm");
        }
        s1 = tgl_get(algo, "salt1"); s2 = tgl_get(algo, "salt2"); g = tgl_get(algo, "g"); p = tgl_get(algo, "p");
        B = tgl_get(pv, "srp_B"); sid = tgl_get(pv, "srp_id");
        if (!s1 || !s2 || !g || !p || !B || !sid || s1->kind != TGL_V_BYTES || s2->kind != TGL_V_BYTES ||
            p->kind != TGL_V_BYTES || B->kind != TGL_V_BYTES || g->kind != TGL_V_INT || sid->kind != TGL_V_INT ||
            s1->nbytes == 0 || s1->nbytes > 256 || s2->nbytes == 0 || s2->nbytes > 256 ||
            p->nbytes != 256 || B->nbytes == 0 || B->nbytes > 256 || g->i < 2 || g->i > 7) {
            tgl_value_free(pv);
            return TGL_ERR_PROTO;
        }
        rc = tgl_srp_compute((const uint8_t *)password, pwlen, s1->bytes, s1->nbytes, s2->bytes, s2->nbytes,
                             (int)g->i, p->bytes, B->bytes, B->nbytes, NULL, A, M1);
        if (rc != TGL_OK) {
            tgl_wipe(A, sizeof A);
            tgl_wipe(M1, sizeof M1);
            tgl_value_free(pv);
            return rc;
        }
        q = vobj(c, "auth.checkPassword", "password",
                 vobj(c, "inputCheckPasswordSRP", "srp_id", tgl_v_int(sid->i), "A", tgl_v_bytes(A, 256),
                      "M1", tgl_v_bytes(M1, 32), END), END);
        tgl_wipe(A, sizeof A);
        tgl_wipe(M1, sizeof M1);
        tgl_value_free(pv);
        if (!q)
            return TGL_ERR_MEM;
        rc = login_call(c, q, &out);
        tgl_value_free(q);
        if (rc == TGL_ERR_RPC && attempt == 0 && strcmp(c->last_rpc.message, "SRP_ID_INVALID") == 0)
            continue;                   /* parameters expired: fetch once more */
        if (rc != TGL_OK)
            return rc;
        rc = finish_auth(c, out);
        tgl_value_free(out);
        return rc;
    }
    return rc;
}

int tgl_login_sign_up(tgl_client *c, const char *first_name, const char *last_name)
{
    tgl_value *q, *out = NULL;
    int rc;
    if (!c || !first_name || !last_name || c->info.state != TGL_LOGIN_SIGNUP || first_name[0] == 0)
        return TGL_ERR_ARG;
    q = vobj(c, "auth.signUp", "phone_number", tgl_v_str(c->info.phone), "phone_code_hash", tgl_v_str(c->code_hash),
             "first_name", tgl_v_str(first_name), "last_name", tgl_v_str(last_name), END);
    if (!q)
        return TGL_ERR_MEM;
    rc = login_call(c, q, &out);
    tgl_value_free(q);
    if (rc == TGL_ERR_RPC && strcmp(c->last_rpc.message, "PHONE_CODE_EXPIRED") == 0) {
        clear_code(c);
        c->info.state = TGL_LOGIN_PHONE;
    }
    if (rc != TGL_OK)
        return rc;
    rc = finish_auth(c, out);
    tgl_value_free(out);
    if (rc == TGL_OK && c->info.state == TGL_LOGIN_SIGNUP)
        rc = TGL_ERR_PROTO;             /* a sign-up cannot ask for a sign-up */
    return rc;
}

int tgl_login_cancel(tgl_client *c)
{
    if (!c || c->info.state == TGL_LOGIN_READY)
        return TGL_ERR_ARG;
    if (is_intr(c))
        return TGL_ERR_INTERRUPTED;
    if (c->info.state == TGL_LOGIN_CODE && c->connected && c->code_hash[0]) {
        tgl_value *q = vobj(c, "auth.cancelCode", "phone_number", tgl_v_str(c->info.phone),
                            "phone_code_hash", tgl_v_str(c->code_hash), END), *out = NULL;
        if (q) {
            if (tgl_client_call(c, q, 10000, &out) == TGL_OK)
                tgl_value_free(out);
            tgl_value_free(q);
        }
    }
    clear_code(c);
    c->info.state = TGL_LOGIN_PHONE;
    return TGL_OK;
}

int tgl_login_refresh_self(tgl_client *c)
{
    tgl_value *q, *out = NULL;
    int rc;
    if (!c)
        return TGL_ERR_ARG;
    {
        tgl_value *vec = tgl_v_vector();
        if (!vec || tgl_v_push(vec, vobj(c, "inputUserSelf", END)) != TGL_OK) {
            tgl_value_free(vec);
            return TGL_ERR_MEM;
        }
        q = vobj(c, "users.getUsers", "id", vec, END);
    }
    if (!q)
        return TGL_ERR_MEM;
    rc = tgl_client_call(c, q, CALL_TIMEOUT_MS, &out);
    tgl_value_free(q);
    if (rc != TGL_OK)
        return rc;
    {
        const tgl_value *u = tgl_get(out, "0");
        rc = u ? fill_user(c, u) : TGL_ERR_PROTO;
    }
    tgl_value_free(out);
    return rc;
}

int tgl_login_log_out(tgl_client *c)
{
    tgl_value *q, *out = NULL;
    int rc;
    if (!c)
        return TGL_ERR_ARG;
    if (!c->state_loaded) {
        rc = ensure_state(c);
        if (rc != TGL_OK)
            return rc;
    }
    if (!c->logged_in) {
        clear_code(c);
        c->info.state = TGL_LOGIN_PHONE;
        return TGL_OK;
    }
    q = vobj(c, "auth.logOut", END);
    if (!q)
        return TGL_ERR_MEM;
    rc = tgl_client_call(c, q, CALL_TIMEOUT_MS, &out);
    tgl_value_free(q);
    if (rc == TGL_ERR_LOGGED_OUT)
        return TGL_OK;                  /* the session was already invalid; keys are gone */
    if (rc != TGL_OK)
        return rc;
    tgl_value_free(out);
    return local_logout(c);
}
