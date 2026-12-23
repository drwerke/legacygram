/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Call signalling cipher and messages: see tgl_callsig.h. C99, no I/O. */
#include "tgl_callsig.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* ================================================================== cipher */

int tgl_callsig_init(tgl_callsig *s, const uint8_t key[256], int outgoing)
{
    if (!s || !key) return TGL_ERR_ARG;
    memset(s, 0, sizeof *s);
    memcpy(s->key, key, 256);
    s->outgoing = outgoing ? 1 : 0;
    s->ready = 1;
    return TGL_OK;
}

void tgl_callsig_wipe(tgl_callsig *s)
{
    if (!s) return;
    tgl_wipe(s, sizeof *s);
}

int tgl_callsig_kdf(const uint8_t key[256], const uint8_t msg_key[16], int x, uint8_t aes_key[32], uint8_t iv[16])
{
    tgl_slice pa[2], pb[2];
    uint8_t a[32], b[32];
    int rc;
    if (!key || !msg_key || !aes_key || !iv || x < 0 || x > 136) return TGL_ERR_ARG;
    pa[0].p = msg_key; pa[0].n = 16; pa[1].p = key + x; pa[1].n = 36;
    pb[0].p = key + 40 + x; pb[0].n = 36; pb[1].p = msg_key; pb[1].n = 16;
    rc = tgl_sha256(pa, 2, a);
    if (rc == TGL_OK) rc = tgl_sha256(pb, 2, b);
    if (rc == TGL_OK) {
        memcpy(aes_key, a, 8);
        memcpy(aes_key + 8, b + 8, 16);
        memcpy(aes_key + 24, a + 24, 8);
        memcpy(iv, b, 4);
        memcpy(iv + 4, a + 8, 8);
        memcpy(iv + 12, b + 24, 4);
    }
    tgl_wipe(a, sizeof a); tgl_wipe(b, sizeof b);
    return rc;
}

/* msg_key = SHA256(key[88+x .. +32] || plain)[8 .. 24] */
static int make_msg_key(const uint8_t key[256], int x, const uint8_t *plain, size_t n, uint8_t out[16])
{
    tgl_slice p[2];
    uint8_t h[32];
    int rc;
    p[0].p = key + 88 + x; p[0].n = 32; p[1].p = plain; p[1].n = n;
    rc = tgl_sha256(p, 2, h);
    if (rc == TGL_OK) memcpy(out, h + 8, 16);
    tgl_wipe(h, sizeof h);
    return rc;
}

int tgl_callsig_seal_seq(const tgl_callsig *s, uint32_t seq, const uint8_t *payload, size_t n, uint8_t *out, size_t cap, size_t *outn)
{
    uint8_t *plain, ak[32], iv[16];
    int x, rc;
    if (!s || !s->ready || !payload || !out || !outn || n == 0 || n > TGL_CALLSIG_MAX_PLAIN) return TGL_ERR_ARG;
    if (cap < n + TGL_CALLSIG_OVERHEAD) return TGL_ERR_ARG;
    x = (s->outgoing ? 0 : 8) + 128;
    plain = (uint8_t *)malloc(n + 4);
    if (!plain) return TGL_ERR_MEM;
    plain[0] = (uint8_t)(seq >> 24); plain[1] = (uint8_t)(seq >> 16); plain[2] = (uint8_t)(seq >> 8); plain[3] = (uint8_t)seq;
    memcpy(plain + 4, payload, n);
    rc = make_msg_key(s->key, x, plain, n + 4, out);
    if (rc == TGL_OK) rc = tgl_callsig_kdf(s->key, out, x, ak, iv);
    if (rc == TGL_OK) rc = tgl_aes256_ctr(ak, iv, plain, out + 16, n + 4);
    if (rc == TGL_OK) *outn = n + TGL_CALLSIG_OVERHEAD;
    tgl_wipe(plain, n + 4); free(plain);
    tgl_wipe(ak, sizeof ak); tgl_wipe(iv, sizeof iv);
    return rc;
}

int tgl_callsig_seal(tgl_callsig *s, const uint8_t *payload, size_t n, uint8_t *out, size_t cap, size_t *outn)
{
    int rc;
    if (!s || !s->ready) return TGL_ERR_ARG;
    if (s->counter >= 0x3fffffffu) return TGL_ERR_ARG;     /* the top two bits of seq are flags in the other framings */
    rc = tgl_callsig_seal_seq(s, s->counter + 1, payload, n, out, cap, outn);
    if (rc == TGL_OK) s->counter++;
    return rc;
}

/* Replay window as in tgcalls registerIncomingCounter: the 64 newest counters; anything older or equal to a seen one is dropped.
 * Returns 1 if the counter is new (and records it). */
static int register_counter(tgl_callsig *s, uint32_t c)
{
    int i, first = 0;
    uint32_t largest = s->nseen ? s->seen[s->nseen - 1] : 0;
    for (i = 0; i < s->nseen; i++) if (s->seen[i] == c) return 0;
    if ((uint64_t)c + TGL_CALLSIG_WINDOW <= largest) return 0;
    while (first < s->nseen && (uint64_t)s->seen[first] + TGL_CALLSIG_WINDOW <= c) first++;
    if (first) { memmove(s->seen, s->seen + first, (size_t)(s->nseen - first) * sizeof s->seen[0]); s->nseen -= first; }
    for (i = s->nseen; i > 0 && s->seen[i - 1] > c; i--) s->seen[i] = s->seen[i - 1];
    s->seen[i] = c;
    s->nseen++;
    return 1;
}

int tgl_callsig_open(tgl_callsig *s, const uint8_t *pkt, size_t n, uint8_t *out, size_t cap, size_t *outn)
{
    uint8_t *plain, mk[16], ak[32], iv[16];
    size_t body;
    int x, rc;
    uint32_t seq;
    if (!s || !s->ready || !pkt || !out || !outn) return TGL_ERR_ARG;
    if (n < 21 || n > TGL_CALLSIG_MAX_PACKET) return TGL_ERR_PROTO;
    body = n - 16;
    if (cap < body - 4) return TGL_ERR_ARG;
    x = (s->outgoing ? 8 : 0) + 128;                       /* the other side's sending direction */
    plain = (uint8_t *)malloc(body);
    if (!plain) return TGL_ERR_MEM;
    rc = tgl_callsig_kdf(s->key, pkt, x, ak, iv);
    if (rc == TGL_OK) rc = tgl_aes256_ctr(ak, iv, pkt + 16, plain, body);
    if (rc == TGL_OK) rc = make_msg_key(s->key, x, plain, body, mk);
    if (rc == TGL_OK && !tgl_ct_equal(mk, pkt, 16)) rc = TGL_ERR_SECURITY;
    if (rc == TGL_OK) {
        seq = ((uint32_t)plain[0] << 24) | ((uint32_t)plain[1] << 16) | ((uint32_t)plain[2] << 8) | plain[3];
        if (!register_counter(s, seq & 0x3fffffffu)) rc = TGL_ERR_REPLAY;
        else { memcpy(out, plain + 4, body - 4); *outn = body - 4; s->last_open = seq & 0x3fffffffu; }
    }
    tgl_wipe(plain, body); free(plain);
    tgl_wipe(ak, sizeof ak); tgl_wipe(iv, sizeof iv);
    return rc;
}

/* ================================================================== JSON (just what the four messages need) */

#define JDEPTH 24

static const char *skip_ws(const char *p, const char *e)
{
    while (p < e && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++;
    return p;
}

static const char *skip_string(const char *p, const char *e)      /* p at the opening quote */
{
    if (p >= e || *p != '"') return NULL;
    for (p++; p < e; p++) {
        if (*p == '\\') {
            if (++p >= e) return NULL;
            if (*p == 'u') { int i; for (i = 1; i <= 4; i++) if (p + i >= e || !strchr("0123456789abcdefABCDEF", p[i])) return NULL; p += 4; }
            else if (!strchr("\"\\/bfnrt", *p)) return NULL;
        } else if (*p == '"') return p + 1;
        else if ((unsigned char)*p < 0x20) return NULL;
    }
    return NULL;
}

static const char *skip_value(const char *p, const char *e, int depth)
{
    p = skip_ws(p, e);
    if (p >= e || depth > JDEPTH) return NULL;
    if (*p == '"') return skip_string(p, e);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        int obj = *p == '{';
        p = skip_ws(p + 1, e);
        if (p < e && *p == close) return p + 1;
        for (;;) {
            if (obj) {
                p = skip_string(skip_ws(p, e), e);
                if (!p) return NULL;
                p = skip_ws(p, e);
                if (p >= e || *p != ':') return NULL;
                p++;
            }
            p = skip_value(p, e, depth + 1);
            if (!p) return NULL;
            p = skip_ws(p, e);
            if (p >= e) return NULL;
            if (*p == ',') { p = skip_ws(p + 1, e); continue; }
            if (*p == close) return p + 1;
            return NULL;
        }
    }
    if (e - p >= 4 && memcmp(p, "true", 4) == 0) return p + 4;
    if (e - p >= 5 && memcmp(p, "false", 5) == 0) return p + 5;
    if (e - p >= 4 && memcmp(p, "null", 4) == 0) return p + 4;
    if (*p == '-' || (*p >= '0' && *p <= '9')) {
        const char *q = p + (*p == '-');
        if (q >= e || *q < '0' || *q > '9') return NULL;
        while (q < e && strchr("0123456789.eE+-", *q)) q++;
        return q;
    }
    return NULL;
}

/* Decodes the JSON string [s, e) (with quotes) into out (NUL terminated). Returns the length, -1 if it does not fit or is invalid. */
static int str_decode(const char *s, const char *e, char *out, size_t cap)
{
    size_t n = 0;
    const char *p = s + 1;
    if (e - s < 2 || *s != '"' || e[-1] != '"') return -1;
    e--;
    while (p < e) {
        uint32_t cp;
        if (*p != '\\') cp = (unsigned char)*p++;
        else {
            p++;
            switch (*p) {
            case 'b': cp = 8; p++; break;
            case 'f': cp = 12; p++; break;
            case 'n': cp = 10; p++; break;
            case 'r': cp = 13; p++; break;
            case 't': cp = 9; p++; break;
            case 'u': {
                char h[5];
                memcpy(h, p + 1, 4); h[4] = 0;
                cp = (uint32_t)strtoul(h, NULL, 16);
                p += 5;
                if (cp >= 0xd800 && cp < 0xdc00 && e - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                    uint32_t lo;
                    memcpy(h, p + 2, 4);
                    lo = (uint32_t)strtoul(h, NULL, 16);
                    if (lo >= 0xdc00 && lo < 0xe000) { cp = 0x10000 + ((cp - 0xd800) << 10) + (lo - 0xdc00); p += 6; }
                }
                if (cp >= 0xd800 && cp < 0xe000) cp = 0xfffd;
                break;
            }
            default: cp = (unsigned char)*p++; break;     /* \" \\ \/ */
            }
        }
        if (cp < 0x80) { if (n + 1 >= cap) return -1; out[n++] = (char)cp; }
        else if (cp < 0x800) { if (n + 2 >= cap) return -1; out[n++] = (char)(0xc0 | (cp >> 6)); out[n++] = (char)(0x80 | (cp & 63)); }
        else if (cp < 0x10000) { if (n + 3 >= cap) return -1; out[n++] = (char)(0xe0 | (cp >> 12)); out[n++] = (char)(0x80 | ((cp >> 6) & 63)); out[n++] = (char)(0x80 | (cp & 63)); }
        else { if (n + 4 >= cap) return -1; out[n++] = (char)(0xf0 | (cp >> 18)); out[n++] = (char)(0x80 | ((cp >> 12) & 63)); out[n++] = (char)(0x80 | ((cp >> 6) & 63)); out[n++] = (char)(0x80 | (cp & 63)); }
    }
    out[n] = 0;
    return (int)n;
}

/* Finds `key` in the object [p, e). Sets [*vs, *ve) to its value. 0 = absent, -1 = malformed. */
static int obj_find(const char *p, const char *e, const char *key, const char **vs, const char **ve)
{
    p = skip_ws(p, e);
    if (p >= e || *p != '{') return -1;
    p = skip_ws(p + 1, e);
    if (p < e && *p == '}') return 0;
    for (;;) {
        const char *ks = skip_ws(p, e), *ke = skip_string(ks, e), *v, *r;
        char kb[40];
        if (!ke) return -1;
        p = skip_ws(ke, e);
        if (p >= e || *p != ':') return -1;
        v = skip_ws(p + 1, e);
        r = skip_value(v, e, 1);
        if (!r) return -1;
        if (str_decode(ks, ke, kb, sizeof kb) >= 0 && strcmp(kb, key) == 0) { *vs = v; *ve = r; return 1; }
        p = skip_ws(r, e);
        if (p < e && *p == ',') { p++; continue; }
        return (p < e && *p == '}') ? 0 : -1;
    }
}

/* string field: 1 = read, 0 = absent, -1 = present but not a string / too long / malformed */
static int get_str(const char *o, const char *e, const char *key, char *out, size_t cap)
{
    const char *vs, *ve;
    int r = obj_find(o, e, key, &vs, &ve);
    if (r <= 0) return r;
    if (*vs != '"') return -1;
    return str_decode(vs, ve, out, cap) < 0 ? -1 : 1;
}
/* bool field */
static int get_bool(const char *o, const char *e, const char *key, int *out)
{
    const char *vs, *ve;
    int r = obj_find(o, e, key, &vs, &ve);
    if (r <= 0) return r;
    if (ve - vs == 4 && memcmp(vs, "true", 4) == 0) { *out = 1; return 1; }
    if (ve - vs == 5 && memcmp(vs, "false", 5) == 0) { *out = 0; return 1; }
    return -1;
}

/* iterates the array [vs, ve): next element start in *it (NULL start = first). Returns 1 with [*es, *ee), 0 at the end, -1 malformed. */
static int arr_next(const char *vs, const char *ve, const char **it, const char **es, const char **ee)
{
    const char *p;
    if (!*it) {
        p = skip_ws(vs, ve);
        if (p >= ve || *p != '[') return -1;
        p = skip_ws(p + 1, ve);
        if (p < ve && *p == ']') return 0;
    } else {
        p = skip_ws(*it, ve);
        if (p < ve && *p == ']') return 0;
        if (p >= ve || *p != ',') return -1;
        p = skip_ws(p + 1, ve);
    }
    *es = p;
    *ee = skip_value(p, ve, 1);
    if (!*ee) return -1;
    *it = *ee;
    return 1;
}

/* ---- writer ---- */
typedef struct { char *p; size_t cap, n; int err; } jw;
static void jput(jw *w, const char *s, size_t n)
{
    if (w->err) return;
    if (w->n + n + 1 > w->cap) { w->err = 1; return; }
    memcpy(w->p + w->n, s, n);
    w->n += n;
    w->p[w->n] = 0;
}
static void jlit(jw *w, const char *s) { jput(w, s, strlen(s)); }
static void jstr(jw *w, const char *s)
{
    jlit(w, "\"");
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        char b[8];
        switch (c) {
        case '"': jlit(w, "\\\""); break;
        case '\\': jlit(w, "\\\\"); break;
        case '\b': jlit(w, "\\b"); break;
        case '\f': jlit(w, "\\f"); break;
        case '\n': jlit(w, "\\n"); break;
        case '\r': jlit(w, "\\r"); break;
        case '\t': jlit(w, "\\t"); break;
        default:
            if (c < 0x20) { snprintf(b, sizeof b, "\\u%04x", c); jlit(w, b); }
            else jput(w, (const char *)&c, 1);
        }
    }
    jlit(w, "\"");
}
static void jbool(jw *w, int v) { jlit(w, v ? "true" : "false"); }

/* ================================================================== messages */

void tgl_sig_init(tgl_sig_msg *m, tgl_sig_type type)
{
    memset(m, 0, sizeof *m);
    m->type = type;
}

void tgl_sig_free(tgl_sig_msg *m)
{
    if (!m) return;
    free(m->contents);
    memset(m, 0, sizeof *m);
}

static const char *const vstate[3] = { "inactive", "suspended", "active" };

int tgl_sig_build(const tgl_sig_msg *m, uint8_t *out, size_t cap, size_t *outn)
{
    jw w;
    int i;
    if (!m || !out || !outn || cap < 2) return TGL_ERR_ARG;
    w.p = (char *)out; w.cap = cap; w.n = 0; w.err = 0; w.p[0] = 0;
    switch (m->type) {
    case TGL_SIG_INITIAL_SETUP:
        jlit(&w, "{\"@type\": \"InitialSetup\", \"fingerprints\": [");
        for (i = 0; i < m->nfp && i < TGL_SIG_MAX_FP; i++) {
            if (i) jlit(&w, ", ");
            jlit(&w, "{\"fingerprint\": "); jstr(&w, m->fp[i].fingerprint);
            jlit(&w, ", \"hash\": "); jstr(&w, m->fp[i].hash);
            jlit(&w, ", \"setup\": "); jstr(&w, m->fp[i].setup);
            jlit(&w, "}");
        }
        jlit(&w, "], \"pwd\": "); jstr(&w, m->pwd);
        jlit(&w, ", \"renomination\": "); jbool(&w, m->renomination);
        jlit(&w, ", \"ufrag\": "); jstr(&w, m->ufrag);
        jlit(&w, "}");
        break;
    case TGL_SIG_NEGOTIATE: {
        char id[16];
        const char *c = m->contents ? m->contents : "[]";
        const char *s = c, *e = c + strlen(c);
        if (!skip_value(s, e, 0) || *skip_ws(s, e) != '[') return TGL_ERR_ARG;
        snprintf(id, sizeof id, "%lu", (unsigned long)m->exchange_id);
        jlit(&w, "{\"@type\": \"NegotiateChannels\", \"contents\": "); jlit(&w, c);
        jlit(&w, ", \"exchangeId\": "); jstr(&w, id);
        jlit(&w, "}");
        break;
    }
    case TGL_SIG_CANDIDATES:
        jlit(&w, "{\"@type\": \"Candidates\", \"candidates\": [");
        for (i = 0; i < m->ncand && i < TGL_SIG_MAX_CAND; i++) {
            if (i) jlit(&w, ", ");
            jlit(&w, "{\"sdpString\": "); jstr(&w, m->cand[i]); jlit(&w, "}");
        }
        jlit(&w, "]}");
        break;
    case TGL_SIG_MEDIA_STATE: {
        char rot[8];
        if (m->video_state < 0 || m->video_state > 2 || m->screencast_state < 0 || m->screencast_state > 2) return TGL_ERR_ARG;
        snprintf(rot, sizeof rot, "%d", m->video_rotation == 90 || m->video_rotation == 180 || m->video_rotation == 270 ? m->video_rotation : 0);
        jlit(&w, "{\"@type\": \"MediaState\", \"lowBattery\": "); jbool(&w, m->low_battery);
        jlit(&w, ", \"muted\": "); jbool(&w, m->muted);
        jlit(&w, ", \"screencastState\": "); jstr(&w, vstate[m->screencast_state]);
        jlit(&w, ", \"videoRotation\": "); jlit(&w, rot);
        jlit(&w, ", \"videoState\": "); jstr(&w, vstate[m->video_state]);
        jlit(&w, "}");
        break;
    }
    default:
        return TGL_ERR_ARG;
    }
    if (w.err) return TGL_ERR_ARG;
    *outn = w.n;
    return TGL_OK;
}

static int parse_vstate(const char *o, const char *e, const char *key, int *out)
{
    char b[16];
    int r = get_str(o, e, key, b, sizeof b), i;
    *out = 0;
    if (r < 0) return -1;
    if (r == 0) return 0;
    for (i = 0; i < 3; i++) if (strcmp(b, vstate[i]) == 0) *out = i;     /* unknown strings are "inactive" as in tgcalls */
    return 0;
}

static int parse_inner(const char *s, const char *e, tgl_sig_msg *m)
{
    char type[24];
    const char *vs, *ve, *it, *es, *ee;
    int r;
    if (get_str(s, e, "@type", type, sizeof type) != 1) return -1;
    if (strcmp(type, "InitialSetup") == 0) {
        m->type = TGL_SIG_INITIAL_SETUP;
        if (get_str(s, e, "ufrag", m->ufrag, sizeof m->ufrag) != 1) return -1;
        if (get_str(s, e, "pwd", m->pwd, sizeof m->pwd) != 1) return -1;
        r = get_bool(s, e, "renomination", &m->renomination);
        if (r < 0) m->renomination = 0;                                  /* tgcalls: a non-bool value counts as false */
        if (obj_find(s, e, "fingerprints", &vs, &ve) != 1) return -1;
        it = NULL;
        while ((r = arr_next(vs, ve, &it, &es, &ee)) == 1) {
            tgl_sig_fp *f;
            if (m->nfp >= TGL_SIG_MAX_FP) continue;
            f = &m->fp[m->nfp];
            if (get_str(es, ee, "hash", f->hash, sizeof f->hash) != 1 || get_str(es, ee, "setup", f->setup, sizeof f->setup) != 1 ||
                get_str(es, ee, "fingerprint", f->fingerprint, sizeof f->fingerprint) != 1) return -1;
            m->nfp++;
        }
        return r < 0 ? -1 : 0;
    }
    if (strcmp(type, "NegotiateChannels") == 0) {
        char id[24];
        m->type = TGL_SIG_NEGOTIATE;
        r = obj_find(s, e, "exchangeId", &vs, &ve);
        if (r != 1) return -1;
        if (*vs == '"') { if (str_decode(vs, ve, id, sizeof id) < 0) return -1; }
        else if (ve - vs < (long)sizeof id) { memcpy(id, vs, (size_t)(ve - vs)); id[ve - vs] = 0; }
        else return -1;
        m->exchange_id = (uint32_t)strtoul(id, NULL, 10);
        r = obj_find(s, e, "contents", &vs, &ve);
        if (r < 0) return -1;
        if (r == 1) {
            if (*vs != '[') return -1;
            m->contents = (char *)malloc((size_t)(ve - vs) + 1);
            if (!m->contents) return -1;
            memcpy(m->contents, vs, (size_t)(ve - vs));
            m->contents[ve - vs] = 0;
            m->contents_n = (size_t)(ve - vs);
        }
        return 0;
    }
    if (strcmp(type, "Candidates") == 0) {
        m->type = TGL_SIG_CANDIDATES;
        if (obj_find(s, e, "candidates", &vs, &ve) != 1) return -1;
        it = NULL;
        while ((r = arr_next(vs, ve, &it, &es, &ee)) == 1) {
            if (get_str(es, ee, "sdpString", m->ncand < TGL_SIG_MAX_CAND ? m->cand[m->ncand] : (char[TGL_SIG_CAND_LEN]){0}, TGL_SIG_CAND_LEN) != 1)
                return -1;
            if (m->ncand < TGL_SIG_MAX_CAND) m->ncand++;
        }
        return r < 0 ? -1 : 0;
    }
    if (strcmp(type, "MediaState") == 0) {
        int rot = 0;
        m->type = TGL_SIG_MEDIA_STATE;
        if (get_bool(s, e, "muted", &m->muted) < 0 || get_bool(s, e, "lowBattery", &m->low_battery) < 0) return -1;
        if (parse_vstate(s, e, "videoState", &m->video_state) < 0 || parse_vstate(s, e, "screencastState", &m->screencast_state) < 0) return -1;
        r = obj_find(s, e, "videoRotation", &vs, &ve);
        if (r < 0) return -1;
        if (r == 1) {
            char b[16];
            if (*vs == '"' || ve - vs >= (long)sizeof b) return -1;
            memcpy(b, vs, (size_t)(ve - vs)); b[ve - vs] = 0;
            rot = atoi(b);
        }
        m->video_rotation = rot == 90 || rot == 180 || rot == 270 ? rot : 0;
        return 0;
    }
    return -1;
}

int tgl_sig_parse(const uint8_t *in, size_t n, tgl_sig_msg *m)
{
    const char *s = (const char *)in, *e = s + n, *q;
    if (!m) return TGL_ERR_ARG;
    tgl_sig_init(m, TGL_SIG_NONE);
    if (!in || n == 0 || n > TGL_CALLSIG_MAX_PACKET) return TGL_ERR_PROTO;
    q = skip_value(s, e, 0);
    if (!q || skip_ws(q, e) != e || *skip_ws(s, e) != '{') return TGL_ERR_PROTO;
    if (parse_inner(s, e, m) != 0) { tgl_sig_free(m); return TGL_ERR_PROTO; }
    return TGL_OK;
}

/* ================================================================== NegotiateChannels contents */

/* iterates the members of the object [vs, ve): the decoded key (cap kcap) and the value range. 1 = member, 0 = end, -1 = malformed. */
static int obj_next(const char *vs, const char *ve, const char **it, char *key, size_t kcap, const char **v0, const char **v1)
{
    const char *p, *ks, *ke;
    if (!*it) {
        p = skip_ws(vs, ve);
        if (p >= ve || *p != '{') return -1;
        p = skip_ws(p + 1, ve);
        if (p < ve && *p == '}') return 0;
    } else {
        p = skip_ws(*it, ve);
        if (p < ve && *p == '}') return 0;
        if (p >= ve || *p != ',') return -1;
        p = skip_ws(p + 1, ve);
    }
    ks = p; ke = skip_string(ks, ve);
    if (!ke) return -1;
    if (str_decode(ks, ke, key, kcap) < 0) key[0] = 0;          /* a key that does not fit matches nothing */
    p = skip_ws(ke, ve);
    if (p >= ve || *p != ':') return -1;
    *v0 = skip_ws(p + 1, ve);
    *v1 = skip_value(*v0, ve, 1);
    if (!*v1) return -1;
    *it = *v1;
    return 1;
}

/* integer field: 1 = read, 0 = absent, -1 = not a number */
static int get_int(const char *o, const char *e, const char *key, long *out)
{
    const char *vs, *ve;
    char b[24];
    int r = obj_find(o, e, key, &vs, &ve);
    if (r <= 0) return r;
    if (*vs == '"' || ve - vs >= (long)sizeof b) return -1;
    memcpy(b, vs, (size_t)(ve - vs)); b[ve - vs] = 0;
    if (b[0] != '-' && (b[0] < '0' || b[0] > '9')) return -1;
    *out = strtol(b, NULL, 10);
    return 1;
}

static int parse_pt(const char *s, const char *e, tgl_sig_pt *pt)
{
    const char *vs, *ve, *it, *es, *ee, *v0, *v1;
    long v;
    char key[24];                                                 /* the size of tgl_sig_param.key: a longer key decodes to "" and is skipped */
    int r;
    memset(pt, 0, sizeof *pt);
    if (get_int(s, e, "id", &v) != 1 || v < 0 || v > 127) return -1;
    pt->id = (int)v;
    if (get_str(s, e, "name", pt->name, sizeof pt->name) != 1) return -1;
    if (get_int(s, e, "clockrate", &v) != 1 || v < 0 || v > 1000000) return -1;
    pt->clockrate = (int)v;
    r = get_int(s, e, "channels", &v);
    if (r < 0) return -1;
    pt->channels = r == 1 && v >= 0 && v <= 16 ? (int)v : 1;
    r = obj_find(s, e, "feedbackTypes", &vs, &ve);
    if (r < 0) return -1;
    if (r == 1) {
        it = NULL;
        while ((r = arr_next(vs, ve, &it, &es, &ee)) == 1) {
            tgl_sig_fb fb;
            if (get_str(es, ee, "type", fb.type, sizeof fb.type) != 1 || get_str(es, ee, "subtype", fb.subtype, sizeof fb.subtype) != 1) return -1;
            if (pt->nfb < TGL_SIG_MAX_FB) pt->fb[pt->nfb++] = fb;
        }
        if (r < 0) return -1;
    }
    r = obj_find(s, e, "parameters", &vs, &ve);
    if (r < 0) return -1;
    if (r == 1) {
        it = NULL;
        while ((r = obj_next(vs, ve, &it, key, sizeof key, &v0, &v1)) == 1) {
            if (*v0 != '"') return -1;                           /* tgcalls: parameter values are strings */
            if (pt->nparam < 6 && key[0] && str_decode(v0, v1, pt->param[pt->nparam].value, sizeof pt->param[0].value) >= 0) {
                snprintf(pt->param[pt->nparam].key, sizeof pt->param[0].key, "%s", key);
                pt->nparam++;
            }
        }
        if (r < 0) return -1;
    }
    return 0;
}

static int parse_content(const char *s, const char *e, tgl_sig_content *c)
{
    const char *vs, *ve, *it, *es, *ee;
    char t[16], num[24];
    int r;
    memset(c, 0, sizeof *c);
    if (get_str(s, e, "type", t, sizeof t) != 1) return -1;
    if (strcmp(t, "audio") == 0) c->video = 0;
    else if (strcmp(t, "video") == 0) c->video = 1;
    else return -1;
    r = obj_find(s, e, "ssrc", &vs, &ve);
    if (r != 1) return -1;
    if (*vs == '"') { if (str_decode(vs, ve, num, sizeof num) < 0) return -1; }
    else if (ve - vs < (long)sizeof num) { memcpy(num, vs, (size_t)(ve - vs)); num[ve - vs] = 0; }
    else return -1;
    if (num[0] < '0' || num[0] > '9') return -1;
    c->ssrc = (uint32_t)strtoull(num, NULL, 10);
    r = obj_find(s, e, "ssrcGroups", &vs, &ve);
    if (r < 0) return -1;
    if (r == 1) {
        it = NULL;
        while ((r = arr_next(vs, ve, &it, &es, &ee)) == 1) {
            tgl_sig_group g;
            const char *a0, *a1, *ai = NULL, *as, *ae;
            int q;
            memset(&g, 0, sizeof g);
            if (get_str(es, ee, "semantics", g.semantics, sizeof g.semantics) != 1) continue;    /* an unknown, long name */
            if (obj_find(es, ee, "ssrcs", &a0, &a1) != 1) return -1;
            while ((q = arr_next(a0, a1, &ai, &as, &ae)) == 1) {
                char b[24];
                if (*as == '"') { if (str_decode(as, ae, b, sizeof b) < 0) return -1; }
                else if (ae - as < (long)sizeof b) { memcpy(b, as, (size_t)(ae - as)); b[ae - as] = 0; }
                else return -1;
                if (g.n < TGL_SIG_MAX_GROUP_SSRC) g.ssrc[g.n++] = (uint32_t)strtoull(b, NULL, 10);
            }
            if (q < 0) return -1;
            if (c->ngroup < TGL_SIG_MAX_GROUP) c->group[c->ngroup++] = g;
        }
        if (r < 0) return -1;
    }
    r = obj_find(s, e, "payloadTypes", &vs, &ve);
    if (r < 0) return -1;
    if (r == 1) {
        it = NULL;
        while ((r = arr_next(vs, ve, &it, &es, &ee)) == 1) {
            tgl_sig_pt pt;
            if (parse_pt(es, ee, &pt) != 0) continue;            /* an unusable entry (over-long name, bad id) is just not offered to us */
            if (c->npt < TGL_SIG_MAX_PT) c->pt[c->npt++] = pt;
        }
        if (r < 0) return -1;
    }
    r = obj_find(s, e, "rtpExtensions", &vs, &ve);
    if (r < 0) return -1;
    if (r == 1) {
        it = NULL;
        while ((r = arr_next(vs, ve, &it, &es, &ee)) == 1) {
            long id;
            tgl_sig_ext x;
            if (get_int(es, ee, "id", &id) != 1) return -1;
            if (get_str(es, ee, "uri", x.uri, sizeof x.uri) != 1) continue;     /* no uri or an over-long one: not an extension we know */
            x.id = (int)id;
            if (id >= 1 && id <= 255 && c->next < TGL_SIG_MAX_EXT) c->ext[c->next++] = x;
        }
        if (r < 0) return -1;
    }
    return 0;
}

int tgl_sig_contents_parse(const char *contents, tgl_sig_content *out, int max, int *n)
{
    const char *s, *e, *it = NULL, *es, *ee;
    int r, cnt = 0, seen = 0;
    if (!contents || !out || !n || max < 0) return TGL_ERR_ARG;
    *n = 0;
    s = contents; e = contents + strlen(contents);
    if (!skip_value(s, e, 0)) return TGL_ERR_PROTO;
    while ((r = arr_next(s, e, &it, &es, &ee)) == 1) {
        if (++seen > 16) break;                                   /* a sane offer has one or two */
        if (cnt < max) {
            if (parse_content(es, ee, &out[cnt]) != 0) return TGL_ERR_PROTO;
            cnt++;
        }
    }
    if (r < 0) return TGL_ERR_PROTO;
    *n = cnt;
    return TGL_OK;
}

int tgl_sig_contents_build(const tgl_sig_content *c, int n, char **out)
{
    char buf[6144], num[24];
    jw w;
    int i, j, k;
    if (!c || !out || n < 0 || n > TGL_SIG_MAX_CONTENTS) return TGL_ERR_ARG;
    w.p = buf; w.cap = sizeof buf; w.n = 0; w.err = 0; buf[0] = 0;
    jlit(&w, "[");
    for (i = 0; i < n; i++) {
        const tgl_sig_content *x = &c[i];
        if (i) jlit(&w, ", ");
        jlit(&w, "{");
        if (x->npt > 0) {
            jlit(&w, "\"payloadTypes\": [");
            for (j = 0; j < x->npt && j < TGL_SIG_MAX_PT; j++) {
                const tgl_sig_pt *p = &x->pt[j];
                if (j) jlit(&w, ", ");
                snprintf(num, sizeof num, "%d", p->channels);
                jlit(&w, "{\"channels\": "); jlit(&w, num);
                snprintf(num, sizeof num, "%d", p->clockrate);
                jlit(&w, ", \"clockrate\": "); jlit(&w, num);
                jlit(&w, ", \"feedbackTypes\": [");
                for (k = 0; k < p->nfb && k < TGL_SIG_MAX_FB; k++) {
                    if (k) jlit(&w, ", ");
                    jlit(&w, "{\"subtype\": "); jstr(&w, p->fb[k].subtype); jlit(&w, ", \"type\": "); jstr(&w, p->fb[k].type); jlit(&w, "}");
                }
                snprintf(num, sizeof num, "%d", p->id);
                jlit(&w, "], \"id\": "); jlit(&w, num);
                jlit(&w, ", \"name\": "); jstr(&w, p->name);
                jlit(&w, ", \"parameters\": {");
                {   /* keys sorted, as json11's std::map does */
                    int idx[6], m = 0, a, b;
                    for (a = 0; a < p->nparam && a < 6; a++) idx[m++] = a;
                    for (a = 1; a < m; a++) for (b = a; b > 0 && strcmp(p->param[idx[b - 1]].key, p->param[idx[b]].key) > 0; b--) { int t = idx[b]; idx[b] = idx[b - 1]; idx[b - 1] = t; }
                    for (a = 0; a < m; a++) {
                        if (a) jlit(&w, ", ");
                        jstr(&w, p->param[idx[a]].key); jlit(&w, ": "); jstr(&w, p->param[idx[a]].value);
                    }
                }
                jlit(&w, "}}");
            }
            jlit(&w, "], ");
        }
        jlit(&w, "\"rtpExtensions\": [");
        for (k = 0; k < x->next && k < TGL_SIG_MAX_EXT; k++) {
            if (k) jlit(&w, ", ");
            snprintf(num, sizeof num, "%d", x->ext[k].id);
            jlit(&w, "{\"id\": "); jlit(&w, num); jlit(&w, ", \"uri\": "); jstr(&w, x->ext[k].uri); jlit(&w, "}");
        }
        snprintf(num, sizeof num, "%lu", (unsigned long)x->ssrc);
        jlit(&w, "], \"ssrc\": "); jstr(&w, num);
        if (x->ngroup > 0) {
            jlit(&w, ", \"ssrcGroups\": [");
            for (j = 0; j < x->ngroup && j < TGL_SIG_MAX_GROUP; j++) {
                if (j) jlit(&w, ", ");
                jlit(&w, "{\"semantics\": "); jstr(&w, x->group[j].semantics); jlit(&w, ", \"ssrcs\": [");
                for (k = 0; k < x->group[j].n && k < TGL_SIG_MAX_GROUP_SSRC; k++) {
                    if (k) jlit(&w, ", ");
                    snprintf(num, sizeof num, "%lu", (unsigned long)x->group[j].ssrc[k]); jstr(&w, num);
                }
                jlit(&w, "]}");
            }
            jlit(&w, "]");
        }
        jlit(&w, ", \"type\": "); jstr(&w, x->video ? "video" : "audio");
        jlit(&w, "}");
    }
    jlit(&w, "]");
    if (w.err) return TGL_ERR_ARG;
    *out = (char *)malloc(w.n + 1);
    if (!*out) return TGL_ERR_MEM;
    memcpy(*out, buf, w.n + 1);
    return TGL_OK;
}
