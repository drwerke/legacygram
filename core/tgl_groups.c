/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_groups.h"
#include "tgl_chats_int.h"
#include "tgl_common.h"
#include "tgl_crypto.h"
#include "tgl_jpeg.h"
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UP_PART (32 << 10)

size_t tgl_client_copy_utf8(char *dst, size_t cap, const uint8_t *src, size_t n);   /* tgl_client.c (internal) */

/* ------------------------------------------------------------------ small helpers */

static const tgl_value *get(const tgl_value *o, const char *path) { return tgl_get(o, path); }
static const char *vname(const tgl_value *o) { return o && o->kind == TGL_V_OBJECT && o->name ? o->name : ""; }
static int is(const tgl_value *o, const char *name) { return strcmp(vname(o), name) == 0; }
static int flag(const tgl_value *o, const char *path) { const tgl_value *v = get(o, path); return v && v->i != 0; }
static int64_t num(const tgl_value *o, const char *path) { const tgl_value *v = get(o, path); return v && v->kind != TGL_V_BYTES ? v->i : 0; }
static size_t count(const tgl_value *v, size_t cap) { return v && v->kind == TGL_V_VECTOR ? (v->count < cap ? v->count : cap) : 0; }

static void str(char *dst, size_t cap, const tgl_value *v)
{
    if (v && v->kind == TGL_V_BYTES)
        tgl_client_copy_utf8(dst, cap, v->bytes, v->nbytes);
    else if (cap)
        dst[0] = 0;
}

/* A constructor or method with the given fields (NULL-terminated name/value pairs); a NULL value fails the whole object. */
static tgl_value *obj(const tgl_chats *s, const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(tgl_client_schema(tgl_chats_x_client(s)), name);
    int bad = o == NULL;
    const char *k;
    va_start(ap, name);
    while ((k = va_arg(ap, const char *)) != NULL) {
        tgl_value *v = va_arg(ap, tgl_value *);
        if (bad)
            tgl_value_free(v);
        else if (!v || tgl_v_set(o, k, v) != TGL_OK)
            bad = 1;
    }
    va_end(ap);
    if (bad) {
        tgl_value_free(o);
        return NULL;
    }
    return o;
}
#define END ((const char *)0)

static int call(tgl_chats *s, tgl_value *q, tgl_value **out)
{
    *out = NULL;
    return q ? tgl_chats_x_call(s, q, out) : TGL_ERR_MEM;
}

/* A request whose answer is Updates: applied like live ones. */
static int call_updates(tgl_chats *s, tgl_value *q)
{
    tgl_value *res;
    int rc = call(s, q, &res);
    if (rc == TGL_OK)
        tgl_chats_x_apply(s, res);
    tgl_value_free(res);
    return rc;
}

static int call_bool(tgl_chats *s, tgl_value *q)
{
    tgl_value *res;
    int rc = call(s, q, &res);
    if (rc == TGL_OK && !(res && res->kind == TGL_V_BOOL && res->i))
        rc = TGL_ERR_PROTO;
    tgl_value_free(res);
    return rc;
}

static int rpc_is(const tgl_chats *s, const char *what)
{
    const tgl_rpc_error *e = tgl_client_last_rpc_error(tgl_chats_x_client(s));
    return e && strcmp(e->message, what) == 0;
}

static tgl_value *ipeer(const tgl_chats *s, tgl_peer p) { return tgl_chats_x_input_peer(s, p); }
static tgl_value *ichan(const tgl_chats *s, tgl_peer p)
{
    return p.type == TGL_PEER_CHANNEL ? tgl_chats_x_input_channel(s, p) : NULL;
}

static tgl_value *iusers(const tgl_chats *s, const int64_t *ids, size_t n)
{
    tgl_value *v = tgl_v_vector();
    size_t i;
    for (i = 0; v && i < n; i++)
        if (tgl_v_push(v, tgl_chats_x_input_user(s, ids[i])) != TGL_OK) {
            tgl_value_free(v);
            v = NULL;
        }
    return v;
}

/* ------------------------------------------------------------------ rights */

int tgl_groups_rights(const tgl_chats *s, tgl_peer p, tgl_group_rights *o)
{
    tgl_x_group g;
    int basic, owner;
    if (!o || !tgl_chats_x_group(s, p, &g))
        return 0;
    memset(o, 0, sizeof *o);
    basic = p.type == TGL_PEER_GROUP;
    o->broadcast = g.broadcast;
    o->megagroup = g.megagroup;
    o->creator = g.creator;
    o->admin = g.admin;
    o->adm = g.adm;
    o->is_public = g.username[0] != 0;
    if (g.migrated > 0) {
        o->migrated.type = TGL_PEER_CHANNEL;
        o->migrated.id = g.migrated;
    }
    o->member = !g.left && !g.forbidden && !g.deactivated;
    if (!o->member)
        return 1;
    owner = g.creator;
    o->can_edit_info = owner || (g.adm & TGL_ADM_CHANGE_INFO) != 0 || (!g.broadcast && !g.def_no_info);
    o->can_add = owner || (g.adm & TGL_ADM_INVITE) != 0 || (!g.broadcast && !g.def_no_invite);
    o->can_invite = owner || (g.adm & TGL_ADM_INVITE) != 0;
    o->can_remove = owner || (g.adm & TGL_ADM_BAN) != 0;
    o->can_promote = owner || (!basic && (g.adm & TGL_ADM_ADD_ADMINS) != 0);
    o->can_delete = owner;
    o->can_leave = basic || !owner;              /* the owner of a channel deletes it (the server refuses to let them leave) */
    o->can_list = !g.broadcast || owner || g.admin;
    return 1;
}

/* ------------------------------------------------------------------ create */

static void read_missing(const tgl_value *res, int64_t *missing, size_t *nmissing)
{
    const tgl_value *m = get(res, "missing_invitees");
    size_t i, n = count(m, TGL_GROUPS_MAX_PICK), k = 0;
    for (i = 0; i < n; i++)
        if (num(m->items[i], "user_id") > 0) {
            if (missing)
                missing[*nmissing + k] = num(m->items[i], "user_id");
            k++;
        }
    *nmissing += k;
}

/* The id of the first chat of `type` ("chat" or "channel") in an Updates answer. */
static int64_t first_chat(const tgl_value *updates, const char *type)
{
    const tgl_value *c = get(updates, "chats");
    size_t i, n = count(c, 64);
    for (i = 0; i < n; i++)
        if (is(c->items[i], type))
            return num(c->items[i], "id");
    return 0;
}

int tgl_groups_create(tgl_chats *s, const char *title, const int64_t *users, size_t n, tgl_peer *out, int64_t *missing,
                      size_t *nmissing)
{
    tgl_value *res;
    const tgl_value *up;
    int64_t id;
    int rc;
    if (!s || !title || !title[0] || !out || !nmissing || n > TGL_GROUPS_MAX_PICK || (n && !users))
        return TGL_ERR_ARG;
    out->type = TGL_PEER_NONE; out->id = 0;
    *nmissing = 0;
    rc = call(s, obj(s, "messages.createChat", "users", iusers(s, users, n), "title", tgl_v_str(title), END), &res);
    if (rc != TGL_OK)
        return rc;
    up = get(res, "updates");
    id = first_chat(up, "chat");
    if (!is(res, "messages.invitedUsers") || id <= 0) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    tgl_chats_x_apply(s, up);
    read_missing(res, missing, nmissing);
    out->type = TGL_PEER_GROUP;
    out->id = id;
    tgl_chats_x_reload(s, *out);
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_groups_create_channel(tgl_chats *s, const char *title, const char *about, tgl_peer *out)
{
    tgl_value *res;
    int64_t id;
    int rc;
    if (!s || !title || !title[0] || !out)
        return TGL_ERR_ARG;
    out->type = TGL_PEER_NONE; out->id = 0;
    rc = call(s, obj(s, "channels.createChannel", "broadcast", tgl_v_bool(1), "title", tgl_v_str(title),
                     "about", tgl_v_str(about ? about : ""), END), &res);
    if (rc != TGL_OK)
        return rc;
    id = first_chat(res, "channel");
    if (id <= 0) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    tgl_chats_x_apply(s, res);
    out->type = TGL_PEER_CHANNEL;
    out->id = id;
    tgl_chats_x_set_profile(s, *out, about ? about : "", NULL);
    tgl_chats_x_reload(s, *out);
    tgl_value_free(res);
    return TGL_OK;
}

/* Telegram's public names: 5 to 32 letters, digits or underscores, starting with a letter. */
static int name_ok(const char *u)
{
    size_t i, n = u ? strlen(u) : 0;
    if (n < 5 || n > 32 || !((u[0] >= 'a' && u[0] <= 'z') || (u[0] >= 'A' && u[0] <= 'Z')))
        return 0;
    for (i = 1; i < n; i++)
        if (!((u[i] >= 'a' && u[i] <= 'z') || (u[i] >= 'A' && u[i] <= 'Z') || (u[i] >= '0' && u[i] <= '9') || u[i] == '_'))
            return 0;
    return 1;
}

int tgl_groups_check_username(tgl_chats *s, tgl_peer p, const char *name, int *available)
{
    tgl_value *res, *ch;
    int rc;
    if (!s || !available)
        return TGL_ERR_ARG;
    *available = 0;
    if (!name_ok(name))
        return TGL_GROUPS_BAD_NAME;
    ch = p.type == TGL_PEER_NONE ? obj(s, "inputChannelEmpty", END) : ichan(s, p);
    rc = call(s, obj(s, "channels.checkUsername", "channel", ch, "username", tgl_v_str(name), END), &res);
    if (rc == TGL_ERR_RPC && rpc_is(s, "USERNAME_INVALID"))
        return TGL_GROUPS_BAD_NAME;
    if (rc != TGL_OK)
        return rc;
    *available = res && res->kind == TGL_V_BOOL && res->i != 0;
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_groups_set_username(tgl_chats *s, tgl_peer p, const char *name)
{
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    if (!name || (name[0] && !name_ok(name)))   /* "" removes the public name: the chat becomes private */
        return TGL_GROUPS_BAD_NAME;
    rc = call_bool(s, obj(s, "channels.updateUsername", "channel", ichan(s, p), "username", tgl_v_str(name), END));
    if (rc == TGL_OK)
        tgl_chats_x_reload(s, p);
    return rc;
}

/* ------------------------------------------------------------------ name, description, picture */

int tgl_groups_set_title(tgl_chats *s, tgl_peer p, const char *title)
{
    tgl_value *q;
    int rc;
    if (!s || !title || !title[0])
        return TGL_ERR_ARG;
    q = p.type == TGL_PEER_GROUP ? obj(s, "messages.editChatTitle", "chat_id", tgl_v_int(p.id), "title", tgl_v_str(title), END)
                                 : obj(s, "channels.editTitle", "channel", ichan(s, p), "title", tgl_v_str(title), END);
    rc = call_updates(s, q);
    return rc == TGL_ERR_RPC && rpc_is(s, "CHAT_NOT_MODIFIED") ? TGL_OK : rc;
}

int tgl_groups_set_about(tgl_chats *s, tgl_peer p, const char *about)
{
    int rc;
    if (!s || !about)
        return TGL_ERR_ARG;
    rc = call_bool(s, obj(s, "messages.editChatAbout", "peer", ipeer(s, p), "about", tgl_v_str(about), END));
    if (rc == TGL_ERR_RPC && rpc_is(s, "CHAT_ABOUT_NOT_MODIFIED"))
        rc = TGL_OK;
    if (rc == TGL_OK)
        tgl_chats_x_set_profile(s, p, about, NULL);
    return rc;
}

int tgl_groups_set_photo(tgl_chats *s, tgl_peer p, const uint8_t *jpeg, size_t len)
{
    uint8_t *clean = NULL;
    size_t n = 0, off;
    int64_t fid = 0;
    int parts, i, rc = TGL_OK, w = 0, h = 0;
    tgl_value *q, *photo;
    if (!s || !jpeg || len == 0 || len > TGL_GROUPS_MAX_PHOTO || (p.type != TGL_PEER_GROUP && p.type != TGL_PEER_CHANNEL))
        return TGL_ERR_ARG;
    rc = tgl_jpeg_sanitize(jpeg, len, &clean, &n, &w, &h);     /* no EXIF or GPS ever leaves the device */
    if (rc != TGL_OK)
        return rc;
    while (fid == 0)
        if (tgl_random(&fid, sizeof fid) != TGL_OK) {
            free(clean);
            return TGL_ERR_CRYPTO;
        }
    parts = (int)((n + UP_PART - 1) / UP_PART);
    for (i = 0, off = 0; rc == TGL_OK && i < parts; i++, off += UP_PART)
        rc = call_bool(s, obj(s, "upload.saveFilePart", "file_id", tgl_v_int(fid), "file_part", tgl_v_int(i),
                              "bytes", tgl_v_bytes(clean + off, n - off < UP_PART ? n - off : UP_PART), END));
    tgl_wipe(clean, n);
    free(clean);
    if (rc != TGL_OK)
        return rc;
    photo = obj(s, "inputChatUploadedPhoto", "file", obj(s, "inputFile", "id", tgl_v_int(fid), "parts", tgl_v_int(parts),
                "name", tgl_v_str("photo.jpg"), "md5_checksum", tgl_v_str(""), END), END);
    q = p.type == TGL_PEER_GROUP ? obj(s, "messages.editChatPhoto", "chat_id", tgl_v_int(p.id), "photo", photo, END)
                                 : obj(s, "channels.editPhoto", "channel", ichan(s, p), "photo", photo, END);
    return call_updates(s, q);
}

/* ------------------------------------------------------------------ members */

int tgl_groups_add(tgl_chats *s, tgl_peer p, const int64_t *users, size_t n, int64_t *missing, size_t *nmissing)
{
    tgl_value *res;
    size_t i;
    int rc;
    if (!s || !users || !n || n > TGL_GROUPS_MAX_PICK || !nmissing)
        return TGL_ERR_ARG;
    *nmissing = 0;
    if (p.type == TGL_PEER_CHANNEL) {
        rc = call(s, obj(s, "channels.inviteToChannel", "channel", ichan(s, p), "users", iusers(s, users, n), END), &res);
        if (rc != TGL_OK)
            return rc;
        tgl_chats_x_apply(s, get(res, "updates"));
        read_missing(res, missing, nmissing);
        tgl_value_free(res);
        return TGL_OK;
    }
    if (p.type != TGL_PEER_GROUP)
        return TGL_ERR_ARG;
    for (i = 0; i < n; i++) {
        rc = call(s, obj(s, "messages.addChatUser", "chat_id", tgl_v_int(p.id), "user_id", tgl_chats_x_input_user(s, users[i]),
                         "fwd_limit", tgl_v_int(50), END), &res);
        if (rc == TGL_ERR_RPC && (rpc_is(s, "USER_PRIVACY_RESTRICTED") || rpc_is(s, "USER_NOT_MUTUAL_CONTACT"))) {
            if (missing)
                missing[*nmissing] = users[i];
            (*nmissing)++;
            continue;
        }
        if (rc == TGL_ERR_RPC && rpc_is(s, "USER_ALREADY_PARTICIPANT"))
            continue;
        if (rc != TGL_OK)
            return rc;
        tgl_chats_x_apply(s, get(res, "updates"));
        read_missing(res, missing, nmissing);
        tgl_value_free(res);
    }
    return TGL_OK;
}

static void member_name(const tgl_chats *s, int64_t id, char *out, size_t cap)
{
    tgl_user_view u;
    char full[256];
    out[0] = 0;
    if (!tgl_chats_user_find(s, id, &u) || u.is_deleted)
        return;
    snprintf(full, sizeof full, "%s%s%s", u.first_name, u.first_name[0] && u.last_name[0] ? " " : "", u.last_name);
    if (!full[0])
        snprintf(full, sizeof full, "%s", u.username);
    tgl_client_copy_utf8(out, cap, (const uint8_t *)full, strlen(full));
}

static unsigned adm_of(const tgl_value *rights)
{
    static const char *const names[] = { TGL_ADM_NAMES };
    unsigned a = 0, i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (rights && flag(rights, names[i]))
            a |= 1u << i;
    return a;
}

/* One ChatParticipant / ChannelParticipant. 0: not a member (left or banned) or unusable. */
static int read_member(const tgl_chats *s, const tgl_value *v, int owner, tgl_member *m)
{
    const char *n = vname(v);
    memset(m, 0, sizeof *m);
    m->user_id = num(v, "user_id");
    if (m->user_id <= 0 || strstr(n, "Banned") || strstr(n, "Left"))
        return 0;
    if (strstr(n, "Creator")) {
        m->role = TGL_MEMBER_CREATOR;
        m->adm = adm_of(get(v, "admin_rights"));
    } else if (strstr(n, "Admin")) {
        m->role = TGL_MEMBER_ADMIN;
        m->adm = adm_of(get(v, "admin_rights"));
        /* basic groups: only the owner changes administrators */
        m->can_edit = owner || flag(v, "can_edit");
    }
    m->is_self = m->user_id == tgl_chats_x_self(s);
    member_name(s, m->user_id, m->name, sizeof m->name);
    return 1;
}

/* Case-insensitive for ASCII; other letters must match as typed (the whole list of a basic group is local). */
static int contains(const char *hay, const char *needle)
{
    size_t n = strlen(needle), i;
    for (; *hay; hay++) {
        for (i = 0; i < n; i++) {
            unsigned char a = (unsigned char)hay[i], b = (unsigned char)needle[i];
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + 32);
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + 32);
            if (!a || a != b)
                break;
        }
        if (i == n)
            return 1;
    }
    return n == 0;
}

int tgl_groups_members(tgl_chats *s, tgl_peer p, const char *query, int offset, tgl_member *out, size_t *n, int *next,
                       int *more, int *total)
{
    tgl_value *res, *filter;
    const tgl_value *v;
    tgl_x_group g;
    size_t i, k;
    int rc;
    if (!s || !out || !n || !next || !more || !total || offset < 0 || !tgl_chats_x_group(s, p, &g))
        return TGL_ERR_ARG;
    *n = 0; *next = offset; *more = 0; *total = 0;
    if (!query)
        query = "";
    if (p.type == TGL_PEER_GROUP) {
        int seen = 0;
        rc = call(s, obj(s, "messages.getFullChat", "chat_id", tgl_v_int(p.id), END), &res);
        if (rc != TGL_OK)
            return rc;
        v = get(res, "full_chat.participants.participants");
        if (!is(res, "messages.chatFull") || !v) {
            tgl_value_free(res);
            return TGL_ERR_PROTO;
        }
        tgl_chats_x_merge(s, get(res, "users"), get(res, "chats"));
        (void)tgl_chats_x_group(s, p, &g);
        k = count(v, 10000);
        for (i = 0; i < k; i++) {
            tgl_member m;
            if (!read_member(s, v->items[i], g.creator, &m) || (query[0] && !contains(m.name, query)))
                continue;
            if (seen++ < offset)
                continue;
            if (*n < TGL_GROUPS_PAGE)
                out[(*n)++] = m;
        }
        *total = seen;
        *next = offset + (int)*n;
        *more = *next < seen;
        tgl_value_free(res);
        return TGL_OK;
    }
    filter = query[0] ? obj(s, "channelParticipantsSearch", "q", tgl_v_str(query), END)
                      : obj(s, "channelParticipantsRecent", END);
    rc = call(s, obj(s, "channels.getParticipants", "channel", ichan(s, p), "filter", filter, "offset", tgl_v_int(offset),
                     "limit", tgl_v_int(TGL_GROUPS_PAGE), "hash", tgl_v_int(0), END), &res);
    if (rc != TGL_OK)
        return rc;
    v = get(res, "participants");
    if (!is(res, "channels.channelParticipants") || !v) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    tgl_chats_x_merge(s, get(res, "users"), get(res, "chats"));
    (void)tgl_chats_x_group(s, p, &g);
    k = count(v, TGL_GROUPS_PAGE);
    for (i = 0; i < k; i++)
        if (read_member(s, v->items[i], g.creator, &out[*n]))
            (*n)++;
    *total = (int)num(res, "count");
    *next = offset + (int)k;
    *more = k > 0 && *next < *total;
    tgl_value_free(res);
    return TGL_OK;
}

/* participant: the InputPeer of the user; rights: banned flags (view = 0 lifts everything). */
static int edit_banned(tgl_chats *s, tgl_peer p, tgl_peer user, int view)
{
    tgl_value *r = obj(s, "chatBannedRights", "until_date", tgl_v_int(0), END);
    if (r && view && tgl_v_set(r, "view_messages", tgl_v_bool(1)) != TGL_OK) {
        tgl_value_free(r);
        r = NULL;
    }
    return call_updates(s, obj(s, "channels.editBanned", "channel", ichan(s, p), "participant", ipeer(s, user),
                               "banned_rights", r, END));
}

int tgl_groups_remove(tgl_chats *s, tgl_peer p, int64_t user_id)
{
    tgl_peer u;
    int rc;
    u.type = TGL_PEER_USER;
    u.id = user_id;
    if (!s || user_id <= 0 || user_id == tgl_chats_x_self(s))
        return TGL_ERR_ARG;
    if (p.type == TGL_PEER_GROUP)
        return call_updates(s, obj(s, "messages.deleteChatUser", "chat_id", tgl_v_int(p.id),
                                   "user_id", tgl_chats_x_input_user(s, user_id), END));
    rc = edit_banned(s, p, u, 1);
    if (rc == TGL_OK)
        rc = edit_banned(s, p, u, 0);            /* removed, not banned forever: there is no unban screen */
    return rc;
}

int tgl_groups_set_admin(tgl_chats *s, tgl_peer p, int64_t user_id, unsigned adm)
{
    static const char *const names[] = { TGL_ADM_NAMES };
    tgl_value *r;
    unsigned i;
    if (!s || user_id <= 0)
        return TGL_ERR_ARG;
    if (p.type == TGL_PEER_GROUP)
        return call_bool(s, obj(s, "messages.editChatAdmin", "chat_id", tgl_v_int(p.id),
                                "user_id", tgl_chats_x_input_user(s, user_id), "is_admin", tgl_v_bool(adm != 0), END));
    r = obj(s, "chatAdminRights", END);
    for (i = 0; r && i < sizeof names / sizeof names[0]; i++)
        if ((adm & (1u << i)) && tgl_v_set(r, names[i], tgl_v_bool(1)) != TGL_OK) {
            tgl_value_free(r);
            r = NULL;
        }
    return call_updates(s, obj(s, "channels.editAdmin", "channel", ichan(s, p), "user_id", tgl_chats_x_input_user(s, user_id),
                               "admin_rights", r, END));
}

int tgl_groups_leave(tgl_chats *s, tgl_peer p)
{
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    if (p.type == TGL_PEER_CHANNEL) {
        rc = call_updates(s, obj(s, "channels.leaveChannel", "channel", ichan(s, p), END));
    } else if (p.type == TGL_PEER_GROUP) {
        rc = call_updates(s, obj(s, "messages.deleteChatUser", "chat_id", tgl_v_int(p.id),
                                 "user_id", obj(s, "inputUserSelf", END), END));
        if (rc == TGL_OK) {                      /* otherwise the chat stays in the list on every device; best effort */
            tgl_value *res;
            (void)call(s, obj(s, "messages.deleteHistory", "peer", ipeer(s, p), "max_id", tgl_v_int(0), END), &res);
            tgl_value_free(res);
        }
    } else {
        return TGL_ERR_ARG;
    }
    if (rc == TGL_OK)
        tgl_chats_x_forget_dialog(s, p, 1);
    return rc;
}

int tgl_groups_delete(tgl_chats *s, tgl_peer p)
{
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    if (p.type == TGL_PEER_CHANNEL)
        rc = call_updates(s, obj(s, "channels.deleteChannel", "channel", ichan(s, p), END));
    else if (p.type == TGL_PEER_GROUP)
        rc = call_bool(s, obj(s, "messages.deleteChat", "chat_id", tgl_v_int(p.id), END));
    else
        return TGL_ERR_ARG;
    if (rc == TGL_OK)
        tgl_chats_x_forget_dialog(s, p, 1);
    return rc;
}

/* ------------------------------------------------------------------ invite links */

static int export_link(tgl_chats *s, tgl_peer p, char *out, size_t cap)
{
    tgl_value *res;
    int rc = call(s, obj(s, "messages.exportChatInvite", "peer", ipeer(s, p), END), &res);
    if (rc != TGL_OK)
        return rc;
    str(out, cap, is(res, "chatInviteExported") ? get(res, "link") : NULL);
    tgl_value_free(res);
    if (!out[0])
        return TGL_ERR_PROTO;
    tgl_chats_x_set_profile(s, p, NULL, out);
    return TGL_OK;
}

int tgl_groups_invite_link(tgl_chats *s, tgl_peer p, char *out, size_t cap)
{
    tgl_x_group g;
    if (!s || !out || cap < 64 || !tgl_chats_x_group(s, p, &g))
        return TGL_ERR_ARG;
    if (g.invite[0]) {
        tgl_client_copy_utf8(out, cap, (const uint8_t *)g.invite, strlen(g.invite));
        return TGL_OK;
    }
    return export_link(s, p, out, cap);
}

int tgl_groups_invite_revoke(tgl_chats *s, tgl_peer p, const char *link, char *out, size_t cap)
{
    tgl_value *res;
    int rc;
    if (!s || !link || !link[0] || !out || cap < 64)
        return TGL_ERR_ARG;
    out[0] = 0;
    rc = call(s, obj(s, "messages.editExportedChatInvite", "revoked", tgl_v_bool(1), "peer", ipeer(s, p),
                     "link", tgl_v_str(link), END), &res);
    if (rc != TGL_OK)
        return rc;
    if (is(res, "messages.exportedChatInviteReplaced"))
        str(out, cap, get(res, "new_invite.link"));
    tgl_value_free(res);
    tgl_chats_x_set_profile(s, p, NULL, out);          /* the old one is gone whatever happens next */
    return out[0] ? TGL_OK : export_link(s, p, out, cap);
}

int tgl_groups_parse_invite(const char *url, char *hash, size_t cap)
{
    static const char *const hosts[] = { "t.me/", "telegram.me/", "telegram.dog/" };
    const char *p = url, *h = NULL;
    size_t i, n, digits = 0;
    if (!url || !hash || cap < 2)
        return 0;
    while (*p == ' ' || *p == '\n')
        p++;
    if (strncmp(p, "tg:", 3) == 0) {
        p += 3;
        if (strncmp(p, "//", 2) == 0)
            p += 2;
        if (strncmp(p, "join?invite=", 12) == 0)
            h = p + 12;
    } else {
        if (strncmp(p, "https://", 8) == 0)
            p += 8;
        else if (strncmp(p, "http://", 7) == 0)
            p += 7;
        for (i = 0; i < sizeof hosts / sizeof hosts[0]; i++)
            if (strncmp(p, hosts[i], strlen(hosts[i])) == 0) {
                p += strlen(hosts[i]);
                if (*p == '+')
                    h = p + 1;
                else if (strncmp(p, "%2B", 3) == 0 || strncmp(p, "%2b", 3) == 0)
                    h = p + 3;
                else if (strncmp(p, "joinchat/", 9) == 0)
                    h = p + 9;
                break;
            }
    }
    if (!h)
        return 0;
    for (n = 0; h[n] && h[n] != '/' && h[n] != '?' && h[n] != '#' && h[n] != '&' && h[n] != ' ' && h[n] != '\n'; n++) {
        char c = h[n];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
        if (c >= '0' && c <= '9')
            digits++;
    }
    if (n == 0 || n >= cap || n > 64 || digits == n)   /* t.me/+<digits> is a phone number */
        return 0;
    memcpy(hash, h, n);
    hash[n] = 0;
    return 1;
}

int tgl_groups_check_invite(tgl_chats *s, const char *hash, tgl_invite_info *out)
{
    tgl_value *res;
    const tgl_value *c;
    int rc;
    if (!s || !hash || !hash[0] || !out)
        return TGL_ERR_ARG;
    memset(out, 0, sizeof *out);
    rc = call(s, obj(s, "messages.checkChatInvite", "hash", tgl_v_str(hash), END), &res);
    if (rc != TGL_OK)
        return rc;
    if (is(res, "chatInviteAlready") || is(res, "chatInvitePeek")) {
        c = get(res, "chat");
        if (num(c, "id") <= 0 || !(is(c, "chat") || is(c, "channel"))) {
            tgl_value_free(res);
            return TGL_ERR_PROTO;
        }
        tgl_chats_x_merge_chat(s, c);
        out->peer.type = is(c, "chat") ? TGL_PEER_GROUP : TGL_PEER_CHANNEL;
        out->peer.id = num(c, "id");
        out->already = is(res, "chatInviteAlready");
        out->broadcast = flag(c, "broadcast");
        out->members = (int)num(c, "participants_count");
        str(out->title, sizeof out->title, get(c, "title"));
    } else if (is(res, "chatInvite")) {
        out->broadcast = flag(res, "broadcast");
        out->request_needed = flag(res, "request_needed");
        out->members = (int)num(res, "participants_count");
        str(out->title, sizeof out->title, get(res, "title"));
        c = get(res, "photo");
        if (is(c, "photo") && num(c, "id") != 0) {
            out->photo_id = num(c, "id");
            out->photo_key.type = TGL_PEER_CHANNEL;
            out->photo_key.id = INT64_MAX;       /* no real chat has it */
            tgl_chats_x_preview_photo(s, out->photo_key, c);
        }
    } else {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    tgl_value_free(res);
    return TGL_OK;
}

/* messages.ChatInviteJoinResult (and, for servers that still send it, plain Updates). */
static int joined(tgl_chats *s, tgl_value *res, tgl_peer *out)
{
    const tgl_value *up = is(res, "messages.chatInviteJoinResultOk") ? get(res, "updates") : NULL;
    int64_t id;
    if (is(res, "messages.chatInviteJoinResultWebView"))
        return TGL_GROUPS_UNSUPPORTED;
    if (!up)
        return TGL_ERR_PROTO;
    tgl_chats_x_apply(s, up);
    if (out) {
        if ((id = first_chat(up, "channel")) > 0)
            out->type = TGL_PEER_CHANNEL;
        else if ((id = first_chat(up, "chat")) > 0)
            out->type = TGL_PEER_GROUP;
        out->id = id;
        tgl_chats_x_reload(s, *out);
    }
    return TGL_OK;
}

int tgl_groups_import_invite(tgl_chats *s, const char *hash, tgl_peer *out)
{
    tgl_value *res;
    int rc;
    if (!s || !hash || !hash[0] || !out)
        return TGL_ERR_ARG;
    out->type = TGL_PEER_NONE; out->id = 0;
    rc = call(s, obj(s, "messages.importChatInvite", "hash", tgl_v_str(hash), END), &res);
    if (rc == TGL_ERR_RPC && rpc_is(s, "INVITE_REQUEST_SENT"))
        return TGL_GROUPS_REQUESTED;
    if (rc != TGL_OK)
        return rc;
    rc = joined(s, res, out);
    tgl_value_free(res);
    return rc;
}

int tgl_groups_join(tgl_chats *s, tgl_peer p)
{
    tgl_value *res;
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    rc = call(s, obj(s, "channels.joinChannel", "channel", ichan(s, p), END), &res);
    if (rc == TGL_ERR_RPC && rpc_is(s, "INVITE_REQUEST_SENT"))
        return TGL_GROUPS_REQUESTED;
    if (rc != TGL_OK)
        return rc;
    rc = joined(s, res, NULL);
    tgl_value_free(res);
    if (rc == TGL_OK)
        tgl_chats_x_reload(s, p);
    return rc;
}

int tgl_groups_send_text(tgl_chats *s, tgl_peer to, const char *text)
{
    int64_t rid = 0;
    int rc;
    if (!s || !text || !text[0])
        return TGL_ERR_ARG;
    while (rid == 0)
        if (tgl_random(&rid, sizeof rid) != TGL_OK)
            return TGL_ERR_CRYPTO;
    rc = call_updates(s, obj(s, "messages.sendMessage", "clear_draft", tgl_v_bool(1), "peer", ipeer(s, to), "message", tgl_v_str(text),
                             "random_id", tgl_v_int(rid), END));
    if (rc == TGL_OK)
        tgl_chats_x_reload(s, to);
    return rc;
}

/* ------------------------------------------------------------------ mentions */

int tgl_groups_next_mention(tgl_chats *s, tgl_peer p, int *msg_id)
{
    tgl_value *res;
    const tgl_value *m;
    size_t i, n;
    int rc, best = 0;
    if (!s || !msg_id)
        return TGL_ERR_ARG;
    *msg_id = 0;
    rc = call(s, obj(s, "messages.getUnreadMentions", "peer", ipeer(s, p), "offset_id", tgl_v_int(0), "add_offset", tgl_v_int(0),
                     "limit", tgl_v_int(100), "max_id", tgl_v_int(0), "min_id", tgl_v_int(0), END), &res);
    if (rc != TGL_OK)
        return rc;
    m = get(res, "messages");
    if (!m) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    tgl_chats_x_merge(s, get(res, "users"), get(res, "chats"));
    n = count(m, 100);
    for (i = 0; i < n; i++) {
        int64_t id = num(m->items[i], "id");
        if (id > 0 && id <= INT_MAX && (!best || id < best))
            best = (int)id;
    }
    tgl_value_free(res);
    *msg_id = best;
    if (!best)
        tgl_chats_x_add_mentions(s, p, -INT_MAX, 0);
    return TGL_OK;
}

/* Moves a pts box forward after a request of ours (an update that deletes nothing carries it). */
static void advance(tgl_chats *s, tgl_peer p, const tgl_value *res)
{
    int chan = p.type == TGL_PEER_CHANNEL;
    tgl_value *u = obj(s, chan ? "updateDeleteChannelMessages" : "updateDeleteMessages", "messages", tgl_v_vector(),
                       "pts", tgl_v_int(num(res, "pts")), "pts_count", tgl_v_int(num(res, "pts_count")), END);
    tgl_value *env;
    if (u && chan && tgl_v_set(u, "channel_id", tgl_v_int(p.id)) != TGL_OK) {
        tgl_value_free(u);
        u = NULL;
    }
    env = obj(s, "updateShort", "update", u, "date", tgl_v_int(0), END);
    tgl_chats_x_apply(s, env);
    tgl_value_free(env);
}

int tgl_groups_mention_read(tgl_chats *s, tgl_peer p, int msg_id)
{
    tgl_value *ids, *res;
    int rc;
    if (!s || msg_id <= 0)
        return TGL_ERR_ARG;
    ids = tgl_v_vector();
    if (!ids || tgl_v_push(ids, tgl_v_int(msg_id)) != TGL_OK) {
        tgl_value_free(ids);
        return TGL_ERR_MEM;
    }
    if (p.type == TGL_PEER_CHANNEL) {
        rc = call_bool(s, obj(s, "channels.readMessageContents", "channel", ichan(s, p), "id", ids, END));
    } else {
        rc = call(s, obj(s, "messages.readMessageContents", "id", ids, END), &res);
        if (rc == TGL_OK)
            advance(s, p, res);
        tgl_value_free(res);
    }
    if (rc == TGL_OK)
        tgl_chats_x_add_mentions(s, p, -1, msg_id);
    return rc;
}

int tgl_groups_mentions_clear(tgl_chats *s, tgl_peer p)
{
    tgl_value *res;
    int rc, rounds = 0, offset;
    if (!s)
        return TGL_ERR_ARG;
    do {                                         /* the server clears in slices: offset > 0 = ask again */
        rc = call(s, obj(s, "messages.readMentions", "peer", ipeer(s, p), END), &res);
        if (rc != TGL_OK)
            return rc;
        offset = (int)num(res, "offset");
        advance(s, p, res);
        tgl_value_free(res);
    } while (offset > 0 && ++rounds < 20);
    tgl_chats_x_add_mentions(s, p, -INT_MAX, 0);
    return TGL_OK;
}
