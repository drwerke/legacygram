/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* CLI probe: auth_key + ping + poll + help.getConfig against a DC (or a local fake server). Single-threaded.
 * Stable lines: "AUTH OK key_id=..", "PING OK", "CONFIG OK this_dc=N test=0|1 date=N dcs=N", "FAIL <phase> <code>". */
#include "tgl_session.h"
#include "tgl_tl.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TGL_LAYER 214

static int fail(const char *phase, int code)
{
    printf("FAIL %s %d\n", phase, code);
    fflush(stdout);
    return 1;
}

static int hexval(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/* File testuale: riga 1 n in hex (512 cifre), riga 2 e in decimale. */
static int load_key_file(const char *path, tgl_rsa_key *k)
{
    FILE *f = fopen(path, "r");
    char l1[1024], l2[128];
    int i;
    if (!f)
        return -1;
    if (!fgets(l1, sizeof l1, f) || !fgets(l2, sizeof l2, f)) {
        fclose(f);
        return -1;
    }
    fclose(f);
    l1[strcspn(l1, "\r\n")] = 0;
    if (strlen(l1) != 512)
        return -1;
    for (i = 0; i < 256; i++) {
        int h = hexval(l1[2 * i]), l = hexval(l1[2 * i + 1]);
        if (h < 0 || l < 0)
            return -1;
        k->n[i] = (uint8_t)(h * 16 + l);
    }
    k->e = (uint32_t)strtoul(l2, NULL, 10);
    if (k->e == 0)
        return -1;
    return tgl_rsa_fingerprint(k->n, k->e, &k->fingerprint) == TGL_OK ? 0 : -1;
}

static void update_cb(void *ctx, const uint8_t *p, size_t n)
{
    (void)ctx; (void)p; (void)n;      /* the content of updates is not shown */
}

/* help.getConfig#c4f9186b needs no login; wrapped in initConnection + invokeWithLayer if wrap != 0. */
static int build_query(tgl_wbuf *w, int wrap, uint32_t api_id)
{
    if (wrap) {
        tgl_w_u32(w, 0xda9b0d0du);          /* invokeWithLayer */
        tgl_w_u32(w, TGL_LAYER);
        tgl_w_u32(w, 0xc1cd5ea9u);          /* initConnection */
        tgl_w_u32(w, 0);                    /* flags */
        tgl_w_u32(w, api_id);
        tgl_w_str(w, "tgl_probe");          /* device_model */
        tgl_w_str(w, "iOS 6.1");            /* system_version */
        tgl_w_str(w, "0.1");                /* app_version */
        tgl_w_str(w, "en");                 /* system_lang_code */
        tgl_w_str(w, "");                   /* lang_pack */
        tgl_w_str(w, "en");                 /* lang_code */
    }
    tgl_w_u32(w, 0xc4f9186bu);              /* help.getConfig */
    return w->err ? TGL_ERR_MEM : TGL_OK;
}

/* config#cc1a241e flags:# date:int expires:int test_mode:Bool this_dc:int dc_options:Vector<DcOption> ... */
static int parse_config(const uint8_t *p, size_t n, int32_t *date, int *test, int32_t *this_dc, uint32_t *dcs)
{
    tgl_rbuf r;
    uint32_t b;
    tgl_r_init(&r, p, n);
    if (tgl_r_u32(&r) != 0xcc1a241eu)
        return TGL_ERR_PROTO;
    (void)tgl_r_u32(&r);                    /* flags */
    *date = (int32_t)tgl_r_u32(&r);
    (void)tgl_r_u32(&r);                    /* expires */
    b = tgl_r_u32(&r);
    if (b == 0x997275b5u) *test = 1;
    else if (b == 0xbc799737u) *test = 0;
    else return TGL_ERR_PROTO;
    *this_dc = (int32_t)tgl_r_u32(&r);
    if (tgl_r_u32(&r) != 0x1cb5c415u)
        return TGL_ERR_PROTO;
    *dcs = tgl_r_u32(&r);
    return r.err ? TGL_ERR_PROTO : TGL_OK;
}

static int run_query(tgl_session *s, int wrap, uint32_t api_id, int32_t *date, int *test, int32_t *this_dc, uint32_t *dcs)
{
    tgl_wbuf w;
    uint8_t *res = NULL;
    size_t rn = 0;
    tgl_rpc_error err;
    int rc;
    tgl_w_init(&w);
    rc = build_query(&w, wrap, api_id);
    if (rc == TGL_OK)
        rc = tgl_session_invoke(s, w.data, w.len, 30000, &res, &rn, &err);
    tgl_w_free(&w);
    if (rc == TGL_OK)
        rc = parse_config(res, rn, date, test, this_dc, dcs);
    free(res);
    return rc;
}

int main(int argc, char **argv)
{
    const char *host = "149.154.167.40", *keyfile = NULL;
    int port = 443, dc = 10002, key_idx = 1, i, rc;
    tgl_rsa_key custom;
    const tgl_rsa_key *key;
    tgl_conn conn;
    tgl_auth_key ak;
    tgl_session *s;
    const char *env;
    uint32_t api_id = 1;         /* default api_id; help.getConfig needs neither a login nor a valid api_id for the test */
    int32_t date = 0, this_dc = 0;
    int test = 0;
    uint32_t dcs = 0;
    int got_mode = 0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--test")) {
            host = "149.154.167.40"; port = 443; dc = 10002; key_idx = 1; keyfile = NULL; got_mode = 1;
        } else if (!strcmp(argv[i], "--prod")) {
            host = "149.154.167.51"; port = 443; dc = 2; key_idx = 0; keyfile = NULL; got_mode = 1;
        } else if (!strcmp(argv[i], "--host") && i + 1 < argc) {
            host = argv[++i]; got_mode = 1;
        } else if (!strcmp(argv[i], "--port") && i + 1 < argc) {
            port = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--dc") && i + 1 < argc) {
            dc = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--key-file") && i + 1 < argc) {
            keyfile = argv[++i];
        } else {
            fprintf(stderr, "usage: %s --test | --prod | --host H --port P --dc N --key-file F\n", argv[0]);
            return 2;
        }
    }
    if (!got_mode) {
        fprintf(stderr, "usage: %s --test | --prod | --host H --port P --dc N --key-file F\n", argv[0]);
        return 2;
    }
    env = getenv("TGL_API_ID");
    if (env && *env && atoi(env) > 0)
        api_id = (uint32_t)atoi(env);

    if (keyfile) {
        if (load_key_file(keyfile, &custom) != 0)
            return fail("keyfile", TGL_ERR_ARG);
        key = &custom;
    } else {
        key = &tgl_telegram_keys[key_idx];
    }

    rc = tgl_conn_open(&conn, host, port, 10000);
    if (rc != TGL_OK)
        return fail("connect", rc);
    rc = tgl_auth_create(&conn, dc, key, 1, 30000, &ak, NULL);
    if (rc != TGL_OK) {
        tgl_conn_close(&conn);
        return fail("auth", rc);
    }
    printf("AUTH OK key_id=%016llx\n", (unsigned long long)ak.key_id);
    fflush(stdout);

    s = tgl_session_new(&conn, &ak, update_cb, NULL);
    tgl_wipe(&ak, sizeof ak);
    if (!s) {
        tgl_conn_close(&conn);
        return fail("session", TGL_ERR_MEM);
    }
    rc = tgl_session_ping(s);
    if (rc != TGL_OK) {
        rc = fail("ping", rc);
        goto end;
    }
    printf("PING OK\n");
    fflush(stdout);
    rc = tgl_session_poll(s, 500);
    if (rc != TGL_OK) {
        rc = fail("poll", rc);
        goto end;
    }
    /* two invocations on the same session: with the wrapper, then a bare help.getConfig */
    rc = run_query(s, 1, api_id, &date, &test, &this_dc, &dcs);
    if (rc != TGL_OK) {
        rc = fail("config1", rc);
        goto end;
    }
    rc = run_query(s, 0, api_id, &date, &test, &this_dc, &dcs);
    if (rc != TGL_OK) {
        rc = fail("config2", rc);
        goto end;
    }
    printf("CONFIG OK this_dc=%d test=%d date=%d dcs=%u\n", (int)this_dc, test, (int)date, (unsigned)dcs);
    fflush(stdout);
    rc = 0;
end:
    tgl_session_free(s);
    tgl_conn_close(&conn);
    return rc ? 1 : 0;
}
