/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_ice.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { K_TURN = 1, K_REFL = 2 };
enum { P_WAITING = 0, P_INPROGRESS, P_SUCCEEDED, P_FAILED };
enum { TX_ALLOC = 1, TX_REFRESH };
#define CHECK_PACE_MS 20
#define CHECK_TRIES 6
#define PROBE_MS 500                /* selected pair: often enough to judge it within seconds, about 2 small datagrams a second */
#define BACKUP_MS 2000              /* other pairs kept known to work; while the selected one is suspect they are probed every PROBE_MS */
#define PROBE_LOST_MS 800           /* longer than the round trip through a far relay; a later answer still counts */
#define PROBES 8                    /* history of one pair */
#define BACKUP_DIRECT 2
#define BACKUP_RELAY 2
#define DEAD_PROBES 5               /* this many unanswered in a row is over 3 s of nothing: a burst of 2 s or less does not get there */
#define DEAD_MS 3000
#define HEAVY_MISSES 5              /* of the last PROBES: bad whatever the media says (30 % each way leaves about 4) */
#define DEGRADED_MISSES 2           /* bad only if the media agrees */
#define GOOD_MISSES 1               /* a target with at most this many is a good one */
#define FRESH_MS 4500               /* a backup must have answered this recently (two BACKUP_MS and a margin) */
#define QUALITY_HOLD_MS 3000        /* after a move, the new path gets this long; doubled from the third quality switch on */
#define QUALITY_HOLD_MAX_MS 24000   /* when nothing helps, moves become rare instead of cycling */
#define PENALTY_MS 15000            /* a pair left for being bad is not used for this long, doubling each time */
#define PENALTY_MAX_MS 120000
#define QUIET_LOOK_MS 300           /* the voice stops for this long: the other paths are asked at once whether they live */
#define QUIET_MOVE_MS 800           /* and after this long the call moves to one that answered since, if the selected one did not */
#define QUIET_PROBE_MS 300          /* a check this old without an answer counts here (PROBE_LOST_MS is for a path nobody doubts) */
#define SHUN_MS 120000              /* controlled side: a pair that went mute gets no answers for this long, so the peer does not come back to it */
#define FOLLOW_MS 300               /* controlled side: the peer's media has moved to another nominated pair for this long */
#define STALE_MS 6000
#define DISCONNECT_MS 5000          /* nothing at all (media or check answers) for this long: DISCONNECTED, shown as reconnecting */
#define CONSENT_EXPIRY_MS 30000     /* RFC 7675: consent expires only after this long without any response */
#define SETTLE_MS 150
#define SWITCH_HOLD_MS 3000         /* a working pair is kept at least this long before a better one takes over */
#define NOMINATION_MS 6000          /* the controlled side: a pair the peer named this recently is still one it may mean */
#define FAILED_RETRY_MS 3000
#define PERM_LIFE_MS 300000
#define PERM_RENEW_MS 60000

typedef struct { int type; tgl_addr addr; int sock, via, found; uint32_t prio; } cand;
typedef struct { tgl_addr ip; int pending, tries; uint8_t tx[12]; int64_t next, ok_until; } perm;
typedef struct {
    int kind; tgl_addr server; int sock;
    char user[64], pass[64]; uint8_t realm[128]; size_t realm_n; uint8_t nonce[128]; size_t nonce_n; uint8_t key[16]; int have_key;
    int state;                                   /* TURN: 0 new, 1 allocating, 2 ready, 3 dead */
    uint8_t tx[12]; int tx_kind, tries, retries; int64_t next, refresh_at;
    tgl_addr relayed, mapped; int cand;          /* local candidate index once allocated */
    perm perms[TGL_ICE_MAX_PERMS]; int nperms;
    uint8_t id, tag12[12], tag[4]; int ready; int64_t hello_at;     /* reflector */
} relay;
typedef struct { tgl_addr server; int sock; uint8_t tx[12]; int tries; int64_t next; int done; } stunq;
typedef struct { uint8_t tx[12]; int64_t at; int state; } probe;     /* state: 0 none, 1 waiting, 2 answered, 3 lost */
typedef struct {
    probe pb[PROBES]; int pbn, run;                                     /* next slot; lost in a row */
    int64_t probe_at, probe_ok, data_at, pen_until, shun_until; int penalties;
    int l, r, state, inflight, tries, kind, use_cand, triggered, rx_ok, nominated, was_nom_req;
    uint8_t tx[12]; int64_t next_at, last_rx, ok_at, nom_at, uc_at, failed_at;
} pair;

struct tgl_ice {
    tgl_ice_config cfg; tgl_ice_ops ops;
    char ufrag[12], pwd[28], rufrag[64], rpwd[128];
    int have_remote, controlling, started; uint64_t tiebreak;
    cand loc[TGL_ICE_MAX_LOCAL]; int nloc;
    cand rem[TGL_ICE_MAX_REMOTE]; int nrem;
    relay rl[2 * TGL_ICE_MAX_RELAYS]; int nrl;
    stunq sq[TGL_ICE_MAX_STUN]; int nsq;
    pair pr[TGL_ICE_MAX_PAIRS]; int npr;
    int selected, naming; tgl_ice_state state;
    int64_t switched_ms;
    tgl_ice_media media;
    int64_t start_ms, lost_ms, next_check; int ever_connected; tgl_ice_stats st;
};

static int rnd(void *b, size_t n) { return tgl_random(b, n) == TGL_OK; }
static uint32_t rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
static uint32_t tag_num(const uint8_t t[4]) { return (uint32_t)t[0] | ((uint32_t)t[1] << 8) | ((uint32_t)t[2] << 16) | ((uint32_t)t[3] << 24); }

static uint32_t mkprio(int type, int local_pref)
{
    static const int tp[4] = { 126, 100, 110, 0 };
    return ((uint32_t)tp[type] << 24) | ((uint32_t)(local_pref & 0xFFFF) << 8) | 255u;
}

/* ------------------------------------------------------------ candidates */
static const char *type_name(int t) { static const char *n[4] = { "host", "srflx", "prflx", "relay" }; return n[t]; }

static void cand_sdp(const tgl_ice *ice, const cand *c, char *out, size_t cap)
{
    char ip[48] = "", rip[48] = "0.0.0.0";
    int rport = 0;
    if (c->addr.fam == TGL_ADDR_REFLECTOR)
        snprintf(ip, sizeof ip, "reflector-%u-%u.reflector", (unsigned)c->addr.ip[0], (unsigned)tag_num(c->addr.ip + 4));
    else (void)tgl_addr_text(&c->addr, ip, sizeof ip);
    if (c->type == TGL_CAND_SRFLX && c->sock >= 0 && ice->cfg.host[c->sock].fam) {      /* related address: the base; relays show none (as WebRTC with a relay policy) */
        (void)tgl_addr_text(&ice->cfg.host[c->sock], rip, sizeof rip);
        rport = ice->cfg.host[c->sock].port;
    } else if (c->addr.fam == TGL_ADDR_V6) snprintf(rip, sizeof rip, "::");
    if (c->type == TGL_CAND_HOST)
        snprintf(out, cap, "candidate:%d 1 udp %u %s %u typ host generation 0 ufrag %s network-id 1 network-cost 10", c->found + 1,
                 (unsigned)c->prio, ip, (unsigned)c->addr.port, ice->ufrag);
    else
        snprintf(out, cap, "candidate:%d 1 udp %u %s %u typ %s raddr %s rport %d generation 0 ufrag %s network-id 1 network-cost 10", c->found + 1,
                 (unsigned)c->prio, ip, (unsigned)c->addr.port, type_name(c->type), rip, rport, ice->ufrag);
}

static int add_local(tgl_ice *ice, int type, const tgl_addr *addr, int sock, int via)
{
    cand *c;
    int i;
    if (ice->nloc >= TGL_ICE_MAX_LOCAL) return -1;
    for (i = 0; i < ice->nloc; i++) if (ice->loc[i].type == type && tgl_addr_eq(&ice->loc[i].addr, addr) && ice->loc[i].via == via) return -1;
    c = &ice->loc[ice->nloc];
    memset(c, 0, sizeof *c);
    c->type = type; c->addr = *addr; c->sock = sock; c->via = via; c->found = ice->nloc;
    c->prio = mkprio(type, (addr->fam == TGL_ADDR_V6 ? 65535 : 65000) - ice->nloc);
    ice->nloc++;
    if (ice->ops.on_candidate) {
        char sdp[TGL_ICE_SDP_MAX + 80];
        cand_sdp(ice, c, sdp, sizeof sdp);
        ice->ops.on_candidate(ice->ops.ctx, sdp);
    }
    return ice->nloc - 1;
}

static int host_cand(const tgl_ice *ice, int sock)
{
    int i;
    for (i = 0; i < ice->nloc; i++) if (ice->loc[i].type == TGL_CAND_HOST && ice->loc[i].sock == sock) return i;
    return -1;
}

static uint64_t pair_prio(const tgl_ice *ice, const pair *p)
{
    uint64_t g = ice->controlling ? ice->loc[p->l].prio : ice->rem[p->r].prio, d = ice->controlling ? ice->rem[p->r].prio : ice->loc[p->l].prio;
    uint64_t mn = g < d ? g : d, mx = g < d ? d : g;
    return (mn << 32) + 2 * mx + (g > d ? 1 : 0);
}

/* ------------------------------------------------------------- sending */
static perm *perm_find(relay *r, const tgl_addr *ip)
{
    int i;
    for (i = 0; i < r->nperms; i++) if (tgl_addr_same_ip(&r->perms[i].ip, ip)) return &r->perms[i];
    return NULL;
}

static void turn_auth(relay *r, tgl_stun_w *w)
{
    tgl_stun_w_str(w, TGL_STUN_A_USERNAME, r->user);
    tgl_stun_w_attr(w, TGL_STUN_A_REALM, r->realm, r->realm_n);
    tgl_stun_w_attr(w, TGL_STUN_A_NONCE, r->nonce, r->nonce_n);
}

static void turn_perm_send(tgl_ice *ice, relay *r, perm *p, int64_t now)
{
    uint8_t buf[TGL_STUN_MAX];
    tgl_stun_w w;
    int n;
    if (!p->pending) { if (!rnd(p->tx, 12)) return; p->pending = 1; p->tries = 0; ice->st.perm_refresh++; }
    tgl_stun_w_init(&w, buf, sizeof buf, tgl_stun_type(TGL_STUN_CREATE_PERMISSION, TGL_STUN_REQUEST), p->tx);
    tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_PEER, &p->ip);
    if (r->have_key) turn_auth(r, &w);
    n = tgl_stun_w_end(&w, r->have_key ? r->key : NULL, 16, 0);
    if (n > 0) ice->ops.send(ice->ops.ctx, r->sock, &r->server, buf, (size_t)n);
    p->tries++;
    p->next = now + 400 * (1 << (p->tries > 4 ? 4 : p->tries - 1));
}

static void turn_ensure_perm(tgl_ice *ice, relay *r, const tgl_addr *ip, int64_t now)
{
    perm *p = perm_find(r, ip);
    if (p) return;
    if (r->nperms >= TGL_ICE_MAX_PERMS) return;
    p = &r->perms[r->nperms++];
    memset(p, 0, sizeof *p);
    p->ip = *ip; p->ip.port = 0;
    turn_perm_send(ice, r, p, now);
}

/* One datagram to `remote` through local candidate l. Returns 1 when it was handed over. */
static int path_send(tgl_ice *ice, int l, const tgl_addr *remote, const uint8_t *p, size_t n, int64_t now)
{
    cand *c = &ice->loc[l];
    uint8_t buf[TGL_STUN_MAX + 64];
    if (n > 1300) return 0;
    if (c->via < 0) { ice->ops.send(ice->ops.ctx, c->sock, remote, p, n); return 1; }
    {
        relay *r = &ice->rl[c->via];
        if (r->kind == K_TURN) {
            tgl_stun_w w;
            uint8_t tx[12];
            perm *pm = perm_find(r, remote);
            int m;
            if (!pm) { turn_ensure_perm(ice, r, remote, now); return 0; }
            if (pm->ok_until <= now || !rnd(tx, 12)) return 0;
            tgl_stun_w_init(&w, buf, sizeof buf, tgl_stun_type(TGL_STUN_SEND, TGL_STUN_INDICATION), tx);
            tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_PEER, remote);
            tgl_stun_w_attr(&w, TGL_STUN_A_DATA, p, n);
            m = tgl_stun_w_end(&w, NULL, 0, 0);
            if (m <= 0) return 0;
            ice->ops.send(ice->ops.ctx, r->sock, &r->server, buf, (size_t)m);
            return 1;
        } else {
            size_t o = 0, pad;
            if (remote->fam != TGL_ADDR_REFLECTOR || remote->ip[0] != r->id) return 0;
            memcpy(buf, r->tag12, 12); memcpy(buf + 12, remote->ip + 4, 4);     /* the destination's tag */
            memcpy(buf + 16, r->tag, 4);                                          /* ours */
            wr32(buf + 20, (uint32_t)n);
            memcpy(buf + 24, p, n);
            o = 24 + n;
            pad = (4 - (o & 3)) & 3;
            memset(buf + o, 0, pad); o += pad;
            ice->ops.send(ice->ops.ctx, r->sock, &r->server, buf, o);
            return 1;
        }
    }
}

static int can_send(tgl_ice *ice, const pair *p, int64_t now)
{
    const cand *c = &ice->loc[p->l];
    if (c->via < 0) return 1;
    if (ice->rl[c->via].kind == K_REFL) return ice->rl[c->via].ready;
    {
        perm *pm = perm_find(&ice->rl[c->via], &ice->rem[p->r].addr);
        return pm && pm->ok_until > now;
    }
}

/* ------------------------------------------------------------- pairs */
static int find_pair(const tgl_ice *ice, int l, int r)
{
    int i;
    for (i = 0; i < ice->npr; i++) if (ice->pr[i].l == l && ice->pr[i].r == r) return i;
    return -1;
}

static int pairable(const tgl_ice *ice, int l, int r)
{
    const cand *a = &ice->loc[l], *b = &ice->rem[r];
    if (a->type == TGL_CAND_SRFLX) return 0;                       /* its base host candidate stands for it */
    if (a->via >= 0 && ice->rl[a->via].kind == K_REFL) return b->addr.fam == TGL_ADDR_REFLECTOR && b->addr.ip[0] == ice->rl[a->via].id;
    if (b->addr.fam == TGL_ADDR_REFLECTOR) return 0;
    if (!ice->cfg.p2p && !(a->via >= 0 && b->type == TGL_CAND_RELAY)) return 0;
    return a->addr.fam == b->addr.fam;
}

static int make_pair(tgl_ice *ice, int l, int r, int64_t now)
{
    pair *p;
    int i = find_pair(ice, l, r);
    if (i >= 0) return i;
    if (!pairable(ice, l, r)) return -1;
    if (ice->npr >= TGL_ICE_MAX_PAIRS) return -1;
    p = &ice->pr[ice->npr];
    memset(p, 0, sizeof *p);
    p->l = l; p->r = r;
    if (ice->loc[l].via >= 0 && ice->rl[ice->loc[l].via].kind == K_TURN) turn_ensure_perm(ice, &ice->rl[ice->loc[l].via], &ice->rem[r].addr, now);
    return ice->npr++;
}

static void form_pairs(tgl_ice *ice, int64_t now)
{
    int l, r;
    for (l = 0; l < ice->nloc; l++) for (r = 0; r < ice->nrem; r++) (void)make_pair(ice, l, r, now);
}

static int add_remote(tgl_ice *ice, int type, const tgl_addr *addr, uint32_t prio, int64_t now)
{
    cand *c;
    int i;
    for (i = 0; i < ice->nrem; i++) if (tgl_addr_eq(&ice->rem[i].addr, addr)) return i;
    if (ice->nrem >= TGL_ICE_MAX_REMOTE) return -1;
    c = &ice->rem[ice->nrem];
    memset(c, 0, sizeof *c);
    c->type = type; c->addr = *addr; c->sock = -1; c->via = -1; c->prio = prio;
    ice->nrem++;
    form_pairs(ice, now);
    return ice->nrem - 1;
}

/* ------------------------------------------------------------- checks */
static void start_check(tgl_ice *ice, pair *p, int kind, int64_t now)
{
    (void)ice;
    p->inflight = 1; p->tries = 0; p->kind = kind; p->next_at = now;
    if (!rnd(p->tx, 12)) memset(p->tx, 0x5A, 12);
    p->was_nom_req = p->use_cand;
    if (p->state == P_WAITING || p->state == P_FAILED) p->state = P_INPROGRESS;
}

static void send_binding(tgl_ice *ice, const pair *p, const uint8_t *tx, int nominate, int64_t now)
{
    uint8_t buf[TGL_STUN_MAX];
    char user[140];
    tgl_stun_w w;
    int n;
    snprintf(user, sizeof user, "%s:%s", ice->rufrag, ice->ufrag);
    tgl_stun_w_init(&w, buf, sizeof buf, tgl_stun_type(TGL_STUN_BINDING, TGL_STUN_REQUEST), tx);
    tgl_stun_w_str(&w, TGL_STUN_A_USERNAME, user);
    tgl_stun_w_u32(&w, TGL_STUN_A_PRIORITY, (ice->loc[p->l].prio & 0x00FFFFFFu) | ((uint32_t)110 << 24));
    tgl_stun_w_u64(&w, ice->controlling ? TGL_STUN_A_CONTROLLING : TGL_STUN_A_CONTROLLED, ice->tiebreak);
    if (ice->controlling && nominate) tgl_stun_w_attr(&w, TGL_STUN_A_USE_CANDIDATE, NULL, 0);
    n = tgl_stun_w_end(&w, (const uint8_t *)ice->rpwd, strlen(ice->rpwd), 1);
    if (n > 0) path_send(ice, p->l, &ice->rem[p->r].addr, buf, (size_t)n, now);
}

static void send_check(tgl_ice *ice, pair *p, int64_t now)
{
    send_binding(ice, p, p->tx, p->was_nom_req, now);
    p->tries++;
    p->next_at = p->kind == 1 && p->state == P_SUCCEEDED ? now + 500 : now + 200 * (1 << (p->tries > 5 ? 4 : p->tries - 1));   /* consent: steady 500 ms (RFC 7675) */
}

/* A check of a pair that already works, one datagram with its own transaction id: what is not answered was lost on the way. */
static void send_probe(tgl_ice *ice, pair *p, int nominate, int64_t now)
{
    probe *pb = &p->pb[p->pbn];
    if (!rnd(pb->tx, 12)) return;
    p->pbn = (p->pbn + 1) % PROBES;
    pb->at = now; pb->state = 1;
    p->probe_at = now;
    send_binding(ice, p, pb->tx, nominate, now);
}

static void reply_binding(tgl_ice *ice, int l, const tgl_addr *remote, const uint8_t *txid, int err, int64_t now)
{
    uint8_t buf[TGL_STUN_MAX];
    tgl_stun_w w;
    int n;
    tgl_stun_w_init(&w, buf, sizeof buf, tgl_stun_type(TGL_STUN_BINDING, err ? TGL_STUN_ERROR : TGL_STUN_SUCCESS), txid);
    if (err) tgl_stun_w_error(&w, 487, "Role Conflict");
    else {
        tgl_addr m = *remote;
        if (m.fam == TGL_ADDR_REFLECTOR) {                         /* the peer has no IP of its own: show the reflector's, as the reflector port of tgcalls does */
            int ri = ice->loc[l].via;
            m = ice->rl[ri].server;
        }
        tgl_stun_w_xaddr(&w, TGL_STUN_A_XOR_MAPPED, &m);
    }
    n = tgl_stun_w_end(&w, (const uint8_t *)ice->pwd, strlen(ice->pwd), 1);
    if (n > 0) path_send(ice, l, remote, buf, (size_t)n, now);
}

static void set_role(tgl_ice *ice, int controlling)
{
    int i;
    ice->controlling = controlling;
    for (i = 0; i < ice->npr; i++) { ice->pr[i].use_cand = 0; ice->pr[i].nominated = 0; }
    ice->selected = -1; ice->naming = -1;
}

static void handle_request(tgl_ice *ice, int l, const tgl_addr *remote, const uint8_t *p, size_t n, const tgl_stun_msg *m, int64_t now)
{
    size_t ul = strlen(ice->ufrag);
    int ri, pi;
    pair *pp;
    if (m->username_n <= ul || memcmp(m->username, ice->ufrag, ul) != 0 || m->username[ul] != ':') return;
    if (tgl_stun_check_integrity(p, n, m, (const uint8_t *)ice->pwd, strlen(ice->pwd)) != TGL_OK) return;
    if (m->has_controlling && ice->controlling) {
        if (ice->tiebreak >= m->controlling) { reply_binding(ice, l, remote, m->txid, 1, now); return; }
        set_role(ice, 0);
    } else if (m->has_controlled && !ice->controlling) {
        if (ice->tiebreak >= m->controlled) set_role(ice, 1);
        else { reply_binding(ice, l, remote, m->txid, 1, now); return; }
    }
    for (ri = 0; ri < ice->nrem; ri++) if (tgl_addr_eq(&ice->rem[ri].addr, remote)) break;
    if (ri == ice->nrem) {                                           /* a source we were not told about: peer-reflexive */
        if (!ice->cfg.p2p && ice->loc[l].via < 0) return;
        ri = add_remote(ice, TGL_CAND_PRFLX, remote, m->has_priority ? m->priority : mkprio(TGL_CAND_PRFLX, 60000), now);
        if (ri < 0) return;
    }
    pi = make_pair(ice, l, ri, now);
    if (pi < 0) return;
    pp = &ice->pr[pi];
    if (!ice->controlling && now < pp->shun_until && ice->selected >= 0 && ice->selected != pi && now - ice->pr[ice->selected].last_rx < 1500) return;
    pp->rx_ok = 1; pp->last_rx = now;
    reply_binding(ice, l, remote, m->txid, 0, now);
    if (m->use_candidate && !ice->controlling) {
        pp->uc_at = now;
        if (!pp->nominated) { pp->nominated = 1; pp->nom_at = now; }
    }
    if (ice->have_remote && pp->state != P_SUCCEEDED) { pp->triggered = 1; if (pp->state == P_FAILED) pp->state = P_WAITING; }
}

static void handle_response(tgl_ice *ice, int l, const tgl_addr *remote, const uint8_t *p, size_t n, const tgl_stun_msg *m, int64_t now)
{
    int i, k;
    pair *pp = NULL;
    probe *pb = NULL;
    for (i = 0; i < ice->npr; i++) if (ice->pr[i].inflight && memcmp(ice->pr[i].tx, m->txid, 12) == 0) { pp = &ice->pr[i]; break; }
    for (i = 0; !pp && i < ice->npr; i++)
        for (k = 0; k < PROBES; k++)
            if ((ice->pr[i].pb[k].state == 1 || ice->pr[i].pb[k].state == 3) && memcmp(ice->pr[i].pb[k].tx, m->txid, 12) == 0) { pp = &ice->pr[i]; pb = &pp->pb[k]; break; }
    if (!pp || !ice->have_remote) return;
    if (pp->l != l || !tgl_addr_eq(&ice->rem[pp->r].addr, remote)) return;        /* the answer must come back the way the request went */
    if (tgl_stun_check_integrity(p, n, m, (const uint8_t *)ice->rpwd, strlen(ice->rpwd)) != TGL_OK) return;
    if (tgl_stun_class(m->type) == TGL_STUN_ERROR) {
        if (m->has_error && m->error_code == 487) { set_role(ice, !ice->controlling); pp->triggered = 1; pp->inflight = 0; pp->state = P_WAITING; return; }
        if (pb) return;
        pp->inflight = 0;
        if (pp->state == P_INPROGRESS) { pp->state = P_FAILED; pp->failed_at = now; }
        return;
    }
    if (pb) { pb->state = 2; pp->run = 0; }
    else pp->inflight = 0;
    pp->last_rx = now;
    pp->probe_ok = now;
    ice->st.answers++;
    if (pp->state != P_SUCCEEDED) { pp->state = P_SUCCEEDED; pp->ok_at = now; }
    if ((pb ? pp->use_cand : pp->was_nom_req) && ice->controlling && !pp->nominated) { pp->nominated = 1; pp->nom_at = now; }
}

static void stun_in(tgl_ice *ice, int l, const tgl_addr *remote, const uint8_t *p, size_t n, int64_t now)
{
    tgl_stun_msg m;
    if (tgl_stun_parse(p, n, &m) != TGL_OK || tgl_stun_method(m.type) != TGL_STUN_BINDING) return;
    switch (tgl_stun_class(m.type)) {
    case TGL_STUN_REQUEST: handle_request(ice, l, remote, p, n, &m, now); break;
    case TGL_STUN_SUCCESS: case TGL_STUN_ERROR: handle_response(ice, l, remote, p, n, &m, now); break;
    default: break;
    }
}

/* A datagram that arrived over local candidate l from the peer address `remote` (already out of TURN / reflector framing). */
static void remote_in(tgl_ice *ice, int l, const tgl_addr *remote, const uint8_t *p, size_t n, int64_t now)
{
    int ri, pi;
    if (l < 0 || n == 0) return;
    if (tgl_stun_looks_like(p, n)) { stun_in(ice, l, remote, p, n, now); return; }
    for (ri = 0; ri < ice->nrem; ri++) if (tgl_addr_eq(&ice->rem[ri].addr, remote)) break;
    if (ri == ice->nrem) { ice->st.data_unknown++; return; }
    pi = find_pair(ice, l, ri);
    if (pi < 0 || (ice->pr[pi].state != P_SUCCEEDED && !ice->pr[pi].rx_ok)) { ice->st.data_unknown++; return; }   /* nobody proved this path yet: not forwarded */
    ice->pr[pi].last_rx = now;
    ice->pr[pi].data_at = now;
    if (ice->ops.on_data) ice->ops.on_data(ice->ops.ctx, p, n);
}

/* ---------------------------------------------------------------- TURN */
static void turn_alloc_send(tgl_ice *ice, relay *r, int kind, int64_t now)
{
    uint8_t buf[TGL_STUN_MAX];
    tgl_stun_w w;
    int n;
    if (r->tx_kind != kind || r->tries == 0) { if (!rnd(r->tx, 12)) return; r->tries = 0; }
    r->tx_kind = kind;
    if (kind == TX_REFRESH && r->tries == 0) ice->st.turn_refresh++;
    tgl_stun_w_init(&w, buf, sizeof buf, tgl_stun_type(kind == TX_ALLOC ? TGL_STUN_ALLOCATE : TGL_STUN_REFRESH, TGL_STUN_REQUEST), r->tx);
    if (kind == TX_ALLOC) tgl_stun_w_u32(&w, TGL_STUN_A_REQ_TRANSPORT, (uint32_t)17 << 24);
    else tgl_stun_w_u32(&w, TGL_STUN_A_LIFETIME, 600);
    if (r->have_key) turn_auth(r, &w);
    n = tgl_stun_w_end(&w, r->have_key ? r->key : NULL, 16, 0);
    if (n > 0) ice->ops.send(ice->ops.ctx, r->sock, &r->server, buf, (size_t)n);
    r->tries++;
    r->next = now + 500 * (1 << (r->tries > 4 ? 3 : r->tries - 1));
}

static int turn_take_nonce(relay *r, const tgl_stun_msg *m)
{
    if (!m->realm || !m->nonce || m->realm_n > sizeof r->realm || m->nonce_n > sizeof r->nonce) return 0;
    memcpy(r->realm, m->realm, m->realm_n); r->realm_n = m->realm_n;
    memcpy(r->nonce, m->nonce, m->nonce_n); r->nonce_n = m->nonce_n;
    if (tgl_stun_lt_key(r->user, (const char *)r->realm, r->realm_n, r->pass, r->key) != TGL_OK) return 0;
    r->have_key = 1;
    return 1;
}

static void turn_in(tgl_ice *ice, int ri, const uint8_t *p, size_t n, int64_t now)
{
    relay *r = &ice->rl[ri];
    tgl_stun_msg m;
    int i, cls;
    if (!tgl_stun_looks_like(p, n) || tgl_stun_parse(p, n, &m) != TGL_OK) return;
    cls = tgl_stun_class(m.type);
    if (cls == TGL_STUN_INDICATION) {
        if (tgl_stun_method(m.type) == TGL_STUN_DATA && m.has_peer && m.has_data && r->cand >= 0 && r->state == 2)
            remote_in(ice, r->cand, &m.peer, m.data, m.data_n, now);
        return;
    }
    for (i = 0; i < r->nperms; i++) {
        perm *pm = &r->perms[i];
        if (!pm->pending || memcmp(pm->tx, m.txid, 12) != 0) continue;
        if (cls == TGL_STUN_SUCCESS && (!r->have_key || tgl_stun_check_integrity(p, n, &m, r->key, 16) == TGL_OK)) { pm->pending = 0; pm->ok_until = now + PERM_LIFE_MS; }
        else if (cls == TGL_STUN_ERROR && (m.error_code == 438 || m.error_code == 401) && turn_take_nonce(r, &m)) turn_perm_send(ice, r, pm, now);
        else if (cls == TGL_STUN_ERROR) pm->pending = 0;
        return;
    }
    if (r->tries == 0 || memcmp(r->tx, m.txid, 12) != 0) return;
    if (cls == TGL_STUN_ERROR) {
        if ((m.error_code == 401 || m.error_code == 438) && r->retries++ < 4 && turn_take_nonce(r, &m)) { r->tries = 0; turn_alloc_send(ice, r, r->tx_kind, now); return; }
        if (r->tx_kind == TX_ALLOC) r->state = 3;               /* refused (403 / 486 / ...): this server is not used */
        r->tries = 0;
        return;
    }
    if (r->have_key && tgl_stun_check_integrity(p, n, &m, r->key, 16) != TGL_OK) return;
    r->tries = 0; r->retries = 0;
    if (r->tx_kind == TX_ALLOC) {
        if (!m.has_relayed || !m.has_mapped) { r->state = 3; return; }
        r->relayed = m.relayed; r->mapped = m.mapped;
        r->state = 2;
        r->cand = add_local(ice, TGL_CAND_RELAY, &r->relayed, r->sock, ri);
        if (ice->cfg.p2p) {
            int hc = host_cand(ice, r->sock);
            if (hc >= 0 && !tgl_addr_eq(&ice->loc[hc].addr, &r->mapped)) (void)add_local(ice, TGL_CAND_SRFLX, &r->mapped, r->sock, -1);
        }
        form_pairs(ice, now);
    }
    r->refresh_at = now + (m.has_lifetime && m.lifetime > 120 ? (int64_t)m.lifetime * 500 : 300000);
}

static void turn_tick(tgl_ice *ice, int ri, int64_t now)
{
    relay *r = &ice->rl[ri];
    int i;
    if (r->state == 3) return;
    if (r->state == 0) { r->state = 1; turn_alloc_send(ice, r, TX_ALLOC, now); return; }
    if (r->state == 1) {
        if (r->tries > 0 && now >= r->next) { if (r->tries >= 6) r->state = 3; else turn_alloc_send(ice, r, TX_ALLOC, now); }
        return;
    }
    if (r->tries > 0) { if (now >= r->next) { if (r->tries >= 5) r->tries = 0; else turn_alloc_send(ice, r, TX_REFRESH, now); } }
    else if (now >= r->refresh_at) turn_alloc_send(ice, r, TX_REFRESH, now);
    for (i = 0; i < r->nperms; i++) {
        perm *pm = &r->perms[i];
        if (pm->pending) { if (now >= pm->next) { if (pm->tries >= 5) pm->pending = 0; else turn_perm_send(ice, r, pm, now); } }
        else if (pm->ok_until > 0 && pm->ok_until - now < PERM_RENEW_MS) turn_perm_send(ice, r, pm, now);
    }
}

/* ------------------------------------------------------------ reflector */
static void refl_hello(tgl_ice *ice, relay *r, int64_t now)
{
    uint8_t b[40];
    memcpy(b, r->tag12, 12); memcpy(b + 12, r->tag, 4);
    memset(b + 16, 0xFF, 12); b[28] = 0xFE; memset(b + 29, 0xFF, 3);
    memset(b + 32, 0, 4); wr32(b + 36, 123);
    ice->ops.send(ice->ops.ctx, r->sock, &r->server, b, sizeof b);
    r->hello_at = now + (r->ready ? 10000 : 500);
}

static void refl_in(tgl_ice *ice, int ri, const uint8_t *p, size_t n, int64_t now)
{
    relay *r = &ice->rl[ri];
    if (n < 16 || memcmp(p, r->tag12, 12) != 0) return;
    if (!r->ready) {
        tgl_addr a;
        memset(&a, 0, sizeof a);
        a.fam = TGL_ADDR_REFLECTOR; a.ip[0] = r->id; memcpy(a.ip + 4, r->tag, 4); a.port = r->server.port;
        r->ready = 1;
        r->cand = add_local(ice, TGL_CAND_RELAY, &a, r->sock, ri);
        form_pairs(ice, now);
        r->hello_at = now + 10000;
    }
    if (n > 24 && !(n >= 28 && p[16] == 0xFF && p[17] == 0xFF && p[18] == 0xFF && p[19] == 0xFF && p[20] == 0xFF && p[21] == 0xFF &&
                    p[22] == 0xFF && p[23] == 0xFF && p[24] == 0xFF && p[25] == 0xFF && p[26] == 0xFF && p[27] == 0xFF)) {
        uint32_t len = rd32(p + 20);
        tgl_addr from;
        if (len > n - 24 || len == 0) return;
        memset(&from, 0, sizeof from);
        from.fam = TGL_ADDR_REFLECTOR; from.ip[0] = r->id; memcpy(from.ip + 4, p + 16, 4); from.port = r->server.port;
        remote_in(ice, r->cand, &from, p + 24, len, now);
    }
}

/* ------------------------------------------------------------ STUN query */
static void sq_send(tgl_ice *ice, stunq *q, int64_t now)
{
    uint8_t buf[TGL_STUN_HDR + 8];
    tgl_stun_w w;
    int n;
    if (q->tries == 0 && !rnd(q->tx, 12)) return;
    tgl_stun_w_init(&w, buf, sizeof buf, tgl_stun_type(TGL_STUN_BINDING, TGL_STUN_REQUEST), q->tx);
    n = tgl_stun_w_end(&w, NULL, 0, 0);
    if (n > 0) ice->ops.send(ice->ops.ctx, q->sock, &q->server, buf, (size_t)n);
    q->tries++;
    q->next = now + 500 * (1 << (q->tries > 3 ? 3 : q->tries - 1));
}

static void sq_in(tgl_ice *ice, stunq *q, const uint8_t *p, size_t n)
{
    tgl_stun_msg m;
    int hc;
    if (q->done || tgl_stun_parse(p, n, &m) != TGL_OK || memcmp(m.txid, q->tx, 12) != 0 || tgl_stun_class(m.type) != TGL_STUN_SUCCESS || !m.has_mapped) return;
    q->done = 1;
    hc = host_cand(ice, q->sock);
    if (hc >= 0 && ice->cfg.p2p && m.mapped.fam == ice->loc[hc].addr.fam && !tgl_addr_eq(&m.mapped, &ice->loc[hc].addr))
        (void)add_local(ice, TGL_CAND_SRFLX, &m.mapped, q->sock, -1);
}

/* ------------------------------------------------------------- lifecycle */
static void gen_cred(char *out, size_t n)
{
    static const char a[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
    uint8_t r[32];
    size_t i;
    (void)rnd(r, n);
    for (i = 0; i < n; i++) out[i] = a[r[i] % 62];
    out[n] = '\0';
}

tgl_ice *tgl_ice_new(const tgl_ice_config *cfg, const tgl_ice_ops *ops)
{
    tgl_ice *ice;
    int i, sock;
    if (!cfg || !ops || !ops->send) return NULL;
    ice = (tgl_ice *)calloc(1, sizeof *ice);
    if (!ice) return NULL;
    ice->cfg = *cfg; ice->ops = *ops;
    if (ice->cfg.fail_ms <= 0) ice->cfg.fail_ms = 25000;
    gen_cred(ice->ufrag, 8); gen_cred(ice->pwd, 24);
    if (!rnd(&ice->tiebreak, sizeof ice->tiebreak)) { free(ice); return NULL; }
    ice->controlling = cfg->controlling != 0;
    ice->selected = -1; ice->naming = -1;
    for (i = 0; i < cfg->nrefl && ice->nrl < 2 * TGL_ICE_MAX_RELAYS; i++) {
        relay *r = &ice->rl[ice->nrl];
        sock = cfg->refl[i].server.fam == TGL_ADDR_V6 ? 1 : 0;
        if (!cfg->host[sock].fam || (cfg->refl[i].server.fam != TGL_ADDR_V4 && cfg->refl[i].server.fam != TGL_ADDR_V6) || cfg->refl[i].id == 0) continue;
        memset(r, 0, sizeof *r);
        r->kind = K_REFL; r->server = cfg->refl[i].server; r->sock = sock; r->id = cfg->refl[i].id; r->cand = -1;
        memcpy(r->tag12, cfg->refl[i].tag12, 12);
        do { if (!rnd(r->tag, 4)) { free(ice); return NULL; } } while (tag_num(r->tag) == 0);
        ice->nrl++;
    }
    for (i = 0; i < cfg->nturn && ice->nrl < 2 * TGL_ICE_MAX_RELAYS; i++) {
        relay *r = &ice->rl[ice->nrl];
        sock = cfg->turn[i].server.fam == TGL_ADDR_V6 ? 1 : 0;
        if (!cfg->host[sock].fam || (cfg->turn[i].server.fam != TGL_ADDR_V4 && cfg->turn[i].server.fam != TGL_ADDR_V6)) continue;
        memset(r, 0, sizeof *r);
        r->kind = K_TURN; r->server = cfg->turn[i].server; r->sock = sock; r->cand = -1;
        snprintf(r->user, sizeof r->user, "%s", cfg->turn[i].username);
        snprintf(r->pass, sizeof r->pass, "%s", cfg->turn[i].password);
        ice->nrl++;
    }
    for (i = 0; i < cfg->nstun && ice->nsq < TGL_ICE_MAX_STUN; i++) {
        sock = cfg->stun[i].fam == TGL_ADDR_V6 ? 1 : 0;
        if (!cfg->host[sock].fam || !cfg->p2p) continue;
        ice->sq[ice->nsq].server = cfg->stun[i]; ice->sq[ice->nsq].sock = sock;
        ice->nsq++;
    }
    return ice;
}

void tgl_ice_free(tgl_ice *ice)
{
    if (!ice) return;
    tgl_wipe(ice, sizeof *ice);
    free(ice);
}

const char *tgl_ice_ufrag(const tgl_ice *ice) { return ice->ufrag; }
const char *tgl_ice_pwd(const tgl_ice *ice) { return ice->pwd; }

void tgl_ice_start(tgl_ice *ice, int64_t now)
{
    int s;
    if (!ice || ice->started) return;
    ice->started = 1; ice->start_ms = now; ice->state = TGL_ICE_NEW;
    if (ice->cfg.p2p) for (s = 0; s < 2; s++) if (ice->cfg.host[s].fam) (void)add_local(ice, TGL_CAND_HOST, &ice->cfg.host[s], s, -1);
}

int tgl_ice_set_remote(tgl_ice *ice, const char *ufrag, const char *pwd, int64_t now)
{
    size_t u, w;
    if (!ice || !ufrag || !pwd || ice->have_remote) return TGL_ERR_ARG;
    u = strlen(ufrag); w = strlen(pwd);
    if (u < 4 || u > 32 || w < 22 || w > 120) return TGL_ERR_ARG;          /* RFC 8445 15.4 lengths */
    memcpy(ice->rufrag, ufrag, u + 1); memcpy(ice->rpwd, pwd, w + 1);
    ice->have_remote = 1;
    if (ice->state == TGL_ICE_NEW) ice->state = TGL_ICE_CHECKING;
    (void)now;
    return TGL_OK;
}

/* "candidate:F 1 udp PRIO ADDR PORT typ TYPE ..." */
int tgl_ice_add_remote(tgl_ice *ice, const char *sdp, int64_t now)
{
    char tok[16][100];
    int nt = 0, i, type = -1;
    size_t len;
    const char *s = sdp;
    unsigned long prio, port;
    char *end;
    tgl_addr a;
    if (!ice || !sdp) return TGL_ERR_ARG;
    if (strncmp(s, "a=", 2) == 0) s += 2;
    if (strncmp(s, "candidate:", 10) != 0) return TGL_OK;
    s += 10;
    while (*s && nt < 16) {
        while (*s == ' ') s++;
        len = 0;
        while (s[len] && s[len] != ' ') len++;
        if (len == 0) break;
        if (len >= sizeof tok[0]) return TGL_OK;
        memcpy(tok[nt], s, len); tok[nt][len] = '\0';
        nt++; s += len;
    }
    if (nt < 8 || strcmp(tok[6], "typ") != 0) return TGL_OK;
    if (strcmp(tok[1], "1") != 0) return TGL_OK;
    for (i = 0; tok[2][i]; i++) if ((tok[2][i] | 32) != "udp"[i]) return TGL_OK;
    if (tok[2][3] != '\0') return TGL_OK;
    prio = strtoul(tok[3], &end, 10); if (*end || prio == 0 || prio > 0xFFFFFFFFul) return TGL_OK;
    port = strtoul(tok[5], &end, 10); if (*end || port == 0 || port > 65535) return TGL_OK;
    if (strcmp(tok[7], "host") == 0) type = TGL_CAND_HOST; else if (strcmp(tok[7], "srflx") == 0) type = TGL_CAND_SRFLX;
    else if (strcmp(tok[7], "prflx") == 0) type = TGL_CAND_PRFLX; else if (strcmp(tok[7], "relay") == 0) type = TGL_CAND_RELAY;
    if (type < 0) return TGL_OK;
    if (strncmp(tok[4], "reflector-", 10) == 0) {
        unsigned id, tag;
        char tail[16];
        if (sscanf(tok[4] + 10, "%u-%u.%15s", &id, &tag, tail) != 3 || strcmp(tail, "reflector") != 0 || id == 0 || id > 255 || tag == 0) return TGL_OK;
        memset(&a, 0, sizeof a);
        a.fam = TGL_ADDR_REFLECTOR; a.ip[0] = (uint8_t)id; a.port = (uint16_t)port;
        a.ip[4] = (uint8_t)tag; a.ip[5] = (uint8_t)(tag >> 8); a.ip[6] = (uint8_t)(tag >> 16); a.ip[7] = (uint8_t)(tag >> 24);
        type = TGL_CAND_RELAY;
    } else {
        if (tgl_addr_parse(tok[4], (int)port, &a) != TGL_OK) return TGL_OK;       /* a host name (mDNS) that we cannot resolve */
        if (!ice->cfg.p2p && type != TGL_CAND_RELAY) return TGL_OK;
    }
    (void)add_remote(ice, type, &a, (uint32_t)prio, now);
    return TGL_OK;
}

void tgl_ice_recv(tgl_ice *ice, int sock, const tgl_addr *from, const uint8_t *p, size_t n, int64_t now)
{
    int i;
    if (!ice || !from || !p || n == 0 || sock < 0 || sock > 1) return;
    for (i = 0; i < ice->nrl; i++) {
        relay *r = &ice->rl[i];
        if (r->sock != sock || !tgl_addr_eq(&r->server, from)) continue;
        if (r->kind == K_TURN) turn_in(ice, i, p, n, now); else refl_in(ice, i, p, n, now);
        return;
    }
    for (i = 0; i < ice->nsq; i++) if (ice->sq[i].sock == sock && tgl_addr_eq(&ice->sq[i].server, from)) { sq_in(ice, &ice->sq[i], p, n); return; }
    remote_in(ice, host_cand(ice, sock), from, p, n, now);
}

int tgl_ice_send(tgl_ice *ice, const uint8_t *p, size_t n, int64_t now)
{
    int i, best = -1;
    if (!ice || !p || n == 0) return TGL_ERR_ARG;
    if (ice->selected >= 0) best = ice->selected;
    else for (i = 0; i < ice->npr; i++) {
        pair *q = &ice->pr[i];
        if ((q->state == P_SUCCEEDED || q->rx_ok) && can_send(ice, q, now) && (best < 0 || pair_prio(ice, q) > pair_prio(ice, &ice->pr[best]))) best = i;
    }
    if (best < 0) return TGL_ERR_NET;
    return path_send(ice, ice->pr[best].l, &ice->rem[ice->pr[best].r].addr, p, n, now) ? TGL_OK : TGL_ERR_NET;
}

int tgl_ice_can_send(tgl_ice *ice, int64_t now)
{
    int i;
    if (!ice) return 0;
    if (ice->selected >= 0) return 1;
    for (i = 0; i < ice->npr; i++) if ((ice->pr[i].state == P_SUCCEEDED || ice->pr[i].rx_ok) && can_send(ice, &ice->pr[i], now)) return 1;
    return 0;
}

/* ----------------------------------------------------------------- tick */
static void select_pair(tgl_ice *ice, int i, int64_t now)
{
    if (ice->selected >= 0 && ice->selected != i) { ice->st.pair_switches++; ice->st.last_switch_ms = (unsigned)(now - ice->start_ms); }
    if (ice->selected != i) ice->switched_ms = now;
    ice->selected = i;
}

/* How direct a pair is: both ends' candidate type, the worse one counting. Two pairs of one class are not worth a move. */
static int pair_class(const tgl_ice *ice, const pair *p)
{
    static const int rank[4] = { 3, 2, 2, 1 };          /* host, srflx, prflx, relay */
    int l = rank[ice->loc[p->l].type], r = rank[ice->rem[p->r].type];
    return l < r ? l : r;
}

/* Lost among the last PROBES, over the probes that have an outcome. */
static int misses(const pair *p)
{
    int k, n = 0;
    for (k = 0; k < PROBES; k++) n += p->pb[k].state == 3;
    return n;
}

static int answered(const pair *p)
{
    int k, n = 0;
    for (k = 0; k < PROBES; k++) n += p->pb[k].state >= 2;
    return n;
}

static void probes_expire(pair *p, int64_t now, tgl_ice_stats *st, int selected)
{
    int k;
    for (k = 0; k < PROBES; k++) {
        probe *pb = &p->pb[(p->pbn + k) % PROBES];                    /* oldest first */
        if (pb->state != 1 || now - pb->at < PROBE_LOST_MS) continue;
        pb->state = 3;
        if (++p->run == CHECK_TRIES && selected) st->consent_fail++;
    }
}

/* Why the selected pair is bad, TGL_ICE_BAD_NONE when it is not. One sign is not enough unless it is a strong one. */
static int bad_reason(const tgl_ice *ice, const pair *s, int64_t now)
{
    const tgl_ice_media *m = &ice->media;
    int lost = misses(s), silent = m->in_silent || m->rtcp_silent;
    if (s->run >= DEAD_PROBES && now - s->probe_ok >= DEAD_MS) return TGL_ICE_BAD_CHECKS;
    if (m->peer_loss_pct) return TGL_ICE_BAD_PEER_LOSS;
    if (m->in_loss_pct) return TGL_ICE_BAD_IN_LOSS;
    if (answered(s) >= PROBES - 2 && lost >= HEAVY_MISSES) return TGL_ICE_BAD_CHECKS;
    if ((silent && lost >= DEGRADED_MISSES) || (m->in_silent && m->rtcp_silent)) return TGL_ICE_BAD_SILENT;
    return TGL_ICE_BAD_NONE;
}

/* A quick way out, on stronger evidence than a figure: since the peer's voice stopped, the selected pair has left a check unanswered
 * and another pair has answered one. Three seconds of silence are not needed to see which of the two is alive. */
static int mute_target(const tgl_ice *ice, int64_t now)
{
    const pair *s = &ice->pr[ice->selected];
    int64_t since = now - ice->media.in_quiet_ms;
    int i, k, asked = 0, best = -1;
    if (ice->media.in_quiet_ms < QUIET_MOVE_MS || s->probe_ok >= since) return -1;
    for (k = 0; k < PROBES; k++) asked |= s->pb[k].state && s->pb[k].state != 2 && s->pb[k].at >= since && now - s->pb[k].at >= QUIET_PROBE_MS;
    if (!asked) return -1;
    for (i = 0; i < ice->npr; i++) {
        const pair *q = &ice->pr[i];
        if (i == ice->selected || q->state != P_SUCCEEDED || q->run || q->probe_ok < since + QUIET_LOOK_MS || now < q->pen_until) continue;
        if (best < 0 || pair_class(ice, q) > pair_class(ice, &ice->pr[best]) ||
            (pair_class(ice, q) == pair_class(ice, &ice->pr[best]) && pair_prio(ice, q) > pair_prio(ice, &ice->pr[best]))) best = i;
    }
    return best;
}

/* The best pair to move to from a bad one: good before not, direct before relay, then fewer losses, then the ICE priority.
 * any: also the ones left earlier (when the selected path carries nothing at all, anything that answers is better). */
static int quality_target(tgl_ice *ice, int64_t now, int any)
{
    const pair *s = &ice->pr[ice->selected];
    int i, best = -1, bk = 0;
    for (i = 0; i < ice->npr; i++) {
        pair *q = &ice->pr[i];
        int key;
        if (i == ice->selected || q->state != P_SUCCEEDED || !q->probe_ok || now - q->probe_ok >= FRESH_MS || !can_send(ice, q, now)) continue;
        if (!any && now < q->pen_until) continue;
        if (q->run >= 2) continue;
        key = (misses(q) <= GOOD_MISSES ? 1000 : 0) + 100 * pair_class(ice, q) + PROBES - misses(q);
        if (best < 0 || key > bk || (key == bk && pair_prio(ice, q) > pair_prio(ice, &ice->pr[best]))) { best = i; bk = key; }
    }
    if (best >= 0 && s->run < DEAD_PROBES) {          /* a path that still carries something is only left for a clearly better one */
        int mine = misses(s), theirs = misses(&ice->pr[best]);
        if (theirs > GOOD_MISSES && theirs + 2 > mine) return -1;
    }
    return best;
}

static int quality_switch(tgl_ice *ice, int64_t now)
{
    pair *s = &ice->pr[ice->selected], *t;
    unsigned n = ice->st.quality_switches;
    int64_t hold = QUALITY_HOLD_MS, pen;
    int why, to, loss;
    while (n-- > 1 && hold < QUALITY_HOLD_MAX_MS) hold *= 2;
    if (now - ice->switched_ms < hold) return 0;
    why = bad_reason(ice, s, now);
    to = mute_target(ice, now);
    if (to >= 0) why = TGL_ICE_BAD_MUTE;
    else if (why == TGL_ICE_BAD_NONE) return 0;
    else to = quality_target(ice, now, 0);
    if (to < 0 && s->run >= DEAD_PROBES) to = quality_target(ice, now, 1);
    if (to < 0) return 0;
    loss = answered(s) ? misses(s) * 100 / answered(s) : 0;
    if (ice->media.loss_now_pct > loss) loss = ice->media.loss_now_pct;
    for (pen = PENALTY_MS, n = 0; n < (unsigned)s->penalties && pen < PENALTY_MAX_MS; n++) pen *= 2;
    s->penalties++; s->pen_until = now + pen; s->nominated = 0; s->use_cand = 0; s->inflight = 0;
    ice->st.quality_switches++; ice->st.quality_reason = (unsigned)why; ice->st.quality_loss_pct = (unsigned)loss;
    memset(&ice->media, 0, sizeof ice->media);                 /* it described the path that is left */
    /* The media moves at once (the pair has been answering); the peer follows the nomination carried by this and every later check. */
    t = &ice->pr[to];
    t->use_cand = 1; t->nominated = 0;
    ice->naming = -1;
    select_pair(ice, to, now);
    ice->st.consent_sent++;
    send_probe(ice, t, 1, now);
    return 1;
}

/* Controlled side. The peer decides where it sends, and going back to a direct pair as soon as it answers again is how libwebrtc works: a
 * pair that goes mute again and again costs seconds each time. When nothing at all has come over the selected pair since the peer's voice
 * stopped, and the peer's checks do arrive over another one, the mute pair is remembered; once the call lives elsewhere its checks are
 * left without an answer, which is what a dead path looks like. They are answered again as soon as the path in use is not well. */
static void shun_mute(tgl_ice *ice, int64_t now)
{
    pair *s = &ice->pr[ice->selected];
    int64_t since = now - ice->media.in_quiet_ms;
    int i;
    if (ice->media.in_quiet_ms < QUIET_MOVE_MS || s->last_rx > since + 100 || now < s->shun_until) return;
    for (i = 0; i < ice->npr; i++) {
        const pair *q = &ice->pr[i];
        if (i == ice->selected || q->state != P_SUCCEEDED || q->last_rx < since + QUIET_LOOK_MS || now < q->shun_until) continue;
        s->shun_until = now + SHUN_MS; ice->st.shunned++;
        return;
    }
}

static void update_selection(tgl_ice *ice, int64_t now)
{
    int i, best = -1, any = -1;
    pair *sel = ice->selected >= 0 ? &ice->pr[ice->selected] : NULL;
    if (!ice->controlling) {
        /* The controlling side decides, we may not. Its media shows its choice at once (it sends on the pair it selected). Without
         * media: it may name several pairs in turn (and go back to an earlier one), so among those named lately the best is used. */
        int64_t newest = 0;
        if (sel) shun_mute(ice, now);
        for (i = 0; i < ice->npr; i++) {
            pair *q = &ice->pr[i];
            if (q->nominated && q->state == P_SUCCEEDED && q->data_at && now - q->data_at < 1000 && (best < 0 || q->data_at > ice->pr[best].data_at)) best = i;
        }
        if (best >= 0) {
            if (!sel || (best != ice->selected && ice->pr[best].data_at - sel->data_at >= FOLLOW_MS)) select_pair(ice, best, now);
            return;
        }
        for (i = 0; i < ice->npr; i++)
            if (ice->pr[i].nominated && ice->pr[i].state == P_SUCCEEDED && ice->pr[i].uc_at > newest) newest = ice->pr[i].uc_at;
        for (i = 0; i < ice->npr; i++) {
            pair *q = &ice->pr[i];
            if (q->nominated && q->state == P_SUCCEEDED && q->uc_at + NOMINATION_MS > newest && (best < 0 || pair_prio(ice, q) > pair_prio(ice, &ice->pr[best]))) best = i;
        }
        if (best >= 0) select_pair(ice, best, now);
        return;
    }
    if (sel && quality_switch(ice, now)) return;
    if (ice->naming >= 0) {                          /* the nomination we asked for */
        pair *q = &ice->pr[ice->naming];
        if (q->nominated && q->state == P_SUCCEEDED) { select_pair(ice, ice->naming, now); ice->naming = -1; return; }
        if (q->inflight) return;
        ice->naming = -1;
    }
    for (i = 0; i < ice->npr; i++) {
        pair *q = &ice->pr[i];
        if (q->state != P_SUCCEEDED || now - q->last_rx >= STALE_MS) continue;
        if (any < 0 || pair_prio(ice, q) > pair_prio(ice, &ice->pr[any])) any = i;
        if (now >= q->pen_until && misses(q) <= GOOD_MISSES && (best < 0 || pair_prio(ice, q) > pair_prio(ice, &ice->pr[best]))) best = i;
    }
    if (best < 0 && (!sel || sel->last_rx + STALE_MS <= now)) best = any;
    if (best < 0 || best == ice->selected) return;
    if (!sel || sel->last_rx + STALE_MS <= now ||
        /* From a relay to a direct pair only. One direct pair is as good as another, and the "more direct" one may be the very pair the
         * call left for being mute: going back to it every time its penalty ended cost seconds of voice. */
        (now - ice->switched_ms >= SWITCH_HOLD_MS && pair_class(ice, sel) == 1 && pair_class(ice, &ice->pr[best]) > 1)) {
        pair *b = &ice->pr[best];
        if (now - b->ok_at >= SETTLE_MS && !b->inflight) { b->use_cand = 1; b->nominated = 0; ice->naming = best; start_check(ice, b, 1, now); }
    }
}

/* Keeps the other pairs worth having known to work before they are needed: the best direct ones and the best relayed ones. */
static void probe_backups(tgl_ice *ice, int64_t now)
{
    const pair *s = &ice->pr[ice->selected];
    int every = s->run || misses(s) >= DEGRADED_MISSES || ice->media.peer_loss_pct || ice->media.in_loss_pct || ice->media.in_silent || ice->media.rtcp_silent || ice->media.in_quiet_ms >= QUIET_LOOK_MS ? PROBE_MS : BACKUP_MS;
    int kept[BACKUP_DIRECT + BACKUP_RELAY], n = 0, k, i, relay;
    for (relay = 0; relay < 2; relay++) {
        int want = relay ? BACKUP_RELAY : BACKUP_DIRECT;
        for (k = 0; k < want; k++) {
            int best = -1, bk = 0, j;
            for (i = 0; i < ice->npr; i++) {
                pair *q = &ice->pr[i];
                int key;
                if (i == ice->selected || q->state != P_SUCCEEDED || (pair_class(ice, q) == 1) != relay || !can_send(ice, q, now)) continue;
                for (j = 0; j < n; j++) if (kept[j] == i) break;
                if (j < n) continue;
                key = (q->run < DEAD_PROBES ? 2 : 0) + (now >= q->pen_until ? 1 : 0);
                if (best < 0 || key > bk || (key == bk && pair_prio(ice, q) > pair_prio(ice, &ice->pr[best]))) { best = i; bk = key; }
            }
            if (best < 0) break;
            kept[n++] = best;
        }
    }
    for (k = 0; k < n; k++) {
        pair *q = &ice->pr[kept[k]];
        if (!q->inflight && now - q->probe_at >= every) send_probe(ice, q, 0, now);
    }
}

void tgl_ice_tick(tgl_ice *ice, int64_t now)
{
    int i, sent = 0;
    if (!ice || !ice->started) return;
    for (i = 0; i < ice->nsq; i++) {
        stunq *q = &ice->sq[i];
        if (!q->done && q->tries < 5 && now >= q->next) sq_send(ice, q, now);
    }
    for (i = 0; i < ice->nrl; i++) {
        relay *r = &ice->rl[i];
        if (r->kind == K_TURN) turn_tick(ice, i, now);
        else if (now >= r->hello_at) refl_hello(ice, r, now);
    }
    if (ice->have_remote) {
        pair *pick = NULL;
        for (i = 0; i < ice->npr; i++) {                       /* retransmissions and failures */
            pair *q = &ice->pr[i];
            if (q->state == P_FAILED && now - q->failed_at >= FAILED_RETRY_MS && ice->state != TGL_ICE_CONNECTED) q->state = P_WAITING;
            if (q->inflight && now >= q->next_at && sent < 4) {
                if (q->tries >= CHECK_TRIES) {
                    q->inflight = 0;
                    if (q->state == P_INPROGRESS) { q->state = P_FAILED; q->failed_at = now; }
                } else if (can_send(ice, q, now)) { send_check(ice, q, now); sent++; }
            }
        }
        if (now >= ice->next_check) {                          /* one new check per pacing step: triggered first, then the best waiting pair */
            for (i = 0; i < ice->npr; i++) {
                pair *q = &ice->pr[i];
                if (q->inflight || !can_send(ice, q, now)) continue;
                if (q->triggered) { if (!pick || !pick->triggered || pair_prio(ice, q) > pair_prio(ice, pick)) pick = q; }
                else if (q->state == P_WAITING && (!pick || (!pick->triggered && pair_prio(ice, q) > pair_prio(ice, pick)))) pick = q;
            }
            if (pick) { pick->triggered = 0; start_check(ice, pick, 0, now); send_check(ice, pick, now); ice->next_check = now + CHECK_PACE_MS; }
        }
        for (i = 0; i < ice->npr; i++)                        /* triggered checks on pairs that are already valid still need the answer */
            if (ice->pr[i].triggered && ice->pr[i].state == P_SUCCEEDED) ice->pr[i].triggered = 0;
        for (i = 0; i < ice->npr; i++) probes_expire(&ice->pr[i], now, &ice->st, i == ice->selected);
        update_selection(ice, now);
        if (ice->selected >= 0) {
            pair *s = &ice->pr[ice->selected];
            if (now - s->probe_at >= PROBE_MS && can_send(ice, s, now)) {          /* consent (RFC 7675) and path measurement in one */
                ice->st.consent_sent++;
                if (ice->controlling && s->nominated) s->use_cand = 1;
                send_probe(ice, s, ice->controlling && s->use_cand, now);
            }
            if (ice->controlling) probe_backups(ice, now);
            if (now - s->last_rx >= DISCONNECT_MS) {
                if (ice->state == TGL_ICE_CONNECTED) { ice->state = TGL_ICE_DISCONNECTED; ice->lost_ms = s->last_rx; }
            } else {
                if (ice->state != TGL_ICE_CONNECTED) ice->state = TGL_ICE_CONNECTED;
                ice->ever_connected = 1;
            }
        }
    }
    if (ice->state == TGL_ICE_NEW && ice->have_remote) ice->state = TGL_ICE_CHECKING;
    if (ice->state == TGL_ICE_DISCONNECTED && now - ice->lost_ms > CONSENT_EXPIRY_MS) ice->state = TGL_ICE_FAILED;
    if (!ice->ever_connected && ice->state != TGL_ICE_FAILED && now - ice->start_ms > ice->cfg.fail_ms) ice->state = TGL_ICE_FAILED;
}

void tgl_ice_media_hint(tgl_ice *ice, const tgl_ice_media *m) { if (ice && m) ice->media = *m; }

tgl_ice_state tgl_ice_get_state(const tgl_ice *ice) { return ice ? ice->state : TGL_ICE_FAILED; }

int tgl_ice_selected(const tgl_ice *ice, tgl_cand_type *local, tgl_cand_type *remote, int *via_reflector)
{
    const pair *p;
    if (!ice || ice->selected < 0) return 0;
    p = &ice->pr[ice->selected];
    if (local) *local = (tgl_cand_type)ice->loc[p->l].type;
    if (remote) *remote = (tgl_cand_type)ice->rem[p->r].type;
    if (via_reflector) *via_reflector = ice->rem[p->r].addr.fam == TGL_ADDR_REFLECTOR;
    return 1;
}

int tgl_ice_nlocal(const tgl_ice *ice) { return ice->nloc; }
int tgl_ice_nremote(const tgl_ice *ice) { return ice->nrem; }
int tgl_ice_local_text(const tgl_ice *ice, int i, char *out, size_t cap)
{
    if (i < 0 || i >= ice->nloc) return TGL_ERR_ARG;
    cand_sdp(ice, &ice->loc[i], out, cap);
    return TGL_OK;
}

void tgl_ice_stats_get(const tgl_ice *ice, tgl_ice_stats *out)
{
    if (!out) return;
    memset(out, 0, sizeof *out);
    if (ice) { *out = ice->st; out->pairs = (unsigned)ice->npr; }
}
