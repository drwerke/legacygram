/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Polls in the repl of tgl_login (used by tests/test_polls.py); included by tgl_login.c only. */
#include "tgl_chats_poll.h"

/* "1,3" -> bit mask; "-" = none */
static unsigned poll_mask(const char *s)
{
    unsigned m = 0;
    for (; s && *s; s++)
        if (*s >= '0' && *s <= '9')
            m |= 1u << (*s - '0');
    return m;
}

static void poll_print(tgl_chats *s)
{
    size_t k, n = tgl_chats_message_count(s);
    tgl_message_view m;
    tgl_dialog_view d;
    int can = tgl_chats_dialog_find(s, tgl_chats_opened(s), &d) ? d.can_polls : -1;
    say("POLLS canpolls=%d", can);
    for (k = 0; k < n; k++) {
        const tgl_poll *p;
        char o[4000], q[600], sol[600];
        size_t at = 0;
        int i, pct[TGL_POLL_MAX_OPTIONS];
        if (!tgl_chats_message_at(s, k, &m) || !(p = m.poll))
            continue;
        tgl_poll_percents(p, pct);
        o[0] = 0;
        for (i = 0; i < p->n && at + 700 < sizeof o; i++) {
            char t[600];
            at += (size_t)snprintf(o + at, sizeof o - at, "%s%s:%d:%d:%d", i ? ";" : "", oneline(tgl_poll_text(p, i), t, sizeof t),
                                   (int)p->opt[i].voters, p->opt[i].flags, pct[i]);
        }
        say("POLL id=%d flags=%d total=%d close=%d shows=%d\tq=%s\tmedia=%s\tsol=%s\topts=%s", m.id, p->flags, (int)p->total,
            (int)p->close_date, tgl_poll_shows_results(p), oneline(tgl_poll_question(p), q, sizeof q), m.media_name,
            oneline(tgl_poll_solution(p), sol, sizeof sol), o);
    }
}

/* polls, vote/votebegin MSGID 0,2|-, voteundo/pollstop MSGID, pollrefresh, pollvoters MSGID OPTION [OFFSET],
 * pollnew REPLY RANDOM a|m|q<correct>|-  question|option|option...[|=solution]: in the open chat. 1: handled. */
static int poll_cmd(tgl_chats *s, char **tok, int nt, const char *rest)
{
    tgl_peer p = tgl_chats_opened(s);
    int id = nt > 1 ? atoi(tok[1]) : 0, rc;
    if (!strcmp(tok[0], "polls")) {
        poll_print(s);
    } else if (nt == 3 && (!strcmp(tok[0], "vote") || !strcmp(tok[0], "votebegin"))) {
        rc = tgl_chats_poll_begin(s, p, id, poll_mask(tok[2]));
        if (rc == TGL_OK && !strcmp(tok[0], "vote"))
            rc = tgl_chats_poll_send(s, p, id);
        say("VOTE rc=%d", rc);
    } else if (nt == 2 && !strcmp(tok[0], "voteundo")) {
        tgl_chats_poll_undo(s, p, id);
        say("VOTE rc=0");
    } else if (!strcmp(tok[0], "pollrefresh")) {
        say("POLLREFRESH v=%d", tgl_chats_poll_refresh(s));
    } else if (nt == 2 && !strcmp(tok[0], "pollstop")) {
        say("POLLSTOP rc=%d", tgl_chats_poll_stop(s, p, id));
    } else if (nt == 3 && !strcmp(tok[0], "pollvoters")) {
        static tgl_poll_voter_list l;
        int i;
        rc = tgl_chats_poll_votes(s, p, id, atoi(tok[2]), rest ? rest : "", &l);
        say("VOTERS rc=%d n=%d total=%d next=%s", rc, rc == TGL_OK ? l.count : 0, rc == TGL_OK ? l.total : 0, rc == TGL_OK ? l.next : "");
        for (i = 0; rc == TGL_OK && i < l.count; i++)
            say("VOTER id=%lld", (long long)l.e[i].who.id);
    } else if (!strcmp(tok[0], "pollnew") && rest) {
        static char line[4096];
        static int64_t rid;
        tgl_poll_new x;
        char *part, *at;
        int reply = 0, keep = 0, used = 0;
        char how[16];
        memset(&x, 0, sizeof x);
        x.anonymous = 1;
        if (sscanf(rest, "%d %d %15s %n", &reply, &keep, how, &used) < 3 || !used) {
            say("POLLNEW rc=-1");
            return 1;
        }
        for (part = how; *part; part++) {
            if (*part == 'p') x.anonymous = 0;
            if (*part == 'm') x.multiple = 1;
            if (*part == 'q') { x.quiz = 1; x.correct = atoi(part + 1); }
        }
        if (!keep)
            rid = 0;
        snprintf(line, sizeof line, "%s", rest + used);
        for (part = line; part; part = at) {
            at = strchr(part, '|');
            if (at)
                *at++ = 0;
            if (!x.question) x.question = part;
            else if (*part == '=') x.solution = part + 1;
            else if (x.n < TGL_POLL_NEW_MAX) x.option[x.n++] = part;
            else x.n = TGL_POLL_NEW_MAX + 1;
        }
        say("POLLNEW rc=%d", tgl_chats_poll_create(s, p, &x, reply, &rid));
    } else {
        return 0;
    }
    return 1;
}
