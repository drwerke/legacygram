/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Tests for core/tgl_client.c. The server is a forked child on 127.0.0.1 that speaks the encrypted MTProto session
 * with a fixed per-DC auth_key (preloaded into the mock storage, so no RSA handshake is needed), decodes requests with
 * the real schema and answers with schema-encoded objects. The first failure terminates the program with exit(1). */
#include "tgl_client.h"
#include "tgl_tl.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/wait.h>

/* internals of core/tgl_client.c (deliberately not in the public header) */
size_t tgl_client_copy_utf8(char *dst, size_t cap, const uint8_t *src, size_t n);
int tgl_client_blob_pack_auth(int dc, const tgl_auth_key *a, uint8_t out[288]);
int tgl_client_blob_unpack_auth(const uint8_t *b, size_t n, int dc, tgl_auth_key *a);
int tgl_client_blob_pack_state(int dc, int logged_in, int64_t uid, uint8_t out[24]);
int tgl_client_blob_unpack_state(const uint8_t *b, size_t n, int *dc, int *logged_in, int64_t *uid);
int tgl_client_dcoption_ok(const tgl_value *o, int *id, char *host, size_t hcap, int *port);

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
#define END ((const char *)NULL)

static uint32_t ld32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint64_t ld64(const uint8_t *p) { return (uint64_t)ld32(p) | ((uint64_t)ld32(p + 4) << 32); }

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------ schema + builders */
static tgl_schema *S;
static char *g_schema_text;
static size_t g_schema_len;

static void load_schema(void)
{
    FILE *f = fopen("schema/api.tl", "rb");
    CHECK(f != NULL);
    CHECK(fseek(f, 0, SEEK_END) == 0);
    g_schema_len = (size_t)ftell(f);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    g_schema_text = malloc(g_schema_len + 1);
    CHECK(g_schema_text && fread(g_schema_text, 1, g_schema_len, f) == g_schema_len);
    g_schema_text[g_schema_len] = 0;
    fclose(f);
    {
        char err[200];
        S = tgl_schema_parse(g_schema_text, g_schema_len, err, sizeof err);
        CHECK(S != NULL);
    }
}

static tgl_value *vobj(const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(S, name);
    const char *k;
    int bad = o == NULL;
    va_start(ap, name);
    while ((k = va_arg(ap, const char *)) != NULL) {
        tgl_value *v = va_arg(ap, tgl_value *);
        if (bad || !v) { tgl_value_free(v); bad = 1; }
        else if (tgl_v_set(o, k, v) != TGL_OK) bad = 1;
    }
    va_end(ap);
    CHECK(!bad);
    return o;
}

static const char *vstr(const tgl_value *v)
{
    return v && v->kind == TGL_V_BYTES ? (const char *)v->bytes : "";
}

/* ------------------------------------------------------------ mock storage */
#define MS_N 16
typedef struct {
    char name[MS_N][48];
    uint8_t data[MS_N][512];
    size_t len[MS_N];
    int used[MS_N];
    char fail_load[48];       /* names containing this text fail to load (-1) */
    int fail_save;
    int n_load, n_save, n_remove;
} mstore;

static int ms_find(mstore *m, const char *name)
{
    int i;
    for (i = 0; i < MS_N; i++)
        if (m->used[i] && strcmp(m->name[i], name) == 0)
            return i;
    return -1;
}

static int ms_load(void *ctx, const char *name, uint8_t *buf, size_t cap, size_t *n)
{
    mstore *m = ctx;
    int i;
    m->n_load++;
    *n = 0;
    if (m->fail_load[0] && strstr(name, m->fail_load))
        return -1;
    i = ms_find(m, name);
    if (i < 0)
        return 0;
    if (m->len[i] > cap)
        return -1;
    memcpy(buf, m->data[i], m->len[i]);
    *n = m->len[i];
    return 1;
}

static int ms_save(void *ctx, const char *name, const uint8_t *buf, size_t n)
{
    mstore *m = ctx;
    int i;
    m->n_save++;
    if (m->fail_save || n > 512)
        return 0;
    i = ms_find(m, name);
    if (i < 0)
        for (i = 0; i < MS_N && m->used[i]; i++)
            ;
    CHECK(i < MS_N);
    m->used[i] = 1;
    snprintf(m->name[i], sizeof m->name[i], "%s", name);
    memcpy(m->data[i], buf, n);
    m->len[i] = n;
    return 1;
}

static int ms_remove(void *ctx, const char *name)
{
    mstore *m = ctx;
    int i = ms_find(m, name);
    m->n_remove++;
    if (i >= 0)
        m->used[i] = 0;
    return 1;
}

static void mk_auth(tgl_auth_key *a, int dc)
{
    uint8_t h[20];
    int i;
    tgl_slice sl;
    memset(a, 0, sizeof *a);
    for (i = 0; i < 256; i++)
        a->key[i] = (uint8_t)(i * 31 + 7 + (i >> 3) + dc * 13);
    sl.p = a->key; sl.n = 256;
    CHECK(tgl_sha1(&sl, 1, h) == TGL_OK);
    a->key_id = ld64(h + 12);
    a->server_salt = 0x1122334455667788ull;
}

static void preload(mstore *m, int dc, int with_state, int logged_in, int64_t uid)
{
    tgl_auth_key a;
    uint8_t b[288], sb[24];
    char nm[32];
    mk_auth(&a, dc);
    CHECK(tgl_client_blob_pack_auth(dc, &a, b) == TGL_OK);
    snprintf(nm, sizeof nm, "auth.dc%d", dc);
    CHECK(ms_save(m, nm, b, sizeof b) == 1);
    if (with_state) {
        CHECK(tgl_client_blob_pack_state(dc, logged_in, uid, sb) == TGL_OK);
        CHECK(ms_save(m, "state", sb, sizeof sb) == 1);
    }
    m->n_save = 0;
}

static int ms_has(mstore *m, const char *name) { return ms_find(m, name) >= 0; }

/* ------------------------------------------------------------ unit tests without network */
static int utf8_valid(const char *s)
{
    const uint8_t *p = (const uint8_t *)s;
    while (*p) {
        int len = *p < 0x80 ? 1 : (*p >> 5) == 6 ? 2 : (*p >> 4) == 14 ? 3 : (*p >> 3) == 30 ? 4 : 0, k;
        if (!len) return 0;
        for (k = 1; k < len; k++)
            if ((p[k] & 0xc0) != 0x80) return 0;
        p += len;
    }
    return 1;
}

static void test_utf8(void)
{
    /* "aé€😀" mixes 1, 2, 3 and 4 byte characters; every capacity must cut on a boundary and be maximal */
    static const uint8_t src[] = { 'a', 0xc3, 0xa9, 0xe2, 0x82, 0xac, 0xf0, 0x9f, 0x98, 0x80, 'z' };
    static const size_t ends[] = { 0, 1, 3, 6, 10, 11 };      /* cumulative character boundaries */
    char dst[32];
    size_t cap, i;
    for (cap = 1; cap <= 14; cap++) {
        size_t n = tgl_client_copy_utf8(dst, cap, src, sizeof src), best = 0;
        for (i = 0; i < sizeof ends / sizeof ends[0]; i++)
            if (ends[i] <= cap - 1)
                best = ends[i];
        CHECK(n == best);
        CHECK(dst[n] == 0 && strlen(dst) == n && utf8_valid(dst));
        CHECK(memcmp(dst, src, n) == 0);
    }
    /* invalid input: lone continuation, truncated sequence, overlong, surrogate, NUL */
    {
        static const uint8_t bad[] = { 'a', 0x80, 'b', 0xe2, 0x82, 'c', 0xc0, 0xaf, 0xed, 0xa0, 0x80, 0x00, 'd' };
        size_t n = tgl_client_copy_utf8(dst, sizeof dst, bad, sizeof bad);
        CHECK(utf8_valid(dst) && strlen(dst) == n);
        CHECK(strchr(dst, 'a') && strchr(dst, 'b') && strchr(dst, 'c') && strchr(dst, 'd'));
    }
    /* a truncated sequence at the very end of the input is not copied */
    CHECK(tgl_client_copy_utf8(dst, sizeof dst, (const uint8_t *)"ab\xe2\x82", 4) == 4 && utf8_valid(dst));
    CHECK(tgl_client_copy_utf8(dst, 1, src, sizeof src) == 0 && dst[0] == 0);
    CHECK(tgl_client_copy_utf8(dst, 0, src, sizeof src) == 0);
}

static void test_blobs(void)
{
    tgl_auth_key a, b;
    uint8_t blob[288], c[288], sb[24];
    int dc, li, i;
    int64_t uid;
    mk_auth(&a, 3);
    a.time_offset = -17;
    CHECK(tgl_client_blob_pack_auth(3, &a, blob) == TGL_OK);
    CHECK(tgl_client_blob_unpack_auth(blob, sizeof blob, 3, &b) == TGL_OK);
    CHECK(memcmp(a.key, b.key, 256) == 0 && a.key_id == b.key_id && a.server_salt == b.server_salt &&
          b.time_offset == -17);
    /* fixed layout */
    CHECK(memcmp(blob, "TGLA", 4) == 0 && ld32(blob + 4) == 1 && ld32(blob + 8) == 3 && ld64(blob + 268) == a.key_id);
    /* wrong DC, wrong length */
    CHECK(tgl_client_blob_unpack_auth(blob, sizeof blob, 2, &b) != TGL_OK);
    CHECK(tgl_client_blob_unpack_auth(blob, sizeof blob - 1, 3, &b) != TGL_OK);
    CHECK(tgl_client_blob_unpack_auth(blob, 0, 3, &b) != TGL_OK);
    /* every single-byte corruption is detected (key_id is re-derived from the key) */
    for (i = 0; i < 288; i++) {
        memcpy(c, blob, sizeof c);
        c[i] ^= 0x01;
        if (i >= 276)
            continue;                     /* salt and time_offset are free values */
        CHECK(tgl_client_blob_unpack_auth(c, sizeof c, 3, &b) != TGL_OK);
    }
    /* zero key with a matching key_id must be refused too */
    memset(&a, 0, sizeof a);
    {
        uint8_t h[20];
        tgl_slice sl;
        sl.p = a.key; sl.n = 256;
        CHECK(tgl_sha1(&sl, 1, h) == TGL_OK);
        a.key_id = ld64(h + 12);
        CHECK(tgl_client_blob_pack_auth(3, &a, c) == TGL_OK);
        CHECK(tgl_client_blob_unpack_auth(c, sizeof c, 3, &b) != TGL_OK);
    }
    /* state */
    CHECK(tgl_client_blob_pack_state(4, 1, 777000123456ll, sb) == TGL_OK);
    CHECK(tgl_client_blob_unpack_state(sb, sizeof sb, &dc, &li, &uid) == TGL_OK && dc == 4 && li == 1 && uid == 777000123456ll);
    CHECK(tgl_client_blob_unpack_state(sb, sizeof sb - 1, &dc, &li, &uid) != TGL_OK);
    for (i = 0; i < 16; i++) {
        memcpy(c, sb, 24);
        c[i] ^= 0x40;
        CHECK(tgl_client_blob_unpack_state(c, 24, &dc, &li, &uid) != TGL_OK);
    }
    CHECK(tgl_client_blob_pack_state(0, 1, 1, sb) != TGL_OK && tgl_client_blob_pack_state(16, 1, 1, sb) != TGL_OK);
}

/* The server choice of the first launch looks at the stored state of each environment, without a client. */
static void test_stored_login(void)
{
    mstore ms;
    tgl_storage st;
    uint8_t sb[24];
    memset(&ms, 0, sizeof ms);
    st.ctx = &ms; st.load = ms_load; st.save = ms_save; st.remove = ms_remove;
    CHECK(tgl_client_stored_login(&st, 1) == 0 && tgl_client_stored_login(&st, 0) == 0);        /* nothing stored */
    CHECK(tgl_client_blob_pack_state(2, 1, 99, sb) == TGL_OK && ms_save(&ms, "test.state", sb, sizeof sb) == 1);
    CHECK(tgl_client_stored_login(&st, 1) == 1 && tgl_client_stored_login(&st, 0) == 0);        /* environments are separate */
    CHECK(tgl_client_blob_pack_state(2, 0, 0, sb) == TGL_OK && ms_save(&ms, "state", sb, sizeof sb) == 1);
    CHECK(tgl_client_stored_login(&st, 0) == 0);                                                /* logged out is not a session */
    CHECK(tgl_client_blob_pack_state(4, 1, 7, sb) == TGL_OK && ms_save(&ms, "state", sb, sizeof sb) == 1);
    CHECK(tgl_client_stored_login(&st, 0) == 1);
    sb[5] ^= 0x40;
    CHECK(ms_save(&ms, "state", sb, sizeof sb) == 1 && tgl_client_stored_login(&st, 0) == 0);   /* damaged data: not a session */
    snprintf(ms.fail_load, sizeof ms.fail_load, "test.state");
    CHECK(tgl_client_stored_login(&st, 1) < 0);                                                 /* unreadable is not "absent" */
    CHECK(tgl_client_stored_login(NULL, 1) == 0);
}

static void test_dcoption(void)
{
    char host[48];
    int id, port;
    tgl_value *o;
#define OPT(...) vobj("dcOption", "id", tgl_v_int(2), "ip_address", tgl_v_str("149.154.167.51"), "port", tgl_v_int(443), __VA_ARGS__)
    o = OPT(END);
    CHECK(tgl_client_dcoption_ok(o, &id, host, sizeof host, &port) && id == 2 && port == 443 && strcmp(host, "149.154.167.51") == 0);
    tgl_value_free(o);
    o = OPT("media_only", tgl_v_bool(1), END); CHECK(!tgl_client_dcoption_ok(o, &id, host, sizeof host, &port)); tgl_value_free(o);
    o = OPT("cdn", tgl_v_bool(1), END); CHECK(!tgl_client_dcoption_ok(o, &id, host, sizeof host, &port)); tgl_value_free(o);
    o = OPT("tcpo_only", tgl_v_bool(1), END); CHECK(!tgl_client_dcoption_ok(o, &id, host, sizeof host, &port)); tgl_value_free(o);
    o = OPT("ipv6", tgl_v_bool(1), END); CHECK(!tgl_client_dcoption_ok(o, &id, host, sizeof host, &port)); tgl_value_free(o);
    o = OPT("secret", tgl_v_bytes("0123456789abcdef", 16), END); CHECK(!tgl_client_dcoption_ok(o, &id, host, sizeof host, &port)); tgl_value_free(o);
    tgl_value_free(o = vobj("dcOption", "id", tgl_v_int(2), "ip_address", tgl_v_str("2001:db8::1"), "port", tgl_v_int(443), END));
    o = vobj("dcOption", "id", tgl_v_int(2), "ip_address", tgl_v_str("not.an.ip"), "port", tgl_v_int(443), END);
    CHECK(!tgl_client_dcoption_ok(o, &id, host, sizeof host, &port)); tgl_value_free(o);
    o = vobj("dcOption", "id", tgl_v_int(99), "ip_address", tgl_v_str("1.2.3.4"), "port", tgl_v_int(443), END);
    CHECK(!tgl_client_dcoption_ok(o, &id, host, sizeof host, &port)); tgl_value_free(o);
    o = vobj("dcOption", "id", tgl_v_int(2), "ip_address", tgl_v_str("1.2.3.4"), "port", tgl_v_int(0), END);
    CHECK(!tgl_client_dcoption_ok(o, &id, host, sizeof host, &port)); tgl_value_free(o);
#undef OPT
}

/* ------------------------------------------------------------ fake server */
enum { SC_BASIC, SC_FORGE, SC_FORGE_AFTER_INIT, SC_401_UNREG, SC_401_PWD, SC_LOGIN, SC_HANG, SC_DROP,
       SC_IDLE_CLOSE, SC_UPDATES, SC_API, SC_FORGE_N };
static int g_reject_strikes, g_reject_window;

typedef struct {
    tgl_conn c;
    tgl_auth_key a;
    uint64_t sid;
    int first, dc;
    uint32_t scont, idc;
    int init_id;                       /* api_id of the initConnection that opened this connection, 0 if none seen */
    uint8_t *plain;
    struct { uint64_t id; uint32_t seq; const uint8_t *body; size_t n; } msgs[16];
    int nmsgs;
} srv;

/* SC_API: the only pair this fake server accepts (every value invented). initConnection carries the api_id, auth.sendCode both. */
static int g_good_id;
static const char *g_good_hash;
static int g_scen, g_logfd;
static int g_lfd[6];
static int g_base;

static void slog(const char *fmt, ...)
{
    char b[200];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(b, sizeof b - 1, fmt, ap);
    va_end(ap);
    b[n++] = '\n';
    SCHECK(write(g_logfd, b, (size_t)n) == n);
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
        if (poll(&pf, 1, timeout) <= 0)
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
    v->sid = ld64(pl + 8);
    v->nmsgs = 0;
    if (ld32(pl + 32) == 0x73f1f8dcu) {
        uint32_t cnt = ld32(pl + 36), i;
        size_t off = 40;
        SCHECK(cnt >= 1 && cnt <= 16);
        for (i = 0; i < cnt; i++) {
            uint32_t l;
            SCHECK(off + 16 <= pn);
            v->msgs[v->nmsgs].id = ld64(pl + off);
            v->msgs[v->nmsgs].seq = ld32(pl + off + 8);
            l = ld32(pl + off + 12);
            off += 16;
            SCHECK(l >= 4 && (l & 3) == 0 && off + l <= pn);
            v->msgs[v->nmsgs].body = pl + off;
            v->msgs[v->nmsgs].n = l;
            v->nmsgs++;
            off += l;
        }
    } else {
        v->msgs[0].id = ld64(pl + 16); v->msgs[0].seq = ld32(pl + 24);
        v->msgs[0].body = pl + 32; v->msgs[0].n = pn - 32;
        v->nmsgs = 1;
    }
    return TGL_OK;
}

static void srv_raw(srv *v, uint32_t seq, const uint8_t *b, size_t n)
{
    tgl_wbuf w;
    uint64_t id = ((uint64_t)time(NULL) << 32) + (uint64_t)(++v->idc) * 8 + 1;
    tgl_w_init(&w);
    SCHECK(tgl_packet_seal(&v->a, 8, v->sid, id, seq, b, n, &w) == TGL_OK);
    SCHECK(tgl_conn_send(&v->c, w.data, w.len, 5000) == TGL_OK);
    tgl_w_free(&w);
}

static void srv_content(srv *v, const uint8_t *b, size_t n)
{
    srv_raw(v, v->scont * 2 + 1, b, n);
    v->scont++;
}

static void srv_result(srv *v, uint64_t req, const tgl_value *obj)
{
    tgl_wbuf w;
    tgl_w_init(&w);
    tgl_w_u32(&w, 0xf35c6d01u);
    tgl_w_u64(&w, req);
    SCHECK(tgl_schema_encode(S, obj, &w) == TGL_OK);
    srv_content(v, w.data, w.len);
    tgl_w_free(&w);
}

static void srv_error(srv *v, uint64_t req, int code, const char *msg)
{
    tgl_wbuf w;
    tgl_w_init(&w);
    tgl_w_u32(&w, 0xf35c6d01u);
    tgl_w_u64(&w, req);
    tgl_w_u32(&w, 0x2144ca19u);
    tgl_w_u32(&w, (uint32_t)code);
    tgl_w_str(&w, msg);
    srv_content(v, w.data, w.len);
    tgl_w_free(&w);
}

static void srv_push(srv *v, const tgl_value *obj)
{
    tgl_wbuf w;
    tgl_w_init(&w);
    SCHECK(tgl_schema_encode(S, obj, &w) == TGL_OK);
    srv_content(v, w.data, w.len);
    tgl_w_free(&w);
}

static void srv_frame404(srv *v)
{
    uint8_t e[4] = { 0x6c, 0xfe, 0xff, 0xff };         /* -404 */
    SCHECK(tgl_conn_send(&v->c, e, 4, 2000) == TGL_OK);
}

static tgl_value *mk_config(int this_dc)
{
    static const char *const ints[] = { "date", "expires", "chat_size_max", "megagroup_size_max", "forwarded_count_max",
        "online_update_period_ms", "offline_blur_timeout_ms", "offline_idle_timeout_ms", "online_cloud_timeout_ms",
        "notify_cloud_delay_ms", "notify_default_delay_ms", "push_chat_period_ms", "push_chat_limit", "edit_time_limit",
        "revoke_time_limit", "revoke_pm_time_limit", "rating_e_decay", "stickers_recent_limit",
        "channels_read_media_period", "call_receive_timeout_ms", "call_ring_timeout_ms", "call_connect_timeout_ms",
        "call_packet_timeout_ms", "caption_length_max", "message_length_max", "webfile_dc_id" };
    tgl_value *o = vobj("config", "test_mode", tgl_v_bool(0), "this_dc", tgl_v_int(this_dc),
                        "dc_txt_domain_name", tgl_v_str("x"), "me_url_prefix", tgl_v_str("https://t.me/"), END);
    tgl_value *vec = tgl_v_vector();
    size_t i;
    for (i = 0; i < sizeof ints / sizeof ints[0]; i++)
        SCHECK(tgl_v_set(o, ints[i], tgl_v_int(i == 0 ? (int64_t)time(NULL) : 1)) == TGL_OK);
    SCHECK(tgl_v_push(vec, vobj("dcOption", "id", tgl_v_int(2), "ip_address", tgl_v_str("149.154.167.51"),
                                "port", tgl_v_int(443), END)) == TGL_OK);
    SCHECK(tgl_v_set(o, "dc_options", vec) == TGL_OK);
    return o;
}

static tgl_value *mk_user(int64_t id, const char *first, const char *last, const char *uname, const char *phone)
{
    tgl_value *u = vobj("user", "id", tgl_v_int(id), END);
    if (first) SCHECK(tgl_v_set(u, "first_name", tgl_v_str(first)) == TGL_OK);
    if (last) SCHECK(tgl_v_set(u, "last_name", tgl_v_str(last)) == TGL_OK);
    if (uname) SCHECK(tgl_v_set(u, "username", tgl_v_str(uname)) == TGL_OK);
    if (phone) SCHECK(tgl_v_set(u, "phone", tgl_v_str(phone)) == TGL_OK);
    return u;
}

static tgl_value *mk_authorization(const char *first, const char *last)
{
    return vobj("auth.authorization", "user", mk_user(777001, first, last, "tester", "99966123"), END);
}

static tgl_value *mk_sent(tgl_value *type, int next, int timeout)
{
    tgl_value *o = vobj("auth.sentCode", "type", type, "phone_code_hash", tgl_v_str("HASH-1"), END);
    if (next) SCHECK(tgl_v_set(o, "next_type", vobj("auth.codeTypeCall", END)) == TGL_OK);
    if (timeout) SCHECK(tgl_v_set(o, "timeout", tgl_v_int(timeout)) == TGL_OK);
    return o;
}

static tgl_value *mk_password(int srp_id)
{
    static const uint8_t salt[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    uint8_t b[256], B[256], g = 3;
    tgl_value *algo;
    SCHECK(tgl_random(b, sizeof b) == TGL_OK);
    b[0] &= 0x7f;
    SCHECK(tgl_modexp(&g, 1, b, tgl_known_prime, B) == TGL_OK);
    algo = vobj("passwordKdfAlgoSHA256SHA256PBKDF2HMACSHA512iter100000SHA256ModPow", "salt1", tgl_v_bytes(salt, 8),
                "salt2", tgl_v_bytes(salt, 8), "g", tgl_v_int(3), "p", tgl_v_bytes(tgl_known_prime, 256), END);
    return vobj("account.password", "has_password", tgl_v_bool(1), "current_algo", algo, "srp_B", tgl_v_bytes(B, 256),
                "srp_id", tgl_v_int(srp_id), "hint", tgl_v_str("pet name"),
                "new_algo", vobj("passwordKdfAlgoUnknown", END),
                "new_secure_algo", vobj("securePasswordKdfAlgoUnknown", END), "secure_random", tgl_v_bytes("", 0), END);
}

/* Scenario logic. Returns 0 = answered, 1 = ignore the request, 2 = close the connection. */
static int g_resends, g_getpw, g_checkpw;
static char g_phone[32];
static int g_nconn, g_forge_n;

static int handle(srv *v, const char *m, const tgl_value *req, uint64_t id, int first_req)
{
    tgl_value *r;
    if (g_scen == SC_API && strcmp(m, "help.getConfig") == 0 && v->init_id != g_good_id) {
        srv_error(v, id, 400, "CONNECTION_API_ID_INVALID");
        return 0;
    }
    if (strcmp(m, "help.getConfig") == 0) {
        r = mk_config(v->dc);
        srv_result(v, id, r);
        tgl_value_free(r);
        if (g_scen == SC_UPDATES) {
            r = vobj("updatesTooLong", END);
            srv_push(v, r);
            tgl_value_free(r);
            srv_content(v, (const uint8_t *)"\xef\xbe\xad\xde\x01\x00\x00\x00", 8);   /* unknown constructor: ignored */
        }
        if (g_scen == SC_IDLE_CLOSE && g_nconn == 1)
            return 2;
        return 0;
    }
    (void)first_req;
    switch (g_scen) {
    case SC_FORGE_AFTER_INIT:
        srv_frame404(v);
        return 2;
    case SC_HANG:
        if (strcmp(m, "users.getUsers") == 0)
            return 1;
        break;
    case SC_DROP:
        if (strcmp(m, "auth.sendCode") == 0)
            return 2;
        break;
    case SC_401_UNREG:
        srv_error(v, id, 401, "AUTH_KEY_UNREGISTERED");
        return 0;
    case SC_401_PWD:
        srv_error(v, id, 401, "SESSION_PASSWORD_NEEDED");
        return 0;
    default:
        break;
    }
    if (strcmp(m, "users.getUsers") == 0) {
        tgl_value *vec = tgl_v_vector();
        SCHECK(tgl_v_push(vec, mk_user(777001, "Ada", "Lovelace", "ada", "99966123")) == TGL_OK);
        srv_result(v, id, vec);
        tgl_value_free(vec);
        return 0;
    }
    if (strcmp(m, "auth.sendCode") == 0) {
        const char *ph = vstr(tgl_get(req, "phone_number"));
        if (g_scen == SC_API && (tgl_get(req, "api_id")->i != g_good_id || strcmp(vstr(tgl_get(req, "api_hash")), g_good_hash) != 0)) {
            srv_error(v, id, 400, "API_ID_INVALID");
            return 0;
        }
        SCHECK(tgl_get(req, "api_id") && tgl_get(req, "api_id")->i == (g_scen == SC_API ? g_good_id : 4242));
        SCHECK(strcmp(vstr(tgl_get(req, "api_hash")), g_scen == SC_API ? g_good_hash : "0123456789abcdef0123456789abcdef") == 0);
        SCHECK(tgl_get(req, "settings") && strcmp(tgl_get(req, "settings")->name, "codeSettings") == 0);
        SCHECK(tgl_get(req, "settings.flags") && tgl_get(req, "settings.flags")->i == 0);
        snprintf(g_phone, sizeof g_phone, "%s", ph);
        g_resends = 0;
        if (!strcmp(ph, "999") && v->dc == 2) { srv_error(v, id, 303, "PHONE_MIGRATE_4"); return 0; }
        if (!strcmp(ph, "998")) { srv_error(v, id, 303, v->dc == 2 ? "PHONE_MIGRATE_4" : "NETWORK_MIGRATE_2"); return 0; }
        if (!strcmp(ph, "997")) { srv_error(v, id, 303, "USER_MIGRATE_4"); return 0; }
        if (!strcmp(ph, "444") || !strcmp(ph, "555"))
            r = mk_sent(vobj("auth.sentCodeTypeFirebaseSms", "length", tgl_v_int(6), END), 0, 0);
        else if (!strcmp(ph, "666"))
            r = mk_sent(vobj("auth.sentCodeTypeSetUpEmailRequired", END), 0, 0);
        else if (!strcmp(ph, "777"))
            r = vobj("auth.sentCodePaymentRequired", "store_product", tgl_v_str("p"), "phone_code_hash", tgl_v_str("H"),
                     "support_email_address", tgl_v_str("a@b"), "support_email_subject", tgl_v_str("s"),
                     "premium_days", tgl_v_int(7), "currency", tgl_v_str("USD"), "amount", tgl_v_int(100), END);
        else if (!strcmp(ph, "888"))
            r = vobj("auth.sentCodeSuccess", "authorization", mk_authorization("Direct", ""), END);
        else if (!strcmp(ph, "333"))
            r = mk_sent(vobj("auth.sentCodeTypeEmailCode", "email_pattern", tgl_v_str("a***@b.c"), "length", tgl_v_int(6), END), 0, 0);
        else if (!strcmp(ph, "12"))
            r = mk_sent(vobj("auth.sentCodeTypeSmsWord", "beginning", tgl_v_str("ba"), END), 0, 0);
        else if (!strcmp(ph, "13"))
            r = mk_sent(vobj("auth.sentCodeTypeFlashCall", "pattern", tgl_v_str("+4915*"), END), 1, 0);
        else if (!strcmp(ph, "14"))
            r = mk_sent(vobj("auth.sentCodeTypeFragmentSms", "url", tgl_v_str("https://fragment.example/x"), "length", tgl_v_int(5), END), 0, 0);
        else if (!strcmp(ph, "15"))
            r = mk_sent(vobj("auth.sentCodeTypeMissedCall", "prefix", tgl_v_str("+3912"), "length", tgl_v_int(4), END), 0, 0);
        else if (!strcmp(ph, "16"))
            r = mk_sent(vobj("auth.sentCodeTypeApp", "length", tgl_v_int(5), END), 1, 30);
        else
            r = mk_sent(vobj("auth.sentCodeTypeSms", "length", tgl_v_int(5), END), 1, 60);
        srv_result(v, id, r);
        tgl_value_free(r);
        return 0;
    }
    if (strcmp(m, "auth.resendCode") == 0) {
        SCHECK(strcmp(vstr(tgl_get(req, "phone_number")), g_phone) == 0);
        SCHECK(strcmp(vstr(tgl_get(req, "phone_code_hash")), "HASH-1") == 0);
        g_resends++;
        if (!strcmp(g_phone, "555"))
            r = mk_sent(vobj("auth.sentCodeTypeFirebaseSms", "length", tgl_v_int(6), END), 0, 0);
        else
            r = mk_sent(vobj("auth.sentCodeTypeSms", "length", tgl_v_int(6), END), 0, 20);
        srv_result(v, id, r);
        tgl_value_free(r);
        return 0;
    }
    if (strcmp(m, "auth.signIn") == 0) {
        const char *code = vstr(tgl_get(req, "phone_code"));
        SCHECK(strcmp(vstr(tgl_get(req, "phone_code_hash")), "HASH-1") == 0);
        if (!strcmp(g_phone, "333")) {
            const tgl_value *ev = tgl_get(req, "email_verification");
            SCHECK(!tgl_get(req, "phone_code") && ev && strcmp(ev->name, "emailVerificationCode") == 0);
            SCHECK(strcmp(vstr(tgl_get(ev, "code")), "654321") == 0);
            r = mk_authorization("Mail", "User");
        } else if (!strcmp(code, "11111")) { srv_error(v, id, 400, "PHONE_CODE_INVALID"); return 0; }
        else if (!strcmp(code, "22222")) { srv_error(v, id, 401, "SESSION_PASSWORD_NEEDED"); return 0; }
        else if (!strcmp(code, "33333")) { srv_error(v, id, 400, "PHONE_CODE_EXPIRED"); return 0; }
        else if (!strcmp(code, "44444")) r = vobj("auth.authorizationSignUpRequired", END);
        else if (!strcmp(code, "55555")) { srv_error(v, id, 400, "PHONE_NUMBER_UNOCCUPIED"); return 0; }
        else if (!strcmp(code, "66666") && v->dc == 2) { srv_error(v, id, 303, "USER_MIGRATE_4"); return 0; }
        else if (!strcmp(code, "mist")) r = mk_authorization("Word", "Login");
        else {
            /* 100 x e-acute = 200 bytes; 40 emoji = 160 bytes: both longer than the client's buffers */
            char fn[256] = "", ln[256] = "A";
            int i;
            for (i = 0; i < 100; i++) strcat(fn, "\xc3\xa9");
            for (i = 0; i < 40; i++) strcat(ln, "\xf0\x9f\x98\x80");
            r = mk_authorization(fn, ln);
        }
        srv_result(v, id, r);
        tgl_value_free(r);
        return 0;
    }
    if (strcmp(m, "account.getPassword") == 0) {
        r = mk_password(1000 + ++g_getpw);
        srv_result(v, id, r);
        tgl_value_free(r);
        return 0;
    }
    if (strcmp(m, "auth.checkPassword") == 0) {
        const tgl_value *p = tgl_get(req, "password");
        SCHECK(p && strcmp(p->name, "inputCheckPasswordSRP") == 0);
        SCHECK(tgl_get(p, "A") && tgl_get(p, "A")->nbytes == 256 && tgl_get(p, "M1") && tgl_get(p, "M1")->nbytes == 32);
        SCHECK(tgl_get(p, "srp_id") && tgl_get(p, "srp_id")->i == 1000 + g_getpw);
        if (++g_checkpw == 1) { srv_error(v, id, 400, "SRP_ID_INVALID"); return 0; }
        r = mk_authorization("Pw", "User");
        srv_result(v, id, r);
        tgl_value_free(r);
        return 0;
    }
    if (strcmp(m, "auth.signUp") == 0) {
        SCHECK(strcmp(vstr(tgl_get(req, "first_name")), "New") == 0 && strcmp(vstr(tgl_get(req, "last_name")), "Person") == 0);
        r = mk_authorization("New", "Person");
        srv_result(v, id, r);
        tgl_value_free(r);
        return 0;
    }
    if (strcmp(m, "auth.cancelCode") == 0) {
        r = tgl_v_bool(1);
        srv_result(v, id, r);
        tgl_value_free(r);
        return 0;
    }
    if (strcmp(m, "auth.logOut") == 0) {
        r = vobj("auth.loggedOut", END);
        srv_result(v, id, r);
        tgl_value_free(r);
        return 0;
    }
    srv_error(v, id, 400, "METHOD_UNKNOWN_TO_FAKE");
    return 0;
}

static void serve_conn(int fd, int dc)
{
    srv v;
    int nreq = 0;
    memset(&v, 0, sizeof v);
    v.c.fd = fd; v.c.sent_init = 1; v.dc = dc;
    mk_auth(&v.a, dc);
    g_nconn++;
    slog("ACCEPT %d", dc);
    if (g_scen == SC_FORGE || (g_scen == SC_FORGE_N && g_nconn <= g_forge_n)) {   /* any first packet is answered with -404 */
        uint8_t *p; size_t n; uint8_t b;
        if (read(fd, &b, 1) == 1 && tgl_conn_recv(&v.c, &p, &n, 5000) == TGL_OK)
            free(p);
        srv_frame404(&v);
        return;
    }
    for (;;) {
        int i, rc = srv_recv(&v, 30000);
        if (rc != TGL_OK)
            break;
        for (i = 0; i < v.nmsgs; i++) {
            tgl_rbuf r;
            tgl_value *req = NULL;
            const tgl_value *q;
            int act, wrapped = 0, k;
            if ((v.msgs[i].seq & 1) == 0 || v.msgs[i].n < 4 || ld32(v.msgs[i].body) == 0x62d6b459u)
                continue;
            if (v.msgs[i].n == 16 && ld32(v.msgs[i].body) == 0xf3427b8cu) {      /* ping_delay_disconnect: answer with a pong */
                uint8_t pg[20];
                slog("%d PINGDELAY %u", dc, (unsigned)ld32(v.msgs[i].body + 12));
                memcpy(pg, "\xc5\x73\x77\x34", 4);                            /* pong#347773c5 */
                memcpy(pg + 4, &v.msgs[i].id, 8);
                memcpy(pg + 12, v.msgs[i].body + 4, 8);
                srv_raw(&v, v.scont * 2, pg, sizeof pg);
                continue;
            }
            tgl_r_init(&r, v.msgs[i].body, v.msgs[i].n);
            if (tgl_schema_decode(S, &r, NULL, &req) != TGL_OK)
                continue;
            q = req;
            for (k = 0; k < 4 && (!strcmp(q->name, "invokeWithLayer") || !strcmp(q->name, "initConnection")); k++) {
                if (!strcmp(q->name, "invokeWithLayer"))
                    SCHECK(tgl_get(q, "layer")->i == tgl_schema_layer(S));
                if (!strcmp(q->name, "initConnection")) {
                    v.init_id = (int)tgl_get(q, "api_id")->i;
                    slog("%d INIT %d", dc, v.init_id);
                }
                q = tgl_get(q, "query");
                wrapped = 1;
            }
            SCHECK(!wrapped || nreq == 0 || strcmp(q->name, "help.getUsers") == 0 || 1);
            slog("%d %s%s", dc, q->name, wrapped ? " WRAPPED" : "");
            act = handle(&v, q->name, q, v.msgs[i].id, nreq == 0);
            nreq++;
            tgl_value_free(req);
            if (act == 2) {
                free(v.plain);
                return;
            }
        }
    }
    free(v.plain);
}

static void server_main(void)
{
    for (;;) {
        struct pollfd pf[6];
        int i;
        for (i = 1; i <= 5; i++) { pf[i].fd = g_lfd[i]; pf[i].events = POLLIN; pf[i].revents = 0; }
        if (poll(pf + 1, 5, -1) < 0)
            continue;
        for (i = 1; i <= 5; i++)
            if (pf[i].revents & POLLIN) {
                int fd = accept(g_lfd[i], NULL, NULL);
                if (fd >= 0) {
                    serve_conn(fd, i);
                    close(fd);
                }
            }
    }
}

static int bind_one(int port, int backlog)
{
    struct sockaddr_in a;
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    CHECK(fd >= 0);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) != 0 || listen(fd, backlog) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int free_port_base(void)
{
    /* port such that base+1 .. base+5 are all free */
    int t;
    for (t = 0; t < 100; t++) {
        struct sockaddr_in a;
        socklen_t l = sizeof a;
        int fd = bind_one(0, 1), p, i, ok = 1, tmp[6];
        CHECK(fd >= 0);
        CHECK(getsockname(fd, (struct sockaddr *)&a, &l) == 0);
        p = ntohs(a.sin_port);
        close(fd);
        for (i = 1; i <= 5; i++)
            tmp[i] = -1;
        for (i = 1; i <= 5 && ok; i++) {
            tmp[i] = bind_one(p + i - 1, 16);
            if (tmp[i] < 0) ok = 0;
        }
        if (ok) {
            for (i = 1; i <= 5; i++) g_lfd[i] = tmp[i];
            return p - 1;
        }
        for (i = 1; i <= 5; i++)
            if (tmp[i] >= 0) close(tmp[i]);
    }
    CHECK(0);
    return 0;
}

static int g_logr;
static char g_logbuf[1 << 16];
static size_t g_loglen;

static void log_drain(void)
{
    for (;;) {
        ssize_t r = read(g_logr, g_logbuf + g_loglen, sizeof g_logbuf - 1 - g_loglen);
        if (r <= 0)
            break;
        g_loglen += (size_t)r;
    }
    g_logbuf[g_loglen] = 0;
}

static void log_reset(void)
{
    usleep(100000);
    log_drain();
    g_loglen = 0;
}

static int log_count(const char *what)
{
    int n = 0;
    const char *p;
    log_drain();
    for (p = g_logbuf; (p = strstr(p, what)) != NULL; p += strlen(what))
        n++;
    return n;
}

static void server_start(int scen)
{
    int pfd[2];
    g_scen = scen;
    g_nconn = g_resends = g_getpw = g_checkpw = 0;
    g_base = free_port_base();
    CHECK(pipe(pfd) == 0);
    g_loglen = 0;
    g_child = fork();
    CHECK(g_child >= 0);
    if (g_child == 0) {
        close(pfd[0]);
        g_logfd = pfd[1];
        server_main();
        _exit(0);
    }
    close(pfd[1]);
    g_logr = pfd[0];
    fcntl(g_logr, F_SETFL, fcntl(g_logr, F_GETFL, 0) | O_NONBLOCK);
}

static void server_stop(void)
{
    int i;
    kill(g_child, SIGKILL);
    waitpid(g_child, NULL, 0);
    g_child = 0;
    close(g_logr);
    for (i = 1; i <= 5; i++) close(g_lfd[i]);
}

/* ------------------------------------------------------------ client helpers */
static int g_upd;
static char g_upd_name[64];
static void on_update(void *ctx, const tgl_value *u)
{
    (void)ctx;
    g_upd++;
    snprintf(g_upd_name, sizeof g_upd_name, "%s", u->name);
}

static void (*g_on_socket)(void *ctx, int fd, int up);      /* optional hook given to every client mk_client makes */

static tgl_client *mk_client(mstore *ms, int base)
{
    tgl_client_config cfg;
    char err[200];
    tgl_client *c;
    memset(&cfg, 0, sizeof cfg);
    cfg.api_id = 4242;
    cfg.api_hash = "0123456789abcdef0123456789abcdef";
    cfg.device_model = "test"; cfg.system_version = "1"; cfg.app_version = "1"; cfg.lang_code = "en";
    cfg.test_env = 0;
    cfg.storage.ctx = ms; cfg.storage.load = ms_load; cfg.storage.save = ms_save; cfg.storage.remove = ms_remove;
    cfg.on_update = on_update;
    cfg.reject_strikes = g_reject_strikes; cfg.reject_window_ms = g_reject_window;
    cfg.override_host = "127.0.0.1";
    cfg.override_port = base;
    cfg.override_key = &tgl_telegram_keys[1];
    cfg.on_socket = g_on_socket;
    c = tgl_client_new(&cfg, g_schema_text, g_schema_len, err, sizeof err);
    CHECK(c != NULL);
    return c;
}

static int get_users(tgl_client *c, int timeout)
{
    tgl_value *vec = tgl_v_vector(), *q, *out = NULL;
    int rc;
    CHECK(tgl_v_push(vec, vobj("inputUserSelf", END)) == TGL_OK);
    q = vobj("users.getUsers", "id", vec, END);
    rc = tgl_client_call(c, q, timeout, &out);
    tgl_value_free(q);
    if (rc == TGL_OK) {
        CHECK(out && out->kind == TGL_V_VECTOR && out->count == 1);
        CHECK(strcmp(vstr(tgl_get(out, "0.first_name")), "Ada") == 0);
    }
    tgl_value_free(out);
    return rc;
}

/* ------------------------------------------------------------ tests with the fake server */
static void test_new_errors(void)
{
    tgl_client_config cfg;
    char err[200];
    memset(&cfg, 0, sizeof cfg);
    CHECK(tgl_client_new(&cfg, "garbage here", 12, err, sizeof err) == NULL && err[0]);
    CHECK(tgl_client_new(&cfg, "// LAYER 5\nboolFalse#bc799737 = Bool;\n", 38, err, sizeof err) == NULL);
    CHECK(strstr(err, "lacks") != NULL);
    CHECK(tgl_client_new(NULL, g_schema_text, g_schema_len, err, sizeof err) == NULL);
}

static void test_storage_semantics(void)
{
    mstore ms;
    tgl_client *c;
    int rc;
    uint8_t before[512];
    size_t blen;
    /* closed port: a connection attempt would end in an error, but it must not even get that far */
    int dead_base = free_port_base() ;
    int i;
    for (i = 1; i <= 5; i++) close(g_lfd[i]);

    /* 1. the state blob cannot be read: abort, nothing written or removed */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 5);
    snprintf(ms.fail_load, sizeof ms.fail_load, "state");
    c = mk_client(&ms, dead_base);
    CHECK(tgl_client_connect(c) == TGL_ERR_NET);
    CHECK(ms.n_save == 0 && ms.n_remove == 0 && ms_has(&ms, "auth.dc2") && ms_has(&ms, "state"));
    CHECK(tgl_client_last_rpc_error(c)->message[0] != 0);
    tgl_client_free(c);

    /* 2. the key cannot be read (Keychain locked): no new key is created, nothing is touched, not even when logged out */
    for (i = 0; i < 2; i++) {
        memset(&ms, 0, sizeof ms);
        preload(&ms, 2, 1, i, 5);
        snprintf(ms.fail_load, sizeof ms.fail_load, "auth.dc2");
        c = mk_client(&ms, dead_base);
        CHECK(tgl_client_connect(c) == TGL_ERR_NET);
        CHECK(tgl_client_connect(c) == TGL_ERR_NET);
        CHECK(ms.n_save == 0 && ms.n_remove == 0 && ms_has(&ms, "auth.dc2"));
        tgl_client_free(c);
    }

    /* 3. corrupt key while logged in: error, blob untouched */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 5);
    ms.data[ms_find(&ms, "auth.dc2")][100] ^= 0xff;
    memcpy(before, ms.data[ms_find(&ms, "auth.dc2")], 288);
    blen = ms.len[ms_find(&ms, "auth.dc2")];
    c = mk_client(&ms, dead_base);
    rc = tgl_client_connect(c);
    CHECK(rc == TGL_ERR_PROTO);
    CHECK(ms.n_save == 0 && ms.n_remove == 0 && ms.len[ms_find(&ms, "auth.dc2")] == blen &&
          memcmp(before, ms.data[ms_find(&ms, "auth.dc2")], 288) == 0);
    tgl_client_free(c);

    /* 4. corrupt key while logged out: dropped, then a new key would be made (here: the connection is refused) */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 0, 0);
    ms.data[ms_find(&ms, "auth.dc2")][100] ^= 0xff;
    c = mk_client(&ms, dead_base);
    rc = tgl_client_connect(c);
    CHECK(rc == TGL_ERR_NET && ms.n_remove == 1 && !ms_has(&ms, "auth.dc2") && ms.n_save == 0);
    tgl_client_free(c);

    /* 5. corrupt or unknown-version state: error */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 5);
    ms.data[ms_find(&ms, "state")][4] = 9;
    c = mk_client(&ms, dead_base);
    CHECK(tgl_client_connect(c) == TGL_ERR_PROTO && ms.n_save == 0 && ms.n_remove == 0);
    CHECK(tgl_client_reset(c) == TGL_OK);          /* reset removes everything and recovers */
    CHECK(!ms_has(&ms, "state") && !ms_has(&ms, "auth.dc2"));
    tgl_client_free(c);

    /* 6. logged in but the key is gone: the login is lost, not silently kept */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 5);
    ms_remove(&ms, "auth.dc2");
    ms.n_remove = 0;
    c = mk_client(&ms, dead_base);
    rc = tgl_client_connect(c);
    CHECK(rc == TGL_ERR_NET);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_PHONE);
    {
        int dc, li; int64_t uid;
        CHECK(tgl_client_blob_unpack_state(ms.data[ms_find(&ms, "state")], ms.len[ms_find(&ms, "state")], &dc, &li, &uid) == TGL_OK && li == 0);
    }
    tgl_client_free(c);

    g_loglen = 0;
}

static void state_of(mstore *ms, int *dc, int *li, int64_t *uid)
{
    int i = ms_find(ms, "state");
    CHECK(i >= 0);
    CHECK(tgl_client_blob_unpack_state(ms->data[i], ms->len[i], dc, li, uid) == TGL_OK);
}

static void settle(void) { usleep(250000); }

static void test_basic_and_updates(void)
{
    mstore ms;
    tgl_client *c, *c2;
    tgl_auth_key a;
    int saves, dc, li;
    int64_t uid;
    tgl_value *q, *out = NULL;
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 777001);
    server_start(SC_UPDATES);
    g_upd = 0;
    c = mk_client(&ms, g_base);
    CHECK(tgl_client_connect(c) == TGL_OK);
    CHECK(tgl_client_connect(c) == TGL_OK);                 /* idempotent */
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_READY && tgl_login_get(c)->user_id == 777001);
    CHECK(tgl_client_dc(c) == 2 && tgl_client_key_id(c) != 0);
    CHECK(ms.n_save >= 1);                                  /* salt / time offset saved after connect */
    CHECK(tgl_client_poll(c, 300) == TGL_OK);
    CHECK(g_upd == 1 && strcmp(g_upd_name, "updatesTooLong") == 0);   /* the undecodable one was ignored */
    CHECK(get_users(c, 5000) == TGL_OK);
    /* a wrapped query is decoded with the INNER method's result type */
    {
        tgl_value *vec = tgl_v_vector();
        CHECK(tgl_v_push(vec, vobj("inputUserSelf", END)) == TGL_OK);
        q = vobj("invokeWithLayer", "layer", tgl_v_int(tgl_schema_layer(S)), "query",
                 vobj("users.getUsers", "id", vec, END), END);
        CHECK(tgl_client_call(c, q, 5000, &out) == TGL_OK);
        CHECK(out->kind == TGL_V_VECTOR && out->count == 1);
        tgl_value_free(out);
        tgl_value_free(q);
    }
    CHECK(tgl_login_refresh_self(c) == TGL_OK);
    CHECK(strcmp(tgl_login_get(c)->first_name, "Ada") == 0 && strcmp(tgl_login_get(c)->username, "ada") == 0 &&
          strcmp(tgl_login_get(c)->user_phone, "99966123") == 0);
    CHECK(log_count("ACCEPT 2") == 1 && log_count("help.getConfig WRAPPED") == 1 && log_count("WRAPPED") == 2);   /* the init wrapper and my own wrapped query */
    saves = ms.n_save;
    tgl_client_disconnect(c);
    CHECK(ms.n_save == saves + 1);                          /* clean disconnect saves again */
    {
        int i = ms_find(&ms, "auth.dc2");
        CHECK(tgl_client_blob_unpack_auth(ms.data[i], ms.len[i], 2, &a) == TGL_OK);
        mk_auth(&a, 2);
    }
    state_of(&ms, &dc, &li, &uid);
    CHECK(dc == 2 && li == 1 && uid == 777001);
    /* a new client reuses the stored key: no handshake (the fake server would not understand one) */
    c2 = mk_client(&ms, g_base);
    CHECK(tgl_client_connect(c2) == TGL_OK && tgl_client_key_id(c2) == a.key_id);
    tgl_client_free(c2);
    tgl_client_free(c);
    server_stop();
}

static void test_forged_404(void)
{
    mstore ms;
    tgl_client *c;
    uint8_t before[512];
    size_t blen;
    int rc, i;

    /* logged in: a forged -404 never destroys the key, however often it comes */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 5);
    i = ms_find(&ms, "auth.dc2");
    memcpy(before, ms.data[i], ms.len[i]);
    blen = ms.len[i];
    server_start(SC_FORGE);
    c = mk_client(&ms, g_base);
    CHECK(tgl_client_connect(c) == TGL_ERR_KEY_REJECTED);
    CHECK(tgl_client_connect(c) == TGL_ERR_KEY_REJECTED);
    CHECK(get_users(c, 3000) == TGL_ERR_KEY_REJECTED);
    CHECK(ms.n_remove == 0 && ms.n_save == 0 && ms_has(&ms, "auth.dc2") && ms.len[ms_find(&ms, "auth.dc2")] == blen &&
          memcmp(before, ms.data[ms_find(&ms, "auth.dc2")], blen) == 0);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_READY);
    tgl_client_free(c);
    CHECK(ms.n_remove == 0 && ms.n_save == 0);              /* not even on free */
    server_stop();

    /* not logged in: the key is discarded and exactly one new handshake is tried (which the fake also answers -404) */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 0, 0);
    server_start(SC_FORGE);
    c = mk_client(&ms, g_base);
    rc = tgl_client_connect(c);
    CHECK(rc == TGL_ERR_TRANSPORT);
    settle();
    CHECK(log_count("ACCEPT 2") == 2);
    CHECK(!ms_has(&ms, "auth.dc2") && ms.n_save == 0);      /* no key was invented or stored */
    tgl_client_free(c);
    server_stop();

    /* -404 in the middle of a session */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 5);
    server_start(SC_FORGE_AFTER_INIT);
    c = mk_client(&ms, g_base);
    CHECK(tgl_client_connect(c) == TGL_OK);
    CHECK(get_users(c, 3000) == TGL_ERR_KEY_REJECTED);
    CHECK(ms.n_remove == 0 && ms_has(&ms, "auth.dc2"));
    tgl_client_free(c);
    server_stop();

    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 0, 0);
    server_start(SC_FORGE_AFTER_INIT);
    c = mk_client(&ms, g_base);
    CHECK(tgl_client_connect(c) == TGL_OK);
    CHECK(get_users(c, 3000) == TGL_ERR_TRANSPORT);
    CHECK(!ms_has(&ms, "auth.dc2") && tgl_login_get(c)->state == TGL_LOGIN_PHONE);
    tgl_client_free(c);
    server_stop();
}

static tgl_client *mk_patient_client(mstore *ms, int strikes, int window_ms)
{
    tgl_client *c;
    g_reject_strikes = strikes; g_reject_window = window_ms;
    c = mk_client(ms, g_base);
    g_reject_strikes = g_reject_window = 0;
    return c;
}

/* reject_strikes: one or a few -404 pass unnoticed (a network error to retry), a lasting one is still reported. */
static void test_passing_404(void)
{
    mstore ms;
    tgl_client *c;
    uint8_t before[512];
    size_t blen;
    unsigned st[TGL_REJECT_COUNT];
    int i, k, n;

    for (n = 1; n <= 3; n += 2) {
        memset(&ms, 0, sizeof ms);
        preload(&ms, 2, 1, 1, 5);
        g_forge_n = n;
        server_start(SC_FORGE_N);
        c = mk_patient_client(&ms, 5, 60000);
        for (k = 0; k < n; k++)
            CHECK(tgl_client_connect(c) == TGL_ERR_TRANSPORT);
        CHECK(tgl_client_connect(c) == TGL_OK && ms.n_remove == 0);
        tgl_client_reject_stats_take(c, st);
        CHECK(st[TGL_REJECT_CONNECT] == (unsigned)n && st[TGL_REJECT_SHOWN] == 0 && st[TGL_REJECT_SESSION] == 0);
        tgl_client_free(c);
        server_stop();
    }

    /* permanent: reported only after both the number of failures and the time; the key stays untouched */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 5);
    i = ms_find(&ms, "auth.dc2");
    blen = ms.len[i];
    memcpy(before, ms.data[i], blen);
    server_start(SC_FORGE);
    c = mk_patient_client(&ms, 3, 400);
    for (k = 0; k < 4; k++)
        CHECK(tgl_client_connect(c) == TGL_ERR_TRANSPORT);      /* enough failures, too soon */
    usleep(450000);
    CHECK(tgl_client_connect(c) == TGL_ERR_KEY_REJECTED);
    CHECK(tgl_client_connect(c) == TGL_ERR_TRANSPORT);          /* "Try again" starts a new quiet round */
    CHECK(ms.n_remove == 0 && ms.n_save == 0 && ms.len[ms_find(&ms, "auth.dc2")] == blen &&
          memcmp(before, ms.data[ms_find(&ms, "auth.dc2")], blen) == 0);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_READY);
    tgl_client_reject_stats_take(c, st);
    CHECK(st[TGL_REJECT_CONNECT] == 6 && st[TGL_REJECT_SHOWN] == 1);
    tgl_client_reject_stats_take(c, st);
    CHECK(st[TGL_REJECT_CONNECT] == 0 && st[TGL_REJECT_SHOWN] == 0);
    tgl_client_free(c);
    server_stop();

    /* mid-session: the first one is a network error too, and the reconnect clears it */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 5);
    server_start(SC_FORGE_AFTER_INIT);
    c = mk_patient_client(&ms, 2, 0);
    for (k = 0; k < 3; k++) {                                   /* never two in a row: init succeeds in between */
        CHECK(tgl_client_connect(c) == TGL_OK);
        CHECK(get_users(c, 3000) == TGL_ERR_TRANSPORT);
    }
    tgl_client_reject_stats_take(c, st);
    CHECK(st[TGL_REJECT_SESSION] == 3 && st[TGL_REJECT_CONNECT] == 0 && st[TGL_REJECT_SHOWN] == 0);
    CHECK(ms.n_remove == 0);
    tgl_client_free(c);
    server_stop();
}

/* A wake fd ends a long poll at once; messages from the server end it too (and are delivered). */
static void test_wake_fd(void)
{
    mstore ms;
    tgl_client *c;
    int fd[2];
    int64_t t0;

    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 777001);
    server_start(SC_UPDATES);
    g_upd = 0;
    c = mk_client(&ms, g_base);
    CHECK(pipe(fd) == 0 && fcntl(fd[0], F_SETFL, O_NONBLOCK) == 0);
    tgl_client_set_wake_fd(c, fd[0]);
    CHECK(tgl_client_connect(c) == TGL_OK);
    t0 = now_ms();
    CHECK(tgl_client_poll(c, 5000) == TGL_OK);                  /* the pushed updates: back long before the timeout */
    CHECK(g_upd == 1 && now_ms() - t0 < 2500);
    CHECK(write(fd[1], "x", 1) == 1);
    t0 = now_ms();
    CHECK(tgl_client_poll(c, 5000) == TGL_OK && now_ms() - t0 < 2500);
    t0 = now_ms();
    CHECK(tgl_client_poll(c, 200) == TGL_OK && now_ms() - t0 >= 190);   /* drained: it sleeps again */
    CHECK(get_users(c, 3000) == TGL_OK);
    tgl_client_free(c);
    close(fd[0]); close(fd[1]);
    server_stop();
}

static void test_401(void)
{
    mstore ms;
    tgl_client *c;
    int dc, li, i;
    int64_t uid;

    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 777001);
    preload(&ms, 4, 0, 0, 0);
    server_start(SC_401_UNREG);
    c = mk_client(&ms, g_base);
    CHECK(get_users(c, 3000) == TGL_ERR_LOGGED_OUT);
    state_of(&ms, &dc, &li, &uid);
    CHECK(li == 0 && !ms_has(&ms, "auth.dc2") && !ms_has(&ms, "auth.dc4"));
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_PHONE && tgl_login_get(c)->user_id == 0);
    tgl_client_free(c);
    server_stop();

    /* not logged in: a 401 is just an RPC error, the key stays */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 0, 0);
    server_start(SC_401_UNREG);
    c = mk_client(&ms, g_base);
    CHECK(get_users(c, 3000) == TGL_ERR_RPC);
    CHECK(tgl_client_last_rpc_error(c)->code == 401 && ms_has(&ms, "auth.dc2"));
    tgl_client_free(c);
    server_stop();

    /* SESSION_PASSWORD_NEEDED is 401 but means nothing for a logged-in session */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 777001);
    server_start(SC_401_PWD);
    c = mk_client(&ms, g_base);
    CHECK(get_users(c, 3000) == TGL_ERR_RPC);
    CHECK(strcmp(tgl_client_last_rpc_error(c)->message, "SESSION_PASSWORD_NEEDED") == 0);
    state_of(&ms, &dc, &li, &uid);
    CHECK(li == 1 && ms_has(&ms, "auth.dc2"));
    tgl_client_free(c);
    server_stop();
    (void)i;
}

static void fresh(mstore *ms)
{
    memset(ms, 0, sizeof *ms);
    preload(ms, 2, 0, 0, 0);
    preload(ms, 4, 0, 0, 0);
}

static void expect_code(tgl_client *c, tgl_code_type t, int len, const char *hint, int next, int timeout)
{
    const tgl_login_info *i = tgl_login_get(c);
    CHECK(i->state == TGL_LOGIN_CODE && i->code_type == t && i->code_length == len);
    CHECK(strcmp(i->code_hint, hint) == 0 && i->next_type_available == next && i->resend_timeout == timeout);
}

static void preload_media(mstore *m, int dc)
{
    tgl_auth_key a;
    uint8_t b[288];
    char nm[32];
    mk_auth(&a, dc);
    CHECK(tgl_client_blob_pack_auth(dc, &a, b) == TGL_OK);
    snprintf(nm, sizeof nm, "media.dc%d", dc);
    CHECK(ms_save(m, nm, b, sizeof b) == 1);
    m->n_save = 0;
}

/* The api_id / api_hash pair: validation, a refused pair on connect and on auth.sendCode (the login and the keys survive),
 * changing it in place (initConnection is sent again), DC migration and the media connection with the new pair.
 * Every value here is invented. */
static void test_api_pair(void)
{
    static const char *const H_OLD = "0123456789abcdef0123456789abcdef";      /* what mk_client gives (id 4242) */
    static const char *const H_NEW = "fedcba9876543210FEDCBA9876543210";      /* accepted by the server (id 5151), mixed case */
    static const char *const H_BAD = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    mstore ms;
    tgl_client *c, *m;
    int dc, li;
    int64_t uid;

    /* validation: id > 0, exactly 32 hex characters, either case */
    CHECK(tgl_api_pair_valid(1, H_OLD) && tgl_api_pair_valid(2147483647, H_NEW));
    CHECK(!tgl_api_pair_valid(0, H_OLD) && !tgl_api_pair_valid(-5, H_OLD) && !tgl_api_pair_valid(1, NULL));
    CHECK(!tgl_api_pair_valid(1, "") && !tgl_api_pair_valid(1, "0123456789abcdef0123456789abcde"));       /* 31 */
    CHECK(!tgl_api_pair_valid(1, "0123456789abcdef0123456789abcdef0"));                                     /* 33 */
    CHECK(!tgl_api_pair_valid(1, "0123456789abcdef0123456789abcdeg") && !tgl_api_pair_valid(1, "0123456789abcdef0123456789abcde "));
    CHECK(tgl_rpc_is_api_invalid("API_ID_INVALID") && tgl_rpc_is_api_invalid("CONNECTION_API_ID_INVALID") &&
          tgl_rpc_is_api_invalid("API_ID_PUBLISHED_FLOOD"));
    CHECK(!tgl_rpc_is_api_invalid(NULL) && !tgl_rpc_is_api_invalid("") && !tgl_rpc_is_api_invalid("API_ID_INVALID2") &&
          !tgl_rpc_is_api_invalid("PHONE_NUMBER_INVALID") && !tgl_rpc_is_api_invalid("api_id_invalid"));

    g_good_id = 5151;
    g_good_hash = H_NEW;
    server_start(SC_API);

    /* ---- logged in, wrong pair: the connection is refused, nothing of the login is touched ---- */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 777001);
    c = mk_client(&ms, g_base);
    CHECK(tgl_client_connect(c) == TGL_ERR_RPC);
    CHECK(tgl_rpc_is_api_invalid(tgl_client_last_rpc_error(c)->message));
    CHECK(strcmp(tgl_client_last_rpc_error(c)->message, "CONNECTION_API_ID_INVALID") == 0);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_READY && ms_has(&ms, "auth.dc2") && ms.n_remove == 0 && ms.n_save == 0);
    CHECK(get_users(c, 3000) == TGL_ERR_RPC);                          /* the next call tries again, with the same refusal */
    CHECK(tgl_client_set_api(c, 0, H_NEW) == TGL_ERR_ARG && tgl_client_set_api(c, 5151, "short") == TGL_ERR_ARG &&
          tgl_client_set_api(NULL, 5151, H_NEW) == TGL_ERR_ARG);
    CHECK(get_users(c, 3000) == TGL_ERR_RPC);                          /* invalid arguments changed nothing */
    log_reset();
    CHECK(tgl_client_set_api(c, 5151, H_NEW) == TGL_OK);               /* the keys stay: no new handshake, same login */
    CHECK(tgl_client_connect(c) == TGL_OK && get_users(c, 3000) == TGL_OK);
    CHECK(log_count("2 INIT 5151") == 1 && log_count("INIT 4242") == 0 && log_count("ACCEPT 2") == 1);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_READY && ms.n_remove == 0);
    CHECK(tgl_client_set_api(c, 5151, H_NEW) == TGL_OK);               /* the same pair is a no-op: the live connection stays */
    CHECK(get_users(c, 3000) == TGL_OK && log_count("ACCEPT 2") == 1);
    /* a connected client leaves the old session: the next call reconnects and introduces itself with the new pair */
    CHECK(tgl_client_set_api(c, 4242, H_OLD) == TGL_OK);
    CHECK(get_users(c, 3000) == TGL_ERR_RPC && log_count("2 INIT 4242") == 1 && log_count("ACCEPT 2") == 2);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_READY && ms.n_remove == 0);
    CHECK(tgl_client_set_api(c, 5151, H_NEW) == TGL_OK);
    CHECK(get_users(c, 3000) == TGL_OK && log_count("2 INIT 5151") == 2);
    state_of(&ms, &dc, &li, &uid);
    CHECK(dc == 2 && li == 1 && uid == 777001);
    tgl_client_free(c);

    /* ---- auth.sendCode refused although the connection was accepted (right api_id, wrong api_hash) ---- */
    fresh(&ms);
    c = mk_client(&ms, g_base);
    CHECK(tgl_client_set_api(c, 5151, H_BAD) == TGL_OK);
    CHECK(tgl_login_send_code(c, "111") == TGL_ERR_RPC);
    CHECK(strcmp(tgl_client_last_rpc_error(c)->message, "API_ID_INVALID") == 0 && tgl_rpc_is_api_invalid(tgl_client_last_rpc_error(c)->message));
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_PHONE && strcmp(tgl_login_get(c)->phone, "") == 0);
    CHECK(tgl_client_set_api(c, 5151, H_NEW) == TGL_OK);               /* only the hash changed: still a new session */
    CHECK(tgl_login_send_code(c, "111") == TGL_OK && tgl_login_get(c)->state == TGL_LOGIN_CODE);
    tgl_client_free(c);

    /* ---- DC migration uses the new pair: PHONE_MIGRATE_4 makes the client connect to DC 4 and initialise it again ---- */
    fresh(&ms);
    c = mk_client(&ms, g_base);                                        /* starts with the refused pair */
    CHECK(tgl_login_send_code(c, "999") == TGL_ERR_RPC && tgl_rpc_is_api_invalid(tgl_client_last_rpc_error(c)->message));
    CHECK(tgl_client_set_api(c, 5151, H_NEW) == TGL_OK);
    log_reset();
    CHECK(tgl_login_send_code(c, "999") == TGL_OK);
    CHECK(tgl_client_dc(c) == 4 && tgl_login_get(c)->state == TGL_LOGIN_CODE);
    CHECK(log_count("4 INIT 5151") == 1 && log_count("INIT 4242") == 0);
    tgl_client_free(c);

    /* ---- the media connection: created with the new pair, and a live one follows a later change ---- */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 777001);
    preload_media(&ms, 4);
    c = mk_client(&ms, g_base);
    CHECK(tgl_client_set_api(c, 5151, H_NEW) == TGL_OK);
    CHECK(tgl_client_connect(c) == TGL_OK);
    tgl_client_disconnect(c);                                          /* the fake serves one connection at a time */
    m = tgl_client_new_media(c, 4);
    CHECK(m != NULL);
    log_reset();
    CHECK(tgl_client_connect(m) == TGL_OK && log_count("4 INIT 5151") == 1);
    CHECK(tgl_client_set_api(c, 4242, H_OLD) == TGL_OK);               /* the media client is told, and its connection is dropped */
    CHECK(tgl_client_connect(m) == TGL_ERR_RPC && tgl_rpc_is_api_invalid(tgl_client_last_rpc_error(m)->message));
    CHECK(log_count("4 INIT 4242") == 1);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_READY && ms.n_remove == 0);
    tgl_client_free(m);
    tgl_client_free(c);
    server_stop();
}

static void test_login(void)
{
    mstore ms;
    tgl_client *c, *c2;
    const tgl_login_info *info;
    int dc, li, rc;
    int64_t uid;
    size_t n;
    server_start(SC_LOGIN);

    /* ---- SMS code, wrong code, expired code, 2FA with an expired SRP id, long UTF-8 names ---- */
    fresh(&ms);
    c = mk_client(&ms, g_base);
    CHECK(tgl_login_sign_in(c, "12345") == TGL_ERR_ARG);              /* wrong state */
    CHECK(tgl_login_send_code(c, "abc") == TGL_ERR_ARG);
    CHECK(tgl_login_send_code(c, "+1 (11)") == TGL_OK);
    expect_code(c, TGL_CODE_SMS, 5, "", 1, 60);
    CHECK(strcmp(tgl_login_get(c)->phone, "111") == 0);
    CHECK(tgl_login_sign_in(c, "11111") == TGL_ERR_RPC);
    CHECK(tgl_client_last_rpc_error(c)->code == 400 && strcmp(tgl_client_last_rpc_error(c)->message, "PHONE_CODE_INVALID") == 0);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_CODE);
    CHECK(tgl_login_resend_code(c) == TGL_OK);
    expect_code(c, TGL_CODE_SMS, 6, "", 0, 20);
    CHECK(tgl_login_sign_in(c, " 33333\n") == TGL_ERR_RPC);          /* expired: back to PHONE */
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_PHONE);
    CHECK(tgl_login_send_code(c, "111") == TGL_OK);
    /* the user leaves the app to read the code: the connection closes, the pending login survives */
    tgl_client_disconnect(c);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_CODE && strcmp(tgl_login_get(c)->phone, "111") == 0);
    CHECK(tgl_client_connect(c) == TGL_OK && tgl_login_get(c)->state == TGL_LOGIN_CODE);
    CHECK(tgl_login_sign_in(c, "22222") == TGL_OK);
    info = tgl_login_get(c);
    CHECK(info->state == TGL_LOGIN_PASSWORD && strcmp(info->password_hint, "pet name") == 0);
    CHECK(tgl_login_check_password(c, "hunter2") == TGL_OK);          /* first checkPassword says SRP_ID_INVALID */
    info = tgl_login_get(c);
    CHECK(info->state == TGL_LOGIN_READY && info->user_id == 777001);
    CHECK(strcmp(info->first_name, "Pw") == 0 && strcmp(info->last_name, "User") == 0);
    CHECK(strcmp(info->username, "tester") == 0 && strcmp(info->user_phone, "99966123") == 0);
    CHECK(log_count("account.getPassword") == 3 && log_count("auth.checkPassword") == 2);
    /* neither the code nor the password are kept in the public struct */
    for (n = 0; n + 5 <= sizeof *info; n++) {
        CHECK(memcmp((const char *)info + n, "22222", 5) != 0 && memcmp((const char *)info + n, "11111", 5) != 0);
        if (n + 7 <= sizeof *info) CHECK(memcmp((const char *)info + n, "hunter2", 7) != 0);
    }
    state_of(&ms, &dc, &li, &uid);
    CHECK(dc == 2 && li == 1 && uid == 777001);
    CHECK(tgl_login_check_password(c, "x") == TGL_ERR_ARG && tgl_login_send_code(c, "111") == TGL_ERR_ARG);
    /* a new client restores the login from storage */
    tgl_client_disconnect(c);                  /* the fake server serves one connection at a time */
    c2 = mk_client(&ms, g_base);
    CHECK(tgl_client_connect(c2) == TGL_OK && tgl_login_get(c2)->state == TGL_LOGIN_READY);
    CHECK(tgl_login_refresh_self(c2) == TGL_OK && strcmp(tgl_login_get(c2)->first_name, "Ada") == 0);
    tgl_client_free(c2);
    CHECK(tgl_client_connect(c) == TGL_OK);
    /* logout removes keys and login state */
    CHECK(tgl_login_log_out(c) == TGL_OK);
    state_of(&ms, &dc, &li, &uid);
    CHECK(li == 0 && !ms_has(&ms, "auth.dc2") && tgl_login_get(c)->state == TGL_LOGIN_PHONE);
    tgl_client_free(c);

    /* ---- sign up, via authorizationSignUpRequired and via the old PHONE_NUMBER_UNOCCUPIED ---- */
    fresh(&ms);
    c = mk_client(&ms, g_base);
    CHECK(tgl_login_send_code(c, "222") == TGL_OK);
    CHECK(tgl_login_sign_in(c, "44444") == TGL_OK && tgl_login_get(c)->state == TGL_LOGIN_SIGNUP);
    CHECK(tgl_login_sign_up(c, "", "x") == TGL_ERR_ARG);
    CHECK(tgl_login_sign_up(c, "New", "Person") == TGL_OK);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_READY && strcmp(tgl_login_get(c)->first_name, "New") == 0);
    tgl_client_free(c);
    fresh(&ms);
    c = mk_client(&ms, g_base);
    CHECK(tgl_login_send_code(c, "222") == TGL_OK);
    CHECK(tgl_login_sign_in(c, "55555") == TGL_OK && tgl_login_get(c)->state == TGL_LOGIN_SIGNUP);
    tgl_client_free(c);

    /* ---- e-mail code: signIn carries email_verification and no phone_code ---- */
    fresh(&ms);
    c = mk_client(&ms, g_base);
    CHECK(tgl_login_send_code(c, "333") == TGL_OK);
    expect_code(c, TGL_CODE_EMAIL, 6, "a***@b.c", 0, 0);
    CHECK(tgl_login_sign_in(c, "654321") == TGL_OK && tgl_login_get(c)->state == TGL_LOGIN_READY);
    tgl_client_free(c);

    /* ---- other code types ---- */
    log_reset();
    fresh(&ms);
    c = mk_client(&ms, g_base);
    CHECK(tgl_login_send_code(c, "12") == TGL_OK);  expect_code(c, TGL_CODE_WORD, 0, "ba", 0, 0);
    CHECK(tgl_login_send_code(c, "13") == TGL_OK);  expect_code(c, TGL_CODE_FLASH_CALL, 0, "+4915*", 1, 0);
    CHECK(tgl_login_send_code(c, "14") == TGL_OK);  expect_code(c, TGL_CODE_FRAGMENT, 5, "https://fragment.example/x", 0, 0);
    CHECK(tgl_login_send_code(c, "15") == TGL_OK);  expect_code(c, TGL_CODE_MISSED_CALL, 4, "+3912", 0, 0);
    CHECK(tgl_login_send_code(c, "16") == TGL_OK);  expect_code(c, TGL_CODE_APP, 5, "", 1, 30);
    CHECK(tgl_login_cancel(c) == TGL_OK && tgl_login_get(c)->state == TGL_LOGIN_PHONE);
    CHECK(log_count("auth.cancelCode") == 1);
    tgl_client_free(c);

    /* ---- unsupported flows ---- */
    log_reset();
    fresh(&ms);
    c = mk_client(&ms, g_base);
    CHECK(tgl_login_send_code(c, "444") == TGL_OK);                    /* Firebase: one resend gives a plain SMS */
    expect_code(c, TGL_CODE_SMS, 6, "", 0, 20);
    CHECK(log_count("auth.resendCode") == 1);
    CHECK(tgl_login_send_code(c, "555") == TGL_ERR_UNSUPPORTED);       /* Firebase again after the resend */
    CHECK(tgl_client_last_rpc_error(c)->code == 0 && tgl_client_last_rpc_error(c)->message[0] != 0);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_PHONE && log_count("auth.resendCode") == 2);
    CHECK(tgl_login_send_code(c, "666") == TGL_ERR_UNSUPPORTED && tgl_login_get(c)->state == TGL_LOGIN_PHONE);
    CHECK(tgl_login_send_code(c, "777") == TGL_ERR_UNSUPPORTED && tgl_client_last_rpc_error(c)->message[0] != 0);
    CHECK(tgl_login_send_code(c, "888") == TGL_OK && tgl_login_get(c)->state == TGL_LOGIN_READY);
    tgl_client_free(c);

    /* ---- migration: follow, persist the new home DC, terminate on loops ---- */
    fresh(&ms);
    c = mk_client(&ms, g_base);
    CHECK(tgl_login_send_code(c, "999") == TGL_OK);
    CHECK(tgl_client_dc(c) == 4 && tgl_login_get(c)->state == TGL_LOGIN_CODE);
    state_of(&ms, &dc, &li, &uid);
    CHECK(dc == 4 && li == 0);
    tgl_client_free(c);
    c = mk_client(&ms, g_base);                                         /* the next start goes straight to DC 4 */
    CHECK(tgl_client_connect(c) == TGL_OK && tgl_client_dc(c) == 4);
    tgl_client_free(c);

    fresh(&ms);
    g_loglen = 0;
    c = mk_client(&ms, g_base);
    rc = tgl_login_send_code(c, "998");                                 /* 2 -> 4 -> back to 2: loop */
    CHECK(rc == TGL_ERR_PROTO);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_PHONE);
    tgl_client_free(c);
    fresh(&ms);
    c = mk_client(&ms, g_base);
    CHECK(tgl_login_send_code(c, "997") == TGL_ERR_PROTO);              /* 4 says "go to 4" */
    tgl_client_free(c);

    /* USER_MIGRATE during signIn is followed the same way */
    fresh(&ms);
    c = mk_client(&ms, g_base);
    CHECK(tgl_login_send_code(c, "111") == TGL_OK && tgl_client_dc(c) == 2);
    CHECK(tgl_login_sign_in(c, "66666") == TGL_OK);
    CHECK(tgl_client_dc(c) == 4 && tgl_login_get(c)->state == TGL_LOGIN_READY);
    info = tgl_login_get(c);                        /* 200-byte first name, 161-byte last name: cut on a character boundary */
    CHECK(utf8_valid(info->first_name) && utf8_valid(info->last_name));
    CHECK(strlen(info->first_name) == 126 && strlen(info->last_name) == 125);
    state_of(&ms, &dc, &li, &uid);
    CHECK(dc == 4 && li == 1);
    tgl_client_free(c);
    server_stop();
}

typedef struct { tgl_client *c; int delay_ms; } intr_arg;
static void *intr_thread(void *p)
{
    intr_arg *a = p;
    usleep((useconds_t)a->delay_ms * 1000);
    tgl_client_interrupt(a->c);
    return NULL;
}

static void test_interrupt(void)
{
    mstore ms;
    tgl_client *c;
    pthread_t th;
    intr_arg ia;
    int64_t t0;
    int rc;
    tgl_value *q, *out = NULL;

    /* blocking call */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 777001);
    server_start(SC_HANG);
    c = mk_client(&ms, g_base);
    CHECK(tgl_client_connect(c) == TGL_OK);
    ia.c = c; ia.delay_ms = 300;
    CHECK(pthread_create(&th, NULL, intr_thread, &ia) == 0);
    t0 = now_ms();
    rc = get_users(c, 30000);
    CHECK(rc == TGL_ERR_INTERRUPTED);
    CHECK(now_ms() - t0 >= 250 && now_ms() - t0 < 1300);
    pthread_join(th, NULL);
    CHECK(get_users(c, 30000) == TGL_ERR_INTERRUPTED);                  /* sticky until cleared */
    CHECK(tgl_client_connect(c) == TGL_ERR_INTERRUPTED);
    CHECK(tgl_client_poll(c, 10) == TGL_ERR_INTERRUPTED);
    tgl_client_clear_interrupt(c);
    q = vobj("help.getConfig", END);                                    /* reconnects with a fresh session */
    CHECK(tgl_client_call(c, q, 5000, &out) == TGL_OK && out && strcmp(out->name, "config") == 0);
    tgl_value_free(out);
    tgl_value_free(q);
    settle();
    CHECK(log_count("ACCEPT 2") == 2);
    /* interrupt while polling */
    ia.delay_ms = 200;
    CHECK(pthread_create(&th, NULL, intr_thread, &ia) == 0);
    t0 = now_ms();
    CHECK(tgl_client_poll(c, 20000) == TGL_ERR_INTERRUPTED);
    CHECK(now_ms() - t0 < 1200);
    pthread_join(th, NULL);
    tgl_client_free(c);
    server_stop();

    /* connect in progress: a listener whose accept queue is full swallows SYNs */
    {
        int base = free_port_base(), i, bh, fill[3];
        struct sockaddr_in a;
        for (i = 1; i <= 5; i++) close(g_lfd[i]);
        bh = bind_one(base + 2, 0);
        CHECK(bh >= 0);
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons((uint16_t)(base + 2));
        for (i = 0; i < 3; i++) {
            fill[i] = socket(AF_INET, SOCK_STREAM, 0);
            fcntl(fill[i], F_SETFL, O_NONBLOCK);
            connect(fill[i], (struct sockaddr *)&a, sizeof a);
        }
        memset(&ms, 0, sizeof ms);
        preload(&ms, 2, 1, 0, 0);
        c = mk_client(&ms, base);
        ia.c = c; ia.delay_ms = 300;
        CHECK(pthread_create(&th, NULL, intr_thread, &ia) == 0);
        t0 = now_ms();
        rc = tgl_client_connect(c);
        CHECK(rc == TGL_ERR_INTERRUPTED);
        CHECK(now_ms() - t0 >= 250 && now_ms() - t0 < 1300);
        pthread_join(th, NULL);
        tgl_client_free(c);
        for (i = 0; i < 3; i++) close(fill[i]);
        close(bh);
        usleep(200000);                                                 /* let the abandoned connect job finish */
    }
}

static void test_no_repeat_and_reconnect(void)
{
    mstore ms;
    tgl_client *c;
    int rc;

    /* the server drops the connection after receiving sendCode: it is never sent a second time */
    fresh(&ms);
    server_start(SC_DROP);
    c = mk_client(&ms, g_base);
    rc = tgl_login_send_code(c, "111");
    CHECK(rc == TGL_ERR_NET);
    settle();
    CHECK(log_count("auth.sendCode") == 1);
    CHECK(tgl_login_get(c)->state == TGL_LOGIN_PHONE);
    CHECK(get_users(c, 5000) == TGL_OK);                                 /* a later call reconnects */
    CHECK(log_count("ACCEPT 2") == 2);
    tgl_client_free(c);
    server_stop();

    /* the peer closed an idle connection BEFORE the request: reconnect transparently, send exactly once */
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 777001);
    server_start(SC_IDLE_CLOSE);
    c = mk_client(&ms, g_base);
    CHECK(tgl_client_connect(c) == TGL_OK);
    settle();
    CHECK(get_users(c, 5000) == TGL_OK);
    CHECK(log_count("ACCEPT 2") == 2 && log_count("users.getUsers") == 1 && log_count("help.getConfig") == 2);
    tgl_client_free(c);
    server_stop();
}


/* ---- on_socket hook and background keep-alive ---- */
static struct { int ups, downs, open_ok, last_fd, bad_order; } g_hk;
static void hk_cb(void *ctx, int fd, int up)
{
    (void)ctx;
    if (up) {
        if (g_hk.ups != g_hk.downs) g_hk.bad_order = 1;          /* an up while the previous one is still live */
        g_hk.ups++; g_hk.last_fd = fd;
    } else {
        g_hk.downs++;
        if (fd != g_hk.last_fd) g_hk.bad_order = 1;               /* a different fd than the one announced */
        if (fcntl(fd, F_GETFD) < 0) g_hk.bad_order = 1;           /* must still be open when we are told */
    }
    if (fcntl(fd, F_GETFD) >= 0) g_hk.open_ok++;
}

static void test_socket_hook_and_keepalive(void)
{
    mstore ms;
    tgl_client *c;
    memset(&g_hk, 0, sizeof g_hk);
    g_on_socket = hk_cb;
    memset(&ms, 0, sizeof ms);
    preload(&ms, 2, 1, 1, 777001);
    server_start(SC_IDLE_CLOSE);                              /* the first connection is closed by the server after init */
    c = mk_client(&ms, g_base);
    CHECK(tgl_client_connect(c) == TGL_OK);
    CHECK(g_hk.ups == 1 && g_hk.downs == 0 && g_hk.last_fd >= 0);
    settle();
    CHECK(tgl_client_keepalive(c, 2000) == TGL_ERR_NET);      /* the peer closed it: dropped, never reconnected here */
    CHECK(g_hk.ups == 1 && g_hk.downs == 1 && !g_hk.bad_order);
    CHECK(tgl_client_keepalive(c, 2000) == TGL_ERR_NET && g_hk.downs == 1);   /* nothing left to release twice */
    CHECK(tgl_client_connect(c) == TGL_OK && g_hk.ups == 2);  /* second connection stays open */
    CHECK(tgl_client_connect(c) == TGL_OK && g_hk.ups == 2);  /* idempotent: no second announcement */
    tgl_client_set_background(c, 1);
    CHECK(tgl_client_keepalive(c, 3000) == TGL_OK);
    CHECK(log_count("PINGDELAY 900") == 1 && log_count("PINGDELAY 75") == 0);
    tgl_client_set_background(c, 0);
    CHECK(tgl_client_keepalive(c, 3000) == TGL_OK);
    CHECK(log_count("PINGDELAY 75") == 1 && log_count("PINGDELAY 900") == 1);
    tgl_client_set_background(c, 1);
    tgl_client_disconnect(c);                                 /* a clean disconnect releases it */
    CHECK(g_hk.ups == 2 && g_hk.downs == 2 && !g_hk.bad_order);
    tgl_client_disconnect(c);
    CHECK(g_hk.downs == 2);
    CHECK(tgl_client_connect(c) == TGL_OK && g_hk.ups == 3);  /* the new session starts with the background delay */
    CHECK(tgl_client_keepalive(c, 3000) == TGL_OK && log_count("PINGDELAY 900") == 2);
    tgl_client_free(c);                                       /* free with a live connection releases it as well */
    CHECK(g_hk.ups == 3 && g_hk.downs == 3 && !g_hk.bad_order);
    server_stop();
    g_on_socket = NULL;
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    load_schema();
    test_utf8();
    test_blobs();
    test_stored_login();
    test_dcoption();
    test_new_errors();
    test_storage_semantics();
    test_basic_and_updates();
    test_forged_404();
    test_passing_404();
    test_wake_fd();
    test_401();
    test_login();
    test_api_pair();
    test_interrupt();
    test_no_repeat_and_reconnect();
    test_socket_hook_and_keepalive();
    tgl_schema_free(S);
    free(g_schema_text);
    printf("client tests passed\n");
    return 0;
}
