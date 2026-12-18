/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Internal door of the chat store for tgl_book.c (address book sync). Not for the UI.
 * Why a door and not a copy: the book must merge users and contact flags through the SAME store the UI reads, and its
 * RPC errors must NOT arm the store's global flood timer (a long FLOOD_WAIT on contacts must not freeze chat sync). Client thread only, like the rest of the chat store. */
#ifndef TGL_CHATS_INT_H
#define TGL_CHATS_INT_H
#include "tgl_chats.h"
tgl_client *tgl_chats_x_client(const tgl_chats *s);
/* Like tgl_client_call (consumes q) but without the flood timer; TGL_ERR_LOGGED_OUT clears the store. */
int tgl_chats_x_call(tgl_chats *s, tgl_value *q, tgl_value **out);
void tgl_chats_x_merge_users(tgl_chats *s, const tgl_value *users);      /* Vector<User> from a server answer */
int tgl_chats_x_is_contact(const tgl_chats *s, int64_t user_id);          /* as the store knows it now */
void tgl_chats_x_set_contact(tgl_chats *s, int64_t user_id, int on);
#endif
