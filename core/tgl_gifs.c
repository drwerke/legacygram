/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Saved GIFs and GIF search. See tgl_gifs.h. */
#include "tgl_gifs.h"
#include "tgl_chats_int.h"
#include "tgl_common.h"
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MAX_RID 64                         /* a result id longer than this cannot be sent back: the result is skipped */
#define MAX_CACHE_S 86400

typedef struct {
    tgl_gif_doc d;
    int64_t query_id;
    char rid[MAX_RID + 1];
    char off[MAX_RID + 1];                 /* the offset of the page it came with, to read it again */
} item;

struct tgl_gifs {
    tgl_chats *chats;
    tgl_gif_doc *saved; size_t nsaved;
    int64_t hash; int loaded, stale;
    time_t loaded_at;
    /* search */
    char query[TGL_GIFS_MAX_QUERY + 1];
    tgl_peer peer;
    unsigned gen;
    item *res; size_t nres;
    char next[MAX_RID + 1];
    int searched, complete;
    time_t expires;
    /* the bot: resolved once per session */
    int bot_state;                         /* 0 not yet, 1 known, -1 the name is no bot */
    int64_t bot_id, bot_hash;
    char bot_name[33];
    unsigned rev, epoch;
};

#define END ((const char *)NULL)
size_t tgl_client_copy_utf8(char *dst, size_t cap, const uint8_t *src, size_t n);   /* tgl_client.c (internal) */

static tgl_value *vobj(const tgl_gifs *g, const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(tgl_client_schema(tgl_chats_x_client(g->chats)), name);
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
static const tgl_value *vvec(const tgl_value *o, const char *k)
{
    const tgl_value *v = o ? tgl_get(o, k) : NULL;
    return v && v->kind == TGL_V_VECTOR ? v : NULL;
}
/* A string that must be sent back byte for byte: 0 when it is too long or holds a NUL. */
static int exact(const tgl_value *o, const char *k, char *out, size_t cap)
{
    const tgl_value *v = o ? tgl_get(o, k) : NULL;
    out[0] = 0;
    if (!v || v->kind != TGL_V_BYTES || v->nbytes >= cap || memchr(v->bytes, 0, v->nbytes))
        return 0;
    memcpy(out, v->bytes, v->nbytes);
    out[v->nbytes] = 0;
    return 1;
}

/* [net] Takes q. NULL answer and an error code on failure. */
static int call(tgl_gifs *g, tgl_value *q, tgl_value **res)
{
    *res = NULL;
    if (!q) return TGL_ERR_MEM;
    return tgl_chats_x_call(g->chats, q, res);
}

static void drop_results(tgl_gifs *g)
{
    free(g->res); g->res = NULL; g->nres = 0;
    g->next[0] = 0; g->searched = 0; g->complete = 0; g->expires = 0;
}

void tgl_gifs_clear(tgl_gifs *g)
{
    if (!g) return;
    free(g->saved); g->saved = NULL; g->nsaved = 0;
    g->hash = 0; g->loaded = 0; g->stale = 0; g->loaded_at = 0;
    drop_results(g);
    g->query[0] = 0; memset(&g->peer, 0, sizeof g->peer);
    g->gen++;
    g->bot_state = 0; g->bot_id = 0; g->bot_hash = 0;
    g->epoch++;
    g->rev++;
}

unsigned tgl_gifs_rev(const tgl_gifs *g) { return g ? g->rev : 0; }

size_t tgl_gifs_count(const tgl_gifs *g, tgl_gifs_src src) { return !g ? 0 : src == TGL_GIFS_SAVED ? g->nsaved : g->nres; }

int tgl_gifs_at(const tgl_gifs *g, tgl_gifs_src src, size_t i, tgl_gif_doc *out)
{
    if (!out || i >= tgl_gifs_count(g, src)) return 0;
    *out = src == TGL_GIFS_SAVED ? g->saved[i] : g->res[i].d;
    return 1;
}

static tgl_gif_doc *saved_by_id(const tgl_gifs *g, int64_t id)
{
    size_t i;
    for (i = 0; g && i < g->nsaved; i++)
        if (g->saved[i].doc.id == id) return &g->saved[i];
    return NULL;
}

static item *result_by_id(const tgl_gifs *g, int64_t id)
{
    size_t i;
    for (i = 0; g && i < g->nres; i++)
        if (g->res[i].d.doc.id == id) return &g->res[i];
    return NULL;
}

int tgl_gifs_find(const tgl_gifs *g, int64_t doc_id, tgl_gif_doc *out)
{
    const tgl_gif_doc *d;
    const item *it;
    if (!g || !doc_id || !out) return 0;
    if ((d = saved_by_id(g, doc_id))) { *out = *d; return 1; }
    if ((it = result_by_id(g, doc_id))) { *out = it->d; return 1; }
    return 0;
}

int tgl_gifs_thumb_ref(const tgl_gifs *g, int64_t doc_id, tgl_media_ref *ref)
{
    tgl_gif_doc d;
    if (!ref || !tgl_gifs_find(g, doc_id, &d) || !d.doc.thumb_type[0]) return TGL_ERR_ARG;
    memset(ref, 0, sizeof *ref);
    ref->kind = TGL_MREF_STICKER_THUMB;    /* "the real thumbnail of a document": the media layer needs nothing GIF specific */
    ref->id = d.doc.id; ref->access_hash = d.doc.access_hash; ref->dc_id = d.doc.dc;
    memcpy(ref->file_ref, d.doc.file_ref, (size_t)d.doc.file_ref_len);
    ref->file_ref_len = d.doc.file_ref_len;
    memcpy(ref->thumb_type, d.doc.thumb_type, sizeof d.doc.thumb_type);
    return TGL_OK;
}

/* ---- saved ---- */

int tgl_gifs_saved_loaded(const tgl_gifs *g) { return g && g->loaded; }
int tgl_gifs_saved_stale(const tgl_gifs *g)
{
    time_t now = time(NULL);
    return g && (!g->loaded || g->stale || now - g->loaded_at >= TGL_GIFS_STALE_S || now < g->loaded_at);
}
int tgl_gifs_is_saved(const tgl_gifs *g, int64_t doc_id) { return saved_by_id(g, doc_id) != NULL; }

static int read_saved(tgl_gifs *g, int64_t hash)
{
    tgl_value *res = NULL;
    const tgl_value *vec;
    tgl_gif_doc *d;
    size_t i, n = 0, count;
    unsigned epoch = g->epoch;
    int rc = call(g, vobj(g, "messages.getSavedGifs", "hash", tgl_v_int(hash), END), &res);
    if (rc != TGL_OK) return rc;
    if (g->epoch != epoch) { tgl_value_free(res); return TGL_OK; }          /* logged out meanwhile */
    if (is(res, "messages.savedGifsNotModified")) {
        tgl_value_free(res);
        g->loaded = 1; g->stale = 0; g->loaded_at = time(NULL);
        return TGL_OK;
    }
    vec = vvec(res, "gifs");
    if (!is(res, "messages.savedGifs") || !vec) { tgl_value_free(res); return TGL_ERR_PROTO; }
    count = vec->count < TGL_GIFS_MAX_SAVED ? vec->count : TGL_GIFS_MAX_SAVED;
    d = (tgl_gif_doc *)calloc(count ? count : 1, sizeof *d);
    if (!d) { tgl_value_free(res); return TGL_ERR_MEM; }
    for (i = 0; i < vec->count && i < 2 * TGL_GIFS_MAX_SAVED && n < count; i++)
        if (tgl_chats_x_gif_doc(vec->items[i], &d[n])) n++;
    free(g->saved);
    g->saved = d; g->nsaved = n;
    g->hash = vi(res, "hash", 0);
    g->loaded = 1; g->stale = 0; g->loaded_at = time(NULL);
    g->rev++;
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_gifs_load_saved(tgl_gifs *g)
{
    if (!g) return TGL_ERR_ARG;
    return tgl_gifs_saved_stale(g) ? read_saved(g, g->loaded ? g->hash : 0) : TGL_OK;
}

static void saved_remove(tgl_gifs *g, int64_t id)
{
    tgl_gif_doc *d = saved_by_id(g, id);
    if (!d) return;
    memmove(d, d + 1, (size_t)(g->saved + g->nsaved - d - 1) * sizeof *d);
    g->nsaved--;
}

/* The server said yes: show it at once, and read the list again the next time (its order and hash are the server's). */
static void saved_done(tgl_gifs *g, const tgl_gif_doc *d, int unsave)
{
    if (g->loaded) {
        saved_remove(g, d->doc.id);
        if (!unsave) {
            tgl_gif_doc *nd = (tgl_gif_doc *)realloc(g->saved, (g->nsaved + 1) * sizeof *nd);
            if (nd) {
                g->saved = nd;
                memmove(nd + 1, nd, g->nsaved * sizeof *nd);
                nd[0] = *d;
                if (g->nsaved < TGL_GIFS_MAX_SAVED - 1) g->nsaved++;
                else g->nsaved = TGL_GIFS_MAX_SAVED;
            }
        }
    }
    g->stale = 1;
    g->rev++;
}

static int save_call(tgl_gifs *g, const tgl_gif_doc *d, int unsave)
{
    tgl_value *res = NULL, *id;
    int rc;
    id = vobj(g, "inputDocument", "id", tgl_v_int(d->doc.id), "access_hash", tgl_v_int(d->doc.access_hash),
              "file_reference", tgl_v_bytes(d->doc.file_ref, (size_t)d->doc.file_ref_len), END);
    rc = call(g, vobj(g, "messages.saveGif", "id", id, "unsave", tgl_v_bool(unsave), END), &res);
    if (rc == TGL_OK && (!res || res->kind != TGL_V_BOOL || !res->i)) rc = TGL_ERR_PROTO;
    tgl_value_free(res);
    return rc;
}

static int file_ref_error(const tgl_gifs *g, int rc)
{
    const tgl_rpc_error *e = rc == TGL_ERR_RPC ? tgl_client_last_rpc_error(tgl_chats_x_client(g->chats)) : NULL;
    return e && strncmp(e->message, "FILE_REFERENCE_", 15) == 0;
}

static int refresh(void *ctx, tgl_sticker_doc *doc);

int tgl_gifs_save(tgl_gifs *g, int64_t doc_id, int unsave)
{
    tgl_gif_doc d;
    int rc;
    if (!g || !tgl_gifs_find(g, doc_id, &d)) return TGL_ERR_ARG;
    rc = save_call(g, &d, unsave);
    if (file_ref_error(g, rc)) {
        rc = refresh(g, &d.doc);
        if (rc == TGL_OK) rc = save_call(g, &d, unsave);
    }
    if (rc == TGL_OK) saved_done(g, &d, unsave);
    return rc;
}

int tgl_gifs_save_message(tgl_gifs *g, size_t i, int unsave)
{
    tgl_gif_doc d;
    tgl_media_ref ref;
    int rc;
    if (!g) return TGL_ERR_ARG;
    rc = tgl_chats_message_gif_doc(g->chats, i, &d);
    if (rc != TGL_OK) return rc;
    rc = save_call(g, &d, unsave);
    if (file_ref_error(g, rc)) {                       /* the message is read again, like for a download */
        tgl_message_view v;
        int id;
        size_t k;
        if (!tgl_chats_message_at(g->chats, i, &v)) return rc;
        id = v.id;
        if ((d.mp4 ? tgl_chats_message_video(g->chats, i, &ref) : tgl_chats_message_image(g->chats, i, &ref)) != TGL_OK) return rc;
        rc = tgl_chats_photo_refresh(g->chats, &ref);
        if (rc != TGL_OK) return rc;
        rc = TGL_ERR_ARG;
        for (k = tgl_chats_message_count(g->chats); k-- > 0; )
            if (tgl_chats_message_at(g->chats, k, &v) && v.id == id) {
                rc = tgl_chats_message_gif_doc(g->chats, k, &d);
                break;
            }
        if (rc == TGL_OK) rc = save_call(g, &d, unsave);
    }
    if (rc == TGL_OK) saved_done(g, &d, unsave);
    return rc;
}

/* ---- search ---- */

const char *tgl_gifs_bot_name(const tgl_gifs *g)
{
    tgl_gifs *m = (tgl_gifs *)g;
    tgl_client_limits l;
    if (!g) return "";
    tgl_client_get_limits(tgl_chats_x_client(g->chats), &l);
    memcpy(m->bot_name, l.gif_bot[0] ? l.gif_bot : "gif", l.gif_bot[0] ? sizeof l.gif_bot : 4);
    return g->bot_name;
}

static size_t characters(const char *s)
{
    size_t n = 0;
    for (; *s; s++)
        if (((unsigned char)*s & 0xc0) != 0x80) n++;
    return n;
}

unsigned tgl_gifs_query(tgl_gifs *g, tgl_peer peer, const char *query)
{
    char q[TGL_GIFS_MAX_QUERY + 1];
    size_t a = 0, b = query ? strlen(query) : 0;
    if (!g) return 0;
    while (a < b && (unsigned char)query[a] <= ' ') a++;
    while (b > a && (unsigned char)query[b - 1] <= ' ') b--;
    tgl_client_copy_utf8(q, sizeof q, (const uint8_t *)(query ? query + a : ""), b - a);
    if (strcmp(q, g->query) == 0 && peer.type == g->peer.type && peer.id == g->peer.id && g->gen &&
        (!g->searched || characters(q) < 2 || time(NULL) < g->expires))
        return g->gen;
    drop_results(g);
    memcpy(g->query, q, sizeof q);
    g->peer = peer;
    if (++g->gen == 0) g->gen = 1;
    if (characters(q) < 2) { g->searched = 1; g->complete = 1; }
    g->rev++;
    return g->gen;
}

int tgl_gifs_searched(const tgl_gifs *g) { return g && g->searched; }
int tgl_gifs_complete(const tgl_gifs *g) { return g && g->complete; }

static int username_ok(const char *s)
{
    size_t i;
    for (i = 0; s[i]; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= 'A' && s[i] <= 'Z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '_'))
            return 0;
    return i > 0 && i <= 32;
}

static int resolve_bot(tgl_gifs *g)
{
    tgl_value *res = NULL;
    const tgl_value *users, *peer;
    const char *name;
    unsigned epoch = g->epoch;
    size_t i;
    int rc;
    if (g->bot_state) return g->bot_state > 0 ? TGL_OK : TGL_GIFS_ERR_BOT;
    name = tgl_gifs_bot_name(g);
    if (!username_ok(name)) { g->bot_state = -1; return TGL_GIFS_ERR_BOT; }
    rc = call(g, vobj(g, "contacts.resolveUsername", "username", tgl_v_str(name), END), &res);
    if (rc == TGL_ERR_RPC) {
        const tgl_rpc_error *e = tgl_client_last_rpc_error(tgl_chats_x_client(g->chats));
        if (e && (strcmp(e->message, "USERNAME_NOT_OCCUPIED") == 0 || strcmp(e->message, "USERNAME_INVALID") == 0)) {
            g->bot_state = -1;
            return TGL_GIFS_ERR_BOT;
        }
    }
    if (rc != TGL_OK) return rc;
    if (g->epoch != epoch) { tgl_value_free(res); return TGL_ERR_ARG; }
    if (!is(res, "contacts.resolvedPeer")) { tgl_value_free(res); return TGL_ERR_PROTO; }
    peer = tgl_get(res, "peer");
    users = vvec(res, "users");
    g->bot_state = -1;
    for (i = 0; is(peer, "peerUser") && users && i < users->count && i < 8; i++) {
        const tgl_value *u = users->items[i], *bot;
        if (!is(u, "user") || vi(u, "id", 0) <= 0 || vi(u, "id", 0) != vi(peer, "user_id", 0)) continue;
        bot = tgl_get(u, "bot");
        if (bot && bot->i && tgl_get(u, "access_hash")) {
            g->bot_state = 1;
            g->bot_id = vi(u, "id", 0);
            g->bot_hash = vi(u, "access_hash", 0);
            tgl_chats_x_merge_users(g->chats, users);      /* "via @gif" on what is sent */
        }
        break;
    }
    tgl_value_free(res);
    return g->bot_state > 0 ? TGL_OK : TGL_GIFS_ERR_BOT;
}

/* messages.getInlineBotResults at `offset`. Takes nothing else from g than what names the request. */
static int ask(tgl_gifs *g, const char *offset, tgl_value **res)
{
    tgl_value *ip = tgl_chats_x_input_peer(g->chats, g->peer);
    *res = NULL;
    if (!ip) return TGL_ERR_ARG;
    return call(g, vobj(g, "messages.getInlineBotResults",
                        "bot", vobj(g, "inputUser", "user_id", tgl_v_int(g->bot_id), "access_hash", tgl_v_int(g->bot_hash), END),
                        "peer", ip, "query", tgl_v_str(g->query), "offset", tgl_v_str(offset), END), res);
}

/* A result we can send: an animation Telegram already holds. Web results (botInlineResult) would make us fetch from elsewhere. */
static int parse_result(const tgl_value *r, int64_t query_id, const char *offset, item *out)
{
    memset(out, 0, sizeof *out);
    if (!is(r, "botInlineMediaResult") || !tgl_get(r, "document") || !exact(r, "id", out->rid, sizeof out->rid) || !out->rid[0] ||
        !tgl_chats_x_gif_doc(tgl_get(r, "document"), &out->d))
        return 0;
    out->query_id = query_id;
    memcpy(out->off, offset, strlen(offset) + 1);
    return 1;
}

int tgl_gifs_search(tgl_gifs *g, unsigned gen, int more)
{
    tgl_value *res = NULL;
    const tgl_value *vec;
    item *nr;
    char offset[MAX_RID + 1];
    size_t i, added = 0;
    int64_t qid, cache;
    int rc;
    if (!g) return TGL_ERR_ARG;
    if (gen != g->gen || (g->searched && (!more || g->complete))) return TGL_OK;
    if ((rc = resolve_bot(g)) != TGL_OK) return gen != g->gen ? TGL_OK : rc;
    if (gen != g->gen) return TGL_OK;
    memcpy(offset, g->searched ? g->next : "", g->searched ? sizeof offset : 1);
    rc = ask(g, offset, &res);
    if (gen != g->gen) { tgl_value_free(res); return TGL_OK; }          /* an answer to an old question */
    if (rc != TGL_OK) return rc;
    vec = vvec(res, "results");
    if (!is(res, "messages.botResults") || !vec) { tgl_value_free(res); return TGL_ERR_PROTO; }
    if (!g->searched) drop_results(g);
    qid = vi(res, "query_id", 0);
    for (i = 0; i < vec->count && i < 100 && added < TGL_GIFS_PAGE && g->nres < TGL_GIFS_MAX_RESULTS; i++) {
        item it;
        if (!parse_result(vec->items[i], qid, offset, &it) || result_by_id(g, it.d.doc.id)) continue;
        nr = (item *)realloc(g->res, (g->nres + 1) * sizeof *nr);
        if (!nr) break;
        g->res = nr;
        g->res[g->nres++] = it;
        added++;
    }
    cache = vi(res, "cache_time", 0);
    if (!g->searched) g->expires = time(NULL) + (time_t)(cache < 0 ? 0 : cache > MAX_CACHE_S ? MAX_CACHE_S : cache);
    g->searched = 1;
    /* The end: no further offset, a full list, or a page that brought nothing (a bot could otherwise keep us asking). */
    if (!exact(res, "next_offset", g->next, sizeof g->next) || !g->next[0] || strcmp(g->next, offset) == 0 || !added ||
        g->nres >= TGL_GIFS_MAX_RESULTS)
        g->complete = 1;
    g->rev++;
    tgl_value_free(res);
    return TGL_OK;
}

/* A file reference expired: read again where the GIF came from. */
static int refresh(void *ctx, tgl_sticker_doc *doc)
{
    tgl_gifs *g = (tgl_gifs *)ctx;
    int64_t id = doc->id, qid;
    tgl_gif_doc *s;
    item *it;
    tgl_value *res = NULL;
    const tgl_value *vec;
    char offset[MAX_RID + 1];
    unsigned gen;
    size_t i;
    int rc;
    if (saved_by_id(g, id)) {
        rc = read_saved(g, 0);
        if (rc != TGL_OK) return rc;
        if ((s = saved_by_id(g, id))) { *doc = s->doc; return TGL_OK; }
    }
    if (!(it = result_by_id(g, id)) || g->bot_state <= 0) return TGL_ERR_ARG;
    memcpy(offset, it->off, sizeof offset);
    gen = g->gen;
    rc = ask(g, offset, &res);
    if (rc != TGL_OK) return rc;
    vec = gen == g->gen ? vvec(res, "results") : NULL;
    qid = vi(res, "query_id", 0);
    rc = TGL_ERR_ARG;
    for (i = 0; vec && i < vec->count && i < 100; i++) {
        item n;
        if (!parse_result(vec->items[i], qid, offset, &n)) continue;
        if ((it = result_by_id(g, n.d.doc.id))) *it = n;
        if (n.d.doc.id == id) { *doc = n.d.doc; rc = TGL_OK; }
    }
    tgl_value_free(res);
    return rc;
}

/* ---- sending ---- */

int64_t tgl_gifs_send_begin(tgl_gifs *g, tgl_gifs_src src, int64_t doc_id)
{
    const tgl_gif_doc *d;
    const item *it;
    if (!g) return TGL_ERR_ARG;
    if (src == TGL_GIFS_SAVED)
        return (d = saved_by_id(g, doc_id)) ? tgl_chats_send_gif_begin(g->chats, d, 0, NULL) : TGL_ERR_ARG;
    it = result_by_id(g, doc_id);
    return it ? tgl_chats_send_gif_begin(g->chats, &it->d, it->query_id, it->rid) : TGL_ERR_ARG;
}

/* ---- lifecycle ---- */

static void changed(void *ctx)
{
    tgl_gifs *g = (tgl_gifs *)ctx;
    g->stale = 1;
    g->rev++;
}
static void cleared(void *ctx) { tgl_gifs_clear((tgl_gifs *)ctx); }

tgl_gifs *tgl_gifs_new(tgl_chats *chats)
{
    tgl_gifs *g;
    tgl_gif_hooks h;
    if (!chats) return NULL;
    g = (tgl_gifs *)calloc(1, sizeof *g);
    if (!g) return NULL;
    g->chats = chats;
    h.ctx = g; h.refresh = refresh; h.changed = changed; h.clear = cleared;
    tgl_chats_x_set_gif_hooks(chats, &h);
    return g;
}

void tgl_gifs_free(tgl_gifs *g)
{
    if (!g) return;
    tgl_chats_x_set_gif_hooks(g->chats, NULL);
    tgl_gifs_clear(g);
    free(g);
}
