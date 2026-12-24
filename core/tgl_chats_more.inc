/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Part of tgl_chats.c (see tgl_chats_more.h): kept in its own file, included at the end, so that it can use the store's
 * internals without widening them for everybody. */

unsigned tgl_chats_more_rev(const tgl_chats *s) { return s ? s->more.rev + s->more.typing.rev : 0; }

static void extra_free(tgl_chat_extra *x)
{
    if (x->text) {
        tgl_wipe(x->text, strlen(x->text));
        free(x->text);
    }
    memset(x, 0, sizeof *x);
}

static void pins_free(tgl_chats *s)
{
    size_t i;
    for (i = 0; i < s->more.npin; i++) {
        sfree(&s->more.pin[i].text);
        sfree(&s->more.pin[i].media);
    }
    s->more.npin = 0;
    memset(&s->more.pin_peer, 0, sizeof s->more.pin_peer);
    s->more.pin_stale = 0;
}

static void more_clear(tgl_chats *s)
{
    unsigned rev = s->more.rev + s->more.typing.rev;
    size_t i;
    for (i = 0; i < s->more.nx; i++)
        extra_free(&s->more.x[i]);
    pins_free(s);
    search_free(s);
    memset(&s->more, 0, sizeof s->more);
    s->more.rev = rev + 1;
}

/* ------------------------------------------------------------------ typing */

static int typing_action_of(const tgl_value *a)
{
    const char *n = vname(a);
    if (strcmp(n, "sendMessageTypingAction") == 0 || strcmp(n, "sendMessageTextDraftAction") == 0) return TGL_TYPING_TEXT;
    if (strcmp(n, "sendMessageRecordAudioAction") == 0) return TGL_TYPING_REC_VOICE;
    if (strcmp(n, "sendMessageRecordVideoAction") == 0 || strcmp(n, "sendMessageRecordRoundAction") == 0) return TGL_TYPING_REC_VIDEO;
    if (strcmp(n, "sendMessageUploadPhotoAction") == 0) return TGL_TYPING_SEND_PHOTO;
    if (strcmp(n, "sendMessageUploadDocumentAction") == 0) return TGL_TYPING_SEND_FILE;
    if (strcmp(n, "sendMessageUploadAudioAction") == 0) return TGL_TYPING_SEND_VOICE;
    if (strcmp(n, "sendMessageUploadVideoAction") == 0 || strcmp(n, "sendMessageUploadRoundAction") == 0) return TGL_TYPING_SEND_VIDEO;
    if (strcmp(n, "sendMessageCancelAction") == 0) return TGL_TYPING_NONE;
    return -1;                                    /* something we do not show */
}

static void typing_update(tgl_chats *s, const tgl_value *u, const char *n)
{
    tgl_peer chat, from;
    int action = typing_action_of(vget(u, "action"));
    memset(&from, 0, sizeof from);
    if (strcmp(n, "updateUserTyping") == 0) {
        chat.type = TGL_PEER_USER; chat.id = vi(u, "user_id", 0);
        from = chat;
    } else {
        int ch = strcmp(n, "updateChannelUserTyping") == 0;
        chat.type = ch ? TGL_PEER_CHANNEL : TGL_PEER_GROUP;
        chat.id = vi(u, ch ? "channel_id" : "chat_id", 0);
        if (!peer_of(vget(u, "from_id"), &from))
            return;
    }
    if (action < 0 || chat.id <= 0 || from.id <= 0 || (from.type == TGL_PEER_USER && from.id == self_id(s)))
        return;
    if (thr_is(s, chat) && vi(u, "top_msg_id", 0) != s->thr.t.root)
        return;                                   /* typing elsewhere in the group */
    tgl_typing_set(&s->more.typing, chat.type, chat.id, from.id, action, tgl_client_now_ms());
}

/* ------------------------------------------------------------------ drafts */

static int extra_find(const tgl_chats *s, tgl_peer p)
{
    size_t i;
    for (i = 0; i < s->more.nx; i++)
        if (peq(s->more.x[i].peer, p))
            return (int)i;
    return -1;
}

static void extra_drop(tgl_chats *s, size_t i)
{
    extra_free(&s->more.x[i]);
    memmove(&s->more.x[i], &s->more.x[i + 1], (s->more.nx - i - 1) * sizeof *s->more.x);
    s->more.nx--;
    memset(&s->more.x[s->more.nx], 0, sizeof *s->more.x);
}

static int extra_empty(const tgl_chat_extra *x) { return !x->text && !x->reply_id && !x->dirty && !x->hidden_pin; }

/* The entry of a chat, made when missing; the oldest synced one makes room. */
static tgl_chat_extra *extra_get(tgl_chats *s, tgl_peer p)
{
    int i = extra_find(s, p);
    size_t k, old = 0;
    if (i >= 0)
        return &s->more.x[i];
    if (s->more.nx == TGL_CHATS_MAX_DRAFTS) {
        for (k = 1; k < s->more.nx; k++)
            if (s->more.x[k].dirty < s->more.x[old].dirty ||
                (s->more.x[k].dirty == s->more.x[old].dirty && s->more.x[k].date < s->more.x[old].date))
                old = k;
        extra_drop(s, old);
    }
    memset(&s->more.x[s->more.nx], 0, sizeof *s->more.x);
    s->more.x[s->more.nx].peer = p;
    return &s->more.x[s->more.nx++];
}

static void extra_changed(tgl_chats *s, tgl_chat_extra *x)
{
    s->more.rev++;
    s->crev++;
    x->touch = s->seq;
    if (extra_empty(x))
        extra_drop(s, (size_t)(x - s->more.x));
}

/* Puts (text, reply) into the entry; 0 when that is what it holds already. text is n valid UTF-8 bytes. */
static int draft_put(tgl_chats *s, tgl_peer p, const char *text, size_t n, int reply_id, int date, int dirty)
{
    int i = extra_find(s, p);
    const tgl_chat_extra *have = i >= 0 ? &s->more.x[i] : NULL;
    const char *old = have && have->text ? have->text : "";
    tgl_chat_extra *x;
    char *copy = NULL;
    if (strlen(old) == n && memcmp(old, text, n) == 0 && (have ? have->reply_id : 0) == reply_id)
        return 0;
    if (n && !(copy = dupn(text, n)))
        return 0;
    x = extra_get(s, p);
    if (x->text) {
        tgl_wipe(x->text, strlen(x->text));
        free(x->text);
    }
    x->text = copy;
    x->reply_id = reply_id;
    x->date = date;
    x->dirty = (uint8_t)dirty;
    extra_changed(s, x);
    return 1;
}

/* Bytes of the first TGL_CHATS_MAX_TEXT UTF-16 units of a valid UTF-8 text. */
static size_t draft_cut(const char *t, size_t n)
{
    size_t i = 0, units = 0;
    while (i < n) {
        uint8_t c = (uint8_t)t[i];
        size_t len = c < 0x80 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4, u = len == 4 ? 2 : 1;
        if (units + u > TGL_CHATS_MAX_TEXT)
            break;
        units += u;
        i += len;
    }
    return i;
}

int tgl_chats_set_draft(tgl_chats *s, tgl_peer p, const char *utf8, int reply_id)
{
    size_t n = utf8 ? strlen(utf8) : 0, units, k;
    if (!s || ht_find(s, p.type, p.id) < 0 || reply_id < 0 || (n && utf8_units(utf8, n, &units) != 0))
        return TGL_ERR_ARG;
    if (thr_is(s, p))
        return TGL_OK;                            /* a comment being typed is not the group's draft */
    for (k = 0; k < n && (utf8[k] == ' ' || utf8[k] == '\n' || utf8[k] == '\r' || utf8[k] == '\t'); k++)
        ;
    n = k == n ? 0 : draft_cut(utf8, n);
    s->seq++;
    if (draft_put(s, p, n ? utf8 : "", n, reply_id, (int)time(NULL), 1))
        s->more.draft_retry_ms = 0;
    return TGL_OK;
}

/* A DraftMessage from the server (NULL: the dialog carries none). `since`: the answer it came in was asked at this sequence. */
static void draft_from_server(tgl_chats *s, tgl_peer p, const tgl_value *d, unsigned since)
{
    int i = extra_find(s, p), reply = 0;
    const tgl_value *t = NULL;
    size_t n = 0, units;
    if (i >= 0 && (s->more.x[i].dirty || s->more.x[i].touch > since))
        return;                                   /* a change of ours, or something newer, is not overwritten */
    if (is(d, "draftMessage")) {
        t = vget(d, "message");
        if (is(vget(d, "reply_to"), "inputReplyToMessage") && !vget(d, "reply_to.reply_to_peer_id")) {
            reply = ival(vi(d, "reply_to.reply_to_msg_id", 0));
            if (reply < 0) reply = 0;
        }
    }
    if (t && t->kind == TGL_V_BYTES && t->nbytes <= MAX_TEXT_BYTES && utf8_units((const char *)t->bytes, t->nbytes, &units) == 0)
        n = draft_cut((const char *)t->bytes, t->nbytes);
    draft_put(s, p, n ? (const char *)t->bytes : "", n, reply, ival(vi(d, "date", 0)), 0);
}

/* A text message is going out: it replaces the draft, and the server is told even if the send takes long. */
static void draft_sent(tgl_chats *s, tgl_peer p)
{
    int i = extra_find(s, p);
    if (i >= 0 && (s->more.x[i].text || s->more.x[i].reply_id))
        draft_put(s, p, "", 0, 0, (int)time(NULL), 1);
}

static void draft_view(const tgl_chat_extra *x, tgl_draft_view *o)
{
    o->peer = x->peer;
    o->text = cs(x->text);
    o->reply_id = x->reply_id;
    o->date = x->date;
    o->unsynced = x->dirty;
}

int tgl_chats_draft(const tgl_chats *s, tgl_peer p, tgl_draft_view *out)
{
    int i = s && out ? extra_find(s, p) : -1;
    if (i < 0 || (!s->more.x[i].text && !s->more.x[i].reply_id) || thr_is(s, p))
        return 0;
    draft_view(&s->more.x[i], out);
    return 1;
}

size_t tgl_chats_draft_count(const tgl_chats *s)
{
    size_t i, n = 0;
    for (i = 0; s && i < s->more.nx; i++)
        n += s->more.x[i].text || s->more.x[i].reply_id;
    return n;
}

int tgl_chats_draft_at(const tgl_chats *s, size_t at, tgl_draft_view *out)
{
    size_t i;
    for (i = 0; s && out && i < s->more.nx; i++)
        if ((s->more.x[i].text || s->more.x[i].reply_id) && !at--) {
            draft_view(&s->more.x[i], out);
            return 1;
        }
    return 0;
}

/* Seconds asked by the last FLOOD_WAIT_X, 0: that was not one. */
static int last_flood(const tgl_chats *s)
{
    const tgl_rpc_error *e = tgl_client_last_rpc_error(s->c);
    long x;
    if (!e || strncmp(e->message, "FLOOD_", 6) != 0 || !strrchr(e->message, '_'))
        return 0;
    x = strtol(strrchr(e->message, '_') + 1, NULL, 10);
    return x <= 0 ? 0 : x > MAX_FLOOD ? MAX_FLOOD : (int)x;
}

static int draft_pending(const tgl_chats *s)
{
    size_t i;
    if (tgl_client_now_ms() < s->more.draft_retry_ms)
        return 0;
    for (i = 0; i < s->more.nx; i++)
        if (s->more.x[i].dirty)
            return 1;
    return 0;
}

/* messages.saveDraft for every waiting change. A refusal other than a flood wait gives the change up (we may no longer write
 * there); only network errors and logout come back to the caller. */
static int draft_flush(tgl_chats *s)
{
    while (draft_pending(s)) {
        tgl_peer p;
        tgl_value *ip, *q, *res = NULL;
        char *text;
        int i, rc, reply, wait = 0;
        for (i = 0; !s->more.x[i].dirty; i++)
            ;
        p = s->more.x[i].peer;
        reply = s->more.x[i].reply_id;
        ip = input_peer(s, p);
        text = xdup(cs(s->more.x[i].text));
        if (!ip || !text) {
            tgl_value_free(ip);
            free(text);
            s->more.x[i].dirty = 0;
            extra_changed(s, &s->more.x[i]);
            continue;
        }
        q = vobj(s, "messages.saveDraft", "peer", ip, "message", tgl_v_str(text), END);
        if (q && reply)
            q = add_reply(s, q, reply, 0);
        rc = tgl_chats_x_call(s, q, &res);
        tgl_value_free(res);
        i = extra_find(s, p);                     /* the call may have delivered updates, or cleared the store */
        if (rc == TGL_ERR_RPC)
            wait = last_flood(s);
        if (rc != TGL_OK && rc != TGL_ERR_RPC) {
            tgl_wipe(text, strlen(text));
            free(text);
            return rc;
        }
        if (wait)
            s->more.draft_retry_ms = tgl_client_now_ms() + (int64_t)wait * 1000;
        else if (i >= 0 && s->more.x[i].reply_id == reply && strcmp(cs(s->more.x[i].text), text) == 0) {
            s->more.x[i].dirty = 0;
            extra_changed(s, &s->more.x[i]);
        }
        tgl_wipe(text, strlen(text));
        free(text);
    }
    return TGL_OK;
}

/* ------------------------------------------------------------------ pinned chats, unread mark */

/* The order number that puts a row above every other pinned one. */
static int pin_top(const tgl_chats *s)
{
    size_t i;
    int top = 0;
    for (i = 0; i < s->nd; i++)
        if (s->dl[i].pinned && s->dl[i].pin_order - 1 < top)
            top = s->dl[i].pin_order - 1;
    return top;
}

static dlg_t *dlg_of(tgl_chats *s, tgl_peer p)
{
    int pi = ht_find(s, p.type, p.id), di = pi >= 0 ? dl_find(s, pi) : -1;
    return di >= 0 ? &s->dl[di] : NULL;
}

static void dlg_set_pin(tgl_chats *s, tgl_peer p, int pinned)
{
    dlg_t *d = dlg_of(s, p);
    if (!d) {
        dialogs_stale(s);
        if (s->dialogs_loaded)
            s->stale_dialogs = 1;
        return;
    }
    if (d->pinned == pinned)
        return;
    d->pin_order = pinned ? pin_top(s) : 0;
    d->pinned = pinned;
    d->touch = s->seq;
    dl_resort(s);
    bump_d(s);
}

static void dlg_set_mark(tgl_chats *s, tgl_peer p, int mark)
{
    dlg_t *d = dlg_of(s, p);
    if (!d || d->unread_mark == mark)
        return;
    d->unread_mark = mark;
    d->touch = s->seq;
    bump_d(s);
}

static int dialog_peer(const tgl_value *v, tgl_peer *out) { return is(v, "dialogPeer") && peer_of(vget(v, "peer"), out); }

/* updatePinnedDialogs: the whole order of one folder. */
static void pinned_order(tgl_chats *s, const tgl_value *u)
{
    const tgl_value *order = vget(u, "order");
    int archived = vi(u, "folder_id", 0) == 1, missing = !order;
    size_t i, n = vcount(order, 512);
    s->seq++;
    if (order) {
        for (i = 0; i < s->nd; i++)
            if (s->dl[i].archived == archived && s->dl[i].pinned) {
                s->dl[i].pinned = 0;
                s->dl[i].touch = s->seq;
            }
        for (i = 0; i < n; i++) {
            tgl_peer p;
            dlg_t *d = dialog_peer(order->items[i], &p) ? dlg_of(s, p) : NULL;
            if (!d || d->archived != archived) {
                missing = 1;
                continue;
            }
            d->pinned = 1;
            d->pin_order = (int)i;
            d->touch = s->seq;
        }
        dl_resort(s);
        bump_d(s);
    }
    if (missing) {                                 /* a chat we do not hold, or no list given: ask */
        dialogs_stale(s);
        if (s->dialogs_loaded)
            s->stale_dialogs = 1;
        if (archived)
            s->a_stale = 1;
    }
}

static void pin_limits_load(tgl_chats *s)
{
    static const char *const key[4] = { "dialogs_pinned_limit_default", "dialogs_folder_pinned_limit_default",
                                        "dialogs_pinned_limit_premium", "dialogs_folder_pinned_limit_premium" };
    tgl_value *res = NULL;
    const tgl_value *vec;
    size_t i;
    int k;
    if (s->more.pin_limit[0])
        return;
    if (tgl_chats_x_call(s, vobj(s, "help.getAppConfig", "hash", tgl_v_int(0), END), &res) != TGL_OK)
        return;                                    /* the server still refuses what is too much */
    vec = vget(res, "config.value");
    for (i = 0; i < vcount(vec, 4096); i++) {
        const tgl_value *k_ = vget(vec->items[i], "key"), *v = vget(vec->items[i], "value.value");
        if (!k_ || k_->kind != TGL_V_BYTES || !v || v->kind != TGL_V_DOUBLE || !(v->d >= 1 && v->d <= 100000))
            continue;
        for (k = 0; k < 4; k++)
            if (k_->nbytes == strlen(key[k]) && memcmp(k_->bytes, key[k], k_->nbytes) == 0)
                (k < 2 ? s->more.pin_limit : s->more.pin_limit_premium)[k % 2] = (int)v->d;
    }
    tgl_value_free(res);
}

int tgl_chats_pin_limit(const tgl_chats *s, int archived)
{
    int i = archived ? 1 : 0, l;
    if (!s)
        return 0;
    l = s->more.premium ? s->more.pin_limit_premium[i] : 0;
    return l ? l : s->more.pin_limit[i];
}

static tgl_value *dialog_input(const tgl_chats *s, tgl_peer p)
{
    tgl_value *ip = input_peer(s, p);
    return ip ? vobj(s, "inputDialogPeer", "peer", ip, END) : NULL;
}

int tgl_chats_set_pinned(tgl_chats *s, tgl_peer p, int pinned)
{
    tgl_value *res = NULL, *q, *dp;
    dlg_t *d;
    int rc;
    if (!s || !(d = dlg_of(s, p)))
        return TGL_ERR_ARG;
    pinned = pinned ? 1 : 0;
    if (pinned && !d->pinned) {
        int archived = d->archived, have = 0, limit;
        size_t i;
        pin_limits_load(s);
        limit = tgl_chats_pin_limit(s, archived);
        for (i = 0; i < s->nd; i++)
            have += s->dl[i].archived == archived && s->dl[i].pinned;
        if (limit && have >= limit)
            return TGL_CHATS_ERR_PIN_LIMIT;
    }
    dp = dialog_input(s, p);
    if (!dp)
        return TGL_ERR_ARG;
    q = vobj(s, "messages.toggleDialogPin", "peer", dp, END);
    if (q && pinned && tgl_v_set(q, "pinned", tgl_v_bool(1)) != TGL_OK) {
        tgl_value_free(q);
        q = NULL;
    }
    rc = call(s, q, &res);
    tgl_value_free(res);
    if (rc == TGL_OK) {
        s->seq++;
        dlg_set_pin(s, p, pinned);
    }
    return rc;
}

int tgl_chats_set_unread(tgl_chats *s, tgl_peer p, int unread)
{
    tgl_value *res = NULL, *q, *dp;
    dlg_t *d;
    int rc, pi;
    if (!s || !(d = dlg_of(s, p)))
        return TGL_ERR_ARG;
    pi = d->pidx;
    if (!unread && d->unread > 0 && d->has_last && d->last.id > 0) {
        int max_id = d->last.id, had = d->unread;
        tgl_value *ip = input_peer(s, p);
        if (!ip)
            return TGL_ERR_ARG;
        if (p.type == TGL_PEER_CHANNEL) {
            tgl_value_free(ip);
            q = vobj(s, "channels.readHistory", "channel", input_channel(s, p), "max_id", tgl_v_int(max_id), END);
        } else {
            q = vobj(s, "messages.readHistory", "peer", ip, "max_id", tgl_v_int(max_id), END);
        }
        rc = call(s, q, &res);
        if (rc != TGL_OK)
            return rc;
        if (p.type != TGL_PEER_CHANNEL && is(res, "messages.affectedMessages")) {
            int tracked;
            if (box_check(&s->common, vi(res, "pts", -1), vi(res, "pts_count", -1), &tracked) == PTS_GAP)
                dialogs_stale(s);
        }
        tgl_value_free(res);
        res = NULL;
        s->seq++;
        if (max_id > s->peers[pi].read_in)
            s->peers[pi].read_in = max_id;
        d = dlg_of(s, p);
        if (d) {
            d->unread = d->unread > had ? d->unread - had : 0;
            d->touch = s->seq;
            bump_d(s);
            bump_m(s);
        }
    }
    d = dlg_of(s, p);
    if (!d || d->unread_mark == (unread ? 1 : 0))
        return TGL_OK;
    dp = dialog_input(s, p);
    if (!dp)
        return TGL_ERR_ARG;
    q = vobj(s, "messages.markDialogUnread", "peer", dp, END);
    if (q && unread && tgl_v_set(q, "unread", tgl_v_bool(1)) != TGL_OK) {
        tgl_value_free(q);
        q = NULL;
    }
    rc = call(s, q, &res);
    tgl_value_free(res);
    if (rc == TGL_OK) {
        s->seq++;
        dlg_set_mark(s, p, unread ? 1 : 0);
    }
    return rc;
}

/* ------------------------------------------------------------------ pinned messages */

/* What our rights in the chat allow, from reg_chat. Zero (also after a snapshot import) = no. */
static void more_chat_rights(peer_t *p, const tgl_value *c)
{
    const tgl_value *ban = vget(c, "default_banned_rights");
    p->pin_right = vflag(c, "creator") || vflag(c, p->broadcast ? "admin_rights.edit_messages" : "admin_rights.pin_messages");
    p->pin_all = !p->broadcast && ban && !vflag(ban, "pin_messages") && !vflag(c, "banned_rights.pin_messages");
}

int tgl_chats_can_pin(const tgl_chats *s, tgl_peer p)
{
    const peer_t *q;
    int pi;
    if (!s || (pi = ht_find(s, p.type, p.id)) < 0)
        return 0;
    q = &s->peers[pi];
    if (p.type == TGL_PEER_USER)
        return !q->deleted && can_write(s, q);
    if (q->forbidden || q->left || q->hidden)
        return 0;
    return q->pin_right || q->pin_all;
}

int tgl_chats_pins_load(tgl_chats *s)
{
    tgl_value *res = NULL, *ip;
    const tgl_value *vec;
    tgl_peer key;
    size_t i, n, raw;
    msg_t *m;
    int rc;
    if (!s || s->open.type == TGL_PEER_NONE)
        return TGL_ERR_ARG;
    key = s->open;
    ip = input_peer(s, key);
    if (!ip)
        return TGL_ERR_ARG;
    s->more.pin_stale = 0;
    rc = call(s, vobj(s, "messages.search", "peer", ip, "q", tgl_v_str(""), "filter", vobj(s, "inputMessagesFilterPinned", END),
                      "min_date", tgl_v_int(0), "max_date", tgl_v_int(0), "offset_id", tgl_v_int(0), "add_offset", tgl_v_int(0),
                      "limit", tgl_v_int(TGL_CHATS_MAX_PINS), "max_id", tgl_v_int(0), "min_id", tgl_v_int(0),
                      "hash", tgl_v_int(0), END), &res);
    if (rc != TGL_OK) {
        if (rc != TGL_ERR_RPC) {                  /* no connection: the next sync asks again */
            if (!peq(s->more.pin_peer, key)) {
                pins_free(s);
                s->more.pin_peer = key;
            }
            s->more.pin_stale = 1;
        }
        return rc;
    }
    vec = vget(res, "messages");
    if (!vec) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    n = parse_msgs(s, vec, &key, &m, &raw);
    pins_free(s);
    s->more.pin_peer = key;
    for (i = n; i-- > 0;) {                        /* parse_msgs sorts oldest first */
        if (s->more.npin < TGL_CHATS_MAX_PINS) {
            tgl_pin_t *t = &s->more.pin[s->more.npin++];
            const char *x = cs(m[i].text);
            size_t len = strlen(x);
            if (len > TGL_CHATS_PIN_TEXT) {
                len = TGL_CHATS_PIN_TEXT;
                while (len && ((uint8_t)x[len] & 0xc0) == 0x80)
                    len--;
            }
            t->id = m[i].id;
            t->kind = (uint8_t)m[i].kind;
            t->service = (uint8_t)m[i].service;
            t->text = dupn(x, len);
            t->media = xdup(cs(m[i].media));
        }
        msg_free(&m[i]);
    }
    free(m);
    tgl_value_free(res);
    s->more.rev++;
    return TGL_OK;
}

size_t tgl_chats_pin_count(const tgl_chats *s, tgl_peer p) { return s && peq(s->more.pin_peer, p) ? s->more.npin : 0; }

int tgl_chats_pin_at(const tgl_chats *s, tgl_peer p, size_t i, tgl_pin_view *out)
{
    const tgl_pin_t *t;
    if (!out || i >= tgl_chats_pin_count(s, p))
        return 0;
    t = &s->more.pin[i];
    out->id = t->id;
    out->kind = t->kind;
    out->service = t->service;
    out->text = cs(t->text);
    out->media_name = cs(t->media);
    return 1;
}

int tgl_chats_pins_hidden(const tgl_chats *s, tgl_peer p)
{
    int i = s ? extra_find(s, p) : -1;
    return i >= 0 && tgl_chats_pin_count(s, p) > 0 && s->more.x[i].hidden_pin >= s->more.pin[0].id;
}

void tgl_chats_hide_pins(tgl_chats *s, tgl_peer p)
{
    tgl_chat_extra *x;
    if (!s || !tgl_chats_pin_count(s, p))
        return;
    s->seq++;
    x = extra_get(s, p);
    x->hidden_pin = s->more.pin[0].id;
    extra_changed(s, x);
}

/* The loaded list loses these ids at once; anything else that changed it asks the server again. */
static void pins_remove(tgl_chats *s, tgl_peer box, const tgl_value *ids)
{
    size_t i, k, n = vcount(ids, MAX_ITEMS);
    /* message ids are per chat in channels, and one sequence for everything else */
    if (box.type == TGL_PEER_CHANNEL ? !peq(s->more.pin_peer, box) : s->more.pin_peer.type == TGL_PEER_CHANNEL)
        return;
    for (i = 0; i < s->more.npin;) {
        for (k = 0; k < n && ids->items[k]->i != s->more.pin[i].id; k++)
            ;
        if (k == n) {
            i++;
            continue;
        }
        sfree(&s->more.pin[i].text);
        sfree(&s->more.pin[i].media);
        memmove(&s->more.pin[i], &s->more.pin[i + 1], (s->more.npin - i - 1) * sizeof *s->more.pin);
        s->more.npin--;
        s->more.rev++;
    }
}

/* Updates that passed their pts check: pins and deletions. */
static void more_seen_update(tgl_chats *s, const tgl_value *u, const char *n, tgl_peer box)
{
    if (strcmp(n, "updateDeleteMessages") == 0 || strcmp(n, "updateDeleteChannelMessages") == 0) {
        pins_remove(s, box, vget(u, "messages"));
    } else if (strcmp(n, "updatePinnedMessages") == 0 || strcmp(n, "updatePinnedChannelMessages") == 0) {
        tgl_peer p = box;
        if (box.type != TGL_PEER_CHANNEL && !peer_of(vget(u, "peer"), &p))
            return;
        if (!vflag(u, "pinned"))
            pins_remove(s, p, vget(u, "messages"));
        else if (peq(p, s->more.pin_peer))
            s->more.pin_stale = 1;
    }
}

static int pins_pending(const tgl_chats *s) { return s->more.pin_stale && peq(s->more.pin_peer, s->open); }

int tgl_chats_pin_message(tgl_chats *s, tgl_peer p, int msg_id, int pin, int silent)
{
    tgl_value *res = NULL, *q, *ip;
    int rc;
    if (!s || msg_id <= 0 || !(ip = input_peer(s, p)))
        return TGL_ERR_ARG;
    if (!tgl_chats_can_pin(s, p)) {
        tgl_value_free(ip);
        return TGL_CHATS_ERR_RIGHTS;
    }
    q = vobj(s, "messages.updatePinnedMessage", "peer", ip, "id", tgl_v_int(msg_id), END);
    if (q && ((silent && tgl_v_set(q, "silent", tgl_v_bool(1)) != TGL_OK) || (!pin && tgl_v_set(q, "unpin", tgl_v_bool(1)) != TGL_OK))) {
        tgl_value_free(q);
        q = NULL;
    }
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    apply_updates(s, res, 0);
    tgl_value_free(res);
    if (peq(p, s->open))
        return tgl_chats_pins_load(s);
    return TGL_OK;
}

/* Updates that carry no pts. 1: handled here. */
static int more_update(tgl_chats *s, const tgl_value *u, const char *n)
{
    if (strcmp(n, "updateUserTyping") == 0 || strcmp(n, "updateChatUserTyping") == 0 || strcmp(n, "updateChannelUserTyping") == 0) {
        typing_update(s, u, n);
        return 1;
    }
    if (strcmp(n, "updateDialogPinned") == 0) {
        tgl_peer p;
        if (dialog_peer(vget(u, "peer"), &p))
            dlg_set_pin(s, p, vflag(u, "pinned") ? 1 : 0);
        return 1;
    }
    if (strcmp(n, "updatePinnedDialogs") == 0) {
        pinned_order(s, u);
        return 1;
    }
    if (strcmp(n, "updateDialogUnreadMark") == 0) {
        tgl_peer p;
        if (!vget(u, "saved_peer_id") && dialog_peer(vget(u, "peer"), &p))
            dlg_set_mark(s, p, vflag(u, "unread") ? 1 : 0);
        return 1;
    }
    if (strcmp(n, "updateDraftMessage") == 0) {
        tgl_peer p;
        if (!vget(u, "top_msg_id") && !vget(u, "saved_peer_id") && peer_of(vget(u, "peer"), &p) && ht_find(s, p.type, p.id) >= 0)
            draft_from_server(s, p, vget(u, "draft"), s->seq);
        return 1;
    }
    return 0;
}

static void more_message(tgl_chats *s, tgl_peer chat, const msg_t *m)
{
    tgl_typing_message(&s->more.typing, chat.type, chat.id, m->from_id);
}

int tgl_chats_typing(const tgl_chats *s, tgl_peer p, tgl_typing_view *out)
{
    tgl_typing_entry e[TGL_TYPING_MAX];
    size_t n, i;
    int64_t now;
    int pi;
    if (!s || !out)
        return 0;
    now = tgl_client_now_ms();
    n = tgl_typing_get(&s->more.typing, p.type, p.id, now, e, TGL_TYPING_MAX);
    if (!n)
        return 0;
    memset(out, 0, sizeof *out);
    out->peer = p;
    out->count = (int)n;
    out->action = e[0].action;
    out->name = "";
    for (i = 0; i < n; i++)
        if (e[i].until - now > out->left_ms)
            out->left_ms = (int)(e[i].until - now);
    if (p.type != TGL_PEER_USER) {
        pi = ht_find(s, TGL_PEER_USER, e[0].user);
        if (pi < 0)
            pi = ht_find(s, TGL_PEER_CHANNEL, e[0].user);
        if (pi >= 0) {
            const peer_t *q = &s->peers[pi];
            out->name = q->first && q->first[0] ? q->first : cs(q->title);
        }
    }
    return 1;
}

size_t tgl_chats_typing_peers(const tgl_chats *s, tgl_peer *out, size_t max)
{
    size_t i, j, n = 0;
    int64_t now = tgl_client_now_ms();
    if (!s)
        return 0;
    for (i = 0; i < s->more.typing.n && n < max; i++) {
        const tgl_typing_entry *e = &s->more.typing.e[i];
        if (e->until <= now)
            continue;
        for (j = 0; j < n; j++)
            if (out[j].type == (tgl_peer_type)e->type && out[j].id == e->chat)
                break;
        if (j < n)
            continue;
        out[n].type = (tgl_peer_type)e->type; out[n].id = e->chat;
        n++;
    }
    return n;
}

static tgl_value *typing_value(const tgl_chats *s, int action)
{
    static const char *const name[] = { "sendMessageCancelAction", "sendMessageTypingAction", "sendMessageRecordAudioAction",
        "sendMessageRecordRoundAction", "sendMessageUploadPhotoAction", "sendMessageUploadDocumentAction",
        "sendMessageUploadAudioAction", "sendMessageUploadVideoAction" };
    if (action < 0 || action > TGL_TYPING_SEND_VIDEO)
        return NULL;
    if (action >= TGL_TYPING_SEND_PHOTO)
        return vobj(s, name[action], "progress", tgl_v_int(0), END);
    return vobj(s, name[action], END);
}

int tgl_chats_send_typing(tgl_chats *s, tgl_peer p, int action)
{
    tgl_value *ip, *res = NULL;
    int pi, rc;
    if (!s || (pi = ht_find(s, p.type, p.id)) < 0)
        return TGL_ERR_ARG;
    if (is_saved(s, p))
        return TGL_OK;
    if (!can_write(s, &s->peers[pi]))
        return TGL_CHATS_ERR_RIGHTS;
    ip = input_peer(s, p);
    if (!ip)
        return TGL_ERR_ARG;
    /* not through call(): a refused or flooded "typing" must not hold back the chat sync */
    {
        tgl_value *q = vobj(s, "messages.setTyping", "peer", ip, "action", typing_value(s, action), END);
        if (q && thr_is(s, p) && tgl_v_set(q, "top_msg_id", tgl_v_int(s->thr.t.root)) != TGL_OK) {
            tgl_value_free(q);
            q = NULL;
        }
        rc = tgl_chats_x_call(s, q, &res);
    }
    tgl_value_free(res);
    return rc;
}
