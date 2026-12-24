/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* repl commands of core/tgl_sched.h, for tests/test_sched.py. Included by tgl_login.c.
 *   s now | silent | load P | list P | send P DATE REPLY TEXT | sendnow P ID | del P ID | edit P ID DATE [TEXT]
 * P is "TYPE ID"; DATE is seconds from the server's now, "online", or 0 (edit: unchanged). */
static int sched_date(const char *w)
{
    if (!strcmp(w, "online"))
        return TGL_SCHED_ONLINE;
    return atoi(w) ? (int)(tgl_sched_now(g_chats) + atoi(w)) : 0;
}

static void sched_cmd(char *args)
{
    char *w[5] = { "", "", "", "", "" }, *p = args;
    int n = 0, rc = TGL_ERR_ARG;
    tgl_peer pr;
    size_t i;
    memset(&pr, 0, sizeof pr);
    while (*p && n < 5) {                             /* four words, then the rest of the line */
        w[n++] = p;
        if (n == 5)
            break;
        while (*p && *p != ' ')
            p++;
        if (*p)
            *p++ = 0;
    }
    if (!strcmp(w[0], "now")) {
        say("NOW %lld", (long long)tgl_sched_now(g_chats));
        return;
    }
    if (!strcmp(w[0], "silent")) {
        tgl_chats_next_silent(g_chats);
        return;
    }
    if (n >= 3)
        (void)parse_peer(w[1], w[2], &pr);
    if (!strcmp(w[0], "load")) {
        rc = tgl_sched_load(g_chats, pr);
    } else if (!strcmp(w[0], "list")) {
        say("LIST n=%lu needs=%d online=%d", (unsigned long)tgl_sched_count(g_chats, pr), tgl_sched_needs_load(g_chats, pr),
            tgl_sched_can_when_online(g_chats, pr));
        for (i = 0; i < tgl_sched_count(g_chats, pr); i++) {
            const tgl_sched_item *m = tgl_sched_at(g_chats, pr, i);
            say("ITEM id=%d date=%d kind=%d fmt=%d\ttext=%s", m->id, m->date, (int)m->kind, m->fmt ? (int)m->fmt->n : 0,
                m->text ? m->text : "");
        }
        return;
    } else if (!strcmp(w[0], "send") && n >= 5) {          /* w[3] = date, w[4] = "REPLY TEXT" */
        char *t = strchr(w[4], ' ');
        if (t) *t++ = 0;
        rc = tgl_sched_send(g_chats, pr, t ? t : "", sched_date(w[3]), atoi(w[4]));
    } else if (!strcmp(w[0], "sendnow") && n >= 4) {
        rc = tgl_sched_send_now(g_chats, pr, atoi(w[3]));
    } else if (!strcmp(w[0], "del") && n >= 4) {
        rc = tgl_sched_delete(g_chats, pr, atoi(w[3]));
    } else if (!strcmp(w[0], "edit") && n >= 5) {          /* w[4] = "DATE [TEXT]" */
        char *t = strchr(w[4], ' ');
        if (t) *t++ = 0;
        rc = tgl_sched_edit(g_chats, pr, atoi(w[3]), t, sched_date(w[4]));
    }
    say("S rc=%d", rc);
}
