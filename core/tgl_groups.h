/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Groups and channels on top of the chat store: create, manage, invite links, join and leave, unread mentions.
 *
 * Stateless: everything lives in the tgl_chats store (or in the caller's buffers); access hashes never leave it. Client
 * thread only, like the store. Every function marked [net] blocks like tgl_client_call and returns its error codes (the
 * server's text is in tgl_client_last_rpc_error); errors never arm the store's flood timer. A request that changes
 * something is never repeated here. Rights are checked before asking; the server has the last word. */
#ifndef TGL_GROUPS_H
#define TGL_GROUPS_H
#include "tgl_chats.h"

#define TGL_GROUPS_MAX_PICK     200              /* people in one create / add */
#define TGL_GROUPS_PAGE         50               /* members per page */
#define TGL_GROUPS_MAX_PHOTO    (10 << 20)
#define TGL_GROUPS_BAD_NAME     (-60)            /* a public link name that cannot exist */
#define TGL_GROUPS_REQUESTED    (-61)            /* joining needs an administrator: the request was sent */
#define TGL_GROUPS_UNSUPPORTED  (-62)            /* the server wants a web page to join: not supported */

/* Administrator rights, in the order of TGL_ADM_NAMES (tgl_chats_int.h). */
enum { TGL_ADM_CHANGE_INFO = 1, TGL_ADM_POST = 2, TGL_ADM_EDIT_MSGS = 4, TGL_ADM_DELETE_MSGS = 8, TGL_ADM_BAN = 16,
       TGL_ADM_INVITE = 32, TGL_ADM_PIN = 64, TGL_ADM_ADD_ADMINS = 128 };

/* What we may do with a group or channel. migrated: a basic group that became a supergroup: follow that peer. */
typedef struct {
    int broadcast, megagroup, member, creator, admin;
    int can_edit_info, can_add, can_remove, can_promote, can_invite /* the invite link */, can_delete, can_leave, can_list;
    unsigned adm;                                /* our TGL_ADM_* */
    tgl_peer migrated;
    int is_public;
} tgl_group_rights;
/* 1 if p is a group or channel the store knows. No network. */
int tgl_groups_rights(const tgl_chats *s, tgl_peer p, tgl_group_rights *out);

/* [net] messages.createChat. missing: ids of the people the server did not add (their privacy settings), *nmissing of them. */
int tgl_groups_create(tgl_chats *s, const char *title, const int64_t *users, size_t n, tgl_peer *out, int64_t *missing,
                      size_t *nmissing);
/* [net] channels.createChannel (broadcast). */
int tgl_groups_create_channel(tgl_chats *s, const char *title, const char *about, tgl_peer *out);
/* [net] channels.checkUsername; p may be TGL_PEER_NONE (not created yet). *available 0 = taken. */
int tgl_groups_check_username(tgl_chats *s, tgl_peer p, const char *name, int *available);
int tgl_groups_set_username(tgl_chats *s, tgl_peer p, const char *name);          /* [net] makes a channel public */

int tgl_groups_set_title(tgl_chats *s, tgl_peer p, const char *title);            /* [net] */
int tgl_groups_set_about(tgl_chats *s, tgl_peer p, const char *about);            /* [net] messages.editChatAbout */
/* [net] Uploads the JPEG (metadata stripped first) and sets it as the picture. */
int tgl_groups_set_photo(tgl_chats *s, tgl_peer p, const uint8_t *jpeg, size_t len);

/* [net] Adds people; missing as for create. Basic groups take one request per person and stop at the first error. */
int tgl_groups_add(tgl_chats *s, tgl_peer p, const int64_t *users, size_t n, int64_t *missing, size_t *nmissing);

enum { TGL_MEMBER = 0, TGL_MEMBER_ADMIN, TGL_MEMBER_CREATOR };
typedef struct {
    int64_t user_id;
    int role, is_self, can_edit;                 /* can_edit: we may change this administrator's rights or remove them */
    unsigned adm;
    char name[128];
} tgl_member;
/* [net] A page of members from `offset`, filtered by query ("" = all). out takes at most TGL_GROUPS_PAGE entries; *next is the
 * offset of the following page, *more 0 = this was the last one, *total as the server counts. */
int tgl_groups_members(tgl_chats *s, tgl_peer p, const char *query, int offset, tgl_member *out, size_t *n, int *next,
                       int *more, int *total);
/* [net] Removes somebody. In supergroups and channels the person is banned and unbanned at once, so that they can be added back. */
int tgl_groups_remove(tgl_chats *s, tgl_peer p, int64_t user_id);
/* [net] adm = 0 takes the administrator role away. Basic groups know only admin or not. */
int tgl_groups_set_admin(tgl_chats *s, tgl_peer p, int64_t user_id, unsigned adm);
/* [net] Leaves; the chat goes from the list. The basic-group history is deleted for us too. */
int tgl_groups_leave(tgl_chats *s, tgl_peer p);
int tgl_groups_delete(tgl_chats *s, tgl_peer p);                                  /* [net] owner only, for everyone */

/* ---- invite links ---- */
/* [net] The main link: what the full profile said, else a new one (messages.exportChatInvite). */
int tgl_groups_invite_link(tgl_chats *s, tgl_peer p, char *out, size_t cap);
/* [net] Revokes `link` and puts its replacement in out. */
int tgl_groups_invite_revoke(tgl_chats *s, tgl_peer p, const char *link, char *out, size_t cap);
/* 1 and the hash when url is an invite link (t.me/+x, t.me/joinchat/x, tg://join?invite=x). Pure. */
int tgl_groups_parse_invite(const char *url, char *hash, size_t cap);
typedef struct {
    int already;                                 /* 1: we are in; peer is set */
    tgl_peer peer;
    int broadcast, request_needed, members;
    int64_t photo_id;                            /* 0 = none; download it as a profile picture of photo_key */
    tgl_peer photo_key;
    char title[256];
} tgl_invite_info;
int tgl_groups_check_invite(tgl_chats *s, const char *hash, tgl_invite_info *out);  /* [net] messages.checkChatInvite */
int tgl_groups_import_invite(tgl_chats *s, const char *hash, tgl_peer *out);        /* [net] only after the user confirmed */
int tgl_groups_join(tgl_chats *s, tgl_peer p);                                      /* [net] channels.joinChannel */
/* [net] Sends text (an invite link) to any known chat we can write to. */
int tgl_groups_send_text(tgl_chats *s, tgl_peer to, const char *text);

/* ---- unread mentions ---- */
/* [net] The oldest unread message that mentions us (messages.getUnreadMentions); *msg_id 0 = none left (the badge clears). */
int tgl_groups_next_mention(tgl_chats *s, tgl_peer p, int *msg_id);
int tgl_groups_mention_read(tgl_chats *s, tgl_peer p, int msg_id);                  /* [net] readMessageContents */
int tgl_groups_mentions_clear(tgl_chats *s, tgl_peer p);                            /* [net] messages.readMentions */

#endif
