/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Comments and reply threads in the repl of tgl_login (used by tests/test_threads.py); included by tgl_login.c only.
 * t find TYPE ID MSGID | open | opened | read | poll | join | info TYPE ID MSGID | typing */
#include "tgl_chats_thread.h"

static tgl_thread g_thread;

static void thread_print(const char *tag, int rc, const tgl_thread *t)
{
    say("%s rc=%d group=%s:%lld root=%d post=%s:%lld postid=%d count=%d readmax=%d max=%d joined=%d can_write=%d must_join=%d", tag, rc,
        ptype_name(t->group.type), (long long)t->group.id, t->root, ptype_name(t->post_peer.type), (long long)t->post_peer.id,
        t->post_id, t->count, t->read_max, t->max, t->joined, t->can_write, t->must_join);
}

static void thread_cmd(tgl_chats *s, const char *line)
{
    char sub[16] = "", type[16] = "", id[32] = "";
    int msg = 0, rc;
    int n = sscanf(line, "%15s %15s %31s %d", sub, type, id, &msg);
    tgl_peer p;
    if (!strcmp(sub, "find") && n == 4 && parse_peer(type, id, &p)) {
        rc = tgl_chats_thread_find(s, p, msg, &g_thread);
        thread_print("TFIND", rc, &g_thread);
    } else if (!strcmp(sub, "open")) {
        say("TOPEN rc=%d", tgl_chats_thread_open(s, &g_thread));
    } else if (!strcmp(sub, "opened")) {
        tgl_thread t;
        rc = tgl_chats_thread_opened(s, &t);
        thread_print("TOPENED", rc, &t);
    } else if (!strcmp(sub, "read")) {
        say("TREAD rc=%d", tgl_chats_thread_read(s));
    } else if (!strcmp(sub, "poll")) {
        say("TPOLL rc=%d", tgl_chats_thread_poll(s));
    } else if (!strcmp(sub, "join")) {
        say("TJOIN rc=%d", tgl_chats_thread_join(s));
    } else if (!strcmp(sub, "typing")) {
        say("TTYPING rc=%d", tgl_chats_send_typing(s, tgl_chats_opened(s), TGL_TYPING_TEXT));
    } else if (!strcmp(sub, "info") && n == 4 && parse_peer(type, id, &p)) {
        tgl_thread_info v;
        char faces[200] = "";
        int i;
        rc = tgl_chats_thread_info(s, p, msg, &v);
        for (i = 0; i < v.n_faces; i++)
            snprintf(faces + strlen(faces), sizeof faces - strlen(faces), "%s%lld", i ? "," : "", (long long)v.face[i].id);
        say("TINFO has=%d comments=%d count=%d unread=%d faces=%s", rc, v.comments, v.count, v.unread, faces);
    } else {
        say("TERR");
    }
}
