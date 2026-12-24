/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See tgl_chats_bots.h. Server data is untrusted. */
#include "tgl_chats_bots.h"
#include "tgl_chats_int.h"
#include "tgl_crypto.h"
#include <stdlib.h>
#include <string.h>

static int same_peer(tgl_peer a, tgl_peer b) { return a.type == b.type && a.id == b.id; }

void tgl_bots_state_clear(tgl_bots_state *st)
{
    free(st->cmds);
    memset(st, 0, sizeof *st);
}

static tgl_value *obj(tgl_chats *s, const char *name)
{
    return tgl_v_object(tgl_client_schema(tgl_chats_x_client(s)), name);
}

/* Sets a field of q; a failure (also a NULL value) frees q. */
static tgl_value *with(tgl_value *q, const char *key, tgl_value *v)
{
    if (!q || !v) {
        tgl_value_free(q);
        tgl_value_free(v);
        return NULL;
    }
    if (tgl_v_set(q, key, v) != TGL_OK) {
        tgl_value_free(q);
        return NULL;
    }
    return q;
}

static size_t items(const tgl_value *v, size_t cap)
{
    return v && v->kind == TGL_V_VECTOR && v->items ? (v->count < cap ? v->count : cap) : 0;
}

/* Copies a string field, cut between characters to fit cap. */
static void text(char *dst, size_t cap, const tgl_value *v)
{
    size_t n;
    dst[0] = 0;
    if (!v || v->kind != TGL_V_BYTES)
        return;
    n = v->nbytes < cap - 1 ? v->nbytes : cap - 1;
    while (n > 0 && n < v->nbytes && (v->bytes[n] & 0xc0) == 0x80)
        n--;
    memcpy(dst, v->bytes, n);
    dst[n] = 0;
}

int tgl_chats_bot_callback(tgl_chats *s, tgl_peer p, int msg_id, int row, int col, tgl_bot_answer *out)
{
    tgl_value *q, *ip, *res = NULL;
    const tgl_rpc_error *e;
    const tgl_value *x;
    tgl_button b;
    int rc;
    if (!s || !out || msg_id <= 0)
        return TGL_ERR_ARG;
    memset(out, 0, sizeof *out);
    if (!tgl_markup_button(tgl_chats_x_markup(s, p, msg_id), row, col, &b) || b.type != TGL_BTN_CALLBACK ||
        !(ip = tgl_chats_x_input_peer(s, p)))
        return TGL_ERR_ARG;
    q = with(with(obj(s, "messages.getBotCallbackAnswer"), "peer", ip), "msg_id", tgl_v_int(msg_id));
    q = with(q, "data", tgl_v_bytes(b.data, b.len));              /* b points into the store: copied before the call */
    /* Many bots never answer, they edit the message, and the server waits for them: everything else would wait here meanwhile. */
    rc = tgl_chats_x_call_ms(s, q, 4000, &res);
    if (rc == TGL_ERR_TIMEOUT ||
        (rc == TGL_ERR_RPC && (e = tgl_client_last_rpc_error(tgl_chats_x_client(s))) != NULL &&
         strcmp(e->message, "BOT_RESPONSE_TIMEOUT") == 0)) {
        out->timeout = 1;
        return TGL_OK;
    }
    if (rc != TGL_OK)
        return rc;
    x = tgl_get(res, "alert");
    out->alert = x && x->i;
    text(out->message, sizeof out->message, tgl_get(res, "message"));
    x = tgl_get(res, "url");
    if (x && x->kind == TGL_V_BYTES && x->nbytes <= TGL_MK_MAX_URL && !memchr(x->bytes, 0, x->nbytes))
        text(out->url, sizeof out->url, x);
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_bot_share_phone(tgl_chats *s, tgl_peer p, int reply_id)
{
    tgl_value *q, *vec, *media, *ip, *res = NULL;
    const tgl_value *u;
    char phone[40], first[260], last[260];
    int64_t rid = 0;
    int rc;
    if (!s || !(ip = tgl_chats_x_input_peer(s, p)))
        return TGL_ERR_ARG;
    vec = tgl_v_vector();
    if (vec && tgl_v_push(vec, obj(s, "inputUserSelf")) != TGL_OK) {
        tgl_value_free(vec);
        vec = NULL;
    }
    rc = tgl_chats_x_call(s, with(obj(s, "users.getUsers"), "id", vec), &res);
    if (rc != TGL_OK) {
        tgl_value_free(ip);
        return rc;
    }
    u = res && res->kind == TGL_V_VECTOR && res->count == 1 ? res->items[0] : NULL;
    text(phone, sizeof phone, u ? tgl_get(u, "phone") : NULL);
    text(first, sizeof first, u ? tgl_get(u, "first_name") : NULL);
    text(last, sizeof last, u ? tgl_get(u, "last_name") : NULL);
    tgl_value_free(res);
    res = NULL;
    if (tgl_random(&rid, sizeof rid) != TGL_OK)
        rid = 0;
    else
        rid |= 1;                                  /* never zero */
    if (!phone[0] || !rid) {
        tgl_value_free(ip);
        return TGL_ERR_PROTO;
    }
    media = with(with(obj(s, "inputMediaContact"), "phone_number", tgl_v_str(phone)), "first_name", tgl_v_str(first));
    media = with(with(media, "last_name", tgl_v_str(last)), "vcard", tgl_v_str(""));
    q = with(with(obj(s, "messages.sendMedia"), "peer", ip), "media", media);
    q = with(with(q, "message", tgl_v_str("")), "random_id", tgl_v_int(rid));
    if (reply_id > 0)
        q = with(q, "reply_to", with(obj(s, "inputReplyToMessage"), "reply_to_msg_id", tgl_v_int(reply_id)));
    rc = tgl_chats_x_call(s, q, &res);
    tgl_wipe(phone, sizeof phone);
    if (rc == TGL_OK && res) {
        tgl_chats_x_apply(s, res);
        tgl_value_free(res);
    }
    return rc;
}

/* "@name" of a bot from the users of a full answer, "" when unknown or odd. */
static void suffix_of(const tgl_value *users, int64_t id, char out[34])
{
    size_t i, k, n = items(users, 512);
    out[0] = 0;
    for (i = 0; i < n; i++) {
        const tgl_value *u = users->items[i], *uid = tgl_get(u, "id"), *nm = tgl_get(u, "username");
        if (!uid || uid->i != id || !nm || nm->kind != TGL_V_BYTES || !nm->nbytes || nm->nbytes > 32)
            continue;
        for (k = 0; k < nm->nbytes; k++) {
            uint8_t c = nm->bytes[k];
            if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
                return;
        }
        out[0] = '@';
        memcpy(out + 1, nm->bytes, nm->nbytes);
        out[1 + nm->nbytes] = 0;
        return;
    }
}

/* A command is what can follow the slash: letters, digits and underscores, at most 32. */
static int command_ok(const tgl_value *v)
{
    size_t k;
    if (!v || v->kind != TGL_V_BYTES || !v->nbytes || v->nbytes > 32)
        return 0;
    for (k = 0; k < v->nbytes; k++) {
        uint8_t c = v->bytes[k];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_'))
            return 0;
    }
    return 1;
}

static void add_bot(tgl_bots_state *st, const tgl_value *info, int64_t bot, const char *suffix)
{
    const tgl_value *cmds = tgl_get(info, "commands");
    size_t i, n = items(cmds, TGL_BOT_CMDS_MAX);
    for (i = 0; i < n && st->ncmds < TGL_BOT_CMDS_MAX; i++) {
        const tgl_value *c = cmds->items[i];
        tgl_bot_command *o = &st->cmds[st->ncmds];
        char *d;
        if (!command_ok(tgl_get(c, "command")))
            continue;
        memset(o, 0, sizeof *o);
        o->bot = bot;
        text(o->command, sizeof o->command, tgl_get(c, "command"));
        text(o->description, sizeof o->description, tgl_get(c, "description"));
        for (d = o->description; *d; d++)
            if ((uint8_t)*d < 32)
                *d = ' ';
        strcpy(o->suffix, suffix);
        st->ncmds++;
    }
}

int tgl_chats_bot_commands_load(tgl_chats *s, tgl_peer p)
{
    tgl_bots_state *st;
    tgl_value *q, *res = NULL;
    const tgl_value *users, *list, *one;
    char suffix[34];
    size_t i, n, bots = 0;
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    st = tgl_chats_x_bots_state(s);
    if (st->loaded && same_peer(st->chat, p))
        return TGL_OK;
    if (p.type == TGL_PEER_USER) {
        tgl_value *iu = tgl_chats_x_input_user(s, p.id);
        if (!iu)
            return TGL_ERR_ARG;
        q = with(obj(s, "users.getFullUser"), "id", iu);
    } else if (p.type == TGL_PEER_GROUP) {
        q = with(obj(s, "messages.getFullChat"), "chat_id", tgl_v_int(p.id));
    } else {
        tgl_value *ic = tgl_chats_x_input_channel(s, p);
        if (!ic)
            return TGL_ERR_ARG;
        q = with(obj(s, "channels.getFullChannel"), "channel", ic);
    }
    rc = tgl_chats_x_call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    tgl_bots_state_clear(st);
    if (!(st->cmds = (tgl_bot_command *)calloc(TGL_BOT_CMDS_MAX, sizeof *st->cmds))) {
        tgl_value_free(res);
        return TGL_ERR_MEM;
    }
    st->chat = p;
    st->loaded = 1;
    users = tgl_get(res, "users");
    tgl_chats_x_merge_users(s, users);
    if (p.type == TGL_PEER_USER) {
        if ((one = tgl_get(res, "full_user.bot_info")) != NULL)
            add_bot(st, one, p.id, "");
    } else {
        list = tgl_get(res, "full_chat.bot_info");
        n = items(list, 64);
        for (i = 0; i < n; i++)
            if (tgl_get(list->items[i], "commands"))
                bots++;
        for (i = 0; i < n; i++) {
            const tgl_value *id = tgl_get(list->items[i], "user_id");
            if (!id || id->i <= 0)
                continue;
            suffix[0] = 0;
            if (bots > 1)
                suffix_of(users, id->i, suffix);
            add_bot(st, list->items[i], id->i, suffix);
        }
    }
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_bot_commands(const tgl_chats *s, tgl_peer p, tgl_bot_command *out, int max)
{
    const tgl_bots_state *st;
    int i;
    if (!s)
        return -1;
    st = tgl_chats_x_bots_state((tgl_chats *)s);
    if (!st->loaded || !same_peer(st->chat, p))
        return -1;
    for (i = 0; out && i < st->ncmds && i < max; i++)
        out[i] = st->cmds[i];
    return st->ncmds;
}

const char *tgl_chats_bot_username(const tgl_chats *s, int64_t bot_id) { return tgl_chats_x_username(s, bot_id); }
