/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_callnet.h"
#include "tgl_dtls.h"
#include "tgl_ice.h"
#include "tgl_srtp.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_PEND 32
#define MAX_OUTQ 32
#define RX_BUF 2048

struct tgl_callnet {
    /* for the life of the object. The SSRC is here because the caller sets it before start, again for every call. */
    tgl_callnet_cb cb; tgl_callnet_opts opts;
    uint32_t ssrc; int have_ssrc;
    /* EVERYTHING below belongs to one call and is cleared as a whole by net_start: the object is reused for the next call, and a flag
     * left over (got_setup) once made every call after the first ignore the peer's ICE password and never connect. */
    tgl_callmgr *mgr;
    int started, outgoing, p2p;
    int fd[2]; tgl_addr host[2];
    tgl_ice *ice; tgl_dtls *dtls; tgl_srtp tx, rx; int srtp_ready, dtls_started;
    int sent_setup, got_setup, bad;
    char pend[MAX_PEND][TGL_SIG_CAND_LEN]; int npend;
    char outq[MAX_OUTQ][TGL_SIG_CAND_LEN]; int noutq;
    uint16_t seq;
    int state, ever_connected;
    tgl_callnet_stats st;
};

/* Only with nothing open (after close_all, or on a new object): descriptors and pointers are forgotten, not released. */
static void clear_call(tgl_callnet *c)
{
    memset((char *)c + offsetof(tgl_callnet, mgr), 0, sizeof *c - offsetof(tgl_callnet, mgr));
    c->fd[0] = c->fd[1] = -1;
    c->state = TGL_NET_CONNECTING;
}

/* ----------------------------------------------------------------- RTP */
static uint16_t rd16(const uint8_t *p) { return (uint16_t)((p[0] << 8) | p[1]); }
static uint32_t rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wr32(uint8_t *p, uint32_t v) { wr16(p, (uint16_t)(v >> 16)); wr16(p + 2, (uint16_t)v); }

int tgl_rtp_parse(const uint8_t *p, size_t n, tgl_rtp_packet *o)
{
    size_t h, end = n;
    memset(o, 0, sizeof *o);
    if (!p || n < 12 || (p[0] >> 6) != 2) return TGL_ERR_PROTO;
    h = 12 + 4 * (size_t)(p[0] & 0x0F);
    if (h > n) return TGL_ERR_PROTO;
    if (p[0] & 0x10) {
        size_t words;
        if (n < h + 4) return TGL_ERR_PROTO;
        words = rd16(p + h + 2);
        o->ext_profile = rd16(p + h);
        if (h + 4 + 4 * words > n) return TGL_ERR_PROTO;
        o->ext = p + h + 4; o->ext_n = 4 * words;
        h += 4 + 4 * words;
    }
    if (p[0] & 0x20) {                                   /* padding */
        size_t pad = p[n - 1];
        if (pad == 0 || pad > n - h) return TGL_ERR_PROTO;
        end = n - pad;
    }
    o->marker = (p[1] >> 7) & 1; o->pt = p[1] & 0x7F; o->seq = rd16(p + 2); o->ts = rd32(p + 4); o->ssrc = rd32(p + 8);
    o->payload = p + h; o->payload_n = end - h;
    return TGL_OK;
}

int tgl_rtp_build(const tgl_rtp_packet *in, uint8_t *out, size_t cap, size_t *n)
{
    size_t h = 12, ext = in->ext ? 4 + in->ext_n : 0;
    if (!in || !out || !n || in->pt > 127 || (in->ext && (in->ext_n % 4 != 0 || in->ext_n > 4 * 0xFFFFu))) return TGL_ERR_ARG;
    if (in->payload_n && !in->payload) return TGL_ERR_ARG;
    if (cap < h + ext + in->payload_n) return TGL_ERR_ARG;
    out[0] = (uint8_t)(0x80 | (in->ext ? 0x10 : 0));
    out[1] = (uint8_t)((in->marker ? 0x80 : 0) | in->pt);
    wr16(out + 2, in->seq); wr32(out + 4, in->ts); wr32(out + 8, in->ssrc);
    if (in->ext) { wr16(out + h, in->ext_profile ? in->ext_profile : 0xBEDE); wr16(out + h + 2, (uint16_t)(in->ext_n / 4)); memcpy(out + h + 4, in->ext, in->ext_n); }
    if (in->payload_n) memcpy(out + h + ext, in->payload, in->payload_n);
    *n = h + ext + in->payload_n;
    return TGL_OK;
}

tgl_demux_kind tgl_demux(const uint8_t *p, size_t n)
{
    if (!p || n == 0) return TGL_DEMUX_OTHER;
    if (p[0] <= 3) return TGL_DEMUX_STUN;
    if (p[0] >= 20 && p[0] <= 63) return TGL_DEMUX_DTLS;
    if (p[0] >= 128 && p[0] <= 191) return (n >= 2 && p[1] >= 192 && p[1] <= 223) ? TGL_DEMUX_RTCP : TGL_DEMUX_RTP;
    return TGL_DEMUX_OTHER;
}

/* ------------------------------------------------------------- sockets */
static void to_sockaddr(const tgl_addr *a, struct sockaddr_storage *ss, socklen_t *len)
{
    memset(ss, 0, sizeof *ss);
    if (a->fam == TGL_ADDR_V4) {
        struct sockaddr_in *s = (struct sockaddr_in *)ss;
        s->sin_family = AF_INET; s->sin_port = htons(a->port); memcpy(&s->sin_addr, a->ip, 4);
        *len = sizeof *s;
    } else {
        struct sockaddr_in6 *s = (struct sockaddr_in6 *)ss;
        s->sin6_family = AF_INET6; s->sin6_port = htons(a->port); memcpy(&s->sin6_addr, a->ip, 16);
        *len = sizeof *s;
    }
}

static int from_sockaddr(const struct sockaddr_storage *ss, tgl_addr *a)
{
    memset(a, 0, sizeof *a);
    if (ss->ss_family == AF_INET) {
        const struct sockaddr_in *s = (const struct sockaddr_in *)ss;
        a->fam = TGL_ADDR_V4; a->port = ntohs(s->sin_port); memcpy(a->ip, &s->sin_addr, 4);
        return 1;
    }
    if (ss->ss_family == AF_INET6) {
        const struct sockaddr_in6 *s = (const struct sockaddr_in6 *)ss;
        a->fam = TGL_ADDR_V6; a->port = ntohs(s->sin6_port); memcpy(a->ip, &s->sin6_addr, 16);
        return 1;
    }
    return 0;
}

/* The address of the default route: connect() on a UDP socket only selects a route, nothing is sent. The target is just a routable
 * address, it never receives a packet. */
static int probe_local(int fam, tgl_addr *out)
{
    struct sockaddr_storage ss, me;
    socklen_t len, mlen = sizeof me;
    tgl_addr dst;
    int fd, ok = 0;
    if (tgl_addr_parse(fam == 6 ? "2001:4860:4860::8888" : "8.8.8.8", 53, &dst) != TGL_OK) return 0;
    fd = socket(fam == 6 ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return 0;
    to_sockaddr(&dst, &ss, &len);
    if (connect(fd, (struct sockaddr *)&ss, len) == 0 && getsockname(fd, (struct sockaddr *)&me, &mlen) == 0 && from_sockaddr(&me, out)) ok = 1;
    close(fd);
    if (ok && out->fam == TGL_ADDR_V6 && out->ip[0] == 0xFE && (out->ip[1] & 0xC0) == 0x80) ok = 0;      /* link-local only: not useful */
    if (ok && out->fam == TGL_ADDR_V4 && out->ip[0] == 0) ok = 0;
    return ok;
}

static int udp_open(int fam, const char *bind_ip, tgl_addr *host)
{
    struct sockaddr_storage ss, me;
    socklen_t len, mlen = sizeof me;
    tgl_addr local, any;
    int fd, one = 1, buf = 128 * 1024;
    if (bind_ip) { if (fam != 4 || tgl_addr_parse(bind_ip, 0, &local) != TGL_OK || local.fam != TGL_ADDR_V4) return -1; }
    else if (!probe_local(fam, &local)) return -1;
    memset(&any, 0, sizeof any);
    any.fam = fam == 6 ? TGL_ADDR_V6 : TGL_ADDR_V4;
    if (bind_ip) any = local;
    fd = socket(fam == 6 ? AF_INET6 : AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    if (fam == 6) (void)setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &one, sizeof one);
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf, sizeof buf);
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf, sizeof buf);
    to_sockaddr(&any, &ss, &len);
    if (fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK) != 0 || bind(fd, (struct sockaddr *)&ss, len) != 0 ||
        getsockname(fd, (struct sockaddr *)&me, &mlen) != 0 || !from_sockaddr(&me, host)) { close(fd); return -1; }
    memcpy(host->ip, local.ip, 16);                 /* advertised address, bound port */
    return fd;
}

/* ----------------------------------------------------------------- glue */
static void ice_send_cb(void *ctx, int sock, const tgl_addr *to, const uint8_t *p, size_t n)
{
    tgl_callnet *c = (tgl_callnet *)ctx;
    struct sockaddr_storage ss;
    socklen_t len;
    if (sock < 0 || sock > 1 || c->fd[sock] < 0 || (to->fam != TGL_ADDR_V4 && to->fam != TGL_ADDR_V6)) return;
    if (c->opts.test_lose && c->opts.test_lose(c->opts.test_ctx, to->port)) return;
    to_sockaddr(to, &ss, &len);
    (void)sendto(c->fd[sock], p, n, 0, (struct sockaddr *)&ss, len);       /* UDP: a lost datagram is the protocol's business */
}

static void ice_cand_cb(void *ctx, const char *sdp)
{
    tgl_callnet *c = (tgl_callnet *)ctx;
    if (c->noutq < MAX_OUTQ && strlen(sdp) < TGL_SIG_CAND_LEN) { strcpy(c->outq[c->noutq], sdp); c->noutq++; }
}

static void ice_data_cb(void *ctx, const uint8_t *p, size_t n)
{
    tgl_callnet *c = (tgl_callnet *)ctx;
    uint8_t buf[RX_BUF];
    size_t out = 0;
    switch (tgl_demux(p, n)) {
    case TGL_DEMUX_DTLS:
        c->st.dtls_in++;
        if (c->dtls && c->got_setup) (void)tgl_dtls_input(c->dtls, p, n);
        break;
    case TGL_DEMUX_RTP:
        if (!c->srtp_ready || n > sizeof buf) { c->st.drop_early++; break; }
        memcpy(buf, p, n);
        {
            int urc = tgl_srtp_unprotect(&c->rx, buf, n, &out);
            if (urc == TGL_OK) {
                tgl_rtp_packet pkt;
                if (tgl_rtp_parse(buf, out, &pkt) == TGL_OK) { c->st.rtp_in++; if (c->cb.on_rtp) c->cb.on_rtp(c->cb.ctx, &pkt); }
            } else if (urc == TGL_ERR_SRTP_REPLAY) c->st.drop_replay++;
            else c->st.drop_auth++;
        }
        break;
    case TGL_DEMUX_RTCP:
        if (!c->srtp_ready || n > sizeof buf) { c->st.drop_early++; break; }
        memcpy(buf, p, n);
        if (tgl_srtp_unprotect_rtcp(&c->rx, buf, n, &out) == TGL_OK) { c->st.rtcp_in++; if (c->cb.on_rtcp) c->cb.on_rtcp(c->cb.ctx, buf, out); }
        else c->st.drop_auth++;
        break;
    default: c->st.drop_other++; break;
    }
    tgl_wipe(buf, sizeof buf);
}

static void flush_dtls(tgl_callnet *c, int64_t now)
{
    uint8_t d[TGL_DTLS_MTU + 64];
    size_t n;
    int guard = 0;
    if (!c->dtls) return;
    while (guard++ < 16 && tgl_ice_can_send(c->ice, now) && tgl_dtls_pop(c->dtls, d, sizeof d, &n) == 1) (void)tgl_ice_send(c->ice, d, n, now);
}

static int emit(tgl_callnet *c, const tgl_sig_msg *m)
{
    if (c->cb.send_signal) return c->cb.send_signal(c->cb.ctx, m);      /* tests wire two instances together here */
    return c->mgr ? tgl_callmgr_send_message(c->mgr, m) : TGL_ERR_ARG;
}

static void send_setup(tgl_callnet *c)
{
    tgl_sig_msg m;
    tgl_sig_init(&m, TGL_SIG_INITIAL_SETUP);
    snprintf(m.ufrag, sizeof m.ufrag, "%s", tgl_ice_ufrag(c->ice));
    snprintf(m.pwd, sizeof m.pwd, "%s", tgl_ice_pwd(c->ice));
    m.renomination = 0;
    m.nfp = 1;
    snprintf(m.fp[0].hash, sizeof m.fp[0].hash, "sha-256");
    snprintf(m.fp[0].setup, sizeof m.fp[0].setup, "%s", c->outgoing ? "actpass" : "passive");
    snprintf(m.fp[0].fingerprint, sizeof m.fp[0].fingerprint, "%s", tgl_dtls_fingerprint(c->dtls));
    c->sent_setup = 1;                              /* before emitting: the peer's answer may arrive re-entrantly */
    (void)emit(c, &m);
    tgl_sig_free(&m);
}

static void flush_cands(tgl_callnet *c)
{
    int i = 0;
    while (i < c->noutq) {
        tgl_sig_msg m;
        int k = 0;
        tgl_sig_init(&m, TGL_SIG_CANDIDATES);
        while (i < c->noutq && k < 4) { snprintf(m.cand[k], sizeof m.cand[k], "%s", c->outq[i]); k++; i++; }
        m.ncand = k;
        (void)emit(c, &m);
        tgl_sig_free(&m);
    }
    c->noutq = 0;
}

static int custom_flag(const char *json, const char *key)
{
    const char *p = json ? strstr(json, key) : NULL;
    if (!p) return 0;
    p += strlen(key);
    while (*p == '"' || *p == ' ' || *p == ':') p++;
    return *p == 't' || *p == '1';
}

static int has_alt_transport(const char *json)
{
    /* 13.0.0-style transports that this layer does not speak. They are only announced for versions we do not offer, so seeing one is a
     * server-side surprise: end the call cleanly instead of failing silently. */
    return custom_flag(json, "network_use_mtproto") || custom_flag(json, "network_standalone_reflectors") || custom_flag(json, "network_kcp_experiment");
}

static int cmp_i64(const void *a, const void *b) { int64_t x = *(const int64_t *)a, y = *(const int64_t *)b; return x < y ? -1 : (x > y); }

static int build_config(tgl_callnet *c, const tgl_callmedia_params *p, tgl_ice_config *cfg)
{
    int64_t ids[TGL_CALL_MAX_CONN];
    int nids = 0, i, j;
    memset(cfg, 0, sizeof *cfg);
    cfg->controlling = p->outgoing; cfg->p2p = p->p2p_allowed != 0; cfg->fail_ms = c->opts.fail_ms;
    cfg->host[0] = c->host[0]; cfg->host[1] = c->host[1];
    for (i = 0; i < p->nconn; i++) if (!p->conn[i].webrtc && !p->conn[i].tcp && p->conn[i].peer_tag_len == 16) ids[nids++] = p->conn[i].id;
    qsort(ids, (size_t)nids, sizeof ids[0], cmp_i64);
    for (i = 0; i < p->nconn; i++) {
        const tgl_call_conn *k = &p->conn[i];
        int fam;
        if (k->port <= 0 || k->port > 65535) continue;
        for (fam = 0; fam < 2; fam++) {
            const char *ip = fam == 0 ? k->ip : k->ipv6;
            tgl_addr a;
            if (!ip[0] || tgl_addr_parse(ip, k->port, &a) != TGL_OK) continue;
            if (!k->webrtc) {
                int idx = -1;
                if (k->tcp || k->peer_tag_len != 16 || cfg->nrefl >= TGL_ICE_MAX_RELAYS) continue;
                for (j = 0; j < nids; j++) if (ids[j] == k->id) { idx = j; break; }
                while (idx > 0 && ids[idx - 1] == ids[idx]) idx--;       /* duplicated ids share the number */
                if (idx < 0 || idx >= 255) continue;
                cfg->refl[cfg->nrefl].server = a; cfg->refl[cfg->nrefl].id = (uint8_t)(idx + 1);
                memcpy(cfg->refl[cfg->nrefl].tag12, k->peer_tag, 12);
                cfg->nrefl++;
            } else {
                if (k->stun && cfg->nstun < TGL_ICE_MAX_STUN) cfg->stun[cfg->nstun++] = a;
                if (k->turn && !k->tcp && cfg->nturn < TGL_ICE_MAX_RELAYS) {
                    snprintf(cfg->turn[cfg->nturn].username, sizeof cfg->turn[0].username, "%s", k->username);
                    snprintf(cfg->turn[cfg->nturn].password, sizeof cfg->turn[0].password, "%s", k->password);
                    cfg->turn[cfg->nturn].server = a; cfg->nturn++;
                }
            }
        }
    }
    return TGL_OK;
}

static void close_all(tgl_callnet *c)
{
    int i;
    for (i = 0; i < 2; i++) if (c->fd[i] >= 0) { close(c->fd[i]); c->fd[i] = -1; }
    if (c->ice) { tgl_ice_free(c->ice); c->ice = NULL; }
    if (c->dtls) { tgl_dtls_free(c->dtls); c->dtls = NULL; }
    tgl_srtp_wipe(&c->tx); tgl_srtp_wipe(&c->rx);
    c->srtp_ready = 0;
}

static int net_start(void *ctx, tgl_callmgr *m, const tgl_callmedia_params *p, int64_t now)
{
    tgl_callnet *c = (tgl_callnet *)ctx;
    tgl_ice_config cfg;
    tgl_ice_ops ops;
    if (c->started) return TGL_ERR_ARG;
    if (has_alt_transport(p->custom_parameters)) return TGL_ERR_PROTO;
    close_all(c);
    clear_call(c);
    c->started = 1; c->mgr = m; c->outgoing = p->outgoing; c->p2p = p->p2p_allowed;
    c->fd[0] = udp_open(4, c->opts.bind_ip, &c->host[0]);
    if (c->fd[0] < 0) memset(&c->host[0], 0, sizeof c->host[0]);
    if (c->opts.enable_ipv6 && !c->opts.bind_ip) {
        c->fd[1] = udp_open(6, NULL, &c->host[1]);
        if (c->fd[1] < 0) memset(&c->host[1], 0, sizeof c->host[1]);
    }
    if (c->fd[0] < 0 && c->fd[1] < 0) return TGL_ERR_NET;
    build_config(c, p, &cfg);
    memset(&ops, 0, sizeof ops);
    ops.ctx = c; ops.send = ice_send_cb; ops.on_candidate = ice_cand_cb; ops.on_data = ice_data_cb;
    c->ice = tgl_ice_new(&cfg, &ops);
    c->dtls = tgl_dtls_new(p->outgoing);
    if (!c->ice || !c->dtls) { close_all(c); return TGL_ERR_MEM; }
    tgl_ice_start(c->ice, now);
    if (c->outgoing) send_setup(c);                 /* tgcalls: the outgoing side starts the exchange, the callee answers */
    flush_cands(c);
    return TGL_OK;
}

static void set_state(tgl_callnet *c, int st)
{
    if (st == c->state) return;
    c->state = st;
    if (st == TGL_NET_CONNECTED) c->ever_connected = 1;
    if (c->cb.on_state) c->cb.on_state(c->cb.ctx, st);
}

static void net_on_signal(void *ctx, tgl_callmgr *m, const tgl_sig_msg *msg, const uint8_t *raw, size_t n)
{
    tgl_callnet *c = (tgl_callnet *)ctx;
    int i;
    (void)m; (void)raw; (void)n;
    if (!c->started || !c->ice || !msg || c->bad) return;
    switch (msg->type) {
    case TGL_SIG_INITIAL_SETUP: {
        const tgl_sig_fp *f;
        if (c->got_setup) return;                    /* a repeated InitialSetup could swap the pinned fingerprint */
        if (msg->nfp < 1) { c->bad = 1; return; }
        f = &msg->fp[0];
        /* our DTLS role is fixed by the call direction: the caller is the DTLS client (setup actpass -> passive), the callee the server */
        if (c->outgoing ? strcmp(f->setup, "active") == 0 : strcmp(f->setup, "passive") == 0) { c->bad = 1; return; }
        if (tgl_dtls_set_peer_fingerprint(c->dtls, f->hash, f->fingerprint) != TGL_OK) { c->bad = 1; return; }
        if (tgl_ice_set_remote(c->ice, msg->ufrag, msg->pwd, 0) != TGL_OK) { c->bad = 1; return; }
        c->got_setup = 1;
        if (!c->sent_setup) send_setup(c);
        for (i = 0; i < c->npend; i++) (void)tgl_ice_add_remote(c->ice, c->pend[i], 0);
        c->npend = 0;
        break;
    }
    case TGL_SIG_CANDIDATES:
        for (i = 0; i < msg->ncand; i++) {
            if (c->got_setup) (void)tgl_ice_add_remote(c->ice, msg->cand[i], 0);
            else if (c->npend < MAX_PEND) { snprintf(c->pend[c->npend], sizeof c->pend[0], "%s", msg->cand[i]); c->npend++; }
        }
        break;
    case TGL_SIG_NEGOTIATE: case TGL_SIG_MEDIA_STATE:
        if (c->cb.on_message) c->cb.on_message(c->cb.ctx, msg);
        break;
    default: break;
    }
}

static void poll_sockets(tgl_callnet *c, int64_t now)
{
    uint8_t buf[RX_BUF];
    int s, k;
    for (s = 0; s < 2; s++) {
        if (c->fd[s] < 0) continue;
        for (k = 0; k < 64; k++) {
            struct sockaddr_storage ss;
            socklen_t len = sizeof ss;
            tgl_addr from;
            ssize_t r = recvfrom(c->fd[s], buf, sizeof buf, 0, (struct sockaddr *)&ss, &len);
            if (r <= 0) break;
            if (!from_sockaddr(&ss, &from)) continue;
            if (tgl_demux(buf, (size_t)r) == TGL_DEMUX_STUN) c->st.stun_in++;
            tgl_ice_recv(c->ice, s, &from, buf, (size_t)r, now);
        }
    }
    tgl_wipe(buf, sizeof buf);
}

/* The I/O half of a step: sockets, ICE, DTLS, SRTP keys, state. It never touches the signalling, so a media thread may run it while
 * the client thread is busy with something else (tgl_callnet_flush_signals does the other half). */
int tgl_callnet_pump(tgl_callnet *c, int64_t now)
{
    tgl_ice_state is;
    int dt;
    if (!c->started || !c->ice) return TGL_CALLMEDIA_FAILED;
    if (c->bad) { set_state(c, TGL_NET_FAILED); return TGL_CALLMEDIA_FAILED; }
    poll_sockets(c, now);
    tgl_ice_tick(c->ice, now);
    if (c->got_setup && !c->dtls_started && c->outgoing && tgl_ice_can_send(c->ice, now)) { c->dtls_started = 1; (void)tgl_dtls_start(c->dtls); }
    (void)tgl_dtls_tick(c->dtls, now);
    flush_dtls(c, now);
    dt = tgl_dtls_state(c->dtls);
    if (dt == TGL_DTLS_ESTABLISHED && !c->srtp_ready) {
        int prof;
        uint8_t lk[16], ls[14], rk[16], rs[14];
        if (tgl_dtls_srtp_keys(c->dtls, &prof, lk, ls, rk, rs) == TGL_OK && tgl_srtp_init(&c->tx, prof, lk, ls) == TGL_OK && tgl_srtp_init(&c->rx, prof, rk, rs) == TGL_OK)
            c->srtp_ready = 1, c->st.ready = 1;
        else c->bad = 1;
        tgl_wipe(lk, 16); tgl_wipe(ls, 14); tgl_wipe(rk, 16); tgl_wipe(rs, 14);
    }
    is = tgl_ice_get_state(c->ice);
    if (is == TGL_ICE_FAILED || dt == TGL_DTLS_FAILED || c->bad) set_state(c, TGL_NET_FAILED);
    else if (c->srtp_ready && is == TGL_ICE_CONNECTED) set_state(c, TGL_NET_CONNECTED);
    else if (c->srtp_ready && is == TGL_ICE_DISCONNECTED) set_state(c, TGL_NET_RECONNECTING);
    else if (!c->ever_connected) set_state(c, TGL_NET_CONNECTING);
    if (c->state == TGL_NET_FAILED) return TGL_CALLMEDIA_FAILED;
    return c->ever_connected ? TGL_CALLMEDIA_CONNECTED : TGL_CALLMEDIA_CONNECTING;
}

/* Sends the candidates gathered so far. Client thread only (it goes through the call manager). */
void tgl_callnet_flush_signals(tgl_callnet *c) { if (c && c->started && c->ice) flush_cands(c); }

static int net_tick(void *ctx, tgl_callmgr *m, int64_t now)
{
    tgl_callnet *c = (tgl_callnet *)ctx;
    int rc;
    (void)m;
    rc = tgl_callnet_pump(c, now);
    tgl_callnet_flush_signals(c);
    return rc;
}

static void net_set_muted(void *ctx, int muted) { (void)ctx; (void)muted; }      /* phase 3: nothing is sent yet */
static int net_get_state(void *ctx) { return ((tgl_callnet *)ctx)->state; }

static void net_stop(void *ctx)
{
    tgl_callnet *c = (tgl_callnet *)ctx;
    close_all(c);
    c->started = 0; c->srtp_ready = 0; c->ever_connected = 0; c->state = TGL_NET_CONNECTING;
}

/* ------------------------------------------------------------------ API */
tgl_callnet *tgl_callnet_new(const tgl_callnet_cb *cb, const tgl_callnet_opts *opts)
{
    tgl_callnet *c = (tgl_callnet *)calloc(1, sizeof *c);
    if (!c) return NULL;
    if (cb) c->cb = *cb;
    if (opts) c->opts = *opts;
    clear_call(c);
    return c;
}

void tgl_callnet_free(tgl_callnet *c)
{
    if (!c) return;
    close_all(c);
    tgl_wipe(c, sizeof *c);
    free(c);
}

void tgl_callnet_media(tgl_callnet *c, tgl_callmedia *out)
{
    memset(out, 0, sizeof *out);
    out->ctx = c; out->start = net_start; out->on_signal = net_on_signal; out->tick = net_tick;
    out->set_muted = net_set_muted; out->stop = net_stop; out->net_state = net_get_state;
}

void tgl_callnet_set_ssrc(tgl_callnet *c, uint32_t ssrc) { c->ssrc = ssrc; c->have_ssrc = 1; }

static int send_packet(tgl_callnet *c, uint32_t ssrc, uint16_t seq, const uint8_t *payload, size_t len, uint8_t pt, uint32_t ts, int marker,
                       const uint8_t *ext, size_t ext_len, int64_t now)
{
    uint8_t buf[1500 + 16];
    tgl_rtp_packet p;
    size_t n = 0, outn = 0;
    memset(&p, 0, sizeof p);
    p.pt = pt; p.marker = marker; p.seq = seq; p.ts = ts; p.ssrc = ssrc; p.payload = payload; p.payload_n = len;
    if (ext && ext_len) { p.ext = ext; p.ext_n = ext_len; p.ext_profile = 0xBEDE; }
    if (tgl_rtp_build(&p, buf, 1500, &n) != TGL_OK) return TGL_ERR_ARG;
    if (tgl_srtp_protect(&c->tx, buf, n, sizeof buf, &outn) != TGL_OK) return TGL_ERR_CRYPTO;
    if (tgl_ice_send(c->ice, buf, outn, now) != TGL_OK) return TGL_ERR_NET;
    c->st.rtp_out++;
    return TGL_OK;
}

int tgl_callnet_send_rtp(tgl_callnet *c, const uint8_t *payload, size_t len, uint8_t pt, uint32_t ts, int marker, const uint8_t *ext, size_t ext_len, int64_t now)
{
    int rc;
    if (!c || !c->srtp_ready || !c->have_ssrc || !c->ice) return TGL_ERR_NET;
    rc = send_packet(c, c->ssrc, c->seq, payload, len, pt, ts, marker, ext, ext_len, now);
    if (rc == TGL_OK || rc == TGL_ERR_NET) c->seq++;       /* a number that was protected is never used again */
    return rc;
}

int tgl_callnet_send_rtp_as(tgl_callnet *c, uint32_t ssrc, uint16_t seq, const uint8_t *payload, size_t len, uint8_t pt, uint32_t ts, int marker,
                            const uint8_t *ext, size_t ext_len, int64_t now)
{
    if (!c || !c->srtp_ready || !c->ice) return TGL_ERR_NET;
    return send_packet(c, ssrc, seq, payload, len, pt, ts, marker, ext, ext_len, now);
}

int tgl_callnet_send_rtcp(tgl_callnet *c, const uint8_t *rtcp, size_t len, int64_t now)
{
    uint8_t buf[1200 + 16];
    size_t outn = 0;
    if (!c || !c->srtp_ready || !c->ice || !rtcp || len < 8 || len > 1200) return TGL_ERR_NET;
    memcpy(buf, rtcp, len);
    if (tgl_srtp_protect_rtcp(&c->tx, buf, len, sizeof buf, &outn) != TGL_OK) return TGL_ERR_CRYPTO;
    return tgl_ice_send(c->ice, buf, outn, now);
}

int tgl_callnet_state(const tgl_callnet *c) { return c ? c->state : TGL_NET_FAILED; }

int tgl_callnet_fds(const tgl_callnet *c, int *fds, int max)
{
    int i, n = 0;
    for (i = 0; i < 2 && n < max; i++) if (c->fd[i] >= 0) fds[n++] = c->fd[i];
    return n;
}

void tgl_callnet_stats_get(const tgl_callnet *c, tgl_callnet_stats *out) { *out = c->st; }
void tgl_callnet_media_hint(tgl_callnet *c, const tgl_ice_media *m) { if (c && c->ice) tgl_ice_media_hint(c->ice, m); }
void tgl_callnet_ice_stats(const tgl_callnet *c, tgl_ice_stats *out) { tgl_ice_stats_get(c ? c->ice : NULL, out); }

int tgl_callnet_selected(const tgl_callnet *c, int *lt, int *rt, int *refl)
{
    tgl_cand_type a = TGL_CAND_HOST, b = TGL_CAND_HOST;
    int r = c->ice ? tgl_ice_selected(c->ice, &a, &b, refl) : 0;
    if (lt) *lt = (int)a;
    if (rt) *rt = (int)b;
    return r;
}
