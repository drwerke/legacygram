/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Search in messages and the jump to one of them. Included at the end of tgl_chats.c, after tgl_chats_more.inc.
 * The words searched for and the results stay in memory only and are never logged.
 *
 * A jump shows a window of the history around one message. While the window does not reach the newest message it is "detached":
 * live messages are not appended to it, it is neither remembered nor written to the snapshot, nothing is marked as read, and
 * tgl_chats_load_newer moves it down until it joins the present. */

#define SEARCH_PAGE 20

static void search_free(tgl_chats *s)
{
    size_t i;
    for (i = 0; i < s->more.nhit; i++)
        msg_free(&s->hit[i].m);
    s->more.nhit = 0;
    s->more.search_has_more = 0;
    s->more.search_total = 0;
    s->more.next_rate = 0;
    if (s->more.query) {
        tgl_wipe(s->more.query, strlen(s->more.query));
        free(s->more.query);
        s->more.query = NULL;
    }
    memset(&s->more.search_peer, 0, sizeof s->more.search_peer);
}

void tgl_chats_search_clear(tgl_chats *s)
{
    if (!s || (!s->more.query && !s->more.nhit))
        return;
    search_free(s);
    s->more.search_rev++;
    s->more.rev++;
}

int tgl_chats_search_wait(const tgl_chats *s)
{
    int64_t left = s ? s->more.search_wait_until - tgl_client_now_ms() : 0;
    return left > 0 ? (int)((left + 999) / 1000) : 0;
}

/* One page. after: the hits already held are kept and the next older ones are added. */
static int search_page(tgl_chats *s, int after)
{
    int global = s->more.search_peer.type == TGL_PEER_NONE, offset_id = 0, rc, wait;
    tgl_value *res = NULL, *q, *ip = NULL;
    const tgl_value *vec;
    size_t i, n, added = 0;
    if (tgl_chats_search_wait(s))
        return TGL_CHATS_ERR_SEARCH_WAIT;
    if (after && s->more.nhit)
        offset_id = s->hit[s->more.nhit - 1].m.id;
    if (global) {
        if (offset_id)
            ip = input_peer(s, s->hit[s->more.nhit - 1].peer);
        if (!ip)
            ip = vobj(s, "inputPeerEmpty", END);
        q = vobj(s, "messages.searchGlobal", "q", tgl_v_str(s->more.query), "filter", vobj(s, "inputMessagesFilterEmpty", END),
                 "min_date", tgl_v_int(0), "max_date", tgl_v_int(0), "offset_rate", tgl_v_int(after ? s->more.next_rate : 0),
                 "offset_peer", ip, "offset_id", tgl_v_int(offset_id), "limit", tgl_v_int(SEARCH_PAGE), END);
    } else {
        ip = input_peer(s, s->more.search_peer);
        if (!ip)
            return TGL_ERR_ARG;
        q = vobj(s, "messages.search", "peer", ip, "q", tgl_v_str(s->more.query),
                 "filter", vobj(s, "inputMessagesFilterEmpty", END), "min_date", tgl_v_int(0), "max_date", tgl_v_int(0),
                 "offset_id", tgl_v_int(offset_id), "add_offset", tgl_v_int(0), "limit", tgl_v_int(SEARCH_PAGE),
                 "max_id", tgl_v_int(0), "min_id", tgl_v_int(0), "hash", tgl_v_int(0), END);
    }
    /* not call(): a flood wait on searching must not stall everything else */
    rc = tgl_chats_x_call(s, q, &res);
    if (rc == TGL_ERR_RPC) {
        wait = last_flood(s);
        if (wait) {
            s->more.search_wait_until = tgl_client_now_ms() + (int64_t)wait * 1000;
            return TGL_CHATS_ERR_SEARCH_WAIT;
        }
    }
    if (rc != TGL_OK)
        return rc;
    vec = vget(res, "messages");
    if (!vec || !s->more.query) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    n = vcount(vec, MAX_ITEMS);
    for (i = 0; i < n && s->more.nhit < TGL_CHATS_MAX_HITS; i++) {      /* the server's order, newest first */
        tgl_hit_t *h = &s->hit[s->more.nhit];
        size_t k;
        if (!msg_parse(s, vec->items[i], &h->m, &h->peer))
            continue;
        for (k = 0; k < s->more.nhit; k++)
            if (s->hit[k].m.id == h->m.id && peq(s->hit[k].peer, h->peer))
                break;
        if (k < s->more.nhit || ht_find(s, h->peer.type, h->peer.id) < 0 ||
            (!global && !peq(h->peer, s->more.search_peer))) {
            msg_free(&h->m);
            continue;
        }
        s->more.nhit++;
        added++;
    }
    s->more.next_rate = ival(vi(res, "next_rate", 0));
    s->more.search_total = ival(vi(res, "count", (int64_t)s->more.nhit));
    s->more.search_has_more = added && s->more.nhit < TGL_CHATS_MAX_HITS && !is(res, "messages.messages") &&
                              (global ? s->more.next_rate != 0 || n >= SEARCH_PAGE : n >= SEARCH_PAGE);
    tgl_value_free(res);
    s->more.search_rev++;
    s->more.rev++;
    return TGL_OK;
}

int tgl_chats_search(tgl_chats *s, tgl_peer chat, const char *utf8)
{
    size_t n = utf8 ? strlen(utf8) : 0, units = 0;
    if (!s || !n || n > 512 || utf8_units(utf8, n, &units) != 0)
        return TGL_ERR_ARG;
    if (chat.type != TGL_PEER_NONE && ht_find(s, chat.type, chat.id) < 0)
        return TGL_ERR_ARG;
    search_free(s);
    s->more.search_rev++;
    s->more.rev++;
    s->more.search_peer = chat;
    s->more.query = dupn(utf8, n);
    if (!s->more.query)
        return TGL_ERR_MEM;
    return search_page(s, 0);
}

int tgl_chats_search_more(tgl_chats *s)
{
    if (!s || !s->more.query)
        return TGL_ERR_ARG;
    return s->more.search_has_more ? search_page(s, 1) : TGL_OK;
}

size_t tgl_chats_search_count(const tgl_chats *s) { return s ? s->more.nhit : 0; }
unsigned tgl_chats_search_rev(const tgl_chats *s) { return s ? s->more.search_rev : 0; }
int tgl_chats_search_total(const tgl_chats *s) { return s ? s->more.search_total : 0; }
int tgl_chats_search_has_more(const tgl_chats *s) { return s && s->more.search_has_more; }
tgl_peer tgl_chats_search_chat(const tgl_chats *s)
{
    tgl_peer none;
    memset(&none, 0, sizeof none);
    return s ? s->more.search_peer : none;
}

int tgl_chats_search_at(const tgl_chats *s, size_t i, tgl_hit_view *out)
{
    const tgl_hit_t *h;
    int pi;
    if (!s || !out || i >= s->more.nhit)
        return 0;
    h = &s->hit[i];
    pi = ht_find(s, h->peer.type, h->peer.id);
    if (pi < 0)
        return 0;
    out->peer = h->peer;
    out->chat_title = cs(s->peers[pi].title);
    view_msg(s, &h->m, 0, &s->peers[pi], &out->msg);
    return 1;
}

/* ------------------------------------------------------------------ jump */

int tgl_chats_history_detached(const tgl_chats *s) { return s && s->more.detached; }

/* getHistory around or below a message of the open chat: up to `newer` of them from offset_id upwards. */
static int window_request(tgl_chats *s, int offset_id, int newer, msg_t **pg, size_t *n, int *whole)
{
    tgl_value *res = NULL, *ip, *q;
    tgl_peer key = s->open;
    unsigned S = s->seq;
    size_t i, j, raw;
    int rc;
    ip = input_peer(s, key);
    if (!ip)
        return TGL_ERR_ARG;
    q = vobj(s, "messages.getHistory", "peer", ip, "offset_id", tgl_v_int(offset_id), "offset_date", tgl_v_int(0),
             "add_offset", tgl_v_int(-newer), "limit", tgl_v_int(PAGE), "max_id", tgl_v_int(0), "min_id", tgl_v_int(0),
             "hash", tgl_v_int(0), END);
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!peq(key, s->open) ||
        (!is(res, "messages.messages") && !is(res, "messages.messagesSlice") && !is(res, "messages.channelMessages"))) {
        rc = peq(key, s->open) ? TGL_ERR_PROTO : TGL_ERR_ARG;
        tgl_value_free(res);
        return rc;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    *n = parse_msgs(s, vget(res, "messages"), &key, pg, &raw);
    *whole = is(res, "messages.messages") ? 1 : 0;
    for (i = j = 0; i < *n; i++) {
        if (tomb_has(s, key, (*pg)[i].id, S))
            msg_free(&(*pg)[i]);
        else
            (*pg)[j++] = (*pg)[i];
    }
    *n = j;
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_jump(tgl_chats *s, int msg_id)
{
    msg_t *pg = NULL;
    size_t i, n = 0, above = 0;
    int rc, whole = 0, found = 0;
    if (!s || msg_id <= 0 || msg_id == INT_MAX || s->open.type == TGL_PEER_NONE)
        return TGL_ERR_ARG;
    h_pos(s, msg_id, &found);
    if (found)
        return TGL_OK;
    if (s->thr.on)
        return TGL_CHATS_ERR_NOT_FOUND;              /* a window of the group's history is not the thread */
    rc = window_request(s, msg_id + 1, PAGE / 2, &pg, &n, &whole);
    if (rc != TGL_OK)
        return rc;
    for (i = 0; i < n; i++) {
        above += pg[i].id > msg_id;
        found |= pg[i].id == msg_id;
    }
    if (!found) {                                   /* deleted meanwhile: the history stays as it is */
        for (i = 0; i < n; i++)
            msg_free(&pg[i]);
        free(pg);
        return TGL_CHATS_ERR_NOT_FOUND;
    }
    rc_remember(s);                                 /* the newest messages come back without a request */
    h_clear(s);
    for (i = 0; i < n; i++)
        h_put(s, &pg[i]);
    free(pg);
    s->hist_loaded = 1;
    s->hist_complete = whole || n - above < PAGE / 2;
    s->more.detached = above >= PAGE / 2 && !whole;
    s->more.rev++;
    bump_m(s);
    return TGL_OK;
}

int tgl_chats_load_newer(tgl_chats *s)
{
    msg_t *pg = NULL;
    size_t i, n = 0, fresh = 0;
    int rc, whole = 0, last;
    if (!s || s->open.type == TGL_PEER_NONE)
        return TGL_ERR_ARG;
    if (!s->more.detached || !s->hn)
        return TGL_OK;
    last = s->h[s->hn - 1].id;
    rc = window_request(s, last + 1, PAGE, &pg, &n, &whole);
    if (rc != TGL_OK)
        return rc;
    for (i = 0; i < n; i++) {
        if (pg[i].id > last) {
            h_put(s, &pg[i]);                       /* over the cap the oldest rows leave */
            fresh++;
        } else {
            msg_free(&pg[i]);
        }
    }
    free(pg);
    if (fresh < PAGE || whole) {                /* we reached the present: one refresh reconciles what came meanwhile */
        s->more.detached = 0;
        s->hist_stale = 1;
        s->more.rev++;
    }
    bump_m(s);
    return TGL_OK;
}

/* Leaves the window: the remembered newest messages at once, the server's state with the next fetch. */
static void window_drop(tgl_chats *s)
{
    h_clear(s);
    rc_restore(s, s->open);
    s->hist_loaded = 1;
    s->hist_stale = 1;
    s->more.rev++;
    bump_m(s);
}

int tgl_chats_latest(tgl_chats *s)
{
    if (!s || s->open.type == TGL_PEER_NONE)
        return TGL_ERR_ARG;
    if (!s->more.detached)
        return TGL_OK;
    window_drop(s);
    return fetch_newest(s);
}
