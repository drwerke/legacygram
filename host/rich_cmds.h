/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Formatting and reactions in the repl of tgl_login (used by tests/test_rich.py); included by tgl_login.c only. */
#include "tgl_chats_react.h"

/* "\tfmt=type:off:len[:address or user];...\trx=emoji*count[!];..." of a message row */
static const char *rich_columns(const tgl_message_view *m, char *o, size_t cap)
{
    size_t i, at;
    at = (size_t)snprintf(o, cap, "\tfmt=");
    for (i = 0; m->fmt && i < m->fmt->n && at + 300 < cap; i++) {
        const tgl_fmt_ent *e = &m->fmt->e[i];
        char s[200];
        at += (size_t)snprintf(o + at, cap - at, "%s%d:%u:%u", i ? ";" : "", e->type, (unsigned)e->off, (unsigned)e->len);
        if (e->type == TGL_FMT_TEXT_URL || e->type == TGL_FMT_PRE)
            at += (size_t)snprintf(o + at, cap - at, ":%s", oneline(tgl_fmt_str(m->fmt, i), s, sizeof s));
        else if (e->type == TGL_FMT_MENTION_NAME)
            at += (size_t)snprintf(o + at, cap - at, ":%lld", (long long)e->id);
    }
    at += (size_t)snprintf(o + at, cap - at, "\trx=");
    for (i = 0; m->reactions && i < m->reactions->n && at + 100 < cap; i++) {
        const tgl_reaction *r = &m->reactions->r[i];
        at += (size_t)snprintf(o + at, cap - at, "%s%s*%d%s", i ? ";" : "",
                               r->kind == TGL_REACT_UNICODE ? r->emoji : r->kind == TGL_REACT_PAID ? "paid" : "custom",
                               (int)r->count, r->mine ? "!" : "");
    }
    snprintf(o + at, cap - at, "\trxlist=%d", m->reactions ? m->reactions->can_list : 0);
    return o;
}

static void rich_allowed(tgl_chats *s, tgl_peer p)
{
    static char list[TGL_ALLOWED_MAX][TGL_REACT_EMOJI];
    char line[TGL_ALLOWED_MAX * TGL_REACT_EMOJI];
    int i, n = tgl_chats_react_allowed(s, p, list, TGL_ALLOWED_MAX);
    size_t at = 0;
    line[0] = 0;
    for (i = 0; i < n; i++)
        at += (size_t)snprintf(line + at, sizeof line - at, "%s%s", i ? " " : "", list[i]);
    say("ALLOWED n=%d\tlist=%s", n, line);
}

/* rx/rxbegin MSGID EMOJI, rxsend/rxundo/rxwho/copy MSGID, rxload, rxallowed, rxpoll: in the open chat. 1: handled. */
static int rich_cmd(tgl_chats *s, char **tok, int nt)
{
    tgl_peer p = tgl_chats_opened(s);
    int id = nt > 1 ? atoi(tok[1]) : 0, rc;
    if (nt == 3 && (!strcmp(tok[0], "rx") || !strcmp(tok[0], "rxbegin"))) {
        rc = tgl_chats_react_begin(s, p, id, tok[2]);
        if (rc == TGL_OK && !strcmp(tok[0], "rx"))
            rc = tgl_chats_react_send(s, p, id);
        say("RX rc=%d", rc);
    } else if (nt == 2 && !strcmp(tok[0], "rxsend")) {
        say("RX rc=%d", tgl_chats_react_send(s, p, id));
    } else if (nt == 2 && !strcmp(tok[0], "rxundo")) {
        tgl_chats_react_undo(s, p, id);
        say("RX rc=0");
    } else if (nt == 2 && !strcmp(tok[0], "copy")) {
        tgl_chats_remember_copy(s, p, id);
        say("COPY rc=0");
    } else if (!strcmp(tok[0], "rxload")) {
        say("RXLOAD rc=%d", tgl_chats_react_load(s, p));
        rich_allowed(s, p);
    } else if (!strcmp(tok[0], "rxallowed")) {
        rich_allowed(s, p);
    } else if (!strcmp(tok[0], "rxpoll")) {
        say("RXPOLL v=%d", tgl_chats_react_poll(s));
    } else if (nt == 2 && !strcmp(tok[0], "rxwho")) {
        static tgl_reactor_list l;
        int i;
        rc = tgl_chats_react_list(s, p, id, &l);
        say("RXWHO rc=%d n=%d total=%d", rc, rc == TGL_OK ? l.count : 0, rc == TGL_OK ? l.total : 0);
        for (i = 0; rc == TGL_OK && i < l.count; i++)
            say("WHO id=%lld type=%d date=%d\temoji=%s", (long long)l.e[i].who.id, (int)l.e[i].who.type, l.e[i].date, l.e[i].emoji);
    } else {
        return 0;
    }
    return 1;
}
