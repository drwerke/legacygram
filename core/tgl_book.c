/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Address book sync (see tgl_book.h for the contract). C99, no logging: phones and names must never reach a log.
 *
 * Shape: prepare() builds an in-memory queue of what must be uploaded; step() sends one batch and records the accepted
 * numbers in the "state" (sorted array of what was uploaded). Everything sensitive in the queue is wiped when consumed. */
#include "tgl_book.h"
#include "tgl_cache.h"
#include "tgl_chats_int.h"
#include "tgl_crypto.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define END ((const char *)NULL)
#define MAX_INPUT_SCAN  50000          /* entries examined; the rest counts as over_cap without being looked at */
#define MAX_NAME_CP     60             /* code points per name part: Telegram refuses longer ones */
#define MAX_NAME_BYTES  240
#define MAX_WAIT        (7 * 86400)
#define BLOB_MAGIC      "LGB1"
#define BLOB_VERSION    1u
#define F_WAS_CONTACT   1u
#define F_PLUS          2u             /* the number was written with a leading '+' (international) and was sent so */

int tgl_client_is_test(const tgl_client *c);     /* tgl_client.c (internal) */

typedef struct { int64_t uid; uint8_t hash[16]; uint8_t flags; char ph[16]; } ent_t;      /* ph: digits */
typedef struct { char ph[16]; char *first, *last; int tries, plus; uint8_t hash[16]; } qi_t;

enum { M_NONE = 0, M_IMPORT, M_DELETE };

struct tgl_book {
    tgl_chats *s;
    ent_t *e; size_t ne, cape, nsorted;       /* state, sorted by ph in [0, nsorted); the tail is unsorted until sort_state */
    unsigned rev;
    qi_t *q; size_t nq, capq, qpos;
    int mode, del_pending, del_reset, reset_done;     /* the last three are persisted */
    int run_started;
    tgl_book_status status;
    int done, error;
    char errtext[48];
    int64_t resume_at;
    size_t total, sent, matched, failed;
};

static int64_t g_skew;
void tgl_book_test_skew(int64_t seconds) { g_skew = seconds; }
static int64_t now_s(void) { return (int64_t)time(NULL) + g_skew; }

/* ------------------------------------------------------------------ small helpers */

static void sfree(char **p)
{
    if (*p) {
        tgl_wipe(*p, strlen(*p));
        free(*p);
        *p = NULL;
    }
}

static void qarr_free(qi_t *q, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        sfree(&q[i].first);
        sfree(&q[i].last);
        tgl_wipe(q[i].ph, sizeof q[i].ph);
    }
    free(q);
}

static void qfree(tgl_book *b)
{
    qarr_free(b->q, b->nq);
    b->q = NULL; b->nq = b->capq = b->qpos = 0;
}

static void state_wipe(tgl_book *b)
{
    if (b->e)
        tgl_wipe(b->e, b->cape * sizeof *b->e);
    free(b->e);
    b->e = NULL; b->ne = b->cape = b->nsorted = 0;
}

static int cmp_ent(const void *a, const void *c) { return strcmp(((const ent_t *)a)->ph, ((const ent_t *)c)->ph); }

static void sort_state(tgl_book *b)
{
    if (b->nsorted != b->ne && b->ne > 1)
        qsort(b->e, b->ne, sizeof *b->e, cmp_ent);
    b->nsorted = b->ne;
}

/* Binary search in the sorted prefix. */
static ent_t *state_find(const tgl_book *b, const char *ph)
{
    size_t lo = 0, hi = b->nsorted;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(b->e[mid].ph, ph);
        if (c == 0) return &b->e[mid];
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

static int state_append(tgl_book *b, const ent_t *x)
{
    if (b->ne >= TGL_BOOK_MAX_STATE)
        return TGL_ERR_MEM;
    if (b->ne == b->cape) {
        size_t nc = b->cape ? b->cape * 2 : 256;
        ent_t *p;
        if (nc > TGL_BOOK_MAX_STATE) nc = TGL_BOOK_MAX_STATE;
        p = (ent_t *)realloc(b->e, nc * sizeof *p);
        if (!p) return TGL_ERR_MEM;
        b->e = p; b->cape = nc;
    }
    b->e[b->ne++] = *x;
    return TGL_OK;
}

/* Removes entries [a, a+n) of a SORTED state. */
static void state_remove(tgl_book *b, size_t a, size_t n)
{
    memmove(&b->e[a], &b->e[a + n], (b->ne - a - n) * sizeof *b->e);
    tgl_wipe(&b->e[b->ne - n], n * sizeof *b->e);
    b->ne -= n;
    b->nsorted = b->ne;
}

/* The number as it goes on the wire. The '+' is kept when the address book has it: without it "+39 333..." and a local
 * "39333..." would look the same to the server, which reads numbers without '+' relative to the account's country. */
static tgl_value *wire_phone(const char *ph, int plus)
{
    char w[20];
    tgl_value *v;
    snprintf(w, sizeof w, "%s%s", plus ? "+" : "", ph);
    v = tgl_v_str(w);
    tgl_wipe(w, sizeof w);
    return v;
}

static tgl_value *obj(const tgl_book *b, const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(tgl_client_schema(tgl_chats_x_client(b->s)), name);
    int bad = o == NULL;
    const char *k;
    va_start(ap, name);
    while ((k = va_arg(ap, const char *)) != NULL) {
        tgl_value *v = va_arg(ap, tgl_value *);
        if (bad) tgl_value_free(v);
        else if (!v) bad = 1;
        else if (tgl_v_set(o, k, v) != TGL_OK) bad = 1;
    }
    va_end(ap);
    if (bad) { tgl_value_free(o); return NULL; }
    return o;
}

/* ------------------------------------------------------------------ normalisation */

int tgl_book_normalize_phone(const char *in, char *out, size_t cap)
{
    size_t k = 0, nd = 0;
    int plus = 0, started = 0;
    const unsigned char *p = (const unsigned char *)in;
    char dig[20];
    if (!out || cap < 18)
        return -1;
    out[0] = 0;
    if (!in)
        return -1;
    for (; *p; p++) {
        if (*p >= '0' && *p <= '9') {
            started = 1;
            if (nd >= 15) return -1;
            dig[nd++] = (char)*p;
        } else if (*p == '+' && !started) {
            plus = 1; started = 1;           /* only a leading '+' means anything */
        } else if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z')) {
            return -1;                       /* "1-800-FLOWERS", extensions: not a plain number */
        }                                    /* everything else (space, - ( ) . / NBSP bytes) is a separator */
    }
    if (nd < 5)
        return -1;
    if (plus) out[k++] = '+';
    memcpy(out + k, dig, nd);
    out[k + nd] = 0;
    return (int)nd;
}

/* Strict UTF-8 (no overlongs, surrogates or > U+10FFFF) trimmed of ASCII white space, cut to MAX_NAME_CP code points.
 * Invalid input gives "" (the entry then falls back to its number as name). Returns malloc'ed text or NULL. */
static char *clean_name(const char *in)
{
    size_t a = 0, b = in ? strlen(in) : 0, i, cps = 0, end;
    const unsigned char *u;
    char *r;
    if (!in)
        return strdup("");
    while (a < b && (in[a] == ' ' || (in[a] >= 9 && in[a] <= 13))) a++;
    while (b > a && (in[b - 1] == ' ' || (in[b - 1] >= 9 && in[b - 1] <= 13))) b--;
    u = (const unsigned char *)in;
    end = a;
    for (i = a; i < b;) {
        unsigned c = u[i], need;
        uint32_t cp;
        if (c < 0x80) { need = 0; cp = c; if (c < 0x20 || c == 0x7f) cp = ' '; }
        else if (c >= 0xc2 && c <= 0xdf) { need = 1; cp = c & 0x1f; }
        else if (c >= 0xe0 && c <= 0xef) { need = 2; cp = c & 0x0f; }
        else if (c >= 0xf0 && c <= 0xf4) { need = 3; cp = c & 0x07; }
        else return strdup("");
        {
            unsigned j;
            for (j = 1; j <= need; j++) {
                if (i + j >= b || (u[i + j] & 0xc0) != 0x80) return strdup("");
                cp = (cp << 6) | (u[i + j] & 0x3f);
            }
        }
        if ((need == 2 && cp < 0x800) || (need == 3 && cp < 0x10000) || cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff))
            return strdup("");
        if (cps >= MAX_NAME_CP || end - a + need + 1 > MAX_NAME_BYTES)
            break;
        i += need + 1;
        end = i;
        cps++;
    }
    r = (char *)malloc(end - a + 1);
    if (!r) return NULL;
    memcpy(r, in + a, end - a);
    r[end - a] = 0;
    for (i = 0; r[i]; i++)
        if ((unsigned char)r[i] < 0x20 || r[i] == 0x7f) r[i] = ' ';
    return r;
}

static void name_hash(const char *first, const char *last, uint8_t out[16])
{
    tgl_slice parts[3];
    uint8_t d[32], z = 0;
    parts[0].p = first; parts[0].n = strlen(first);
    parts[1].p = &z; parts[1].n = 1;
    parts[2].p = last; parts[2].n = strlen(last);
    if (tgl_sha256(parts, 3, d) != TGL_OK)
        memset(d, 0xa5, sizeof d);           /* cannot happen; a constant only makes the entry look renamed */
    memcpy(out, d, 16);
    tgl_wipe(d, sizeof d);
}

/* ------------------------------------------------------------------ life cycle */

tgl_book *tgl_book_new(tgl_chats *s)
{
    tgl_book *b;
    if (!s)
        return NULL;
    b = (tgl_book *)calloc(1, sizeof *b);
    if (b)
        b->s = s;
    return b;
}

void tgl_book_clear(tgl_book *b)
{
    if (!b)
        return;
    qfree(b);
    state_wipe(b);
    b->mode = M_NONE; b->del_pending = b->del_reset = b->reset_done = 0;
    b->run_started = 0; b->status = TGL_BOOK_IDLE; b->done = 0; b->error = 0; b->errtext[0] = 0; b->resume_at = 0;
    b->total = b->sent = b->matched = b->failed = 0;
    b->rev++;
}

void tgl_book_free(tgl_book *b)
{
    if (!b)
        return;
    tgl_book_clear(b);
    free(b);
}

unsigned tgl_book_rev(const tgl_book *b) { return b ? b->rev : 0; }

/* ------------------------------------------------------------------ prepare */

typedef struct { char ph[16], disp[20]; size_t idx; int ok, keep; } cand_t;

static int cmp_cand(const void *a, const void *c)
{
    const cand_t *x = (const cand_t *)a, *y = (const cand_t *)c;
    int r = strcmp(x->ph, y->ph);
    if (r) return r;
    return x->idx < y->idx ? -1 : x->idx > y->idx;
}

int tgl_book_prepare(tgl_book *b, const tgl_book_contact *in, size_t n, tgl_book_info *info)
{
    tgl_book_info inf;
    cand_t *c = NULL, *sorted = NULL;
    size_t proc, i, kept = 0, room, newn = 0;
    int rc = TGL_OK;
    qi_t *q = NULL;
    size_t nq = 0;
    memset(&inf, 0, sizeof inf);
    if (info) memset(info, 0, sizeof *info);
    if (!b || (n && !in) || b->del_pending)
        return TGL_ERR_ARG;
    sort_state(b);
    inf.input = n;
    proc = n < MAX_INPUT_SCAN ? n : MAX_INPUT_SCAN;
    if (n > proc)
        inf.over_cap = n - proc;
    if (proc) {
        c = (cand_t *)calloc(proc, sizeof *c);
        sorted = (cand_t *)malloc(proc * sizeof *sorted);
        if (!c || !sorted) { rc = TGL_ERR_MEM; goto done; }
    }
    for (i = 0; i < proc; i++) {
        char norm[20];
        int nd = tgl_book_normalize_phone(in[i].phone, norm, sizeof norm);
        c[i].idx = i;
        if (nd < 0) { inf.invalid++; continue; }
        c[i].ok = 1;
        strcpy(c[i].disp, norm);
        strcpy(c[i].ph, norm[0] == '+' ? norm + 1 : norm);
        tgl_wipe(norm, sizeof norm);
    }
    /* duplicates: the first entry (input order) of equal digits wins */
    if (proc) {
        memcpy(sorted, c, proc * sizeof *sorted);
        qsort(sorted, proc, sizeof *sorted, cmp_cand);
    }
    for (i = 0; i < proc; i++) {
        if (!sorted[i].ok) continue;
        if (i > 0 && sorted[i - 1].ok && strcmp(sorted[i - 1].ph, sorted[i].ph) == 0) { inf.duplicates++; continue; }
        c[sorted[i].idx].keep = 1;
    }
    /* the state must never overflow: new numbers beyond the room are dropped too */
    room = TGL_BOOK_MAX_STATE - b->ne;
    for (i = 0; i < proc; i++) {
        if (!c[i].keep) continue;
        if (kept >= TGL_BOOK_MAX_ENTRIES) { c[i].keep = 0; inf.over_cap++; continue; }
        if (!state_find(b, c[i].ph)) {
            if (newn >= room) { c[i].keep = 0; inf.over_cap++; continue; }
            newn++;
        }
        kept++;
    }
    inf.total = kept;
    q = kept ? (qi_t *)calloc(kept, sizeof *q) : NULL;
    if (kept && !q) { rc = TGL_ERR_MEM; goto done; }
    for (i = 0; i < proc; i++) {
        char *f, *l;
        uint8_t h[16];
        ent_t *old;
        if (!c[i].keep) continue;
        f = clean_name(in[i].first);
        l = clean_name(in[i].last);
        if (!f || !l) { free(f); free(l); rc = TGL_ERR_MEM; goto done; }
        if (!f[0] && !l[0]) {                       /* Telegram refuses nameless contacts: the number is the name */
            free(f);
            f = strdup(c[i].disp);
            if (!f) { free(l); rc = TGL_ERR_MEM; goto done; }
        }
        if (!f[0]) {                                /* surname only: Telegram wants a first name */
            char *t = f;
            f = l; l = t;
        }
        name_hash(f, l, h);
        old = state_find(b, c[i].ph);
        /* an unmatched number that gained its '+' since then is worth asking again */
        if (old && memcmp(old->hash, h, 16) == 0 &&
            !(old->uid == 0 && c[i].disp[0] == '+' && !(old->flags & F_PLUS))) {
            inf.unchanged++;
            sfree(&f); sfree(&l);
            continue;
        }
        strcpy(q[nq].ph, c[i].ph);
        q[nq].first = f; q[nq].last = l; q[nq].tries = 0;
        q[nq].plus = c[i].disp[0] == '+';
        memcpy(q[nq].hash, h, 16);
        nq++;
    }
    inf.to_send = nq;
    qfree(b);
    b->q = q; b->nq = nq; b->capq = kept; b->qpos = 0;
    q = NULL;
    b->mode = nq ? M_IMPORT : M_NONE;
    b->run_started = 0;
    b->status = nq ? TGL_BOOK_RUNNING : TGL_BOOK_IDLE;
    b->done = nq == 0;
    b->error = 0; b->errtext[0] = 0; b->resume_at = 0;
    b->total = nq; b->sent = b->matched = b->failed = 0;
    if (info) *info = inf;
done:
    if (q)
        qarr_free(q, nq);                            /* failure half way: wipe what was built, keep the old queue */
    if (c) { tgl_wipe(c, proc * sizeof *c); free(c); }
    if (sorted) { tgl_wipe(sorted, proc * sizeof *sorted); free(sorted); }
    return rc;
}

/* ------------------------------------------------------------------ step */

static int fail(tgl_book *b, int rc)
{
    const tgl_rpc_error *e;
    size_t i, k = 0;
    b->status = TGL_BOOK_ERROR;
    b->error = rc;
    b->errtext[0] = 0;
    if (rc == TGL_ERR_RPC && (e = tgl_client_last_rpc_error(tgl_chats_x_client(b->s))) != NULL) {
        for (i = 0; e->message[i] && k + 1 < sizeof b->errtext; i++)
            if ((e->message[i] >= 'A' && e->message[i] <= 'Z') || (e->message[i] >= 'a' && e->message[i] <= 'z') ||
                (e->message[i] >= '0' && e->message[i] <= '9') || e->message[i] == '_')
                b->errtext[k++] = e->message[i];
        b->errtext[k] = 0;
    }
    if (rc == TGL_ERR_LOGGED_OUT) {         /* the account is gone: so is what we knew about it */
        tgl_book_clear(b);
        b->status = TGL_BOOK_ERROR; b->error = rc;
    }
    return rc;
}

/* FLOOD_WAIT_x (and FLOOD_PREMIUM_WAIT_x): stop and expose the time to resume. 1 if it was a flood answer. */
static int note_flood(tgl_book *b)
{
    const tgl_rpc_error *e = tgl_client_last_rpc_error(tgl_chats_x_client(b->s));
    const char *us;
    long x;
    if (!e || strncmp(e->message, "FLOOD", 5) != 0)
        return 0;
    us = strrchr(e->message, '_');
    x = us && us[1] ? strtol(us + 1, NULL, 10) : 0;
    if (x <= 0) x = 300;                    /* a flood answer without a number: be patient anyway */
    if (x > MAX_WAIT) x = MAX_WAIT;
    b->status = TGL_BOOK_WAITING;
    b->resume_at = now_s() + x;
    b->error = 0; b->errtext[0] = 0;
    return 1;
}

static int64_t vint(const tgl_value *v)
{
    return v && (v->kind == TGL_V_INT || v->kind == TGL_V_LONG) ? v->i : 0;
}

static int import_batch(tgl_book *b)
{
    size_t n = b->nq - b->qpos, i, nimp, nret;
    tgl_value *vec, *res = NULL;
    const tgl_value *imp, *ret;
    int64_t uid[TGL_BOOK_BATCH];
    uint8_t retry[TGL_BOOK_BATCH], before[TGL_BOOK_BATCH];
    int rc, any_retry = 0;
    int64_t me = 0;
    const tgl_login_info *li;
    if (n > TGL_BOOK_BATCH) n = TGL_BOOK_BATCH;
    vec = tgl_v_vector();
    if (!vec) return fail(b, TGL_ERR_MEM);
    for (i = 0; i < n; i++) {
        qi_t *x = &b->q[b->qpos + i];
        tgl_value *ic = obj(b, "inputPhoneContact", "client_id", tgl_v_int((int64_t)(b->qpos + i + 1)), "phone", wire_phone(x->ph, x->plus),
                            "first_name", tgl_v_str(x->first), "last_name", tgl_v_str(x->last), END);
        if (!ic || tgl_v_push(vec, ic) != TGL_OK) {
            tgl_value_free(vec);
            return fail(b, TGL_ERR_MEM);
        }
    }
    {
        tgl_value *q = obj(b, "contacts.importContacts", "contacts", vec, END);
        rc = tgl_chats_x_call(b->s, q, &res);
    }
    if (rc != TGL_OK) {
        if (rc == TGL_ERR_RPC && note_flood(b)) return TGL_OK;
        return fail(b, rc);
    }
    if (!res || res->kind != TGL_V_OBJECT || !res->name || strcmp(res->name, "contacts.importedContacts") != 0) {
        tgl_value_free(res);
        return fail(b, TGL_ERR_PROTO);
    }
    li = tgl_login_get(tgl_chats_x_client(b->s));
    me = li ? li->user_id : 0;
    memset(uid, 0, sizeof uid); memset(retry, 0, sizeof retry); memset(before, 0, sizeof before);
    imp = tgl_get(res, "imported");
    nimp = imp && imp->kind == TGL_V_VECTOR && imp->items ? (imp->count < 2 * n ? imp->count : 2 * n) : 0;
    for (i = 0; i < nimp; i++) {                    /* the server is untrusted: only ids of THIS batch count */
        int64_t cid = vint(tgl_get(imp->items[i], "client_id")), u = vint(tgl_get(imp->items[i], "user_id"));
        int64_t k = cid - 1 - (int64_t)b->qpos;
        if (k < 0 || k >= (int64_t)n || u <= 0 || u == me || uid[k] != 0) continue;
        uid[k] = u;
        before[k] = (uint8_t)tgl_chats_x_is_contact(b->s, u);      /* BEFORE the answer's users are merged */
    }
    ret = tgl_get(res, "retry_contacts");
    nret = ret && ret->kind == TGL_V_VECTOR && ret->items ? (ret->count < n ? ret->count : n) : 0;
    for (i = 0; i < nret; i++) {
        int64_t k = vint(ret->items[i]) - 1 - (int64_t)b->qpos;
        if (k >= 0 && k < (int64_t)n && uid[k] == 0) retry[k] = 1;
    }
    tgl_chats_x_merge_users(b->s, tgl_get(res, "users"));
    for (i = 0; i < n; i++) {
        qi_t *x = &b->q[b->qpos + i];
        ent_t *old, ne;
        size_t j;
        if (retry[i]) {
            if (++x->tries > TGL_BOOK_MAX_RETRIES) {
                b->failed++;
            } else if (b->nq < (size_t)1 << 20) {            /* re-queue at the end: one more attempt after the delay */
                if (b->nq == b->capq) {
                    size_t nc = b->capq ? b->capq * 2 : 64;
                    qi_t *p = (qi_t *)realloc(b->q, nc * sizeof *p);
                    if (!p) { b->failed++; sfree(&x->first); sfree(&x->last); continue; }
                    b->q = p; b->capq = nc;
                    x = &b->q[b->qpos + i];
                }
                b->q[b->nq] = *x;
                b->nq++;
                x->first = x->last = NULL;
                any_retry = 1;
            }
            continue;
        }
        memset(&ne, 0, sizeof ne);
        strcpy(ne.ph, x->ph);
        memcpy(ne.hash, x->hash, 16);
        ne.uid = uid[i];
        ne.flags = x->plus ? F_PLUS : 0;
        if (uid[i] > 0) {
            int was = before[i];
            old = state_find(b, x->ph);
            if (old && old->uid == uid[i]) {
                was = (old->flags & F_WAS_CONTACT) != 0;       /* a rename keeps what we knew from the first upload */
            } else {
                for (j = 0; j < b->ne; j++)                    /* another number of the same person: same answer */
                    if (b->e[j].uid == uid[i]) { was = (b->e[j].flags & F_WAS_CONTACT) != 0; break; }
            }
            if (was) ne.flags |= F_WAS_CONTACT;
            b->matched++;
            tgl_chats_x_set_contact(b->s, uid[i], 1);
        }
        old = state_find(b, x->ph);
        if (old) *old = ne;
        else if (state_append(b, &ne) != TGL_OK) { tgl_value_free(res); return fail(b, TGL_ERR_MEM); }
        b->sent++;
    }
    tgl_value_free(res);
    for (i = 0; i < n; i++) {                      /* consumed: wipe what the server has now */
        qi_t *x = &b->q[b->qpos + i];
        sfree(&x->first); sfree(&x->last);
        tgl_wipe(x->ph, sizeof x->ph);
    }
    b->qpos += n;
    sort_state(b);
    b->rev++;
    b->status = TGL_BOOK_RUNNING;
    if (any_retry && b->qpos < b->nq) {
        b->status = TGL_BOOK_WAITING;
        b->resume_at = now_s() + TGL_BOOK_RETRY_DELAY;
    }
    return TGL_OK;
}

static int delete_batch(tgl_book *b)
{
    size_t n = b->ne < TGL_BOOK_BATCH ? b->ne : TGL_BOOK_BATCH, i;
    tgl_value *vec = tgl_v_vector(), *res = NULL, *q;
    int rc;
    if (!vec) return fail(b, TGL_ERR_MEM);
    for (i = 0; i < n; i++) {
        tgl_value *sv = wire_phone(b->e[i].ph, (b->e[i].flags & F_PLUS) != 0);
        if (!sv || tgl_v_push(vec, sv) != TGL_OK) {
            tgl_value_free(vec);
            return fail(b, TGL_ERR_MEM);
        }
    }
    q = obj(b, "contacts.deleteByPhones", "phones", vec, END);
    rc = tgl_chats_x_call(b->s, q, &res);
    if (rc != TGL_OK) {
        if (rc == TGL_ERR_RPC && note_flood(b)) return TGL_OK;
        return fail(b, rc);
    }
    if (!res || res->kind != TGL_V_BOOL) {
        tgl_value_free(res);
        return fail(b, TGL_ERR_PROTO);
    }
    tgl_value_free(res);
    for (i = 0; i < n; i++)
        if (b->e[i].uid > 0) {
            tgl_chats_x_set_contact(b->s, b->e[i].uid, 0);
            b->matched++;
        }
    state_remove(b, 0, n);                         /* confirmed: only now do they leave the state */
    b->sent += n;
    b->rev++;
    b->status = TGL_BOOK_RUNNING;
    return TGL_OK;
}

static int reset_saved(tgl_book *b)
{
    tgl_value *res = NULL;
    int rc = tgl_chats_x_call(b->s, obj(b, "contacts.resetSaved", END), &res);
    if (rc != TGL_OK) {
        if (rc == TGL_ERR_RPC && note_flood(b)) return TGL_OK;
        return fail(b, rc);
    }
    if (!res || res->kind != TGL_V_BOOL) {
        tgl_value_free(res);
        return fail(b, TGL_ERR_PROTO);
    }
    tgl_value_free(res);
    b->reset_done = 1;
    b->rev++;
    return TGL_OK;
}

int tgl_book_step(tgl_book *b)
{
    int rc;
    if (!b)
        return TGL_ERR_ARG;
    if (b->mode == M_NONE) {
        if (b->status != TGL_BOOK_IDLE && b->status != TGL_BOOK_ERROR) b->status = TGL_BOOK_IDLE;
        return TGL_OK;
    }
    if (b->status == TGL_BOOK_WAITING) {
        if (now_s() < b->resume_at)
            return TGL_OK;                           /* never hammer: nothing is sent before the time */
        b->status = TGL_BOOK_RUNNING;
    }
    b->status = TGL_BOOK_RUNNING; b->error = 0; b->errtext[0] = 0;
    if (!b->run_started) {
        /* The contact list as the server has it NOW decides who "was already a contact"; nothing is uploaded before it. */
        rc = tgl_chats_load_contacts(b->s);
        if (rc != TGL_OK) return fail(b, rc);
        b->run_started = 1;
    }
    if (b->mode == M_IMPORT) {
        if (b->qpos < b->nq) {
            rc = import_batch(b);
            if (rc != TGL_OK || b->status == TGL_BOOK_WAITING || b->qpos < b->nq)
                return rc;
        }
    } else {
        if (b->ne > 0) {
            rc = delete_batch(b);
            if (rc != TGL_OK || b->status == TGL_BOOK_WAITING || b->ne > 0)
                return rc;
        }
        if (b->del_reset && !b->reset_done) {
            rc = reset_saved(b);
            if (rc != TGL_OK || b->status == TGL_BOOK_WAITING)
                return rc;
        }
    }
    /* everything sent: the contact list is reloaded through the existing path so that the UI sees the result */
    rc = tgl_chats_load_contacts(b->s);
    if (rc != TGL_OK)
        return fail(b, rc);
    if (b->mode == M_DELETE) {
        b->del_pending = b->del_reset = b->reset_done = 0;
        b->rev++;
    }
    qfree(b);
    b->mode = M_NONE; b->run_started = 0; b->status = TGL_BOOK_IDLE; b->done = 1;
    return TGL_OK;
}

void tgl_book_get_progress(const tgl_book *b, tgl_book_progress *o)
{
    size_t i;
    if (!o)
        return;
    memset(o, 0, sizeof *o);
    if (!b)
        return;
    o->status = b->status;
    if (o->status == TGL_BOOK_WAITING && now_s() >= b->resume_at)
        o->status = TGL_BOOK_RUNNING;
    o->done = b->done;
    o->delete_pending = b->del_pending;
    o->deleting = b->mode == M_DELETE;
    o->error = b->status == TGL_BOOK_ERROR ? b->error : 0;
    memcpy(o->error_text, b->errtext, sizeof o->error_text);
    o->resume_at = b->status == TGL_BOOK_WAITING ? b->resume_at : 0;
    o->total = b->total; o->sent = b->sent; o->matched = b->matched; o->failed = b->failed;
    o->uploaded = b->ne;
    for (i = 0; i < b->ne; i++)
        if (b->e[i].uid > 0) o->uploaded_matched++;
}

void tgl_book_cancel(tgl_book *b)
{
    if (!b)
        return;
    if (b->mode == M_IMPORT)
        qfree(b);
    b->mode = M_NONE; b->run_started = 0; b->status = TGL_BOOK_IDLE; b->resume_at = 0;
    b->error = 0; b->errtext[0] = 0;
}

int tgl_book_delete_begin(tgl_book *b, int reset)
{
    size_t i, k = 0;
    if (!b)
        return TGL_ERR_ARG;
    if (!b->del_pending && b->ne == 0 && !reset)
        return TGL_ERR_ARG;
    sort_state(b);
    qfree(b);
    for (i = 0; i < b->ne; i++)                     /* people who were contacts before: nothing to remove, forget them */
        if (!(b->e[i].flags & F_WAS_CONTACT)) {
            if (k != i) b->e[k] = b->e[i];
            k++;
        }
    if (k != b->ne) {
        tgl_wipe(&b->e[k], (b->ne - k) * sizeof *b->e);
        b->ne = b->nsorted = k;
    }
    if (reset) b->del_reset = 1;
    if (!b->del_pending) b->reset_done = 0;
    b->del_pending = 1;
    b->mode = M_DELETE; b->run_started = 0; b->status = TGL_BOOK_RUNNING; b->done = 0;
    b->error = 0; b->errtext[0] = 0; b->resume_at = 0;
    b->total = b->ne; b->sent = b->matched = b->failed = 0;
    b->rev++;
    return TGL_OK;
}

void tgl_book_delete_abort(tgl_book *b)
{
    if (!b)
        return;
    if (b->mode == M_DELETE)
        tgl_book_cancel(b);
    b->del_pending = b->del_reset = b->reset_done = 0;
    b->rev++;
}

size_t tgl_book_forget_unmatched(tgl_book *b)
{
    size_t i, k = 0, n;
    if (!b)
        return 0;
    sort_state(b);
    for (i = 0; i < b->ne; i++)
        if (b->e[i].uid > 0) {
            if (k != i) b->e[k] = b->e[i];
            k++;
        }
    n = b->ne - k;
    if (n) {
        tgl_wipe(&b->e[k], n * sizeof *b->e);
        b->ne = b->nsorted = k;
        b->rev++;
    }
    return n;
}

/* ------------------------------------------------------------------ state blob */

#define HDR_LEN 24      /* magic, version, 4 flag bytes, user id, count */
#define ENT_MIN (8 + 1 + 1 + 5 + 16)

static int identity(const tgl_book *b, int *test, int64_t *uid)
{
    const tgl_login_info *li = tgl_login_get(tgl_chats_x_client(b->s));
    if (!li || li->state != TGL_LOGIN_READY || li->user_id <= 0)
        return TGL_ERR_ARG;
    *test = tgl_client_is_test(tgl_chats_x_client(b->s));
    *uid = li->user_id;
    return TGL_OK;
}

static void p32(uint8_t *p, uint32_t v) { int i; for (i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static void p64(uint8_t *p, uint64_t v) { int i; for (i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i)); }
static uint32_t g32(const uint8_t *p) { uint32_t v = 0; int i; for (i = 0; i < 4; i++) v |= (uint32_t)p[i] << (8 * i); return v; }
static uint64_t g64(const uint8_t *p) { uint64_t v = 0; int i; for (i = 0; i < 8; i++) v |= (uint64_t)p[i] << (8 * i); return v; }

int tgl_book_export(const tgl_book *b, uint8_t **out, size_t *n)
{
    size_t i, len = HDR_LEN, pos;
    uint8_t *buf;
    int test, rc;
    int64_t uid;
    if (out) *out = NULL;
    if (n) *n = 0;
    if (!b || !out || !n)
        return TGL_ERR_ARG;
    rc = identity(b, &test, &uid);
    if (rc != TGL_OK)
        return rc;
    sort_state((tgl_book *)b);                       /* lazy ordering, not observable state */
    for (i = 0; i < b->ne; i++)
        len += 8 + 1 + 1 + strlen(b->e[i].ph) + 16;
    buf = (uint8_t *)malloc(len);
    if (!buf)
        return TGL_ERR_MEM;
    memcpy(buf, BLOB_MAGIC, 4);
    p32(buf + 4, BLOB_VERSION);
    buf[8] = (uint8_t)test; buf[9] = (uint8_t)b->del_pending; buf[10] = (uint8_t)b->del_reset; buf[11] = (uint8_t)b->reset_done;
    p64(buf + 12, (uint64_t)uid);
    p32(buf + 20, (uint32_t)b->ne);
    pos = HDR_LEN;
    for (i = 0; i < b->ne; i++) {
        size_t pl = strlen(b->e[i].ph);
        p64(buf + pos, (uint64_t)b->e[i].uid); pos += 8;
        buf[pos++] = b->e[i].flags;
        buf[pos++] = (uint8_t)pl;
        memcpy(buf + pos, b->e[i].ph, pl); pos += pl;
        memcpy(buf + pos, b->e[i].hash, 16); pos += 16;
    }
    *out = buf; *n = len;
    return TGL_OK;
}

int tgl_book_import(tgl_book *b, const uint8_t *p, size_t n)
{
    size_t pos, i, count;
    int test, rc;
    int64_t uid;
    ent_t *e = NULL;
    if (!b || !p)
        return TGL_ERR_ARG;
    if (b->ne || b->del_pending || b->mode != M_NONE)
        return TGL_ERR_ARG;
    rc = identity(b, &test, &uid);
    if (rc != TGL_OK)
        return rc;
    if (n < HDR_LEN || n > TGL_BOOK_MAX_BLOB || memcmp(p, BLOB_MAGIC, 4) != 0 || g32(p + 4) != BLOB_VERSION)
        return TGL_ERR_PROTO;
    if (p[8] > 1 || p[9] > 1 || p[10] > 1 || p[11] > 1 || (p[11] && !p[10]) || (p[10] && !p[9]))
        return TGL_ERR_PROTO;
    if (p[8] != (uint8_t)test || (int64_t)g64(p + 12) != uid)
        return TGL_ERR_ARG;                           /* another environment or account: not ours */
    count = g32(p + 20);
    if (count > TGL_BOOK_MAX_STATE || count > (n - HDR_LEN) / ENT_MIN)
        return TGL_ERR_PROTO;
    if (count) {
        e = (ent_t *)calloc(count, sizeof *e);
        if (!e) return TGL_ERR_MEM;
    }
    pos = HDR_LEN;
    for (i = 0; i < count; i++) {
        size_t pl, j;
        if (n - pos < 10) goto bad;
        e[i].uid = (int64_t)g64(p + pos); pos += 8;
        e[i].flags = p[pos++];
        pl = p[pos++];
        if (e[i].uid < 0 || e[i].flags > (F_WAS_CONTACT | F_PLUS) || ((e[i].flags & F_WAS_CONTACT) && e[i].uid == 0) || pl < 5 || pl > 15 ||
            n - pos < pl + 16)
            goto bad;
        for (j = 0; j < pl; j++) {
            if (p[pos + j] < '0' || p[pos + j] > '9') goto bad;
            e[i].ph[j] = (char)p[pos + j];
        }
        pos += pl;
        memcpy(e[i].hash, p + pos, 16); pos += 16;
        if (i > 0 && strcmp(e[i - 1].ph, e[i].ph) >= 0) goto bad;      /* strictly ascending: sorted and unique */
    }
    if (pos != n)
        goto bad;                                     /* trailing bytes */
    b->e = e; b->ne = b->cape = b->nsorted = count;
    if (count == 0) { free(e); b->e = NULL; b->cape = 0; }
    b->del_pending = p[9]; b->del_reset = p[10]; b->reset_done = p[11];
    b->rev++;
    return TGL_OK;
bad:
    tgl_wipe(e, count * sizeof *e);
    free(e);
    return TGL_ERR_PROTO;
}

static int context(const tgl_book *b, char *out, size_t cap)
{
    int test, rc;
    int64_t uid;
    rc = identity(b, &test, &uid);
    if (rc != TGL_OK)
        return rc;
    snprintf(out, cap, "legacygram-book-v1:%s:%lld", test ? "test" : "prod", (long long)uid);
    return TGL_OK;
}

int tgl_book_export_sealed(const tgl_book *b, const uint8_t key[32], uint8_t **out, size_t *n)
{
    uint8_t *plain = NULL;
    size_t pn = 0;
    char ctx[64];
    int rc;
    if (out) *out = NULL;
    if (n) *n = 0;
    if (!b || !key || !out || !n)
        return TGL_ERR_ARG;
    if ((rc = context(b, ctx, sizeof ctx)) != TGL_OK || (rc = tgl_book_export(b, &plain, &pn)) != TGL_OK)
        return rc;
    rc = tgl_cache_seal(key, ctx, plain, pn, out, n);
    tgl_wipe(plain, pn);
    free(plain);
    return rc;
}

int tgl_book_import_sealed(tgl_book *b, const uint8_t key[32], const uint8_t *box, size_t n)
{
    uint8_t *plain = NULL;
    size_t pn = 0;
    char ctx[64];
    int rc;
    if (!b || !key || !box)
        return TGL_ERR_ARG;
    if ((rc = context(b, ctx, sizeof ctx)) != TGL_OK)
        return rc;
    if (n > TGL_BOOK_MAX_BLOB + TGL_CACHE_OVERHEAD)
        return TGL_ERR_SECURITY;
    rc = tgl_cache_open(key, ctx, box, n, &plain, &pn);
    if (rc != TGL_OK)
        return rc;
    rc = tgl_book_import(b, plain, pn);
    tgl_wipe(plain, pn);
    free(plain);
    return rc;
}
