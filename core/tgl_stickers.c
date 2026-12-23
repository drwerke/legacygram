/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Sticker library. See tgl_stickers.h. */
#include "tgl_stickers.h"
#include "tgl_chats_int.h"
#include "tgl_common.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

typedef struct { tgl_sticker_doc *d; size_t n; int64_t hash; int known; } dlist;

typedef struct {
    int64_t id, access_hash;
    int hash, count, has_thumb, thumb_version, thumb_dc;
    char title[128], short_name[64];
    int has_cover; tgl_sticker_doc cover;
    tgl_sticker_doc *d; size_t n;          /* contents: loaded when d != NULL */
    int content_hash;                      /* the set hash the contents were read with (0: none) */
    unsigned used;                         /* for dropping the least recently opened contents */
} sset;

struct tgl_stickers {
    tgl_chats *chats;
    sset *sets; size_t nsets;
    int64_t sets_hash; int sets_known;
    dlist recent, faved;
    sset peek;                             /* the last resolved set that is not installed */
    unsigned rev, use;
};

#define END ((const char *)NULL)
size_t tgl_client_copy_utf8(char *dst, size_t cap, const uint8_t *src, size_t n);   /* tgl_client.c (internal) */

static tgl_value *vobj(const tgl_stickers *l, const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(tgl_client_schema(tgl_chats_x_client(l->chats)), name);
    int bad = o == NULL;
    const char *k;
    va_start(ap, name);
    while ((k = va_arg(ap, const char *)) != NULL) {
        tgl_value *v = va_arg(ap, tgl_value *);
        if (bad) tgl_value_free(v);
        else if (!v || tgl_v_set(o, k, v) != TGL_OK) bad = 1;
    }
    va_end(ap);
    if (bad) { tgl_value_free(o); return NULL; }
    return o;
}

static int is(const tgl_value *o, const char *name) { return o && o->kind == TGL_V_OBJECT && o->name && strcmp(o->name, name) == 0; }
static int64_t vi(const tgl_value *o, const char *k, int64_t def)
{
    const tgl_value *v = o ? tgl_get(o, k) : NULL;
    return v && v->kind == TGL_V_INT ? v->i : def;
}
static void vstr(const tgl_value *o, const char *k, char *out, size_t cap)
{
    const tgl_value *v = o ? tgl_get(o, k) : NULL;
    out[0] = 0;
    if (v && v->kind == TGL_V_BYTES)
        tgl_client_copy_utf8(out, cap, v->bytes, v->nbytes < cap * 4 ? v->nbytes : cap * 4);
}
static const tgl_value *vvec(const tgl_value *o, const char *k)
{
    const tgl_value *v = o ? tgl_get(o, k) : NULL;
    return v && v->kind == TGL_V_VECTOR ? v : NULL;
}

/* The sticker documents of a Vector<Document>, at most cap; masks are left out. */
static int parse_docs(const tgl_value *vec, size_t cap, tgl_sticker_doc **out, size_t *n)
{
    size_t i, count = vec ? vec->count : 0, k = 0;
    tgl_sticker_doc *d;
    if (count > cap * 2) count = cap * 2;
    d = (tgl_sticker_doc *)calloc(count ? (count < cap ? count : cap) : 1, sizeof *d);
    if (!d) return TGL_ERR_MEM;
    for (i = 0; i < count && k < cap; i++)
        if (tgl_chats_x_sticker_doc(vec->items[i], &d[k]) && !d[k].mask) k++;
        else memset(&d[k], 0, sizeof d[k]);
    *out = d; *n = k;
    return TGL_OK;
}

static void list_free(dlist *x) { free(x->d); memset(x, 0, sizeof *x); }
static void set_free(sset *s) { free(s->d); memset(s, 0, sizeof *s); }

void tgl_stickers_clear(tgl_stickers *l)
{
    size_t i;
    if (!l) return;
    for (i = 0; i < l->nsets; i++) set_free(&l->sets[i]);
    free(l->sets); l->sets = NULL; l->nsets = 0;
    l->sets_hash = 0; l->sets_known = 0;
    list_free(&l->recent); list_free(&l->faved);
    set_free(&l->peek);
    l->rev++;
}

unsigned tgl_stickers_rev(const tgl_stickers *l) { return l ? l->rev : 0; }

static sset *set_by_id(const tgl_stickers *l, int64_t id)
{
    size_t i;
    for (i = 0; i < l->nsets; i++)
        if (l->sets[i].id == id) return &l->sets[i];
    return NULL;
}

static const tgl_sticker_doc *find_in(const tgl_sticker_doc *d, size_t n, int64_t id)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (d[i].id == id) return &d[i];
    return NULL;
}

static const tgl_sticker_doc *find_doc(const tgl_stickers *l, int64_t id)
{
    const tgl_sticker_doc *d;
    size_t i;
    if ((d = find_in(l->recent.d, l->recent.n, id)) || (d = find_in(l->faved.d, l->faved.n, id))) return d;
    for (i = 0; i < l->nsets; i++)
        if ((d = find_in(l->sets[i].d, l->sets[i].n, id))) return d;
    for (i = 0; i < l->nsets; i++)
        if (l->sets[i].has_cover && l->sets[i].cover.id == id) return &l->sets[i].cover;
    return NULL;
}

int tgl_stickers_find(const tgl_stickers *l, int64_t doc_id, tgl_sticker_doc *out)
{
    const tgl_sticker_doc *d = l && doc_id ? find_doc(l, doc_id) : NULL;
    if (!d) return 0;
    *out = *d;
    return 1;
}

/* [net] Takes q. NULL answer and an error code on failure. */
static int call(tgl_stickers *l, tgl_value *q, tgl_value **res)
{
    *res = NULL;
    if (!q) return TGL_ERR_MEM;
    return tgl_chats_x_call(l->chats, q, res);
}

/* ---- the set list ---- */

static void parse_set(const tgl_value *o, sset *s)
{
    const tgl_value *th;
    memset(s, 0, sizeof *s);
    s->id = vi(o, "id", 0); s->access_hash = vi(o, "access_hash", 0);
    s->hash = (int)vi(o, "hash", 0); s->count = (int)vi(o, "count", 0);
    vstr(o, "title", s->title, sizeof s->title);
    vstr(o, "short_name", s->short_name, sizeof s->short_name);
    th = vvec(o, "thumbs");
    s->thumb_dc = (int)vi(o, "thumb_dc_id", 0);
    s->thumb_version = (int)vi(o, "thumb_version", 0);
    if (th && s->thumb_dc > 0 && s->thumb_dc <= 15) {
        size_t i;                                  /* only a real picture size: an outline (photoPathSize) is nothing to download */
        for (i = 0; i < th->count; i++)
            if (is(th->items[i], "photoSize") || is(th->items[i], "photoSizeProgressive")) s->has_thumb = 1;
    }
}

static int flag(const tgl_value *o, const char *k) { const tgl_value *v = tgl_get(o, k); return v && v->i; }

static int reload_sets(tgl_stickers *l, int64_t hash)
{
    tgl_value *res = NULL;
    const tgl_value *vec;
    sset *ns;
    size_t i, n = 0, count;
    int rc = call(l, vobj(l, "messages.getAllStickers", "hash", tgl_v_int(hash), END), &res);
    if (rc != TGL_OK) return rc;
    if (is(res, "messages.allStickersNotModified")) {
        tgl_value_free(res);
        l->sets_known = 1;
        return TGL_OK;
    }
    vec = vvec(res, "sets");
    if (!is(res, "messages.allStickers") || !vec) { tgl_value_free(res); return TGL_ERR_PROTO; }
    count = vec->count < TGL_STK_MAX_SETS ? vec->count : TGL_STK_MAX_SETS;
    ns = (sset *)calloc(count ? count : 1, sizeof *ns);
    if (!ns) { tgl_value_free(res); return TGL_ERR_MEM; }
    for (i = 0; i < vec->count && n < count; i++) {
        const tgl_value *o = vec->items[i];
        sset *old;
        if (!o || flag(o, "masks") || flag(o, "emojis") || flag(o, "archived") || vi(o, "id", 0) == 0) continue;
        parse_set(o, &ns[n]);
        old = set_by_id(l, ns[n].id);
        if (old) {                                 /* keep what was opened; a changed hash makes the next opening read it again */
            ns[n].d = old->d; ns[n].n = old->n; old->d = NULL; old->n = 0;
            ns[n].content_hash = old->content_hash; ns[n].used = old->used;
            ns[n].has_cover = old->has_cover; ns[n].cover = old->cover;
        }
        n++;
    }
    for (i = 0; i < l->nsets; i++) set_free(&l->sets[i]);
    free(l->sets);
    l->sets = ns; l->nsets = n;
    l->sets_hash = vi(res, "hash", 0);
    l->sets_known = 1;
    l->rev++;
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_stickers_load_sets(tgl_stickers *l) { return l ? reload_sets(l, l->sets_known ? l->sets_hash : 0) : TGL_ERR_ARG; }
int tgl_stickers_sets_loaded(const tgl_stickers *l) { return l && l->sets_known; }

/* ---- recents and favourites ---- */

static int load_list(tgl_stickers *l, dlist *x, int faved, int64_t hash)
{
    tgl_value *res = NULL, *q;
    tgl_sticker_doc *d = NULL;
    size_t n = 0;
    int rc;
    q = faved ? vobj(l, "messages.getFavedStickers", "hash", tgl_v_int(hash), END)
              : vobj(l, "messages.getRecentStickers", "hash", tgl_v_int(hash), END);
    rc = call(l, q, &res);
    if (rc != TGL_OK) return rc;
    if (is(res, faved ? "messages.favedStickersNotModified" : "messages.recentStickersNotModified")) {
        tgl_value_free(res);
        x->known = 1;
        return TGL_OK;
    }
    if (!is(res, faved ? "messages.favedStickers" : "messages.recentStickers") || !vvec(res, "stickers")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    rc = parse_docs(vvec(res, "stickers"), TGL_STK_MAX_RECENT, &d, &n);
    if (rc == TGL_OK) {
        free(x->d);
        x->d = d; x->n = n; x->known = 1;
        x->hash = vi(res, "hash", 0);
        l->rev++;
    }
    tgl_value_free(res);
    return rc;
}

int tgl_stickers_load_recent(tgl_stickers *l) { return l ? load_list(l, &l->recent, 0, l->recent.known ? l->recent.hash : 0) : TGL_ERR_ARG; }
int tgl_stickers_load_faved(tgl_stickers *l) { return l ? load_list(l, &l->faved, 1, l->faved.known ? l->faved.hash : 0) : TGL_ERR_ARG; }

/* A sticker was sent: it becomes the newest recent one at once. The server keeps its own list and its hash then differs from ours,
 * so the next load brings the server's version. */
static void used(void *ctx, const tgl_sticker_doc *doc)
{
    tgl_stickers *l = (tgl_stickers *)ctx;
    tgl_sticker_doc copy = *doc, *nd;
    size_t i = 0;
    while (i < l->recent.n && l->recent.d[i].id != copy.id) i++;
    if (i == l->recent.n) {
        if (l->recent.n < TGL_STK_MAX_RECENT) {
            nd = (tgl_sticker_doc *)realloc(l->recent.d, (l->recent.n + 1) * sizeof *nd);
            if (!nd) return;
            l->recent.d = nd;
            l->recent.n++;
        } else {
            i--;                                    /* full: the oldest falls off */
        }
    }
    memmove(&l->recent.d[1], &l->recent.d[0], i * sizeof copy);
    l->recent.d[0] = copy;
    l->rev++;
}

/* ---- set contents ---- */

static void drop_old_contents(tgl_stickers *l)
{
    size_t i, loaded;
    sset *old;
    for (;;) {
        for (i = 0, loaded = 0, old = NULL; i < l->nsets; i++)
            if (l->sets[i].d) {
                loaded++;
                if (!old || l->sets[i].used < old->used) old = &l->sets[i];
            }
        if (loaded <= TGL_STK_LOADED_SETS || !old) return;
        free(old->d); old->d = NULL; old->n = 0; old->content_hash = 0;
    }
}

static tgl_value *input_set(const tgl_stickers *l, int64_t id, int64_t access_hash, const char *short_name)
{
    if (short_name && short_name[0])
        return vobj(l, "inputStickerSetShortName", "short_name", tgl_v_str(short_name), END);
    return vobj(l, "inputStickerSetID", "id", tgl_v_int(id), "access_hash", tgl_v_int(access_hash), END);
}

int tgl_stickers_load_set(tgl_stickers *l, int64_t set_id)
{
    tgl_value *res = NULL;
    tgl_sticker_doc *d = NULL;
    size_t n = 0;
    sset *s;
    int rc, held;
    if (!l || !(s = set_by_id(l, set_id))) return TGL_ERR_ARG;
    s->used = ++l->use;
    held = s->d ? s->content_hash : 0;
    rc = call(l, vobj(l, "messages.getStickerSet", "stickerset", input_set(l, s->id, s->access_hash, NULL), "hash", tgl_v_int(held), END), &res);
    if (rc != TGL_OK) return rc;
    if (!(s = set_by_id(l, set_id))) { tgl_value_free(res); return TGL_ERR_ARG; }   /* cleared meanwhile */
    if (is(res, "messages.stickerSetNotModified")) { tgl_value_free(res); return TGL_OK; }
    if (!is(res, "messages.stickerSet") || !vvec(res, "documents")) { tgl_value_free(res); return TGL_ERR_PROTO; }
    rc = parse_docs(vvec(res, "documents"), TGL_STK_MAX_PER_SET, &d, &n);
    if (rc == TGL_OK) {
        free(s->d);
        s->d = d; s->n = n;
        s->content_hash = (int)vi(res, "set.hash", s->hash);
        s->has_cover = n > 0;
        if (n) s->cover = d[0];
        drop_old_contents(l);
        l->rev++;
    }
    tgl_value_free(res);
    return rc;
}

/* The file reference of a sticker expired: read again the list it is in. */
static int refresh(void *ctx, tgl_sticker_doc *doc)
{
    tgl_stickers *l = (tgl_stickers *)ctx;
    int64_t id = doc->id;
    const tgl_sticker_doc *d = find_doc(l, id);
    size_t i;
    int rc = TGL_ERR_ARG, in_recent = find_in(l->recent.d, l->recent.n, id) != NULL, in_faved = find_in(l->faved.d, l->faved.n, id) != NULL;
    sset *s;
    if (d && !doc->set_id) doc->set_id = d->set_id;      /* a download asks with the id alone */
    s = set_by_id(l, doc->set_id);
    if (s) {
        free(s->d); s->d = NULL; s->n = 0; s->content_hash = 0; s->has_cover = 0;
        rc = tgl_stickers_load_set(l, doc->set_id);
        if (rc != TGL_OK) return rc;
        s = set_by_id(l, doc->set_id);
        d = s ? find_in(s->d, s->n, id) : NULL;
        if (d) {
            *doc = *d;
            for (i = 0; i < l->recent.n; i++) if (l->recent.d[i].id == id) l->recent.d[i] = *doc;
            for (i = 0; i < l->faved.n; i++) if (l->faved.d[i].id == id) l->faved.d[i] = *doc;
            return TGL_OK;
        }
    }
    if (in_recent && (rc = load_list(l, &l->recent, 0, 0)) != TGL_OK) return rc;
    if (in_faved && !find_in(l->recent.d, l->recent.n, id) && (rc = load_list(l, &l->faved, 1, 0)) != TGL_OK) return rc;
    if ((d = find_in(l->recent.d, l->recent.n, id)) || (d = find_in(l->faved.d, l->faved.n, id))) {
        *doc = *d;
        return TGL_OK;
    }
    return TGL_ERR_ARG;
}

/* ---- views ---- */

static void set_view(const sset *s, int installed, tgl_sticker_set_view *out)
{
    memset(out, 0, sizeof *out);
    out->id = s->id; out->access_hash = s->access_hash; out->count = s->count; out->installed = installed;
    out->loaded = s->d != NULL;
    out->has_thumb = s->has_thumb; out->thumb_version = s->thumb_version;
    out->cover_id = s->has_cover ? s->cover.id : 0;
    out->title = s->title; out->short_name = s->short_name;
}

size_t tgl_stickers_set_count(const tgl_stickers *l) { return l ? l->nsets : 0; }
int tgl_stickers_set_at(const tgl_stickers *l, size_t i, tgl_sticker_set_view *out)
{
    if (!l || !out || i >= l->nsets) return 0;
    set_view(&l->sets[i], 1, out);
    return 1;
}

static const tgl_sticker_doc *source(const tgl_stickers *l, tgl_stk_source src, int64_t set_id, size_t *n)
{
    const sset *s;
    *n = 0;
    if (!l) return NULL;
    if (src == TGL_STK_RECENT) { *n = l->recent.n; return l->recent.d; }
    if (src == TGL_STK_FAVED) { *n = l->faved.n; return l->faved.d; }
    s = set_by_id(l, set_id);
    if (!s) return NULL;
    *n = s->n;
    return s->d;
}

size_t tgl_stickers_count(const tgl_stickers *l, tgl_stk_source src, int64_t set_id)
{
    size_t n;
    (void)source(l, src, set_id, &n);
    return n;
}

int tgl_stickers_at(const tgl_stickers *l, tgl_stk_source src, int64_t set_id, size_t i, tgl_sticker_doc *out)
{
    size_t n;
    const tgl_sticker_doc *d = source(l, src, set_id, &n);
    if (!d || !out || i >= n) return 0;
    *out = d[i];
    return 1;
}

int tgl_stickers_ref(const tgl_stickers *l, int64_t doc_id, int thumb, tgl_media_ref *ref)
{
    const tgl_sticker_doc *d = l && ref && doc_id ? find_doc(l, doc_id) : NULL;
    if (!d || d->dc <= 0 || d->dc > 15) return TGL_ERR_ARG;
    if (thumb ? !d->thumb_type[0] : (d->kind != 1 || d->size > TGL_MEDIA_MAX_STICKER)) return TGL_ERR_ARG;
    memset(ref, 0, sizeof *ref);
    ref->kind = thumb ? TGL_MREF_STICKER_THUMB : TGL_MREF_STICKER;
    ref->id = d->id; ref->access_hash = d->access_hash; ref->dc_id = d->dc;
    memcpy(ref->file_ref, d->file_ref, (size_t)d->file_ref_len);
    ref->file_ref_len = d->file_ref_len;
    if (thumb) memcpy(ref->thumb_type, d->thumb_type, sizeof d->thumb_type);
    else ref->size_hint = d->size;
    return TGL_OK;
}

int tgl_stickers_set_thumb_ref(const tgl_stickers *l, int64_t set_id, tgl_media_ref *ref)
{
    const sset *s = l && ref ? set_by_id(l, set_id) : NULL;
    if (!s || !s->has_thumb) return TGL_ERR_ARG;
    memset(ref, 0, sizeof *ref);
    ref->kind = TGL_MREF_SET_THUMB;
    ref->id = s->id; ref->access_hash = s->access_hash; ref->dc_id = s->thumb_dc; ref->thumb_version = s->thumb_version;
    return TGL_OK;
}

/* ---- the set of a received sticker, and installing ---- */

int tgl_stickers_resolve(tgl_stickers *l, const tgl_sticker_doc *doc, tgl_sticker_set_view *out)
{
    tgl_value *res = NULL;
    const tgl_value *set;
    sset *s = NULL;
    size_t i;
    int rc;
    if (!l || !doc || !out || (!doc->set_id && !doc->set_name[0])) return TGL_ERR_ARG;
    for (i = 0; i < l->nsets && !s; i++)
        if (doc->set_id ? l->sets[i].id == doc->set_id : strcmp(l->sets[i].short_name, doc->set_name) == 0) s = &l->sets[i];
    if (s) { set_view(s, 1, out); return TGL_OK; }
    rc = call(l, vobj(l, "messages.getStickerSet", "stickerset", input_set(l, doc->set_id, doc->set_hash, doc->set_name),
                      "hash", tgl_v_int(0), END), &res);
    if (rc != TGL_OK) return rc;
    set = is(res, "messages.stickerSet") ? tgl_get(res, "set") : NULL;
    if (!set || vi(set, "id", 0) == 0 || flag(set, "masks") || flag(set, "emojis")) { tgl_value_free(res); return TGL_ERR_ARG; }
    set_free(&l->peek);
    parse_set(set, &l->peek);
    set_view(&l->peek, tgl_get(set, "installed_date") != NULL && !flag(set, "archived"), out);
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_stickers_install(tgl_stickers *l, int64_t set_id, int64_t access_hash)
{
    tgl_value *res = NULL;
    int rc;
    if (!l || !set_id) return TGL_ERR_ARG;
    rc = call(l, vobj(l, "messages.installStickerSet", "stickerset", input_set(l, set_id, access_hash, NULL),
                      "archived", tgl_v_bool(0), END), &res);
    if (rc != TGL_OK) return rc;
    if (!is(res, "messages.stickerSetInstallResultSuccess") && !is(res, "messages.stickerSetInstallResultArchive")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    tgl_value_free(res);
    /* Installed: a failure to read the list again is not a failure of the installation (the next opening reads it). */
    (void)reload_sets(l, 0);
    return TGL_OK;
}

/* ---- cache blob ---- */

#define BLOB_MAGIC 0x54534c54u          /* "TLST" */
#define BLOB_VERSION 1u

typedef struct { uint8_t *p; size_t n, cap; int err; } wb;
static void wput(wb *w, const void *d, size_t n)
{
    if (w->err) return;
    if (w->n + n > w->cap) {
        size_t c = w->cap ? w->cap * 2 : 4096;
        uint8_t *q;
        while (c < w->n + n) c *= 2;
        q = (uint8_t *)realloc(w->p, c);
        if (!q) { w->err = 1; return; }
        w->p = q; w->cap = c;
    }
    memcpy(w->p + w->n, d, n);
    w->n += n;
}
static void wint(wb *w, uint64_t v, int bytes) { uint8_t b[8]; int i; for (i = 0; i < bytes; i++) b[i] = (uint8_t)(v >> (8 * i)); wput(w, b, (size_t)bytes); }
static void wtext(wb *w, const char *s) { size_t n = strlen(s); wint(w, n, 1); wput(w, s, n); }

typedef struct { const uint8_t *p; size_t n, pos; int bad; } rb;
static const uint8_t *rget(rb *r, size_t k)
{
    const uint8_t *p;
    if (r->bad || k > r->n - r->pos) { r->bad = 1; return NULL; }
    p = r->p + r->pos;
    r->pos += k;
    return p;
}
static uint64_t rint_(rb *r, int bytes)
{
    const uint8_t *p = rget(r, (size_t)bytes);
    uint64_t v = 0;
    int i;
    for (i = 0; p && i < bytes; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}
static void rtext(rb *r, char *out, size_t cap)
{
    size_t n = (size_t)rint_(r, 1);
    const uint8_t *p;
    out[0] = 0;
    if (n >= cap) { r->bad = 1; return; }
    p = rget(r, n);
    if (p) tgl_client_copy_utf8(out, cap, p, n);
}

static void wdoc(wb *w, const tgl_sticker_doc *d)
{
    wint(w, (uint64_t)d->id, 8); wint(w, (uint64_t)d->access_hash, 8); wint(w, (uint64_t)d->set_id, 8); wint(w, (uint64_t)d->set_hash, 8);
    wint(w, (uint32_t)d->dc, 1); wint(w, (uint32_t)d->size, 4); wint(w, (uint32_t)d->w, 2); wint(w, (uint32_t)d->h, 2);
    wint(w, (uint32_t)d->thumb_w, 2); wint(w, (uint32_t)d->thumb_h, 2); wint(w, (uint32_t)d->kind, 1);
    wtext(w, d->thumb_type); wtext(w, d->alt); wtext(w, d->set_name);
    wint(w, (uint32_t)d->file_ref_len, 1); wput(w, d->file_ref, (size_t)d->file_ref_len);
}

static void rdoc(rb *r, tgl_sticker_doc *d)
{
    const uint8_t *p;
    memset(d, 0, sizeof *d);
    d->id = (int64_t)rint_(r, 8); d->access_hash = (int64_t)rint_(r, 8); d->set_id = (int64_t)rint_(r, 8); d->set_hash = (int64_t)rint_(r, 8);
    d->dc = (int)rint_(r, 1); d->size = (int)(rint_(r, 4) & 0x7fffffff); d->w = (int)rint_(r, 2); d->h = (int)rint_(r, 2);
    d->thumb_w = (int)rint_(r, 2); d->thumb_h = (int)rint_(r, 2); d->kind = (int)rint_(r, 1);
    rtext(r, d->thumb_type, sizeof d->thumb_type); rtext(r, d->alt, sizeof d->alt); rtext(r, d->set_name, sizeof d->set_name);
    d->file_ref_len = (int)rint_(r, 1);
    if (d->file_ref_len > TGL_MEDIA_MAX_FILEREF) { r->bad = 1; d->file_ref_len = 0; }
    p = rget(r, (size_t)d->file_ref_len);
    if (p) memcpy(d->file_ref, p, (size_t)d->file_ref_len);
    if (d->id == 0 || d->dc > 15 || d->kind > 3) r->bad = 1;
}

static void wlist(wb *w, const dlist *x)
{
    size_t i;
    wint(w, (uint32_t)x->known, 1); wint(w, (uint64_t)x->hash, 8); wint(w, (uint32_t)x->n, 2);
    for (i = 0; i < x->n; i++) wdoc(w, &x->d[i]);
}

static void rlist(rb *r, dlist *x)
{
    size_t i, n;
    x->known = rint_(r, 1) != 0; x->hash = (int64_t)rint_(r, 8); n = (size_t)rint_(r, 2);
    if (n > TGL_STK_MAX_RECENT) r->bad = 1;
    if (r->bad || !n) return;
    x->d = (tgl_sticker_doc *)calloc(n, sizeof *x->d);
    if (!x->d) { r->bad = 1; return; }
    for (i = 0; i < n && !r->bad; i++) rdoc(r, &x->d[i]);
    x->n = n;
}

int tgl_stickers_export(const tgl_stickers *l, uint8_t **out, size_t *n)
{
    wb w;
    size_t i;
    if (!l || !out || !n) return TGL_ERR_ARG;
    memset(&w, 0, sizeof w);
    wint(&w, BLOB_MAGIC, 4); wint(&w, BLOB_VERSION, 4);
    wint(&w, (uint32_t)l->sets_known, 1); wint(&w, (uint64_t)l->sets_hash, 8); wint(&w, (uint32_t)l->nsets, 2);
    for (i = 0; i < l->nsets; i++) {
        const sset *s = &l->sets[i];
        wint(&w, (uint64_t)s->id, 8); wint(&w, (uint64_t)s->access_hash, 8); wint(&w, (uint32_t)s->hash, 4);
        wint(&w, (uint32_t)s->count, 4); wint(&w, (uint32_t)s->has_thumb, 1); wint(&w, (uint32_t)s->thumb_version, 4);
        wint(&w, (uint32_t)s->thumb_dc, 1); wtext(&w, s->title); wtext(&w, s->short_name);
        wint(&w, (uint32_t)s->has_cover, 1);
        if (s->has_cover) wdoc(&w, &s->cover);
    }
    wlist(&w, &l->recent); wlist(&w, &l->faved);
    if (w.err) { free(w.p); return TGL_ERR_MEM; }
    *out = w.p; *n = w.n;
    return TGL_OK;
}

int tgl_stickers_import(tgl_stickers *l, const uint8_t *p, size_t n)
{
    rb r;
    size_t i, count;
    if (!l || !p || l->sets_known || l->nsets || l->recent.known || l->faved.known) return TGL_ERR_ARG;
    memset(&r, 0, sizeof r);
    r.p = p; r.n = n;
    if (rint_(&r, 4) != BLOB_MAGIC || rint_(&r, 4) != BLOB_VERSION) return TGL_ERR_PROTO;
    l->sets_known = rint_(&r, 1) != 0; l->sets_hash = (int64_t)rint_(&r, 8); count = (size_t)rint_(&r, 2);
    if (count > TGL_STK_MAX_SETS) r.bad = 1;
    if (!r.bad && count) {
        l->sets = (sset *)calloc(count, sizeof *l->sets);
        if (!l->sets) r.bad = 1;
        else l->nsets = count;
    }
    for (i = 0; i < l->nsets && !r.bad; i++) {
        sset *s = &l->sets[i];
        s->id = (int64_t)rint_(&r, 8); s->access_hash = (int64_t)rint_(&r, 8); s->hash = (int)(uint32_t)rint_(&r, 4);
        s->count = (int)(rint_(&r, 4) & 0x7fffffff); s->has_thumb = rint_(&r, 1) != 0; s->thumb_version = (int)(uint32_t)rint_(&r, 4);
        s->thumb_dc = (int)rint_(&r, 1); rtext(&r, s->title, sizeof s->title); rtext(&r, s->short_name, sizeof s->short_name);
        s->has_cover = rint_(&r, 1) != 0;
        if (s->has_cover) rdoc(&r, &s->cover);
        if (s->id == 0 || s->thumb_dc > 15) r.bad = 1;
    }
    if (!r.bad) rlist(&r, &l->recent);
    if (!r.bad) rlist(&r, &l->faved);
    if (r.bad || r.pos != r.n) { tgl_stickers_clear(l); return TGL_ERR_PROTO; }
    l->rev++;
    return TGL_OK;
}

/* ---- lifecycle ---- */

static void cleared(void *ctx) { tgl_stickers_clear((tgl_stickers *)ctx); }

tgl_stickers *tgl_stickers_new(struct tgl_chats *chats)
{
    tgl_stickers *l;
    tgl_sticker_hooks h;
    if (!chats) return NULL;
    l = (tgl_stickers *)calloc(1, sizeof *l);
    if (!l) return NULL;
    l->chats = chats;
    h.ctx = l; h.refresh = refresh; h.sent = used; h.clear = cleared;
    tgl_chats_x_set_sticker_hooks(chats, &h);
    return l;
}

void tgl_stickers_free(tgl_stickers *l)
{
    if (!l) return;
    tgl_chats_x_set_sticker_hooks(l->chats, NULL);
    tgl_stickers_clear(l);
    free(l);
}
