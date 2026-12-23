/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Call manager: see tgl_callmgr.h. C99, no I/O of its own. */
#include "tgl_callmgr.h"
#include <stdlib.h>
#include <string.h>

#define IN_N 96              /* the peer's candidates arrive one per update, all while one of our own requests is waiting */
#define OUT_N 16
#define RECENT_N 8
#define RPC_MS 8000
#define SIG_TRIES 4                  /* one signalling message: the peer cannot ask for it again */
#define SIG_RETRY_MS 500             /* then 1 s, 2 s: a connection being made anew needs a moment */
#define AGAIN_N 8

typedef enum { K_RECEIVED = 1, K_REQUEST, K_ACCEPT, K_CONFIRM, K_DISCARD, K_SIGNAL } req_kind;
typedef struct { tgl_wbuf w; int kind, tries; int64_t due; } outreq;

struct tgl_callmgr {
    const tgl_schema *s;
    tgl_callmgr_rpc_fn rpc; void *rpc_ctx;
    tgl_call call;
    int have_call;                       /* `call` was initialised for the current / last call */
    tgl_call_dh dh;
    tgl_call_config cfg; int cfg_loaded;
    char versions[TGL_CALL_MAX_VERS][16]; int nvers;
    tgl_callsig sig; int sig_ready;
    tgl_callmedia media; int has_media, media_started, media_connected, net_state;
    tgl_value *inbox[IN_N]; int in_head, in_count;
    tgl_callmgr_sig_stats sig_st;        /* of the current call */
    outreq out[OUT_N]; int out_head, out_count;
    outreq again[AGAIN_N]; int nagain;   /* signalling that did not get through, waiting for another attempt */
    int64_t recent[RECENT_N]; int nrecent;     /* ids of calls that ended (or were refused): duplicates of their updates are ignored */
    int ended; tgl_cm_end cause;
    int muted, peer_muted, low_battery, peer_low_battery;
    int camera, rotation, peer_camera;
    int64_t t_begin_ms, t_talk_ms, t_end_ms;
    int duration_s;
    unsigned rev;
    unsigned seen_rev;                   /* what tgl_callmgr_step reported last */
};

/* ---------- small helpers ---------- */
static tgl_value *vclone(const tgl_value *v, int depth)
{
    tgl_value *c;
    size_t i;
    if (!v || depth > 16) return NULL;
    c = (tgl_value *)calloc(1, sizeof *c);
    if (!c) return NULL;
    *c = *v;
    c->bytes = NULL; c->items = NULL;
    if (v->bytes) {
        c->bytes = (uint8_t *)malloc(v->nbytes + 1);
        if (!c->bytes) { free(c); return NULL; }
        memcpy(c->bytes, v->bytes, v->nbytes + 1);
    }
    if (v->items && v->count) {
        c->items = (tgl_value **)calloc(v->count, sizeof *c->items);
        if (!c->items) { tgl_value_free(c); return NULL; }
        for (i = 0; i < v->count; i++) {
            if (!v->items[i]) continue;
            c->items[i] = vclone(v->items[i], depth + 1);
            if (!c->items[i]) { tgl_value_free(c); return NULL; }
        }
    } else c->count = v->items ? v->count : 0;
    return c;
}

static int is(const tgl_value *o, const char *name)
{
    return o && o->kind == TGL_V_OBJECT && o->name && strcmp(o->name, name) == 0;
}
static int64_t vl(const tgl_value *o, const char *path, int64_t def)
{
    const tgl_value *v = tgl_get(o, path);
    return v && (v->kind == TGL_V_INT || v->kind == TGL_V_BOOL) ? v->i : def;
}

static void touch(tgl_callmgr *m) { m->rev++; }

static int active(const tgl_callmgr *m)
{
    return m->have_call && !m->ended && m->call.state != TGL_CALL_IDLE;
}

static int recent_has(const tgl_callmgr *m, int64_t id)
{
    int i;
    for (i = 0; i < m->nrecent; i++) if (m->recent[i] == id) return 1;
    return 0;
}
static void recent_add(tgl_callmgr *m, int64_t id)
{
    if (!id || recent_has(m, id)) return;
    if (m->nrecent == RECENT_N) { memmove(m->recent, m->recent + 1, (RECENT_N - 1) * sizeof m->recent[0]); m->nrecent--; }
    m->recent[m->nrecent++] = id;
}

/* ---------- outbox ---------- */
static int push_out(tgl_callmgr *m, tgl_wbuf *w, int kind)
{
    outreq *o;
    if (m->out_count >= OUT_N) { tgl_w_free(w); return TGL_ERR_MEM; }
    o = &m->out[(m->out_head + m->out_count) % OUT_N];
    o->w = *w; o->kind = kind; o->tries = 0; o->due = 0;       /* the buffer moves */
    memset(w, 0, sizeof *w);
    m->out_count++;
    return TGL_OK;
}

/* ---------- lifecycle ---------- */
tgl_callmgr *tgl_callmgr_new(const tgl_schema *schema, tgl_callmgr_rpc_fn rpc, void *rpc_ctx)
{
    tgl_callmgr *m;
    if (!schema || !rpc) return NULL;
    m = (tgl_callmgr *)calloc(1, sizeof *m);
    if (!m) return NULL;
    m->s = schema; m->rpc = rpc; m->rpc_ctx = rpc_ctx;
    tgl_call_config_default(&m->cfg);
    strcpy(m->versions[0], "7.0.0"); m->nvers = 1;
    return m;
}

static void drop_again(tgl_callmgr *m);

static void media_stop(tgl_callmgr *m)
{
    if (m->media_started && m->has_media && m->media.stop) m->media.stop(m->media.ctx);
    m->media_started = 0;
    m->media_connected = 0; m->net_state = 0;
}

static void drop_queues(tgl_callmgr *m)
{
    while (m->in_count) { tgl_value_free(m->inbox[m->in_head]); m->inbox[m->in_head] = NULL; m->in_head = (m->in_head + 1) % IN_N; m->in_count--; }
    while (m->out_count) { tgl_w_free(&m->out[m->out_head].w); m->out_head = (m->out_head + 1) % OUT_N; m->out_count--; }
}

void tgl_callmgr_free(tgl_callmgr *m)
{
    if (!m) return;
    drop_again(m);
    media_stop(m);
    drop_queues(m);
    if (m->have_call) tgl_call_free(&m->call);
    memset(&m->sig_st, 0, sizeof m->sig_st);
    drop_again(m);
    tgl_callsig_wipe(&m->sig);
    tgl_wipe(&m->call, sizeof m->call);
    tgl_wipe(&m->dh, sizeof m->dh);
    free(m);
}

void tgl_callmgr_set_media(tgl_callmgr *m, const tgl_callmedia *media)
{
    if (!m) return;
    if (media) { m->media = *media; m->has_media = 1; } else { memset(&m->media, 0, sizeof m->media); m->has_media = 0; }
}

int tgl_callmgr_set_versions(tgl_callmgr *m, const char *const *versions, int n)
{
    int i;
    if (!m || !versions || n < 1 || n > TGL_CALL_MAX_VERS || active(m)) return TGL_ERR_ARG;
    for (i = 0; i < n; i++) if (!versions[i] || !versions[i][0] || strlen(versions[i]) >= sizeof m->versions[0]) return TGL_ERR_ARG;
    for (i = 0; i < n; i++) strcpy(m->versions[i], versions[i]);
    m->nvers = n;
    return TGL_OK;
}

const char *tgl_cm_end_name(tgl_cm_end e)
{
    switch (e) {
    case TGL_CM_END_LOCAL_HANGUP: return "local_hangup";
    case TGL_CM_END_DECLINED: return "declined";
    case TGL_CM_END_REMOTE_HANGUP: return "remote_hangup";
    case TGL_CM_END_MISSED: return "missed";
    case TGL_CM_END_BUSY: return "busy";
    case TGL_CM_END_FAILED: return "failed";
    case TGL_CM_END_UNSUPPORTED: return "unsupported";
    case TGL_CM_END_PRIVACY: return "privacy";
    case TGL_CM_END_NETWORK: return "network";
    case TGL_CM_END_NO_MEDIA: return "no_media";
    default: return "none";
    }
}

/* ---------- ending ---------- */
/* One place where a call becomes ENDED. `cause` is final unless it is NONE, then it is derived from the core state. */
static void finish_call(tgl_callmgr *m, tgl_cm_end cause, int locally_generated, int64_t now)
{
    if (m->ended || !m->have_call) return;
    if (cause == TGL_CM_END_NONE) {
        switch (m->call.state) {
        case TGL_CALL_MISSED: cause = TGL_CM_END_MISSED; break;
        case TGL_CALL_BUSY: cause = TGL_CM_END_BUSY; break;
        case TGL_CALL_FAILED: cause = m->call.version_mismatch ? TGL_CM_END_UNSUPPORTED : TGL_CM_END_FAILED; break;
        default:
            if (locally_generated) cause = m->has_media ? TGL_CM_END_NETWORK : TGL_CM_END_NO_MEDIA;   /* only the connect timeout ends a call by itself */
            else cause = TGL_CM_END_REMOTE_HANGUP;
        }
    }
    if (m->t_talk_ms && now >= m->t_talk_ms) m->duration_s = (int)((now - m->t_talk_ms) / 1000);
    m->ended = 1; m->cause = cause; m->t_end_ms = now;
    media_stop(m);
    tgl_callsig_wipe(&m->sig); m->sig_ready = 0;
    if (m->call.bound) recent_add(m, m->call.id);
    tgl_call_wipe(&m->call);
    touch(m);
}

/* A call that never had a server id (request failed) or a state the core could not end by itself. */
static void force_end(tgl_callmgr *m, tgl_cm_end cause, int64_t now)
{
    if (!m->have_call || m->ended) return;
    if (m->call.state != TGL_CALL_FAILED && m->call.state != TGL_CALL_DISCARDED && m->call.state != TGL_CALL_MISSED && m->call.state != TGL_CALL_BUSY)
        m->call.state = cause == TGL_CM_END_MISSED ? TGL_CALL_MISSED : cause == TGL_CM_END_BUSY ? TGL_CALL_BUSY : TGL_CALL_DISCARDED;
    finish_call(m, cause, 1, now);
}

/* ---------- lazy server data ---------- */
static int do_rpc(tgl_callmgr *m, const tgl_wbuf *req, int timeout_ms, tgl_value **out, char *err, size_t errn)
{
    if (err && errn) err[0] = 0;
    *out = NULL;
    return m->rpc(m->rpc_ctx, req, timeout_ms, out, err, errn);
}

/* getDhConfig: the first time the full parameters (validated by tgl_call_dh_from_value), later only a fresh random. */
static int fetch_dh(tgl_callmgr *m)
{
    tgl_wbuf w;
    tgl_value *v = NULL;
    char err[96];
    int rc;
    tgl_w_init(&w);
    rc = tgl_call_build_get_dh_config(m->s, m->dh.valid ? m->dh.version : 0, &w);
    if (rc != TGL_OK) { tgl_w_free(&w); return rc; }
    rc = do_rpc(m, &w, RPC_MS, &v, err, sizeof err);
    tgl_w_free(&w);
    if (rc != TGL_OK) return rc;
    rc = tgl_call_dh_from_value(&m->dh, v);
    tgl_value_free(v);
    return rc;
}

static void load_config(tgl_callmgr *m)
{
    tgl_wbuf w;
    tgl_value *v = NULL;
    char err[96];
    if (m->cfg_loaded) return;
    m->cfg_loaded = 1;                      /* one try per run: the defaults are the official clients' */
    tgl_w_init(&w);
    if (tgl_call_build_get_call_config(m->s, &w) == TGL_OK && do_rpc(m, &w, RPC_MS, &v, err, sizeof err) == TGL_OK && v) {
        (void)tgl_call_config_from_value(&m->cfg, v);
        tgl_value_free(v);
    }
    tgl_w_free(&w);
    if (m->have_call) m->call.cfg = m->cfg;
}

static void new_call_object(tgl_callmgr *m)
{
    const char *vp[TGL_CALL_MAX_VERS];
    int i;
    if (m->have_call) tgl_call_free(&m->call);
    media_stop(m);
    tgl_callsig_wipe(&m->sig); m->sig_ready = 0;
    tgl_call_init(&m->call, m->s, &m->cfg, &m->dh);
    for (i = 0; i < m->nvers; i++) vp[i] = m->versions[i];
    tgl_call_set_protocol(&m->call, 65, 92, vp, m->nvers);
    m->have_call = 1; m->ended = 0; m->cause = TGL_CM_END_NONE;
    m->muted = m->peer_muted = m->low_battery = m->peer_low_battery = 0; m->duration_s = 0;
    m->camera = m->rotation = m->peer_camera = 0;   /* the app reports the battery again for each call */
    m->t_begin_ms = m->t_talk_ms = m->t_end_ms = 0;
}

static void send_media_state(tgl_callmgr *m);

/* ---------- reacting to the core ---------- */
static int kind_for_state(const tgl_callmgr *m)
{
    switch (m->call.state) {
    case TGL_CALL_INCOMING: return K_RECEIVED;
    case TGL_CALL_ACCEPTED: return K_CONFIRM;
    default: return K_DISCARD;                  /* FAILED / ended: the core wrote a discardCall */
    }
}

static void on_key(tgl_callmgr *m, int64_t now)
{
    tgl_callmedia_params p;
    const uint8_t *key = tgl_call_key(&m->call);
    if (!key) return;
    if (tgl_callsig_init(&m->sig, key, m->call.outgoing) == TGL_OK) m->sig_ready = 1;
    touch(m);
    if (!m->has_media || !m->media.start) return;
    memset(&p, 0, sizeof p);
    p.call_id = m->call.id; p.outgoing = m->call.outgoing; p.video = m->call.video; p.p2p_allowed = m->call.p2p_allowed;
    p.key = key; p.version = m->call.sel_version; p.custom_parameters = m->call.custom; p.conn = m->call.conn; p.nconn = m->call.nconn;
    m->media_started = 1;            /* stop() is owed from here on, even if start fails half way */
    if (m->media.set_video) m->media.set_video(m->media.ctx, m->camera);
    if (m->media.start(m->media.ctx, m, &p, now) != TGL_OK) {
        tgl_wbuf w;
        int act = 0;
        tgl_w_init(&w);
        if (tgl_call_discard(&m->call, TGL_CALL_REASON_DISCONNECT, now, &w) == TGL_OK) push_out(m, &w, K_DISCARD);
        (void)act;
        finish_call(m, TGL_CM_END_NETWORK, 1, now);
    }
}

/* Feeds one PhoneCall / phone.PhoneCall / update into the core and acts on the result. */
static void feed_call(tgl_callmgr *m, const tgl_value *v, int64_t now)
{
    tgl_wbuf req;
    int act = 0, rc;
    tgl_call_state before = m->call.state;
    tgl_w_init(&req);
    rc = tgl_call_handle(&m->call, v, now, &req, &act);
    if (act & TGL_CALL_ACT_SEND) push_out(m, &req, kind_for_state(m));
    tgl_w_free(&req);
    if (act & TGL_CALL_ACT_STATE || m->call.state != before) touch(m);
    if (act & TGL_CALL_ACT_KEY) on_key(m, now);
    if (act & TGL_CALL_ACT_END) finish_call(m, TGL_CM_END_NONE, (act & TGL_CALL_ACT_SEND) != 0 && m->call.state != TGL_CALL_FAILED, now);
    else if (rc != TGL_OK && m->call.state == TGL_CALL_FAILED) finish_call(m, TGL_CM_END_NONE, 0, now);
}

/* A call that arrives while another exists (or that we cannot take): say busy / disconnect without involving the current call. */
static void refuse_call(tgl_callmgr *m, const tgl_value *pc, tgl_call_reason why, int64_t now)
{
    tgl_call t;
    tgl_wbuf w;
    int64_t id = vl(pc, "id", 0);
    if (!id) return;
    recent_add(m, id);
    tgl_call_init(&t, m->s, NULL, NULL);
    t.state = TGL_CALL_INCOMING; t.bound = 1; t.id = id; t.access_hash = vl(pc, "access_hash", 0);
    tgl_w_init(&w);
    if (tgl_call_discard(&t, why, now, &w) == TGL_OK) push_out(m, &w, K_DISCARD);
    tgl_w_free(&w);
    tgl_call_free(&t);
}

static int common_version(const tgl_callmgr *m)
{
    int i;
    for (i = 0; i < m->nvers; i++) if (tgl_call_peer_supports(&m->call, m->versions[i])) return 1;
    return 0;
}

static void incoming(tgl_callmgr *m, const tgl_value *pc, int64_t now)
{
    int64_t id = vl(pc, "id", 0);
    if (!id || recent_has(m, id)) return;
    if (active(m)) {
        if (m->call.bound && m->call.id == id) return;              /* duplicate of the ringing call */
        refuse_call(m, pc, TGL_CALL_REASON_BUSY, now);
        return;
    }
    if (!m->dh.valid && fetch_dh(m) != TGL_OK) { refuse_call(m, pc, TGL_CALL_REASON_DISCONNECT, now); return; }
    new_call_object(m);
    m->call.dh = m->dh;
    m->t_begin_ms = now;
    feed_call(m, pc, now);                                          /* INCOMING + phone.receivedCall in the outbox */
    if (m->call.state != TGL_CALL_INCOMING) { if (!m->ended) force_end(m, TGL_CM_END_FAILED, now); return; }
    if (!common_version(m)) {                                       /* ringing for a call that cannot connect would only annoy */
        tgl_wbuf w;
        tgl_w_init(&w);
        if (tgl_call_discard(&m->call, TGL_CALL_REASON_DISCONNECT, now, &w) == TGL_OK) push_out(m, &w, K_DISCARD);
        tgl_w_free(&w);
        finish_call(m, TGL_CM_END_UNSUPPORTED, 1, now);
        return;
    }
    touch(m);
}

static void handle_update(tgl_callmgr *m, const tgl_value *u, int64_t now)
{
    if (is(u, "updatePhoneCall")) {
        const tgl_value *pc = tgl_get(u, "phone_call");
        if (!pc) return;
        if (is(pc, "phoneCallRequested")) { incoming(m, pc, now); return; }
        if (!active(m)) return;
        feed_call(m, u, now);
    } else if (is(u, "updatePhoneCallSignalingData")) {
        int act = 0;
        if (active(m)) (void)tgl_call_handle_signal(&m->call, u, &act);
    }
}

static void consider(tgl_callmgr *m, const tgl_value *u)
{
    tgl_value *c;
    if (!is(u, "updatePhoneCall") && !is(u, "updatePhoneCallSignalingData")) return;
    if (m->in_count >= IN_N) { m->sig_st.dropped++; return; }
    c = vclone(u, 0);
    if (!c) return;
    m->inbox[(m->in_head + m->in_count) % IN_N] = c;
    m->in_count++;
}

void tgl_callmgr_on_updates(tgl_callmgr *m, const tgl_value *u)
{
    size_t i;
    const tgl_value *list;
    if (!m || !u || u->kind != TGL_V_OBJECT) return;
    if (is(u, "updateShort")) { const tgl_value *in = tgl_get(u, "update"); if (in) consider(m, in); return; }
    if (is(u, "updates") || is(u, "updatesCombined")) {
        list = tgl_get(u, "updates");
        if (list && list->kind == TGL_V_VECTOR && list->items)
            for (i = 0; i < list->count; i++) if (list->items[i]) consider(m, list->items[i]);
        return;
    }
    consider(m, u);
}

/* ---------- executing requests ---------- */
static tgl_cm_end map_rpc_error(const char *err, int rc)
{
    if (rc != TGL_ERR_RPC) return TGL_CM_END_NETWORK;
    if (strstr(err, "VERSION_OUTDATED") || strstr(err, "PROTOCOL")) return TGL_CM_END_UNSUPPORTED;
    if (strstr(err, "PRIVACY") || strstr(err, "BLOCKED") || strstr(err, "USER_IS_BOT")) return TGL_CM_END_PRIVACY;
    if (strstr(err, "ALREADY_DECLINED") || strstr(err, "ALREADY_ACCEPTED")) return TGL_CM_END_REMOTE_HANGUP;
    return TGL_CM_END_FAILED;
}

static void run_one(tgl_callmgr *m, int64_t now)
{
    outreq r = m->out[m->out_head];
    tgl_value *v = NULL;
    char err[128];
    int rc;
    m->out_head = (m->out_head + 1) % OUT_N;
    m->out_count--;
    if (r.kind != K_DISCARD && (!active(m))) { tgl_w_free(&r.w); return; }     /* the call ended while this waited */
    rc = do_rpc(m, &r.w, r.kind == K_SIGNAL ? 3000 : RPC_MS, &v, err, sizeof err);
    if (r.kind == K_SIGNAL) {
        if (rc == TGL_OK) m->sig_st.acked++;
        else {
            m->sig_st.send_failed++;
            /* The same packet again: the peer drops a counter it has seen, so a double is harmless and a loss is not. */
            if (++r.tries < SIG_TRIES && active(m) && m->nagain < AGAIN_N) {
                tgl_value_free(v);
                r.due = now + (SIG_RETRY_MS << (r.tries - 1));
                m->again[m->nagain++] = r;
                return;
            }
            m->sig_st.gave_up++;
        }
    }
    tgl_w_free(&r.w);
    switch (r.kind) {
    case K_REQUEST:
    case K_ACCEPT:
    case K_CONFIRM:
        if (rc == TGL_OK && v) feed_call(m, v, now);
        else {
            tgl_cm_end cause = map_rpc_error(err, rc);
            if (r.kind != K_REQUEST && m->call.bound && active(m)) {       /* the server knows this call: leave it properly */
                tgl_wbuf w;
                tgl_w_init(&w);
                if (tgl_call_discard(&m->call, TGL_CALL_REASON_DISCONNECT, now, &w) == TGL_OK) push_out(m, &w, K_DISCARD);
                tgl_w_free(&w);
                finish_call(m, cause, 1, now);
            } else force_end(m, cause, now);
        }
        break;
    default:                      /* receivedCall, discardCall, signalling: best effort, nothing to do with the answer */
        break;
    }
    tgl_value_free(v);
}

static void drop_again(tgl_callmgr *m)
{
    while (m->nagain > 0) tgl_w_free(&m->again[--m->nagain].w);
}

static void retry_signals(tgl_callmgr *m, int64_t now)
{
    int i = 0;
    while (i < m->nagain) {
        outreq r = m->again[i];
        if (!active(m)) { drop_again(m); return; }
        if (now < r.due || m->out_count >= OUT_N) { i++; continue; }
        memmove(&m->again[i], &m->again[i + 1], (size_t)(--m->nagain - i) * sizeof r);
        m->out[(m->out_head + m->out_count) % OUT_N] = r;
        m->out_count++;
        m->sig_st.resent++;
    }
}

static void flush(tgl_callmgr *m, int64_t now)
{
    int guard = 0;
    while (m->out_count > 0 && guard++ < 64) run_one(m, now);
}

/* ---------- signalling in ---------- */
static void drain_signals(tgl_callmgr *m)
{
    uint8_t *pkt;
    size_t n;
    if (!m->sig_ready || !active(m)) return;
    while (tgl_call_signal_pop(&m->call, &pkt, &n)) {
        uint8_t *plain = (uint8_t *)malloc(n > 4 ? n : 4);       /* heap: up to 128 KiB, too much for a thread stack */
        size_t pn = 0;
        int rc = plain && n <= TGL_CALLSIG_MAX_PACKET ? tgl_callsig_open(&m->sig, pkt, n, plain, n, &pn) : TGL_ERR_PROTO;
        free(pkt);
        if (rc != TGL_OK) {                                              /* repeated, forged or malformed */
            if (rc == TGL_ERR_REPLAY) m->sig_st.duplicate++; else m->sig_st.rejected++;
            free(plain);
            continue;
        }
        m->sig_st.received++;
        {
            tgl_sig_msg msg;
            int parsed = tgl_sig_parse(plain, pn, &msg) == TGL_OK;
            if (parsed) msg.seq = m->sig.last_open; else m->sig_st.unparsed++;
            if (parsed && msg.type == TGL_SIG_MEDIA_STATE && (msg.muted != m->peer_muted || msg.low_battery != m->peer_low_battery ||
                                                              (msg.video_state == TGL_SIG_VIDEO_ACTIVE) != m->peer_camera)) {
                m->peer_muted = msg.muted; m->peer_low_battery = msg.low_battery; m->peer_camera = msg.video_state == TGL_SIG_VIDEO_ACTIVE; touch(m);
            }
            if (m->media_started && m->media.on_signal) m->media.on_signal(m->media.ctx, m, parsed ? &msg : NULL, plain, pn);
            if (parsed) tgl_sig_free(&msg);
        }
        tgl_wipe(plain, pn);
        free(plain);
    }
}

int tgl_callmgr_send_message(tgl_callmgr *m, const tgl_sig_msg *msg)
{
    uint8_t plain[TGL_CALLSIG_MAX_PLAIN], *pkt;
    size_t pn = 0, kn = 0;
    tgl_wbuf w;
    int rc;
    if (!m || !msg) return TGL_ERR_ARG;
    if (!active(m) || !m->sig_ready || m->call.state != TGL_CALL_CONFIRMED) return TGL_ERR_CALL_STATE;
    rc = tgl_sig_build(msg, plain, sizeof plain, &pn);
    if (rc != TGL_OK) return rc;
    pkt = (uint8_t *)malloc(pn + TGL_CALLSIG_OVERHEAD);
    if (!pkt) return TGL_ERR_MEM;
    rc = tgl_callsig_seal(&m->sig, plain, pn, pkt, pn + TGL_CALLSIG_OVERHEAD, &kn);
    tgl_wipe(plain, pn);
    tgl_w_init(&w);
    if (rc == TGL_OK) rc = tgl_call_build_signal(&m->call, pkt, kn, &w);
    free(pkt);
    if (rc == TGL_OK) rc = push_out(m, &w, K_SIGNAL);
    if (rc == TGL_OK) m->sig_st.sent++;
    tgl_w_free(&w);
    return rc;
}

void tgl_callmgr_sig_stats_get(const tgl_callmgr *m, tgl_callmgr_sig_stats *out)
{
    *out = m->sig_st;
    if (m->have_call) out->dropped += m->call.sig_dropped;
}

/* ---------- the loop ---------- */
int tgl_callmgr_step(tgl_callmgr *m, int64_t now)
{
    int round;
    if (!m) return 0;
    retry_signals(m, now);
    for (round = 0; round < 8; round++) {
        int did = 0;
        while (m->in_count) {
            tgl_value *u = m->inbox[m->in_head];
            m->inbox[m->in_head] = NULL;
            m->in_head = (m->in_head + 1) % IN_N;
            m->in_count--;
            handle_update(m, u, now);
            tgl_value_free(u);
            drain_signals(m);            /* one at a time, so the call's own queue never fills behind a burst */
            did = 1;
            flush(m, now);               /* receivedCall must go out before anything slow happens */
        }
        if (m->out_count) { flush(m, now); did = 1; }
        if (!did) break;
    }
    if (active(m)) {
        tgl_wbuf req;
        int act = 0;
        tgl_w_init(&req);
        if (tgl_call_tick(&m->call, now, &req, &act) == TGL_OK && act) {
            if (act & TGL_CALL_ACT_SEND) push_out(m, &req, K_DISCARD);
            if (act & TGL_CALL_ACT_END) finish_call(m, TGL_CM_END_NONE, 1, now);
            else touch(m);
        }
        tgl_w_free(&req);
        if (m->call.state == TGL_CALL_INCOMING && m->cfg_loaded == 0) {   /* after the ring started: it must not delay it */
            load_config(m);
            touch(m);
        }
        drain_signals(m);
        if (active(m) && m->media_started && m->media.tick && m->call.state == TGL_CALL_CONFIRMED) {
            int st = m->media.tick(m->media.ctx, m, now), ns = st == TGL_CALLMEDIA_CONNECTED ? TGL_NET_CONNECTED : (st == TGL_CALLMEDIA_FAILED ? TGL_NET_FAILED : TGL_NET_CONNECTING);
            if (m->media.net_state) ns = m->media.net_state(m->media.ctx);
            if (ns != m->net_state) { m->net_state = ns; touch(m); }
            if (st == TGL_CALLMEDIA_CONNECTED && !m->media_connected) {
                m->media_connected = 1; m->t_talk_ms = now;
                tgl_call_set_connected(&m->call, now);
                send_media_state(m);                    /* tgcalls tells the peer as soon as the channels exist */
                touch(m);
            } else if (st == TGL_CALLMEDIA_FAILED) {
                tgl_wbuf w;
                tgl_w_init(&w);
                if (tgl_call_discard(&m->call, TGL_CALL_REASON_DISCONNECT, now, &w) == TGL_OK) push_out(m, &w, K_DISCARD);
                tgl_w_free(&w);
                finish_call(m, TGL_CM_END_NETWORK, 1, now);
            }
        }
        flush(m, now);
    }
    if (m->rev == m->seen_rev) return 0;
    m->seen_rev = m->rev;
    return 1;
}

/* ---------- local actions ---------- */
int tgl_callmgr_start(tgl_callmgr *m, int64_t user_id, int64_t access_hash, int video, int64_t now)
{
    tgl_wbuf w;
    int rc;
    if (!m || user_id <= 0) return TGL_ERR_ARG;
    if (active(m)) return TGL_ERR_CALL_BUSY;
    rc = fetch_dh(m);                                               /* the parameters the first time, a fresh server random after that */
    if (rc != TGL_OK && !m->dh.valid) {                             /* no parameters at all: the call cannot even start */
        new_call_object(m);
        m->call.peer_id = user_id; m->call.outgoing = 1; m->t_begin_ms = now;
        m->call.state = TGL_CALL_OUTGOING;
        force_end(m, TGL_CM_END_NETWORK, now);
        return TGL_OK;
    }
    new_call_object(m);
    m->call.dh = m->dh;
    m->t_begin_ms = now;
    load_config(m);
    m->call.cfg = m->cfg;
    tgl_w_init(&w);
    rc = tgl_call_request(&m->call, user_id, access_hash, video, now, &w);
    if (rc != TGL_OK) { tgl_w_free(&w); m->call.state = TGL_CALL_OUTGOING; force_end(m, TGL_CM_END_FAILED, now); return TGL_OK; }
    rc = push_out(m, &w, K_REQUEST);
    tgl_w_free(&w);
    touch(m);
    flush(m, now);
    return rc;
}

int tgl_callmgr_accept(tgl_callmgr *m, int64_t now)
{
    tgl_wbuf w;
    int rc;
    if (!m || !active(m) || m->call.state != TGL_CALL_INCOMING) return TGL_ERR_CALL_STATE;
    if (fetch_dh(m) == TGL_OK) m->call.dh = m->dh;                  /* fresh server random; on failure the earlier one still works */
    tgl_w_init(&w);
    rc = tgl_call_accept(&m->call, now, &w);
    if (rc != TGL_OK) { tgl_w_free(&w); force_end(m, TGL_CM_END_FAILED, now); return TGL_OK; }
    rc = push_out(m, &w, K_ACCEPT);
    tgl_w_free(&w);
    touch(m);
    flush(m, now);
    return rc;
}

int tgl_callmgr_hangup(tgl_callmgr *m, int64_t now)
{
    tgl_wbuf w;
    tgl_cm_end cause;
    if (!m || !active(m)) return TGL_ERR_CALL_STATE;
    cause = m->call.state == TGL_CALL_INCOMING ? TGL_CM_END_DECLINED : TGL_CM_END_LOCAL_HANGUP;
    tgl_w_init(&w);
    if (tgl_call_discard(&m->call, TGL_CALL_REASON_HANGUP, now, &w) == TGL_OK) {
        push_out(m, &w, K_DISCARD);
        tgl_w_free(&w);
        finish_call(m, cause, 1, now);
        flush(m, now);
    } else {                                    /* no id yet: nothing the server could be told */
        tgl_w_free(&w);
        force_end(m, cause, now);
    }
    return TGL_OK;
}

static void send_media_state(tgl_callmgr *m)
{
    tgl_sig_msg msg;
    tgl_sig_init(&msg, TGL_SIG_MEDIA_STATE);
    msg.muted = m->muted; msg.low_battery = m->low_battery;
    msg.video_state = m->camera ? TGL_SIG_VIDEO_ACTIVE : TGL_SIG_VIDEO_INACTIVE; msg.video_rotation = m->camera ? m->rotation : 0;
    (void)tgl_callmgr_send_message(m, &msg);      /* best effort: the next state change repeats it */
}

int tgl_callmgr_set_muted(tgl_callmgr *m, int muted, int64_t now)
{
    (void)now;
    if (!m || !active(m)) return TGL_ERR_CALL_STATE;
    muted = muted ? 1 : 0;
    if (muted == m->muted) return TGL_OK;
    m->muted = muted;
    touch(m);
    if (m->has_media && m->media_started) {
        if (m->media.set_muted) m->media.set_muted(m->media.ctx, muted);
        send_media_state(m);
    }
    return TGL_OK;
}

int tgl_callmgr_set_video(tgl_callmgr *m, int on, int rotation, int64_t now)
{
    int changed;
    (void)now;
    if (!m || !active(m)) return TGL_ERR_CALL_STATE;
    on = on ? 1 : 0;
    changed = on != m->camera || rotation != m->rotation;
    m->rotation = rotation;
    if (on != m->camera) { m->camera = on; touch(m); }
    if (m->has_media && m->media_started) {
        if (m->media.set_video) m->media.set_video(m->media.ctx, on);    /* also when unchanged: a retry after the governor gave up */
        if (changed) send_media_state(m);
    }
    return TGL_OK;
}

int tgl_callmgr_set_low_battery(tgl_callmgr *m, int low, int64_t now)
{
    (void)now;
    if (!m || !active(m)) return TGL_ERR_CALL_STATE;
    low = low ? 1 : 0;
    if (low == m->low_battery) return TGL_OK;
    m->low_battery = low;
    touch(m);
    if (m->has_media && m->media_started) send_media_state(m);
    return TGL_OK;
}

void tgl_callmgr_get(const tgl_callmgr *m, int64_t now, tgl_callmgr_info *o)
{
    memset(o, 0, sizeof *o);
    if (!m) return;
    o->rev = m->rev;
    if (!m->have_call) return;
    o->outgoing = m->call.outgoing; o->video = m->call.video; o->peer_id = m->call.peer_id; o->call_id = m->call.bound ? m->call.id : 0;
    o->muted = m->muted; o->peer_muted = m->peer_muted; o->camera = m->camera; o->peer_camera = m->peer_camera; o->low_battery = m->low_battery; o->peer_low_battery = m->peer_low_battery; o->net_state = m->net_state;
    if (m->ended) {
        o->phase = TGL_CM_ENDED; o->cause = m->cause; o->duration_s = m->duration_s;
        o->elapsed_s = m->t_begin_ms ? (int)((m->t_end_ms - m->t_begin_ms) / 1000) : 0;
        return;
    }
    switch (m->call.state) {
    case TGL_CALL_OUTGOING: o->phase = TGL_CM_CALLING; break;
    case TGL_CALL_RINGING: o->phase = TGL_CM_RINGING_OUT; break;
    case TGL_CALL_INCOMING: o->phase = TGL_CM_RINGING_IN; break;
    case TGL_CALL_ACCEPTING: case TGL_CALL_ACCEPTED: case TGL_CALL_CONFIRMED:
        o->phase = m->media_connected ? TGL_CM_ACTIVE : TGL_CM_CONNECTING; break;
    default: o->phase = TGL_CM_IDLE; break;
    }
    if (m->call.state == TGL_CALL_CONFIRMED && m->call.have_key) o->have_emoji = tgl_call_emoji(&m->call, o->emoji) == TGL_OK;
    if (m->t_begin_ms && now >= m->t_begin_ms) o->elapsed_s = (int)((now - m->t_begin_ms) / 1000);
    if (m->media_connected && now >= m->t_talk_ms) o->duration_s = (int)((now - m->t_talk_ms) / 1000);
}
