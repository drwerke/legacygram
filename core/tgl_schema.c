/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Dynamic TL parser + value codec. Pure C99, no unaligned access. Schemas are immutable after parsing; decoded values belong to the caller. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <zlib.h>
#include "tgl_schema.h"

#define ID_VECTOR    0x1cb5c415u
#define ID_BOOL_TRUE 0x997275b5u
#define ID_BOOL_FALSE 0xbc799737u
#define ID_GZIP      0x3072cfa1u

#define MAX_DEPTH      64        /* maximum decode/encode depth */
#define MAX_TYPE_DEPTH 8         /* nesting of Vector<Vector<...>> in the schema */
#define MAX_FIELDS     1024
#define MAX_PARAMS     16
#define MAX_CONS       200000
#define MAX_NODES      (1u << 19)           /* tgl_value nodes per decode */
#define GZ_MAX_LEVEL   (16u * 1024u * 1024u) /* maximum expansion per level */
#define GZ_MAX_TOTAL   (32u * 1024u * 1024u) /* total expansion per decode */
#define GZ_MAX_NEST    3

/* ---------- schema structures ---------- */

enum { K_INT, K_LONG, K_DOUBLE, K_STRING, K_BYTES, K_I128, K_I256, K_BOOL, K_TRUE,
       K_FLAGS, K_VEC, K_BVEC, K_OBJ, K_BARE, K_ANY };

struct tcons;
typedef struct ttype {
    int kind;
    char *name;                 /* K_OBJ: type name; K_BARE: constructor or type (pct) */
    int pct;                    /* K_BARE: riferimento %Tipo */
    struct ttype *elem;         /* K_VEC / K_BVEC */
    const struct tcons *ref;    /* K_BARE: resolved after parsing (NULL if unknown/ambiguous) */
} ttype;

typedef struct {
    char *name;
    ttype *type;
    int cond;                   /* index of the flags field, -1 if unconditional */
    int bit;
} tfield;

typedef struct tcons {
    char *name;
    uint32_t id;
    char *result;
    int is_method;
    int line;
    tfield *f;
    size_t nf;
    const char **keys;
    int mstate;
    size_t minsz;
} tcons;

struct tgl_schema {
    tcons **all; size_t n, cap;
    tcons **by_id, **by_name, **by_type;
    size_t ntype;
    int layer;
};

/* ---------- utilities ---------- */

static char *dupn(const char *s, size_t n)
{
    char *p;
    if (n == SIZE_MAX) return NULL;
    p = (char *)malloc(n + 1);
    if (!p) return NULL;
    if (n) memcpy(p, s, n);
    p[n] = 0;
    return p;
}

static void seterr(char *err, size_t errn, int line, const char *msg)
{
    if (!err || errn == 0) return;
    if (line > 0) snprintf(err, errn, "line %d: %s", line, msg);
    else snprintf(err, errn, "%s", msg);
}

static int is_ident_n(const char *s, size_t n, int allow_dot)
{
    size_t i, comp = 0;
    if (n == 0) return 0;
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '.') {
            if (!allow_dot || comp == 0 || i + 1 == n) return 0;
            comp = 0;
            continue;
        }
        if (comp == 0 && !(isalpha(c) || c == '_')) return 0;
        if (!(isalnum(c) || c == '_')) return 0;
        comp++;
    }
    return 1;
}

static char last_comp_first(const char *s)
{
    const char *d = strrchr(s, '.');
    return d ? d[1] : s[0];
}

/* ---------- tipi ---------- */

static void type_free(ttype *t)
{
    if (!t) return;
    type_free(t->elem);
    free(t->name);
    free(t);
}

static ttype *type_new(int kind)
{
    ttype *t = (ttype *)calloc(1, sizeof *t);
    if (t) t->kind = kind;
    return t;
}

/* params: names of the generic parameters {X:Type} (treated as "any object") */
static ttype *parse_type(const char *s, size_t n, int depth, char **params, size_t nparams,
                         const char **why)
{
    ttype *t;
    size_t i;
    *why = "invalid type";
    if (n == 0 || depth > MAX_TYPE_DEPTH) return NULL;
    if (s[0] == '!') {
        if (!is_ident_n(s + 1, n - 1, 1)) return NULL;
        return type_new(K_ANY);
    }
    for (i = 0; i < nparams; i++)
        if (strlen(params[i]) == n && memcmp(params[i], s, n) == 0) return type_new(K_ANY);
#define EQ(lit) (n == sizeof(lit) - 1 && memcmp(s, lit, n) == 0)
    if (EQ("int")) return type_new(K_INT);
    if (EQ("long")) return type_new(K_LONG);
    if (EQ("double")) return type_new(K_DOUBLE);
    if (EQ("string")) return type_new(K_STRING);
    if (EQ("bytes")) return type_new(K_BYTES);
    if (EQ("int128")) return type_new(K_I128);
    if (EQ("int256")) return type_new(K_I256);
    if (EQ("true")) return type_new(K_TRUE);
    if (EQ("Bool")) return type_new(K_BOOL);
    if (EQ("Object")) return type_new(K_ANY);
#undef EQ
    if (n > 7 && (memcmp(s, "Vector<", 7) == 0 || memcmp(s, "vector<", 7) == 0)) {
        if (s[n - 1] != '>') return NULL;
        t = type_new(s[0] == 'V' ? K_VEC : K_BVEC);
        if (!t) { *why = "out of memory"; return NULL; }
        t->elem = parse_type(s + 7, n - 8, depth + 1, params, nparams, why);
        if (!t->elem) { type_free(t); return NULL; }
        return t;
    }
    if (s[0] == '%') {
        if (!is_ident_n(s + 1, n - 1, 1)) return NULL;
        t = type_new(K_BARE);
        if (!t) { *why = "out of memory"; return NULL; }
        t->pct = 1;
        t->name = dupn(s + 1, n - 1);
        if (!t->name) { type_free(t); *why = "out of memory"; return NULL; }
        return t;
    }
    if (!is_ident_n(s, n, 1)) return NULL;
    {
        char *nm = dupn(s, n);
        char c;
        if (!nm) { *why = "out of memory"; return NULL; }
        c = last_comp_first(nm);
        t = type_new(islower((unsigned char)c) || c == '_' ? K_BARE : K_OBJ);
        if (!t) { free(nm); *why = "out of memory"; return NULL; }
        t->name = nm;
    }
    return t;
}

/* ---------- indici ---------- */

static int cmp_id(const void *a, const void *b)
{
    uint32_t x = (*(tcons *const *)a)->id, y = (*(tcons *const *)b)->id;
    return x < y ? -1 : x > y ? 1 : 0;
}
static int cmp_name(const void *a, const void *b)
{
    return strcmp((*(tcons *const *)a)->name, (*(tcons *const *)b)->name);
}
static int cmp_type(const void *a, const void *b)
{
    return strcmp((*(tcons *const *)a)->result, (*(tcons *const *)b)->result);
}

static const tcons *find_id(const tgl_schema *s, uint32_t id)
{
    size_t lo = 0, hi = s->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        uint32_t x = s->by_id[mid]->id;
        if (x == id) return s->by_id[mid];
        if (x < id) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

static const tcons *find_name(const tgl_schema *s, const char *name)
{
    size_t lo = 0, hi = s->n;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        int c = strcmp(s->by_name[mid]->name, name);
        if (c == 0) return s->by_name[mid];
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

/* the only non-method constructor with that result type, NULL if none or more than one */
static const tcons *find_unique_type(const tgl_schema *s, const char *type)
{
    size_t lo = 0, hi = s->ntype;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (strcmp(s->by_type[mid]->result, type) < 0) lo = mid + 1; else hi = mid;
    }
    if (lo >= s->ntype || strcmp(s->by_type[lo]->result, type) != 0) return NULL;
    if (lo + 1 < s->ntype && strcmp(s->by_type[lo + 1]->result, type) == 0) return NULL;
    return s->by_type[lo];
}

static void resolve_type(const tgl_schema *s, ttype *t)
{
    if (!t) return;
    if (t->kind == K_BARE) {
        const tcons *c = NULL;
        if (t->pct && !islower((unsigned char)last_comp_first(t->name)))
            c = find_unique_type(s, t->name);
        else {
            c = find_name(s, t->name);
            if (c && c->is_method) c = NULL;
        }
        t->ref = c;
    }
    resolve_type(s, t->elem);
}

static size_t min_size(const ttype *t);

static size_t cons_min(tcons *c, int depth)
{
    size_t i, sum = 0;
    if (c->mstate == 2) return c->minsz;
    if (c->mstate == 1 || depth > 32) return 0;   /* cycle or too deep: 0 is always a valid limit */
    c->mstate = 1;
    for (i = 0; i < c->nf; i++) {
        const ttype *t = c->f[i].type;
        size_t m;
        if (c->f[i].cond >= 0) continue;
        if (t->kind == K_BARE && t->ref) m = cons_min((tcons *)(uintptr_t)t->ref, depth + 1);
        else m = min_size(t);
        sum += m;                     /* al massimo 1024 * 32 */
    }
    c->mstate = 2;
    c->minsz = sum;
    return sum;
}

static size_t min_size(const ttype *t)
{
    switch (t->kind) {
    case K_INT: case K_STRING: case K_BYTES: case K_BOOL: case K_FLAGS: case K_BVEC:
    case K_OBJ: case K_ANY: return 4;
    case K_LONG: case K_DOUBLE: case K_VEC: return 8;
    case K_I128: return 16;
    case K_I256: return 32;
    case K_BARE: return t->ref ? t->ref->minsz : 0;
    default: return 0;
    }
}

/* ---------- liberazione ---------- */

static void cons_free(tcons *c)
{
    size_t i;
    if (!c) return;
    for (i = 0; i < c->nf; i++) {
        free(c->f[i].name);
        type_free(c->f[i].type);
    }
    free(c->f);
    free((void *)c->keys);
    free(c->name);
    free(c->result);
    free(c);
}

void tgl_schema_free(tgl_schema *s)
{
    size_t i;
    if (!s) return;
    for (i = 0; i < s->n; i++) cons_free(s->all[i]);
    free(s->all);
    free(s->by_id);
    free(s->by_name);
    free(s->by_type);
    free(s);
}

int tgl_schema_layer(const tgl_schema *s) { return s ? s->layer : 0; }

/* ---------- parser ---------- */

typedef struct { char *p; size_t n, cap; int oom; } sbuf;

static void sb_add(sbuf *b, const char *s, size_t n)
{
    if (b->oom) return;
    if (n > SIZE_MAX - b->n - 1) { b->oom = 1; return; }
    if (b->n + n + 1 > b->cap) {
        size_t nc = b->cap ? b->cap : 64;
        char *np;
        while (nc < b->n + n + 1) {
            if (nc > SIZE_MAX / 2) { b->oom = 1; return; }
            nc *= 2;
        }
        np = (char *)realloc(b->p, nc);
        if (!np) { b->oom = 1; return; }
        b->p = np;
        b->cap = nc;
    }
    if (n) memcpy(b->p + b->n, s, n);
    b->n += n;
    b->p[b->n] = 0;
}

/* Computes the CRC32 of the normalised line (Telethon/tl-parser rules; {X:Type} loses its braces). toks: NUL-terminated strings. */
static uint32_t calc_crc(const char *name, size_t nname, char **tok, size_t ntok,
                         const char *result, int *oom)
{
    sbuf b;
    size_t i, j;
    uint32_t crc;
    memset(&b, 0, sizeof b);
    sb_add(&b, name, nname);
    for (i = 0; i < ntok; i++) {
        const char *t = tok[i];
        const char *colon, *q;
        size_t tl = strlen(t);
        if (t[0] == '{') {            /* parametri generici: "{X:Type}" diventa "X:Type" (verificato su da9b0d0d) */
            sb_add(&b, " ", 1);
            sb_add(&b, t + 1, tl >= 2 ? tl - 2 : 0);
            continue;
        }
        colon = strchr(t, ':');
        if (!colon) continue;
        q = strchr(colon + 1, '?');
        /* flags.N?true fields omitted */
        if (q && strcmp(q + 1, "true") == 0) {
            const char *d = strchr(colon + 1, '.');
            if (d && d < q) continue;
        }
        sb_add(&b, " ", 1);
        if (strcmp(colon + 1, "bytes") == 0) {
            sb_add(&b, t, (size_t)(colon + 1 - t));
            sb_add(&b, "string", 6);
        } else if (q && strcmp(q + 1, "bytes") == 0) {
            sb_add(&b, t, (size_t)(q + 1 - t));
            sb_add(&b, "string", 6);
        } else {
            sb_add(&b, t, tl);
        }
    }
    sb_add(&b, " = ", 3);
    sb_add(&b, result, strlen(result));
    if (b.oom) { *oom = 1; free(b.p); return 0; }
    for (i = j = 0; i < b.n; i++) {
        char c = b.p[i];
        if (c == '<') b.p[j++] = ' ';
        else if (c == '>') continue;
        else b.p[j++] = c;
    }
    crc = (uint32_t)crc32(0L, (const Bytef *)b.p, (uInt)j);
    free(b.p);
    return crc;
}

typedef struct { char *p; size_t n; } ctext;

/* Removes comments (replaced by spaces, lines preserved) and reads "// LAYER N". */
static int strip_comments(const char *text, size_t n, ctext *out, int *layer, char *err, size_t errn)
{
    size_t i = 0, j = 0;
    char *o;
    if (n == SIZE_MAX) return TGL_ERR_MEM;
    o = (char *)malloc(n + 1);
    if (!o) { seterr(err, errn, 0, "out of memory"); return TGL_ERR_MEM; }
    while (i < n) {
        char c = text[i];
        if (c == 0) {
            free(o);
            seterr(err, errn, 0, "NUL byte in the text");
            return TGL_ERR_PROTO;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '/') {
            size_t k = i + 2, v = 0;
            while (k < n && (text[k] == ' ' || text[k] == '\t')) k++;
            if (n - k > 5 && memcmp(text + k, "LAYER", 5) == 0 && (text[k + 5] == ' ' || text[k + 5] == '\t')) {
                k += 5;
                while (k < n && (text[k] == ' ' || text[k] == '\t')) k++;
                if (k < n && isdigit((unsigned char)text[k])) {
                    while (k < n && isdigit((unsigned char)text[k]) && v < 100000) {
                        v = v * 10 + (size_t)(text[k] - '0');
                        k++;
                    }
                    *layer = (int)v;
                }
            }
            while (i < n && text[i] != '\n') i++;
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '*') {
            size_t k = i + 2;
            int closed = 0;
            while (k + 1 < n) {
                if (text[k] == '*' && text[k + 1] == '/') { closed = 1; break; }
                if (text[k] == '\n') o[j++] = '\n';
                k++;
            }
            if (!closed) {
                int line = 1;
                size_t q;
                for (q = 0; q < i; q++) if (text[q] == '\n') line++;
                free(o);
                seterr(err, errn, line, "unterminated /* comment");
                return TGL_ERR_PROTO;
            }
            o[j++] = ' ';
            i = k + 2;
            continue;
        }
        o[j++] = c;
        i++;
    }
    o[j] = 0;
    out->p = o;
    out->n = j;
    return TGL_OK;
}

/* normalises a statement: collapsed spaces, none around ':' or inside {}, '=' isolated */
static char *normalize_stmt(const char *s, size_t n)
{
    char *o;
    size_t i, j = 0;
    int pending = 0;
    if (n > (SIZE_MAX - 8) / 3) return NULL;
    o = (char *)malloc(n * 3 + 8);
    if (!o) return NULL;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (isspace((unsigned char)c)) { pending = 1; continue; }
        if (c == ':' || c == '}') pending = 0;
        if (c == '=') {
            if (j > 0 && o[j - 1] != ' ') o[j++] = ' ';
            o[j++] = '=';
            pending = 1;
            continue;
        }
        if (pending && j > 0 && o[j - 1] != ':' && o[j - 1] != '{' && o[j - 1] != ' ') o[j++] = ' ';
        pending = 0;
        o[j++] = c;
    }
    o[j] = 0;
    return o;
}

typedef struct {
    tgl_schema *s;
    int mode;           /* 0 types, 1 functions */
    char *err; size_t errn;
} pctx;

static int fail(pctx *pc, int line, const char *msg, int rc)
{
    seterr(pc->err, pc->errn, line, msg);
    return rc;
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int is_builtin_name(const char *s, size_t n)
{
    static const char *const b[] = { "int", "long", "double", "string", "bytes", "int128", "int256", "vector", "Vector" };
    size_t i;
    for (i = 0; i < sizeof b / sizeof b[0]; i++)
        if (strlen(b[i]) == n && memcmp(b[i], s, n) == 0) return 1;
    return 0;
}

static int add_cons(tgl_schema *s, tcons *c)
{
    if (s->n >= MAX_CONS) return TGL_ERR_PROTO;
    if (s->n == s->cap) {
        size_t nc = s->cap ? s->cap * 2 : 256;
        tcons **np = (tcons **)realloc(s->all, nc * sizeof *np);
        if (!np) return TGL_ERR_MEM;
        s->all = np;
        s->cap = nc;
    }
    s->all[s->n++] = c;
    return TGL_OK;
}

static int parse_stmt(pctx *pc, char *norm, int line)
{
    char **tok = NULL;
    size_t ntok = 0, i, k, nsp = 0, eq = (size_t)-1;
    char *params[MAX_PARAMS];
    size_t nparams = 0;
    tcons *c = NULL;
    int rc = TGL_OK, oom = 0;
    char *p;
    const char *head, *hash;
    size_t hlen, namelen;
    int has_id = 0;
    uint32_t id = 0;
    const char *why = NULL;

    for (p = norm; *p; p++) if (*p == ' ') nsp++;
    tok = (char **)malloc((nsp + 2) * sizeof *tok);
    if (!tok) return fail(pc, line, "out of memory", TGL_ERR_MEM);
    for (p = norm; *p; ) {
        tok[ntok++] = p;
        while (*p && *p != ' ') p++;
        if (*p) *p++ = 0;
    }
    /* marcatori ---types--- / ---functions--- */
    k = 0;
    while (k < ntok && strncmp(tok[k], "---", 3) == 0) {
        if (strcmp(tok[k], "---functions---") == 0) pc->mode = 1;
        else if (strcmp(tok[k], "---types---") == 0) pc->mode = 0;
        k++;
    }
    if (k == ntok) goto done;   /* statement vuoto */
    /* builtin type lines: ignored */
    for (i = k; i < ntok; i++) {
        const char *t = tok[i];
        if (strcmp(t, "?") == 0 || strcmp(t, "[") == 0 || strcmp(t, "]") == 0 ||
            (isdigit((unsigned char)t[0]) && strchr(t, '*'))) goto done;
    }
    head = tok[k];
    hash = strchr(head, '#');
    hlen = strlen(head);
    namelen = hash ? (size_t)(hash - head) : hlen;
    if (is_builtin_name(head, namelen)) goto done;
    if (!is_ident_n(head, namelen, 1)) { rc = fail(pc, line, "invalid constructor name", TGL_ERR_PROTO); goto done; }
    if (hash) {
        size_t hl = hlen - namelen - 1, q;
        if (hl < 1 || hl > 8) { rc = fail(pc, line, "invalid #id", TGL_ERR_PROTO); goto done; }
        for (q = 0; q < hl; q++) {
            int h = hexval(hash[1 + q]);
            if (h < 0) { rc = fail(pc, line, "#id is not hexadecimal", TGL_ERR_PROTO); goto done; }
            id = (id << 4) | (uint32_t)h;
        }
        has_id = 1;
    }
    for (i = k + 1; i < ntok; i++) if (strcmp(tok[i], "=") == 0) { eq = i; break; }
    if (eq == (size_t)-1) { rc = fail(pc, line, "missing '='", TGL_ERR_PROTO); goto done; }
    if (eq + 2 != ntok) { rc = fail(pc, line, "missing or multiple result type", TGL_ERR_PROTO); goto done; }
    if (tok[eq + 1][0] == '!' || tok[eq + 1][0] == '%' || tok[eq + 1][0] == '{') {
        rc = fail(pc, line, "invalid result type", TGL_ERR_PROTO); goto done;
    }
    {
        ttype *rt = parse_type(tok[eq + 1], strlen(tok[eq + 1]), 0, NULL, 0, &why);
        if (!rt) { rc = fail(pc, line, "invalid result type", TGL_ERR_PROTO); goto done; }
        type_free(rt);
    }

    c = (tcons *)calloc(1, sizeof *c);
    if (!c) { rc = fail(pc, line, "out of memory", TGL_ERR_MEM); goto done; }
    c->line = line;
    c->is_method = pc->mode;
    c->name = dupn(head, namelen);
    c->result = dupn(tok[eq + 1], strlen(tok[eq + 1]));
    if (!c->name || !c->result) { rc = fail(pc, line, "out of memory", TGL_ERR_MEM); goto done; }
    if (eq - (k + 1) > MAX_FIELDS + MAX_PARAMS) { rc = fail(pc, line, "too many parameters", TGL_ERR_PROTO); goto done; }
    c->f = (tfield *)calloc(eq - (k + 1) + 1, sizeof *c->f);
    if (!c->f) { rc = fail(pc, line, "out of memory", TGL_ERR_MEM); goto done; }

    for (i = k + 1; i < eq; i++) {
        char *t = tok[i], *colon;
        tfield *f;
        size_t j;
        if (t[0] == '{') {
            size_t tl = strlen(t);
            if (t[tl - 1] != '}' ) { rc = fail(pc, line, "unclosed brace", TGL_ERR_PROTO); goto done; }
            colon = memchr(t, ':', tl);
            if (!colon || colon == t + 1 || nparams >= MAX_PARAMS || !is_ident_n(t + 1, (size_t)(colon - t - 1), 0)) {
                rc = fail(pc, line, "invalid generic parameter", TGL_ERR_PROTO); goto done;
            }
            params[nparams] = dupn(t + 1, (size_t)(colon - t - 1));
            if (!params[nparams]) { rc = fail(pc, line, "out of memory", TGL_ERR_MEM); goto done; }
            nparams++;
            continue;
        }
        colon = strchr(t, ':');
        if (!colon || !is_ident_n(t, (size_t)(colon - t), 0) || colon[1] == 0) {
            rc = fail(pc, line, "invalid parameter (expected name:type)", TGL_ERR_PROTO); goto done;
        }
        if (c->nf >= MAX_FIELDS) { rc = fail(pc, line, "too many fields", TGL_ERR_PROTO); goto done; }
        for (j = 0; j < c->nf; j++)
            if (strlen(c->f[j].name) == (size_t)(colon - t) && memcmp(c->f[j].name, t, (size_t)(colon - t)) == 0) {
                rc = fail(pc, line, "duplicate field name", TGL_ERR_PROTO); goto done;
            }
        f = &c->f[c->nf];
        f->cond = -1;
        f->name = dupn(t, (size_t)(colon - t));
        if (!f->name) { rc = fail(pc, line, "out of memory", TGL_ERR_MEM); goto done; }
        c->nf++;
        {
            const char *ty = colon + 1;
            const char *q = strchr(ty, '?');
            if (strcmp(ty, "#") == 0) {
                f->type = type_new(K_FLAGS);
            } else {
                if (q) {
                    const char *d = memchr(ty, '.', (size_t)(q - ty));
                    size_t fl, v = 0, b;
                    int found = -1;
                    if (!d || d == ty || q - d < 2 || q - d > 3) { rc = fail(pc, line, "invalid flags condition", TGL_ERR_PROTO); goto done; }
                    for (b = 1; b < (size_t)(q - d); b++) {
                        if (!isdigit((unsigned char)d[b])) { rc = fail(pc, line, "invalid flag bit", TGL_ERR_PROTO); goto done; }
                        v = v * 10 + (size_t)(d[b] - '0');
                    }
                    if (v > 31) { rc = fail(pc, line, "flag bit out of range", TGL_ERR_PROTO); goto done; }
                    fl = (size_t)(d - ty);
                    for (j = 0; j + 1 < c->nf; j++)
                        if (c->f[j].type && c->f[j].type->kind == K_FLAGS &&
                            strlen(c->f[j].name) == fl && memcmp(c->f[j].name, ty, fl) == 0) found = (int)j;
                    if (found < 0) { rc = fail(pc, line, "flags field not declared before use", TGL_ERR_PROTO); goto done; }
                    f->cond = found;
                    f->bit = (int)v;
                    ty = q + 1;
                }
                f->type = parse_type(ty, strlen(ty), 0, params, nparams, &why);
                if (!f->type) {
                    rc = fail(pc, line, why, strcmp(why, "out of memory") == 0 ? TGL_ERR_MEM : TGL_ERR_PROTO);
                    goto done;
                }
            }
            if (!f->type) { rc = fail(pc, line, "out of memory", TGL_ERR_MEM); goto done; }
        }
    }
    if (c->nf) {
        c->keys = (const char **)malloc(c->nf * sizeof *c->keys);
        if (!c->keys) { rc = fail(pc, line, "out of memory", TGL_ERR_MEM); goto done; }
        for (i = 0; i < c->nf; i++) c->keys[i] = c->f[i].name;
    }
    c->id = has_id ? id : calc_crc(head, namelen, tok + k + 1, eq - (k + 1), tok[eq + 1], &oom);
    if (oom) { rc = fail(pc, line, "out of memory", TGL_ERR_MEM); goto done; }
    rc = add_cons(pc->s, c);
    if (rc) { rc = fail(pc, line, rc == TGL_ERR_MEM ? "out of memory" : "too many constructors", rc); goto done; }
    c = NULL;
done:
    cons_free(c);
    for (i = 0; i < nparams; i++) free(params[i]);
    free(tok);
    return rc;
}

static int build_indexes(pctx *pc)
{
    tgl_schema *s = pc->s;
    size_t i, nt = 0;
    s->by_id = (tcons **)malloc((s->n + 1) * sizeof(tcons *));
    s->by_name = (tcons **)malloc((s->n + 1) * sizeof(tcons *));
    s->by_type = (tcons **)malloc((s->n + 1) * sizeof(tcons *));
    if (!s->by_id || !s->by_name || !s->by_type) return fail(pc, 0, "out of memory", TGL_ERR_MEM);
    for (i = 0; i < s->n; i++) {
        s->by_id[i] = s->by_name[i] = s->all[i];
        if (!s->all[i]->is_method) s->by_type[nt++] = s->all[i];
    }
    s->ntype = nt;
    qsort(s->by_id, s->n, sizeof(tcons *), cmp_id);
    qsort(s->by_name, s->n, sizeof(tcons *), cmp_name);
    qsort(s->by_type, nt, sizeof(tcons *), cmp_type);
    for (i = 1; i < s->n; i++) {
        if (s->by_id[i]->id == s->by_id[i - 1]->id) {
            char m[96];
            snprintf(m, sizeof m, "duplicate id %08x (%.30s)", (unsigned)s->by_id[i]->id, s->by_id[i]->name);
            return fail(pc, s->by_id[i]->line, m, TGL_ERR_PROTO);
        }
        if (strcmp(s->by_name[i]->name, s->by_name[i - 1]->name) == 0) {
            char m[96];
            snprintf(m, sizeof m, "duplicate name %.60s", s->by_name[i]->name);
            return fail(pc, s->by_name[i]->line, m, TGL_ERR_PROTO);
        }
    }
    for (i = 0; i < s->n; i++) {
        size_t j;
        for (j = 0; j < s->all[i]->nf; j++) resolve_type(s, s->all[i]->f[j].type);
    }
    for (i = 0; i < s->n; i++) cons_min(s->all[i], 0);
    return TGL_OK;
}

tgl_schema *tgl_schema_parse(const char *text, size_t n, char *err, size_t errn)
{
    tgl_schema *s;
    ctext ct;
    pctx pc;
    size_t i = 0;
    int line = 1, rc;
    if (err && errn) err[0] = 0;
    if (!text && n) { seterr(err, errn, 0, "null argument"); return NULL; }
    s = (tgl_schema *)calloc(1, sizeof *s);
    if (!s) { seterr(err, errn, 0, "out of memory"); return NULL; }
    if (strip_comments(text ? text : "", n, &ct, &s->layer, err, errn)) { tgl_schema_free(s); return NULL; }
    pc.s = s; pc.mode = 0; pc.err = err; pc.errn = errn;
    while (i < ct.n) {
        size_t st, e;
        char *norm;
        int stline;
        while (i < ct.n && isspace((unsigned char)ct.p[i])) { if (ct.p[i] == '\n') line++; i++; }
        if (i >= ct.n) break;
        st = i;
        stline = line;
        while (i < ct.n && ct.p[i] != ';') { if (ct.p[i] == '\n') line++; i++; }
        e = i;
        if (i < ct.n) i++;           /* salta ';' */
        else {
            /* remainder without ';': allowed only if it is just ---x--- markers */
            norm = normalize_stmt(ct.p + st, e - st);
            if (!norm) { seterr(err, errn, stline, "out of memory"); goto bad; }
            {
                char *q = norm;
                int only_markers = 1;
                while (*q) {
                    if (strncmp(q, "---", 3) != 0) { only_markers = 0; break; }
                    while (*q && *q != ' ') q++;
                    while (*q == ' ') q++;
                }
                free(norm);
                if (!only_markers) { seterr(err, errn, stline, "missing ';' at end of file"); goto bad; }
            }
            break;
        }
        norm = normalize_stmt(ct.p + st, e - st);
        if (!norm) { seterr(err, errn, stline, "out of memory"); goto bad; }
        rc = parse_stmt(&pc, norm, stline);
        free(norm);
        if (rc) goto bad;
    }
    free(ct.p);
    if (build_indexes(&pc)) { tgl_schema_free(s); return NULL; }
    return s;
bad:
    free(ct.p);
    tgl_schema_free(s);
    return NULL;
}

const char *tgl_schema_result_type(const tgl_schema *s, const char *method)
{
    const tcons *c;
    if (!s || !method) return NULL;
    c = find_name(s, method);
    return (c && c->is_method) ? c->result : NULL;
}

/* ---------- values ---------- */

static tgl_value *vnew(tgl_vkind k)
{
    tgl_value *v = (tgl_value *)calloc(1, sizeof *v);
    if (v) v->kind = k;
    return v;
}

void tgl_value_free(tgl_value *v)
{
    size_t i;
    if (!v) return;
    if (v->items) {
        for (i = 0; i < v->count; i++) tgl_value_free(v->items[i]);
        free(v->items);
    }
    if (v->bytes) {
        tgl_wipe(v->bytes, v->nbytes);
        free(v->bytes);
    }
    free(v);
}

tgl_value *tgl_v_int(int64_t x)
{
    tgl_value *v = vnew(TGL_V_INT);
    if (v) v->i = x;
    return v;
}

tgl_value *tgl_v_bool(int b)
{
    tgl_value *v = vnew(TGL_V_BOOL);
    if (v) v->i = b ? 1 : 0;
    return v;
}

tgl_value *tgl_v_double(double d)
{
    tgl_value *v = vnew(TGL_V_DOUBLE);
    if (v) v->d = d;
    return v;
}

tgl_value *tgl_v_bytes(const void *p, size_t n)
{
    tgl_value *v;
    if (n > 0 && !p) return NULL;
    if (n == SIZE_MAX) return NULL;
    v = vnew(TGL_V_BYTES);
    if (!v) return NULL;
    v->bytes = (uint8_t *)malloc(n + 1);
    if (!v->bytes) { free(v); return NULL; }
    if (n) memcpy(v->bytes, p, n);
    v->bytes[n] = 0;
    v->nbytes = n;
    return v;
}

tgl_value *tgl_v_str(const char *s)
{
    return s ? tgl_v_bytes(s, strlen(s)) : NULL;
}

tgl_value *tgl_v_vector(void) { return vnew(TGL_V_VECTOR); }

/* implicit capacity of the items array of a vector with "count" elements */
static size_t vec_cap(size_t count)
{
    size_t c = 4;
    while (c < count) c *= 2;     /* count <= 2^30 in practice; see below for the limit */
    return c;
}

int tgl_v_push(tgl_value *vec, tgl_value *item)
{
    if (!vec || vec->kind != TGL_V_VECTOR || !item || item == vec) {
        if (item != vec) tgl_value_free(item);
        return TGL_ERR_ARG;
    }
    if (vec->count >= ((size_t)1 << 28) ) { tgl_value_free(item); return TGL_ERR_ARG; }
    if (!vec->items || vec->count == vec_cap(vec->count)) {
        size_t nc = vec->items ? vec_cap(vec->count) * 2 : 4;
        tgl_value **ni = (tgl_value **)realloc(vec->items, nc * sizeof *ni);
        if (!ni) { tgl_value_free(item); return TGL_ERR_MEM; }
        vec->items = ni;
    }
    vec->items[vec->count++] = item;
    return TGL_OK;
}

tgl_value *tgl_v_object(const tgl_schema *s, const char *name)
{
    const tcons *c;
    tgl_value *v;
    if (!s || !name) return NULL;
    c = find_name(s, name);
    if (!c) return NULL;
    v = vnew(TGL_V_OBJECT);
    if (!v) return NULL;
    v->name = c->name;
    v->id = c->id;
    v->keys = c->keys;
    if (c->nf) {
        v->items = (tgl_value **)calloc(c->nf, sizeof *v->items);
        if (!v->items) { free(v); return NULL; }
    }
    v->count = c->nf;
    return v;
}

int tgl_v_set(tgl_value *obj, const char *key, tgl_value *v)
{
    size_t i;
    if (!obj || obj->kind != TGL_V_OBJECT || !key || obj == v || (obj->count && (!obj->keys || !obj->items))) {
        if (obj != v) tgl_value_free(v);
        return TGL_ERR_ARG;
    }
    for (i = 0; i < obj->count; i++) {
        if (strcmp(obj->keys[i], key) == 0) {
            tgl_value *old = obj->items[i];
            if (old == v) return TGL_OK;
            obj->items[i] = v;
            tgl_value_free(old);
            return TGL_OK;
        }
    }
    tgl_value_free(v);
    return TGL_ERR_ARG;
}

const tgl_value *tgl_get(const tgl_value *obj, const char *path)
{
    const char *p = path;
    if (!obj || !path) return NULL;
    while (*p) {
        const char *e = strchr(p, '.');
        size_t len = e ? (size_t)(e - p) : strlen(p), i;
        if (len == 0 || !obj) return NULL;
        if (obj->kind == TGL_V_OBJECT) {
            const tgl_value *nx = NULL;
            if (obj->count && (!obj->keys || !obj->items)) return NULL;
            for (i = 0; i < obj->count; i++)
                if (strlen(obj->keys[i]) == len && memcmp(obj->keys[i], p, len) == 0) { nx = obj->items[i]; break; }
            obj = nx;
        } else if (obj->kind == TGL_V_VECTOR) {
            size_t idx = 0;
            for (i = 0; i < len; i++) {
                if (p[i] < '0' || p[i] > '9' || idx > 100000000u) return NULL;
                idx = idx * 10 + (size_t)(p[i] - '0');
            }
            obj = idx < obj->count ? obj->items[idx] : NULL;
        } else {
            return NULL;
        }
        if (!obj) return NULL;
        p += len;
        if (*p == '.') p++;
        else break;
    }
    return obj;
}

/* ---------- decode ---------- */

typedef struct {
    const tgl_schema *s;
    size_t nodes;           /* nodes still allocatable */
    size_t gz_left;         /* remaining gzip expansion budget */
    int gz_depth;
    int rc;
} dctx;

static tgl_value *dnode(dctx *c, tgl_vkind k)
{
    tgl_value *v;
    if (c->nodes == 0) { c->rc = TGL_ERR_PROTO; return NULL; }
    v = vnew(k);
    if (!v) { c->rc = TGL_ERR_MEM; return NULL; }
    c->nodes--;
    return v;
}

static int dec_type(dctx *c, tgl_rbuf *r, const ttype *t, int depth, tgl_value **out);

static int64_t s32(uint32_t v) { return v >= 0x80000000u ? -(int64_t)(0xffffffffu - v) - 1 : (int64_t)v; }
static int64_t s64(uint64_t v) { return v >= 0x8000000000000000ull ? -(int64_t)(~v) - 1 : (int64_t)v; }

static int dec_cons(dctx *c, tgl_rbuf *r, const tcons *cn, int depth, tgl_value **out)
{
    tgl_value *o;
    size_t i;
    int rc = TGL_OK;
    if (depth >= MAX_DEPTH) return TGL_ERR_PROTO;
    o = dnode(c, TGL_V_OBJECT);
    if (!o) return c->rc;
    o->name = cn->name;
    o->id = cn->id;
    o->keys = cn->keys;
    if (cn->nf) {
        o->items = (tgl_value **)calloc(cn->nf, sizeof *o->items);
        if (!o->items) { tgl_value_free(o); return TGL_ERR_MEM; }
    }
    for (i = 0; i < cn->nf; i++) {
        const tfield *f = &cn->f[i];
        if (f->cond >= 0) {
            const tgl_value *fl = o->items[f->cond];
            if (!fl || !(((uint32_t)fl->i >> f->bit) & 1u)) { o->count = i + 1; continue; }
        }
        rc = dec_type(c, r, f->type, depth + 1, &o->items[i]);
        o->count = i + 1;
        if (rc) { tgl_value_free(o); return rc; }
    }
    o->count = cn->nf;
    *out = o;
    return TGL_OK;
}

static int dec_vec_body(dctx *c, tgl_rbuf *r, const ttype *elem, int depth, tgl_value **out)
{
    uint32_t cnt = tgl_r_u32(r);
    size_t m, i;
    tgl_value *v;
    if (r->err) return TGL_ERR_PROTO;
    if (depth >= MAX_DEPTH) return TGL_ERR_PROTO;
    m = min_size(elem);
    if (m > 0 && (size_t)cnt > tgl_r_left(r) / m) return TGL_ERR_PROTO;
    if ((size_t)cnt > c->nodes) return TGL_ERR_PROTO;
    v = dnode(c, TGL_V_VECTOR);
    if (!v) return c->rc;
    if (cnt) {
        v->items = (tgl_value **)calloc(vec_cap(cnt), sizeof *v->items);
        if (!v->items) { tgl_value_free(v); return TGL_ERR_MEM; }
    }
    for (i = 0; i < cnt; i++) {
        int rc = dec_type(c, r, elem, depth + 1, &v->items[i]);
        if (rc) { tgl_value_free(v); return rc; }
        v->count = i + 1;
    }
    *out = v;
    return TGL_OK;
}

static int dec_boxed(dctx *c, tgl_rbuf *r, const ttype *t, int depth, tgl_value **out)
{
    uint32_t id = tgl_r_u32(r);
    const tcons *cn;
    if (r->err) return TGL_ERR_PROTO;
    if (id == ID_GZIP) {
        size_t n, outn, lim;
        const uint8_t *p = tgl_r_bytes(r, &n);
        uint8_t *buf = NULL;
        tgl_rbuf sub;
        int rc;
        if (!p) return TGL_ERR_PROTO;
        if (c->gz_depth >= GZ_MAX_NEST) return TGL_ERR_PROTO;
        lim = c->gz_left < GZ_MAX_LEVEL ? c->gz_left : GZ_MAX_LEVEL;
        rc = tgl_gunzip(p, n, lim, &buf, &outn);
        if (rc) return rc == TGL_ERR_MEM ? rc : TGL_ERR_PROTO;
        c->gz_left -= outn;
        tgl_r_init(&sub, buf, outn);
        c->gz_depth++;
        rc = dec_boxed(c, &sub, t, depth + 1, out);
        c->gz_depth--;
        if (rc == TGL_OK && (sub.err || tgl_r_left(&sub) != 0)) { tgl_value_free(*out); *out = NULL; rc = TGL_ERR_PROTO; }
        tgl_wipe(buf, outn);
        free(buf);
        return rc;
    }
    if (t->kind == K_VEC) {
        if (id != ID_VECTOR) return TGL_ERR_PROTO;
        return dec_vec_body(c, r, t->elem, depth, out);
    }
    if (id == ID_BOOL_TRUE || id == ID_BOOL_FALSE) {
        tgl_value *b;
        if (t->kind != K_ANY) return TGL_ERR_PROTO;
        b = dnode(c, TGL_V_BOOL);
        if (!b) return c->rc;
        b->i = id == ID_BOOL_TRUE;
        *out = b;
        return TGL_OK;
    }
    if (id == ID_VECTOR) return TGL_ERR_PROTO;
    cn = find_id(c->s, id);
    if (!cn) return TGL_ERR_PROTO;
    if (t->kind == K_OBJ) {
        if (cn->is_method) return TGL_ERR_PROTO;
        if (strcmp(cn->result, t->name) != 0 && strcmp(cn->result, "Object") != 0) return TGL_ERR_PROTO;
    }
    return dec_cons(c, r, cn, depth, out);
}

static int dec_type(dctx *c, tgl_rbuf *r, const ttype *t, int depth, tgl_value **out)
{
    tgl_value *v = NULL;
    const uint8_t *p;
    size_t n;
    *out = NULL;
    switch (t->kind) {
    case K_INT: case K_FLAGS: {
        uint32_t x = tgl_r_u32(r);
        if (r->err) return TGL_ERR_PROTO;
        v = dnode(c, TGL_V_INT);
        if (!v) return c->rc;
        v->i = t->kind == K_FLAGS ? (int64_t)x : s32(x);
        break;
    }
    case K_LONG: {
        uint64_t x = tgl_r_u64(r);
        if (r->err) return TGL_ERR_PROTO;
        v = dnode(c, TGL_V_INT);
        if (!v) return c->rc;
        v->i = s64(x);
        break;
    }
    case K_DOUBLE: {
        uint64_t x = tgl_r_u64(r);
        if (r->err) return TGL_ERR_PROTO;
        v = dnode(c, TGL_V_DOUBLE);
        if (!v) return c->rc;
        memcpy(&v->d, &x, sizeof x);
        break;
    }
    case K_STRING: case K_BYTES: case K_I128: case K_I256:
        if (t->kind == K_I128) { n = 16; p = tgl_r_raw(r, n); }
        else if (t->kind == K_I256) { n = 32; p = tgl_r_raw(r, n); }
        else p = tgl_r_bytes(r, &n);
        if (!p || r->err) return TGL_ERR_PROTO;
        v = dnode(c, TGL_V_BYTES);
        if (!v) return c->rc;
        v->bytes = (uint8_t *)malloc(n + 1);
        if (!v->bytes) { free(v); return TGL_ERR_MEM; }
        if (n) memcpy(v->bytes, p, n);
        v->bytes[n] = 0;
        v->nbytes = n;
        break;
    case K_BOOL: {
        uint32_t id = tgl_r_u32(r);
        if (r->err) return TGL_ERR_PROTO;
        if (id != ID_BOOL_TRUE && id != ID_BOOL_FALSE) return TGL_ERR_PROTO;
        v = dnode(c, TGL_V_BOOL);
        if (!v) return c->rc;
        v->i = id == ID_BOOL_TRUE;
        break;
    }
    case K_TRUE:
        v = dnode(c, TGL_V_BOOL);
        if (!v) return c->rc;
        v->i = 1;
        break;
    case K_BVEC:
        return dec_vec_body(c, r, t->elem, depth, out);
    case K_VEC: case K_OBJ: case K_ANY:
        return dec_boxed(c, r, t, depth, out);
    case K_BARE:
        if (!t->ref) return TGL_ERR_PROTO;
        return dec_cons(c, r, t->ref, depth, out);
    default:
        return TGL_ERR_PROTO;
    }
    *out = v;
    return TGL_OK;
}

int tgl_schema_decode(const tgl_schema *s, tgl_rbuf *r, const char *result_type, tgl_value **out)
{
    ttype any, *et = NULL;
    const ttype *t = &any;
    dctx c;
    int rc;
    if (out) *out = NULL;
    if (!s || !r || !out) return TGL_ERR_ARG;
    memset(&any, 0, sizeof any);
    any.kind = K_ANY;
    if (result_type && *result_type) {
        const char *why;
        size_t n = strlen(result_type);
        if (!(n == 1 && isupper((unsigned char)result_type[0]))) {
            et = parse_type(result_type, n, 0, NULL, 0, &why);
            if (!et) return strcmp(why, "out of memory") == 0 ? TGL_ERR_MEM : TGL_ERR_ARG;
            resolve_type(s, et);
            t = et;
        }
    }
    c.s = s; c.nodes = MAX_NODES; c.gz_left = GZ_MAX_TOTAL; c.gz_depth = 0; c.rc = 0;
    rc = dec_type(&c, r, t, 0, out);
    type_free(et);
    if (rc) {
        tgl_value_free(*out);
        *out = NULL;
        if (!r->err) r->err = rc;
    }
    return rc;
}

/* ---------- encode ---------- */

static int enc_type(const tgl_schema *s, tgl_wbuf *w, const ttype *t, const tgl_value *v, int depth);

static int obj_cons(const tgl_schema *s, const tgl_value *v, const tcons **out)
{
    const tcons *cn;
    size_t i;
    if (!v || v->kind != TGL_V_OBJECT || !v->name) return TGL_ERR_ARG;
    cn = find_id(s, v->id);
    if (!cn || strcmp(cn->name, v->name) != 0) return TGL_ERR_ARG;
    if (v->count != cn->nf || (cn->nf && (!v->items || !v->keys))) return TGL_ERR_ARG;
    for (i = 0; i < cn->nf; i++)
        if (v->keys[i] != cn->keys[i] && (!v->keys[i] || strcmp(v->keys[i], cn->keys[i]) != 0)) return TGL_ERR_ARG;
    *out = cn;
    return TGL_OK;
}

static int enc_cons(const tgl_schema *s, tgl_wbuf *w, const tcons *cn, const tgl_value *v, int depth, int boxed)
{
    size_t i, j;
    int rc;
    if (depth >= MAX_DEPTH) return TGL_ERR_ARG;
    if (boxed) tgl_w_u32(w, cn->id);
    for (i = 0; i < cn->nf; i++) {
        const tfield *f = &cn->f[i];
        const tgl_value *it = v->items[i];
        if (f->type->kind == K_FLAGS) {
            uint32_t bits = 0;
            for (j = i + 1; j < cn->nf; j++) {
                const tfield *g = &cn->f[j];
                const tgl_value *gv = v->items[j];
                if (g->cond != (int)i || !gv) continue;
                if (g->type->kind == K_TRUE) {
                    if (gv->kind != TGL_V_BOOL) return TGL_ERR_ARG;
                    if (!gv->i) continue;
                }
                bits |= (uint32_t)1 << g->bit;
            }
            tgl_w_u32(w, bits);
            continue;
        }
        if (f->cond >= 0) {
            if (!it) continue;
            if (f->type->kind == K_TRUE) {
                if (it->kind != TGL_V_BOOL) return TGL_ERR_ARG;
                continue;
            }
        } else if (f->type->kind == K_TRUE) {
            continue;
        } else if (!it) {
            return TGL_ERR_ARG;
        }
        rc = enc_type(s, w, f->type, it, depth + 1);
        if (rc) return rc;
        if (w->err) return w->err;
    }
    return TGL_OK;
}

static int enc_vec(const tgl_schema *s, tgl_wbuf *w, const ttype *elem, const tgl_value *v, int depth, int boxed)
{
    size_t i;
    if (!v || v->kind != TGL_V_VECTOR) return TGL_ERR_ARG;
    if (v->count > 0xffffffffu || (v->count && !v->items)) return TGL_ERR_ARG;
    if (depth >= MAX_DEPTH) return TGL_ERR_ARG;
    if (boxed) tgl_w_u32(w, ID_VECTOR);
    tgl_w_u32(w, (uint32_t)v->count);
    for (i = 0; i < v->count; i++) {
        int rc;
        if (!v->items[i]) return TGL_ERR_ARG;
        rc = enc_type(s, w, elem, v->items[i], depth + 1);
        if (rc) return rc;
        if (w->err) return w->err;
    }
    return TGL_OK;
}

static int enc_type(const tgl_schema *s, tgl_wbuf *w, const ttype *t, const tgl_value *v, int depth)
{
    const tcons *cn;
    int rc;
    if (!v) return TGL_ERR_ARG;
    switch (t->kind) {
    case K_INT:
        if (v->kind != TGL_V_INT || v->i < -2147483647 - 1 || v->i > 4294967295ll) return TGL_ERR_ARG;
        tgl_w_u32(w, (uint32_t)(v->i & 0xffffffff));
        return TGL_OK;
    case K_LONG:
        if (v->kind != TGL_V_INT) return TGL_ERR_ARG;
        tgl_w_u64(w, (uint64_t)v->i);
        return TGL_OK;
    case K_DOUBLE: {
        uint64_t x;
        if (v->kind != TGL_V_DOUBLE) return TGL_ERR_ARG;
        memcpy(&x, &v->d, sizeof x);
        tgl_w_u64(w, x);
        return TGL_OK;
    }
    case K_STRING: case K_BYTES: case K_I128: case K_I256:
        if (v->kind != TGL_V_BYTES || (v->nbytes && !v->bytes)) return TGL_ERR_ARG;
        if (t->kind == K_I128) {
            if (v->nbytes != 16) return TGL_ERR_ARG;
            tgl_w_raw(w, v->bytes, 16);
        } else if (t->kind == K_I256) {
            if (v->nbytes != 32) return TGL_ERR_ARG;
            tgl_w_raw(w, v->bytes, 32);
        } else {
            if (v->nbytes > 0xffffff) return TGL_ERR_ARG;
            tgl_w_bytes(w, v->bytes, v->nbytes);
        }
        return TGL_OK;
    case K_BOOL:
        if (v->kind == TGL_V_BOOL) tgl_w_u32(w, v->i ? ID_BOOL_TRUE : ID_BOOL_FALSE);
        else if (v->kind == TGL_V_OBJECT && v->count == 0 && (v->id == ID_BOOL_TRUE || v->id == ID_BOOL_FALSE))
            tgl_w_u32(w, v->id);
        else return TGL_ERR_ARG;
        return TGL_OK;
    case K_TRUE:
        return TGL_OK;
    case K_FLAGS:
        return TGL_ERR_ARG;     /* handled by enc_cons */
    case K_VEC:
        return enc_vec(s, w, t->elem, v, depth, 1);
    case K_BVEC:
        return enc_vec(s, w, t->elem, v, depth, 0);
    case K_OBJ:
        rc = obj_cons(s, v, &cn);
        if (rc) return rc;
        if (cn->is_method) return TGL_ERR_ARG;
        if (strcmp(cn->result, t->name) != 0 && strcmp(cn->result, "Object") != 0) return TGL_ERR_ARG;
        return enc_cons(s, w, cn, v, depth, 1);
    case K_ANY:
        if (v->kind == TGL_V_BOOL) { tgl_w_u32(w, v->i ? ID_BOOL_TRUE : ID_BOOL_FALSE); return TGL_OK; }
        if (v->kind == TGL_V_VECTOR) {
            ttype any;
            memset(&any, 0, sizeof any);
            any.kind = K_ANY;
            return enc_vec(s, w, &any, v, depth, 1);
        }
        rc = obj_cons(s, v, &cn);
        if (rc) return rc;
        return enc_cons(s, w, cn, v, depth, 1);
    case K_BARE:
        rc = obj_cons(s, v, &cn);
        if (rc) return rc;
        if (!t->ref || t->ref != cn) return TGL_ERR_ARG;
        return enc_cons(s, w, cn, v, depth, 0);
    default:
        return TGL_ERR_ARG;
    }
}

int tgl_schema_encode(const tgl_schema *s, const tgl_value *v, tgl_wbuf *w)
{
    ttype any;
    size_t start;
    int rc;
    if (!s || !v || !w) return TGL_ERR_ARG;
    if (w->err) return w->err;
    memset(&any, 0, sizeof any);
    any.kind = K_ANY;
    start = w->len;
    rc = enc_type(s, w, &any, v, 0);
    if (!rc && w->err) rc = w->err;
    if (rc && !w->err && w->len > start) {
        tgl_wipe(w->data + start, w->len - start);
        w->len = start;
    }
    return rc;
}
