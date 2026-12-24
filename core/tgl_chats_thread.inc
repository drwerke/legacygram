/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Part of tgl_chats.c (see tgl_chats_thread.h): the store side of comments and reply threads. An open thread is the group's chat
 * (s->open) with s->thr.on: the history holds only the thread's messages, is never remembered or saved, and the group's own
 * remembered history keeps following the live updates. */

#define THR_POLL_MS 10000

static int thr_is(const tgl_chats *s, tgl_peer p) { return s->thr.on && peq(s->open, p); }

/* May a message of the open history, or a live one, be part of the open thread? Service messages (a pin names the pinned
 * message as if it answered it) never are. */
static int thr_belongs(const tgl_chats *s, const msg_t *m)
{
    return m->kind != TGL_MSG_SERVICE && m->id > s->thr.t.root && m->top == s->thr.t.root;
}

/* Which unsent messages the open history shows: those of the open thread, or, in the chat itself, those of no thread. */
static int pend_shown(const tgl_chats *s, const pend_t *p)
{
    return peq(p->key, s->open) && p->thread == (s->thr.on ? s->thr.t.root : 0);
}

static void thr_reset(tgl_chats *s)
{
    msg_free(&s->thr.root);
    memset(&s->thr, 0, sizeof s->thr);
}

static void thr_clear_all(tgl_chats *s)
{
    thr_reset(s);
    msg_free(&s->thf.m);
    memset(&s->thf, 0, sizeof s->thf);
    memset(s->thmap, 0, sizeof s->thmap);
    memset(s->thrid, 0, sizeof s->thrid);
}

/* Every copy the store holds of message (p, id). */
static void thr_each(tgl_chats *s, tgl_peer p, int id, void (*fn)(tgl_chats *, msg_t *, void *), void *ctx)
{
    size_t i;
    int pi, di, ri, found;
    if (id <= 0)
        return;
    if (peq(s->open, p)) {
        size_t at = h_pos(s, id, &found);
        if (found)
            fn(s, &s->h[at], ctx);
    }
    if ((ri = rc_find(s, p)) >= 0)
        for (i = 0; i < s->rc[ri].n; i++)
            if (s->rc[ri].m[i].id == id)
                fn(s, &s->rc[ri].m[i], ctx);
    if ((pi = ht_find(s, p.type, p.id)) >= 0 && (di = dl_find(s, pi)) >= 0 && s->dl[di].has_last && s->dl[di].last.id == id)
        fn(s, &s->dl[di].last, ctx);
    if (thr_is(s, p) && s->thr.t.root == id && s->thr.root.id == id)
        fn(s, &s->thr.root, ctx);
}

/* A copy changed: whoever shows it, or saves it, must look again. */
static void thr_touched(tgl_chats *s, msg_t *m)
{
    m->touch = s->seq;
    s->mrev++; s->drev++; s->crev++;
}

typedef struct { int id, out; tgl_peer from; int mega; } thr_new_t;

static void thr_add_one(tgl_chats *s, msg_t *m, void *ctx)
{
    const thr_new_t *n = (const thr_new_t *)ctx;
    if (!m->th) {
        if (!n->mega || !(m->th = (tgl_replies *)calloc(1, sizeof *m->th)))
            return;                                   /* supergroups count replies of any message, as the server does */
    }
    if (!tgl_replies_add(m->th, n->id, n->from))
        return;
    if (n->out && m->th->read_max)
        m->th->read_max = n->id;                      /* what we wrote is not news to us */
    thr_touched(s, m);
}

/* A new message of a group: it raises the counter of the thread it is in, once, wherever the store shows that counter. */
static void thr_count(tgl_chats *s, tgl_peer key, const msg_t *m)
{
    thr_new_t n;
    int pi, i;
    if (key.type != TGL_PEER_CHANNEL || m->kind == TGL_MSG_SERVICE || m->top <= 0 || m->id <= m->top)
        return;
    if ((pi = ht_find(s, key.type, key.id)) < 0 || s->peers[pi].broadcast)
        return;
    n.id = m->id; n.out = m->out; n.mega = s->peers[pi].mega;
    n.from.type = m->from_id > 0 ? (ht_find(s, TGL_PEER_USER, m->from_id) >= 0 ? TGL_PEER_USER : TGL_PEER_CHANNEL) : TGL_PEER_NONE;
    n.from.id = m->from_id;
    thr_each(s, key, m->top, thr_add_one, &n);
    n.mega = 0;
    for (i = 0; i < THR_MAP; i++)
        if (s->thmap[i].root == m->top && peq(s->thmap[i].group, key))
            thr_each(s, s->thmap[i].post_peer, s->thmap[i].post_id, thr_add_one, &n);
    if (thr_is(s, key) && s->thr.t.root == m->top && m->id > s->thr.t.max) {
        s->thr.t.max = m->id;
        if (s->thr.t.count < INT_MAX)
            s->thr.t.count++;
        if (m->out && s->thr.t.read_max)
            s->thr.t.read_max = m->id;
    }
}

typedef struct { int count, max, read; } thr_state_t;            /* -1 / 0: not known */

static void thr_set_one(tgl_chats *s, msg_t *m, void *ctx)
{
    const thr_state_t *v = (const thr_state_t *)ctx;
    tgl_replies *r = m->th;
    int changed = 0;
    if (!r)
        return;
    if (v->count >= 0 && r->count != v->count) { r->count = v->count; changed = 1; }
    if (v->max > r->max_id) { r->max_id = v->max; changed = 1; }
    if (v->read > r->read_max) { r->read_max = v->read; changed = 1; }
    if (changed)
        thr_touched(s, m);
}

/* What the server just told about thread (group, root): every copy of the root and of the post it came from follows. */
static void thr_publish(tgl_chats *s, tgl_peer group, int root, int count, int max, int read)
{
    thr_state_t v;
    int i;
    v.count = count; v.max = max; v.read = read;
    thr_each(s, group, root, thr_set_one, &v);
    for (i = 0; i < THR_MAP; i++)
        if (s->thmap[i].root == root && peq(s->thmap[i].group, group))
            thr_each(s, s->thmap[i].post_peer, s->thmap[i].post_id, thr_set_one, &v);
}

/* ---- the open thread's history ---- */

/* The root or the access to it is gone: what is loaded stays, nothing more is asked or sent. */
static void thr_gone(tgl_chats *s)
{
    int found;
    size_t at = h_pos(s, s->thr.t.root, &found);
    if (found)
        h_remove(s, at);
    msg_free(&s->thr.root);
    s->thr.gone = 1;
    s->hist_loaded = s->hist_complete = 1;
    s->hist_stale = 0;
    bump_m(s);
}

static void thr_error(tgl_chats *s, int rc)
{
    if (rc == TGL_ERR_RPC && s->thr.on &&
        (rpc_is(s, "MSG_ID_INVALID") || rpc_is(s, "MESSAGE_ID_INVALID") || rpc_is(s, "CHANNEL_PRIVATE")))
        thr_gone(s);
}

static int thr_request(tgl_chats *s, int offset_id, tgl_value **res)
{
    tgl_value *ip = input_peer(s, s->open), *q;
    if (!ip)
        return TGL_ERR_ARG;
    q = vobj(s, "messages.getReplies", "peer", ip, "msg_id", tgl_v_int(s->thr.t.root), "offset_id", tgl_v_int(offset_id),
             "offset_date", tgl_v_int(0), "add_offset", tgl_v_int(0), "limit", tgl_v_int(PAGE), "max_id", tgl_v_int(0),
             "min_id", tgl_v_int(0), "hash", tgl_v_int(0), END);
    return call(s, q, res);
}

static size_t thr_filter(const tgl_chats *s, msg_t *pg, size_t n)
{
    size_t i, j;
    for (i = j = 0; i < n; i++) {
        if (thr_belongs(s, &pg[i]))
            pg[j++] = pg[i];
        else
            msg_free(&pg[i]);
    }
    return j;
}

/* The root leaves the history while pages are merged: it is not one of the replies the server pages through. */
static void thr_take_root(tgl_chats *s)
{
    int found;
    size_t at = h_pos(s, s->thr.t.root, &found);
    if (!found)
        return;
    msg_free(&s->thr.root);
    s->thr.root = s->h[at];
    memmove(&s->h[at], &s->h[at + 1], (s->hn - 1 - at) * sizeof *s->h);
    s->hn--;
}

/* channels.getMessages for a root no earlier answer left us. */
static int thr_fetch_root(tgl_chats *s)
{
    tgl_value *vec = tgl_v_vector(), *id, *res = NULL;
    tgl_peer key = s->open;
    int root = s->thr.t.root, rc;
    msg_t *pg;
    size_t n, raw, i;
    id = vobj(s, "inputMessageID", "id", tgl_v_int(root), END);
    if (!vec || !id || tgl_v_push(vec, id) != TGL_OK) {
        tgl_value_free(vec);
        return TGL_ERR_MEM;
    }
    rc = call(s, vobj(s, "channels.getMessages", "channel", input_channel(s, key), "id", vec, END), &res);
    if (rc != TGL_OK)
        return rc;
    if (!thr_is(s, key) || s->thr.t.root != root) {
        tgl_value_free(res);
        return TGL_OK;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    n = parse_msgs(s, vget(res, "messages"), &key, &pg, &raw);
    for (i = 0; i < n; i++) {
        if (pg[i].id == root && !s->thr.root.id) {
            s->thr.root = pg[i];
            memset(&pg[i], 0, sizeof pg[i]);
        }
        msg_free(&pg[i]);
    }
    free(pg);
    tgl_value_free(res);
    if (!s->thr.root.id)
        thr_gone(s);
    return TGL_OK;
}

/* A page was merged: the complete history starts with the root. */
static void thr_put_root(tgl_chats *s)
{
    msg_t c;
    int found;
    if (!s->thr.on || s->thr.gone || !s->hist_loaded || !s->hist_complete || s->hn >= TGL_CHATS_MAX_MESSAGES)
        return;
    h_pos(s, s->thr.t.root, &found);
    if (found)
        return;
    if (!s->thr.root.id && thr_fetch_root(s) != TGL_OK)
        return;                                       /* the next refresh tries again */
    if (!s->thr.on || !s->thr.root.id)
        return;
    msg_copy(&c, &s->thr.root);
    h_put(s, &c);
    bump_m(s);
}

/* The newest page told how many replies there are and which is the last. */
static void thr_newest(tgl_chats *s, const tgl_value *res, size_t raw)
{
    int count = is(res, "messages.messages") ? ival((int64_t)raw) : ival(vi(res, "count", -1));
    int max = s->hn ? s->h[s->hn - 1].id : 0;
    if (max <= s->thr.t.root)
        max = 0;
    if (count >= 0)
        s->thr.t.count = count;
    if (max > s->thr.t.max)
        s->thr.t.max = max;
    thr_publish(s, s->open, s->thr.t.root, count, max, 0);
    s->thr.next_poll_ms = tgl_client_now_ms() + THR_POLL_MS;
}

/* A new message of the chat whose thread is open: into the thread if it is one of its own; the chat's remembered history
 * takes all of them. */
static void thr_deliver(tgl_chats *s, tgl_peer key, msg_t *m, int tracked)
{
    rc_new(s, key, m, tracked);
    if (!s->thr.gone && thr_belongs(s, m) && (s->hist_loaded || s->hist_fetch) && (tracked || !s->hist_stale)) {
        h_put(s, m);
        bump_m(s);
    } else if (m->local_id) {
        bump_m(s);
    }
}

/* Message `id` of channel chan was deleted. */
static void thr_deleted(tgl_chats *s, int64_t chan, int id)
{
    if (!s->thr.on || s->open.id != chan)
        return;
    if (id == s->thr.t.root) {
        thr_gone(s);
    } else {
        int found;
        size_t at = h_pos(s, id, &found);
        if (found && thr_belongs(s, &s->h[at]) && s->thr.t.count > 0) {
            s->thr.t.count--;
            bump_m(s);
        }
    }
}

/* updateReadChannelDiscussionInbox / Outbox: read on another device, or by the others. */
static void thr_read_update(tgl_chats *s, const tgl_value *u, int inbox)
{
    tgl_peer g, post;
    int64_t top = vi(u, "top_msg_id", 0), read = vi(u, "read_max_id", 0), bp = vi(u, "broadcast_post", 0);
    thr_state_t v;
    g.type = TGL_PEER_CHANNEL; g.id = vi(u, "channel_id", 0);
    if (g.id <= 0 || top <= 0 || top >= INT_MAX || read <= 0 || read >= INT_MAX)
        return;
    if (!inbox) {
        if (thr_is(s, g) && s->thr.t.root == top && read > s->thr.read_out) {
            s->thr.read_out = (int)read;
            bump_m(s);
        }
        return;
    }
    if (thr_is(s, g) && s->thr.t.root == top && read > s->thr.t.read_max) {
        s->thr.t.read_max = (int)read;
        bump_m(s);
    }
    thr_publish(s, g, (int)top, -1, 0, (int)read);
    post.type = TGL_PEER_CHANNEL; post.id = vi(u, "broadcast_id", 0);
    if (post.id > 0 && bp > 0 && bp < INT_MAX) {
        v.count = -1; v.max = 0; v.read = (int)read;
        thr_each(s, post, (int)bp, thr_set_one, &v);
    }
}

/* May we write in the thread of a group we are not a member of? */
static int thr_open_to_all(const tgl_chats *s, const peer_t *p)
{
    return s->thr.on && s->open.type == p->type && s->open.id == p->id && !p->join_to_send;
}

static void thr_rights(const tgl_chats *s, const peer_t *p, tgl_thread *t)
{
    int64_t now = (int64_t)time(NULL);
    int banned = p->view_banned || p->def_ban || (p->ban_send && (p->ban_until == 0 || p->ban_until > now));
    int open_all = !p->join_to_send;
    t->joined = !p->left && !p->forbidden;
    t->can_write = !p->forbidden && p->has_hash && (t->joined ? can_write(s, p) : open_all && !banned);
    t->must_join = !t->joined && !open_all && !banned && !p->forbidden;
}

/* ---- the calls of tgl_chats_thread.h ---- */

int tgl_chats_thread_info(const tgl_chats *s, tgl_peer p, int msg_id, tgl_thread_info *out)
{
    const msg_t *m;
    const tgl_replies *r;
    int pi, di, i;
    if (out)
        memset(out, 0, sizeof *out);
    if (!s || !out)
        return 0;
    m = msg_find(s, p, msg_id);
    if (!m && (pi = ht_find(s, p.type, p.id)) >= 0 && (di = dl_find(s, pi)) >= 0 && s->dl[di].has_last && s->dl[di].last.id == msg_id)
        m = &s->dl[di].last;
    if (!m || !(r = m->th) || (!r->comments && r->count <= 0))
        return 0;
    out->comments = r->comments;
    out->count = r->count;
    out->unread = tgl_replies_unread(r);
    out->n_faces = r->n_faces;
    for (i = 0; i < r->n_faces; i++)
        out->face[i] = r->face[i];
    return 1;
}

int tgl_chats_thread_find(tgl_chats *s, tgl_peer p, int msg_id, tgl_thread *out)
{
    tgl_value *ip, *res = NULL;
    const tgl_value *vec;
    msg_t root, m;
    tgl_peer group, key;
    tgl_thread t;
    const msg_t *post;
    size_t i, n;
    int rc, pi, broadcast;
    if (out)
        memset(out, 0, sizeof *out);
    if (!s || !out || p.type != TGL_PEER_CHANNEL || p.id <= 0 || msg_id <= 0 || msg_id >= INT_MAX ||
        (pi = ht_find(s, p.type, p.id)) < 0)
        return TGL_ERR_ARG;
    broadcast = s->peers[pi].broadcast;
    if (!(ip = input_peer(s, p)))
        return TGL_ERR_ARG;
    rc = call(s, vobj(s, "messages.getDiscussionMessage", "peer", ip, "msg_id", tgl_v_int(msg_id), END), &res);
    if (rc == TGL_ERR_RPC && (rpc_is(s, "MSG_ID_INVALID") || rpc_is(s, "MESSAGE_ID_INVALID")))
        return TGL_ERR_ARG;
    if (rc != TGL_OK)
        return rc;
    if (!is(res, "messages.discussionMessage")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    memset(&root, 0, sizeof root);
    memset(&group, 0, sizeof group);
    vec = vget(res, "messages");
    n = vcount(vec, 32);
    /* The answer holds the copy of the post in the group, several messages for an album. The comments hang from the first one of
     * the album, the lowest id: that is the one the server counts the replies on. */
    for (i = 0; i < n; i++) {
        if (!is(vec->items[i], "message") || !msg_parse(s, vec->items[i], &m, &key))
            continue;
        if (key.type != TGL_PEER_CHANNEL || (broadcast ? peq(key, p) : !peq(key, p)) || (root.id && m.id >= root.id)) {
            msg_free(&m);
            continue;
        }
        msg_free(&root);
        root = m;
        group = key;
    }
    pi = root.id ? ht_find(s, group.type, group.id) : -1;
    ip = pi >= 0 && !s->peers[pi].broadcast ? input_peer(s, group) : NULL;
    if (!ip) {
        rc = root.id ? TGL_ERR_PROTO : TGL_ERR_ARG;
        msg_free(&root);
        tgl_value_free(res);
        return rc;
    }
    tgl_value_free(ip);
    memset(&t, 0, sizeof t);
    t.group = group;
    t.root = root.id;
    t.post_peer = p;
    t.post_id = msg_id;
    post = msg_find(s, p, msg_id);
    if (root.th)
        t.count = root.th->count;
    if (post && post->th && post->th->count > t.count)
        t.count = post->th->count;
    rc = ival(vi(res, "read_inbox_max_id", 0));
    t.read_max = rc > 0 && rc < INT_MAX ? rc : 0;
    rc = ival(vi(res, "max_id", 0));
    t.max = rc > 0 && rc < INT_MAX ? rc : 0;
    thr_rights(s, &s->peers[pi], &t);
    msg_free(&s->thf.m);
    s->thf.m = root;
    s->thf.group = group;
    rc = ival(vi(res, "read_outbox_max_id", 0));
    s->thf.read_out = rc > 0 && rc < INT_MAX ? rc : 0;
    tgl_value_free(res);
    if (!peq(p, group) || msg_id != t.root) {
        for (i = 0; i < THR_MAP; i++)
            if (s->thmap[i].post_id == msg_id && peq(s->thmap[i].post_peer, p))
                break;
        if (i == THR_MAP)
            i = s->thmap_at++ % THR_MAP;
        s->thmap[i].group = group; s->thmap[i].root = t.root;
        s->thmap[i].post_peer = p; s->thmap[i].post_id = msg_id;
    }
    thr_publish(s, group, t.root, -1, t.max, t.read_max);
    *out = t;
    return TGL_OK;
}

int tgl_chats_thread_open(tgl_chats *s, const tgl_thread *t)
{
    tgl_value *ip;
    int pi;
    if (!s || !t || t->group.type != TGL_PEER_CHANNEL || t->group.id <= 0 || t->root <= 0 || t->root >= INT_MAX)
        return TGL_ERR_ARG;
    pi = ht_find(s, t->group.type, t->group.id);
    if (pi < 0 || s->peers[pi].broadcast || !(ip = input_peer(s, t->group)))
        return TGL_ERR_ARG;
    tgl_value_free(ip);
    if (thr_is(s, t->group) && s->thr.t.root == t->root && !s->thr.gone)
        return TGL_OK;
    rc_remember(s);
    h_clear(s);
    s->open = t->group;
    s->thr.on = 1;
    s->thr.t = *t;
    if (s->thr.t.count < 0)
        s->thr.t.count = 0;
    if (s->thf.m.id == t->root && peq(s->thf.group, t->group)) {
        msg_copy(&s->thr.root, &s->thf.m);
        s->thr.read_out = s->thf.read_out;
    }
    bump_m(s);
    return TGL_OK;
}

int tgl_chats_thread_opened(const tgl_chats *s, tgl_thread *out)
{
    int pi;
    if (out)
        memset(out, 0, sizeof *out);
    if (!s || !out || !s->thr.on || (pi = ht_find(s, s->open.type, s->open.id)) < 0)
        return 0;
    *out = s->thr.t;
    thr_rights(s, &s->peers[pi], out);
    if (s->thr.gone)
        out->root = out->can_write = out->must_join = 0;
    return 1;
}

int tgl_chats_thread_read(tgl_chats *s)
{
    tgl_value *ip, *res = NULL;
    tgl_peer key;
    int rc, root, max = 0;
    size_t i;
    if (!s || !s->thr.on || s->thr.gone)
        return TGL_OK;
    for (i = s->hn; i > 0; i--)
        if (s->h[i - 1].id > s->thr.t.root) {
            max = s->h[i - 1].id;
            break;
        }
    if (max <= s->thr.t.read_max || max <= s->thr.read_tried)
        return TGL_OK;
    key = s->open;
    root = s->thr.t.root;
    if (!(ip = input_peer(s, key)))
        return TGL_ERR_ARG;
    rc = call(s, vobj(s, "messages.readDiscussion", "peer", ip, "msg_id", tgl_v_int(root), "read_max_id", tgl_v_int(max), END), &res);
    tgl_value_free(res);
    if (rc == TGL_ERR_RPC && thr_is(s, key))
        s->thr.read_tried = max;                      /* a refusal is not repeated for the same message */
    if (rc != TGL_OK)
        return rc;
    if (thr_is(s, key) && s->thr.t.root == root) {
        s->thr.t.read_max = max;
        thr_publish(s, key, root, -1, 0, max);
        bump_m(s);
    }
    return TGL_OK;
}

static uint32_t thr_hash(uint32_t h, const void *p, size_t n)
{
    const uint8_t *b = (const uint8_t *)p;
    while (n--)
        h = (h ^ *b++) * 16777619u;
    return h;
}

/* What a poll can change on screen. */
static uint32_t thr_signature(const tgl_chats *s)
{
    uint32_t h = 2166136261u;
    size_t i;
    h = thr_hash(h, &s->thr.t.count, sizeof s->thr.t.count);
    h = thr_hash(h, &s->thr.gone, sizeof s->thr.gone);
    for (i = 0; i < s->hn; i++) {
        const msg_t *m = &s->h[i];
        uint8_t *b;
        size_t n;
        h = thr_hash(h, &m->id, sizeof m->id);
        h = thr_hash(h, &m->edit_date, sizeof m->edit_date);
        if ((n = tgl_react_pack(m->rx, NULL)) != 0 && (b = (uint8_t *)malloc(n)) != NULL) {
            tgl_react_pack(m->rx, b);
            h = thr_hash(h, b, n);
            free(b);
        }
        if ((n = tgl_poll_pack(m->pl, NULL)) != 0 && (b = (uint8_t *)malloc(n)) != NULL) {
            tgl_poll_pack(m->pl, b);
            h = thr_hash(h, b, n);
            free(b);
        }
    }
    return h;
}

int tgl_chats_thread_poll(tgl_chats *s)
{
    int64_t now;
    uint32_t before;
    unsigned rev;
    int pi, rc;
    if (!s || !s->thr.on || s->thr.gone || !s->hist_loaded || (int64_t)time(NULL) < s->flood_until)
        return 0;
    pi = ht_find(s, s->open.type, s->open.id);
    now = tgl_client_now_ms();
    if (pi < 0 || !s->peers[pi].left || now < s->thr.next_poll_ms)
        return 0;                                     /* members get updates */
    s->thr.next_poll_ms = now + THR_POLL_MS;
    before = thr_signature(s);
    rev = s->mrev;
    rc = fetch_newest(s);
    if (rc != TGL_OK)
        return rc == TGL_ERR_RPC && s->thr.gone ? 1 : rc;
    if (!s->thr.on || thr_signature(s) != before)
        return 1;
    s->mrev = rev;                                    /* nothing new: no reason to redraw */
    return 0;
}

int tgl_chats_thread_join(tgl_chats *s)
{
    tgl_value *res = NULL;
    tgl_peer key;
    int rc, pi;
    if (!s || !s->thr.on || s->thr.gone)
        return TGL_ERR_ARG;
    key = s->open;
    rc = call(s, vobj(s, "channels.joinChannel", "channel", input_channel(s, key), END), &res);
    if (rc == TGL_ERR_RPC && rpc_is(s, "INVITE_REQUEST_SENT"))
        return TGL_CHATS_ERR_JOIN_REQUEST;
    if (rc != TGL_OK && !(rc == TGL_ERR_RPC && rpc_is(s, "USER_ALREADY_PARTICIPANT")))
        return rc;
    if (is(res, "messages.chatInviteJoinResultWebView")) {
        tgl_value_free(res);
        return TGL_CHATS_ERR_JOIN_REQUEST;
    }
    /* the flag first: the updates of the join may already belong in the chat list */
    if ((pi = ht_find(s, key.type, key.id)) >= 0)
        s->peers[pi].left = 0;
    if (res) {
        const tgl_value *up = is(res, "messages.chatInviteJoinResultOk") ? vget(res, "updates") : res;
        apply_updates(s, up, 0);
        tgl_value_free(res);
    }
    dialogs_stale(s);
    bump_d(s);
    bump_m(s);
    return TGL_OK;
}

/* ---- what is sent from a thread ---- */

int tgl_chats_x_in_thread(const tgl_chats *s, tgl_peer p) { return s && thr_is(s, p); }

/* Senders that keep no pending message repeat a failed request with the same random_id: the thread it was first made in is
 * remembered with that id, so that a retry after the thread was closed still goes there. */
tgl_value *tgl_chats_x_reply(tgl_chats *s, tgl_value *q, tgl_peer p, int reply_to, int64_t random_id)
{
    int i, top = 0;
    for (i = 0; i < THR_RID; i++)
        if (random_id && s->thrid[i].rid == random_id)
            break;
    if (i < THR_RID) {
        top = s->thrid[i].top;
    } else if (thr_is(s, p)) {
        top = s->thr.t.root;
        i = (int)(s->thrid_at++ % THR_RID);
        s->thrid[i].rid = random_id;
        s->thrid[i].top = top;
    }
    return add_reply(s, q, reply_to, top);
}
