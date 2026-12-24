/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Part of tgl_chats.c: notifications for reactions to our messages (rules in tgl_chats.h, "reactions").
 *
 * Whose message: a message we hold must be ours. One we do not hold (an older one in a chat that is not loaded) is taken on the
 * word of the reaction's `unread` flag, which the server keeps for the reader it is news to, the author: asking for the message
 * would cost a request per reaction. The event then has no text ("reacted to your message"). */

#define RN_CATCHUP_CHATS 2         /* requests after one (re)load of the dialogs, however many chats changed */
#define RN_CATCHUP_MSGS 10

static void rn_clear(tgl_chats *s)
{
    memset(&s->rn.ring, 0, sizeof s->rn.ring);
    s->rn.floor = 0;
    s->rn.pending = 0;
    tgl_reactn_settings_default(&s->rn.set);
}

void tgl_chats_reactn_enable(tgl_chats *s, int on)
{
    if (s)
        s->rn.off = !on;
}

/* The account's choice, read along with the other notification defaults (no update announces a change). */
static int rn_fetch_settings(tgl_chats *s)
{
    tgl_value *res = NULL, *q = vobj(s, "account.getReactionsNotifySettings", END);
    int rc = call(s, q, &res);
    if (rc == TGL_ERR_RPC)
        return TGL_OK;
    if (rc != TGL_OK)
        return rc;
    tgl_reactn_settings_parse(res, &s->rn.set);
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_reactn_from(const tgl_chats *s) { return s && s->rn.set.known ? s->rn.set.from : -1; }

int tgl_chats_reactn_load(tgl_chats *s)
{
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    rc = rn_fetch_settings(s);
    return rc != TGL_OK || s->rn.set.known ? rc : TGL_ERR_RPC;
}

/* The server replaces the whole object: what it holds now is read first and sent back with one field changed. */
int tgl_chats_reactn_set_from(tgl_chats *s, int from)
{
    tgl_value *cur = NULL, *who = NULL, *q, *res = NULL;
    int rc;
    if (!s || from < TGL_RN_NOBODY || from > TGL_RN_ALL)
        return TGL_ERR_ARG;
    rc = call(s, vobj(s, "account.getReactionsNotifySettings", END), &cur);
    if (rc != TGL_OK)
        return rc;
    if (!is(cur, "reactionsNotifySettings")) {
        tgl_value_free(cur);
        return TGL_ERR_PROTO;
    }
    if (from != TGL_RN_NOBODY &&
        !(who = vobj(s, from == TGL_RN_ALL ? "reactionNotificationsFromAll" : "reactionNotificationsFromContacts", END))) {
        tgl_value_free(cur);
        return TGL_ERR_MEM;
    }
    if (tgl_v_set(cur, "messages_notify_from", who) != TGL_OK) {        /* NULL: the field is left out, "disabled" */
        tgl_value_free(cur);
        return TGL_ERR_PROTO;
    }
    q = vobj(s, "account.setReactionsNotifySettings", "settings", cur, END);
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!tgl_reactn_settings_parse(res, &s->rn.set))
        rc = TGL_ERR_PROTO;
    tgl_value_free(res);
    return rc;
}

static void rn_drop_at(tgl_chats *s, size_t i)
{
    tgl_wipe(&s->nq[i], sizeof s->nq[0]);
    memmove(&s->nq[i], &s->nq[i + 1], (s->nq_n - i - 1) * sizeof s->nq[0]);
    tgl_wipe(&s->nq[s->nq_n - 1], sizeof s->nq[0]);
    s->nq_n--;
}

/* Waiting events of this message that the update takes back: the reaction was withdrawn, changed or read elsewhere. */
static void rn_cancel(tgl_chats *s, const peer_t *p, int msg_id, const tgl_value *mr, const tgl_rn_item *it, size_t n, long total)
{
    size_t i = 0, k;
    while (i < s->nq_n) {
        const tgl_notify_event *e = &s->nq[i];
        const tgl_rn_item *now = NULL;
        int drop;
        if (!e->reaction || (int)e->peer.type != p->type || e->peer.id != p->id || e->msg_id != msg_id) {
            i++;
            continue;
        }
        for (k = 0; k < n; k++)
            if (it[k].who_type == e->actor_type && it[k].who_id == e->actor_id) {
                now = &it[k];
                if (tgl_reactn_hash(now) == e->rx_hash)
                    break;
            }
        if (now)
            drop = !now->unread || tgl_reactn_hash(now) != e->rx_hash;
        else {                                  /* not listed: gone for sure only when the list is complete or the emoji is */
            tgl_rn_item like;
            memset(&like, 0, sizeof like);
            like.kind = e->reaction == TGL_NOTIFY_RX_EMOJI ? TGL_REACT_UNICODE : TGL_REACT_CUSTOM;
            if (like.kind == TGL_REACT_UNICODE)
                memcpy(like.emoji, e->emoji, sizeof like.emoji);
            drop = (long)n >= total || (like.kind == TGL_REACT_UNICODE && tgl_reactn_count_of(mr, &like) == 0);
        }
        if (drop)
            rn_drop_at(s, i);
        else
            i++;
    }
}

static void rn_push(tgl_chats *s, const peer_t *p, int msg_id, const msg_t *m, const tgl_rn_item *it)
{
    tgl_notify_event *e;
    int pi;
    if (s->nq_n == TGL_NOTIFY_QUEUE) {          /* a reaction never pushes a message out */
        s->nstat[TGL_NSTAT_RX_SKIPPED]++;
        return;
    }
    s->nstat[TGL_NSTAT_RX_QUEUED]++;
    e = &s->nq[s->nq_n++];
    memset(e, 0, sizeof *e);
    e->peer.type = (tgl_peer_type)p->type; e->peer.id = p->id;
    e->msg_id = msg_id; e->date = it->date; e->count = 1;
    e->silent = s->rn.set.silent;
    e->no_preview = !s->rn.set.previews;
    e->is_group = p->type == TGL_PEER_GROUP || (p->type == TGL_PEER_CHANNEL && !p->broadcast);
    e->reaction = it->kind == TGL_REACT_UNICODE ? TGL_NOTIFY_RX_EMOJI : TGL_NOTIFY_RX_CUSTOM;
    e->actor_type = it->who_type; e->actor_id = it->who_id; e->rx_hash = tgl_reactn_hash(it);
    memcpy(e->emoji, it->emoji, sizeof e->emoji);
    nq_copy(e->title, sizeof e->title, p->title);
    pi = ht_find(s, it->who_type, it->who_id);
    nq_copy(e->sender, sizeof e->sender, pi >= 0 ? s->peers[pi].title : p->type == TGL_PEER_USER ? p->title : "");
    if (!m)
        return;
    e->known = 1;
    e->kind = (tgl_msg_kind)m->kind;
    e->ttl = m->ttl; e->expired = m->expired;
    if (!m->ttl && !m->expired) {
        char *hidden = tgl_fmt_mask(m->text, m->fmt);
        nq_copy(e->text, sizeof e->text, hidden ? hidden : m->text && m->text[0] ? m->text : m->media);
        sfree(&hidden);
    }
}

/* The reactions of message msg_id of chat `key`. m: the message when the caller has it. since: only reactions newer than this
 * (catch-up), 0 for a live update. */
static void rn_apply(tgl_chats *s, tgl_peer key, int msg_id, const tgl_value *mr, const msg_t *m, int since)
{
    tgl_rn_item it[TGL_RN_ITEMS];
    long total = 0;
    size_t i, n;
    int pi = ht_find(s, key.type, key.id), di;
    const peer_t *p;
    int64_t me = self_id(s);
    if (pi < 0 || msg_id <= 0)
        return;
    p = &s->peers[pi];
    if (!m)
        m = msg_lookup(s, key, msg_id);
    n = tgl_reactn_recent(mr, it, TGL_RN_ITEMS, &total);
    rn_cancel(s, p, msg_id, mr, it, n, total);
    if (p->self || (p->type == TGL_PEER_USER && p->id == me))
        return;
    for (i = 0; i < n; i++) {
        tgl_rn_key k;
        if (!it[i].unread || it[i].my || (it[i].who_type == TGL_PEER_USER && it[i].who_id == me))
            continue;
        if (m && !m->out) {
            s->nstat[TGL_NSTAT_RX_SKIPPED]++;
            continue;
        }
        if (!s->dialogs_fresh) {                 /* not loaded yet: mute state and history are unknown */
            s->nstat[TGL_NSTAT_EARLY]++;
            continue;
        }
        if (it[i].date < s->rn.floor || it[i].date <= since)
            continue;
        memset(&k, 0, sizeof k);
        k.ctype = p->type; k.chat = p->id; k.msg = msg_id; k.atype = it[i].who_type; k.actor = it[i].who_id;
        k.rx = tgl_reactn_hash(&it[i]);
        if (!tgl_reactn_ring_add(&s->rn.ring, &k)) {
            s->nstat[TGL_NSTAT_DUPLICATE]++;
            continue;
        }
        if ((di = dl_find(s, pi)) >= 0) {        /* the heart of the chat list; also what catch-up compares with */
            if (s->dl[di].rx_unread < 9999)
                s->dl[di].rx_unread++;
            bump_d(s);
        }
        if (peer_muted(s, p)) {
            s->nstat[TGL_NSTAT_RX_MUTED]++;
            continue;
        }
        if (s->rn.off || p->hidden || p->deleted || s->rn.set.from == TGL_RN_NOBODY ||
            (s->rn.set.from == TGL_RN_CONTACTS &&
             (it[i].who_type != TGL_PEER_USER || !tgl_chats_x_is_contact(s, it[i].who_id)))) {
            s->nstat[TGL_NSTAT_RX_SKIPPED]++;
            continue;
        }
        {   /* a changed reaction replaces the one that still waits */
            size_t j = 0;
            while (j < s->nq_n) {
                const tgl_notify_event *e = &s->nq[j];
                if (e->reaction && (int)e->peer.type == p->type && e->peer.id == p->id && e->msg_id == msg_id &&
                    e->actor_type == it[i].who_type && e->actor_id == it[i].who_id)
                    rn_drop_at(s, j);
                else
                    j++;
            }
        }
        rn_push(s, p, msg_id, m, &it[i]);
    }
}

/* The diagnostics: what one update said. */
static void rn_count(tgl_chats *s, const tgl_value *mr)
{
    tgl_rn_item it[TGL_RN_ITEMS];
    size_t i, n = tgl_reactn_recent(mr, it, TGL_RN_ITEMS, NULL);
    int others = 0, unread = 0, fresh = 0;
    for (i = 0; i < n; i++) {
        if (it[i].my || (it[i].who_type == TGL_PEER_USER && it[i].who_id == self_id(s)))
            continue;
        others = 1;
        if (it[i].unread) {
            unread = 1;
            if (it[i].date >= s->rn.floor)
                fresh = 1;
        }
    }
    if (!fresh)
        s->nstat[!n ? TGL_NSTAT_RX_NOLIST : !others ? TGL_NSTAT_RX_MINE : !unread ? TGL_NSTAT_RX_SEEN : TGL_NSTAT_RX_OLD]++;
}

static void rn_live(tgl_chats *s, tgl_peer key, int msg_id, const tgl_value *mr)
{
    s->nstat[TGL_NSTAT_RX_UPDATES]++;
    rn_count(s, mr);
    rn_apply(s, key, msg_id, mr, NULL, 0);
}

/* The server also tells of a reaction by sending the whole message as edited (with edit_hide). A real edit comes here too: the
 * reactions it carries were announced already, or are read, or are older than the start. */
static void rn_edited(tgl_chats *s, tgl_peer key, const msg_t *m, const tgl_value *mr)
{
    if (mr && m->out) {
        s->nstat[TGL_NSTAT_RX_EDITS]++;
        rn_count(s, mr);
    }
    rn_apply(s, key, m->id, mr, m, 0);
}

/* Read receipts of message contents (another device): their waiting events go. */
static void rn_contents(tgl_chats *s, int64_t chan, const tgl_value *ids)
{
    size_t k, n = vcount(ids, 4096), i;
    for (k = 0; k < n; k++) {
        int64_t id = ids->items[k] && ids->items[k]->kind == TGL_V_INT ? ids->items[k]->i : 0;
        for (i = 0; i < s->nq_n;) {
            const tgl_notify_event *e = &s->nq[i];
            if (e->reaction && e->msg_id == id &&
                (chan ? e->peer.type == TGL_PEER_CHANNEL && e->peer.id == chan : e->peer.type != TGL_PEER_CHANNEL))
                rn_drop_at(s, i);
            else
                i++;
        }
    }
}

/* One row of a dialogs answer: count = unread_reactions_count. armed: a reload of an already loaded list, wm: newest message
 * known before it. A count that grew while we were not listening is looked up later (rn_sync). */
static void rn_dialog(tgl_chats *s, int di, int count, int armed, int wm)
{
    dlg_t *d = &s->dl[di];
    const peer_t *p = &s->peers[d->pidx];
    if (count < 0)
        count = 0;
    if (count > 9999)
        count = 9999;
    if (armed && count > d->rx_unread && !s->rn.off && s->rn.set.from != TGL_RN_NOBODY && !peer_muted(s, p)) {
        d->rx_check = 1;
        d->rx_since = wm;
        s->rn.pending = 1;
    }
    d->rx_unread = count;
}

/* First complete load of the run: nothing older than what the list already holds is ever news. */
static void rn_floor(tgl_chats *s)
{
    size_t i;
    if (s->rn.floor)
        return;
    for (i = 0; i < s->nd; i++)
        if (s->dl[i].has_last && s->dl[i].last.date > s->rn.floor)
            s->rn.floor = s->dl[i].last.date;
}

static int rn_sync(tgl_chats *s)
{
    size_t i, n;
    int asked = 0;
    for (i = 0; i < s->nd && asked < RN_CATCHUP_CHATS; i++) {
        tgl_peer key;
        tgl_value *ip, *q, *res = NULL;
        const tgl_value *mv;
        size_t k, nm;
        int rc, since, pi;
        if (!s->dl[i].rx_check)
            continue;
        key.type = (tgl_peer_type)s->peers[s->dl[i].pidx].type; key.id = s->peers[s->dl[i].pidx].id;
        since = s->dl[i].rx_since;
        ip = input_peer(s, key);
        if (!ip) {
            s->dl[i].rx_check = 0;
            continue;
        }
        q = vobj(s, "messages.getUnreadReactions", "peer", ip, "offset_id", tgl_v_int(0), "add_offset", tgl_v_int(0),
                 "limit", tgl_v_int(RN_CATCHUP_MSGS), "max_id", tgl_v_int(0), "min_id", tgl_v_int(0), END);
        asked++;
        rc = call(s, q, &res);
        if (rc != TGL_OK && rc != TGL_ERR_RPC)
            return rc;                           /* the flag stays: the next sync tries again */
        if ((pi = ht_find(s, key.type, key.id)) >= 0 && dl_find(s, pi) >= 0)
            s->dl[dl_find(s, pi)].rx_check = 0;
        if (rc != TGL_OK)
            continue;
        reg_peers(s, vget(res, "users"), vget(res, "chats"));
        mv = vget(res, "messages");
        nm = vcount(mv, RN_CATCHUP_MSGS);
        for (k = nm; k-- > 0;) {                 /* oldest first */
            msg_t m;
            tgl_peer mk;
            int count = (pi = ht_find(s, key.type, key.id)) >= 0 && dl_find(s, pi) >= 0 ? s->dl[dl_find(s, pi)].rx_unread : -1;
            if (!msg_parse(s, mv->items[k], &m, &mk))
                continue;
            if (peq(mk, key))
                rn_apply(s, key, m.id, vget(mv->items[k], "reactions"), &m, since);
            msg_free(&m);
            if (count >= 0 && (pi = ht_find(s, key.type, key.id)) >= 0 && dl_find(s, pi) >= 0)
                s->dl[dl_find(s, pi)].rx_unread = count;     /* the server's number stands */
        }
        tgl_value_free(res);
    }
    n = s->nd;                                   /* the rest stays unannounced: no burst of requests after a long absence */
    for (i = 0; i < n; i++)
        s->dl[i].rx_check = 0;
    s->rn.pending = 0;
    return TGL_OK;
}

/* The open chat shows our messages: tell the server once, so that the other devices agree. */
static int rn_read(tgl_chats *s, tgl_peer key)
{
    int pi = ht_find(s, key.type, key.id), di, rc, tracked;
    tgl_value *ip, *q, *res = NULL;
    size_t i;
    if (pi < 0 || (di = dl_find(s, pi)) < 0 || s->dl[di].rx_unread <= 0)
        return TGL_OK;
    ip = input_peer(s, key);
    if (!ip)
        return TGL_OK;
    q = vobj(s, "messages.readReactions", "peer", ip, END);
    rc = call(s, q, &res);
    if (rc != TGL_OK && rc != TGL_ERR_RPC)
        return rc;
    if ((pi = ht_find(s, key.type, key.id)) < 0 || (di = dl_find(s, pi)) < 0) {
        tgl_value_free(res);
        return TGL_OK;
    }
    if (rc == TGL_OK && is(res, "messages.affectedHistory")) {
        ptsbox *box = key.type == TGL_PEER_CHANNEL ? &s->peers[pi].box : &s->common;
        if (vi(res, "pts_count", 0) > 0 && box_check(box, vi(res, "pts", -1), vi(res, "pts_count", -1), &tracked) == PTS_GAP) {
            if (key.type == TGL_PEER_CHANNEL)
                box->stale = 1;
            dialogs_stale(s);
            mark_hist_stale(s);
        }
    }
    tgl_value_free(res);
    s->dl[di].rx_unread = 0;                     /* also after a refusal: asking again would not help */
    for (i = 0; i < s->nq_n;)
        if (s->nq[i].reaction && s->nq[i].peer.type == key.type && s->nq[i].peer.id == key.id)
            rn_drop_at(s, i);
        else
            i++;
    bump_d(s);
    return TGL_OK;
}
