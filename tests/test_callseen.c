/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The Calls tab bookkeeping (core/tgl_callseen.c), including the exact shape of the 0.2.0 crash: the tab listens to "the log changed",
 * marks the log as seen from that listener, and marking announced "the log changed" again. On the phone that was an endless recursion
 * on the main thread (about 100 frames of markLogSeen / logChanged, then a stack overflow a few seconds after opening the tab). */
#include "tgl_callseen.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)

/* the listeners, wired like TGLCalls / TGLCallsViewController / TGLRootViewController */
typedef struct { tgl_callseen st; const tgl_callseen_entry *e; size_t n; int on_screen; int notifications, depth, max_depth, badge; } world;
static void notify(world *w);
static void mark(world *w, int64_t now)
{
    if (tgl_callseen_mark(&w->st, w->e, w->n, now)) notify(w);          /* the rule under test: announce only a real change */
}
static void notify(world *w)
{
    w->notifications++;
    if (++w->depth > w->max_depth) w->max_depth = w->depth;
    CHECK(w->depth < 20);                                               /* the phone died at about 100 */
    w->badge = w->st.unseen;                                            /* the tab bar badge */
    if (w->on_screen && w->st.unseen > 0) mark(w, 1000);                /* the tab's own listener: what arrives on screen is seen */
    w->depth--;
}

int main(void)
{
    tgl_callseen_entry log[4] = { { 500, 1 }, { 400, 0 }, { 300, 1 }, { 200, 1 } };
    world w;
    tgl_callseen s;

    /* never opened: every missed call counts; opening marks the newest and clears the badge */
    s.seen = 0; s.unseen = 0;
    CHECK(tgl_callseen_recount(&s, log, 4) == 1 && s.unseen == 3);
    CHECK(tgl_callseen_recount(&s, log, 4) == 0);                       /* nothing new: no change */
    CHECK(tgl_callseen_mark(&s, log, 4, 999) == 1 && s.seen == 500 && s.unseen == 0);
    CHECK(tgl_callseen_mark(&s, log, 4, 999) == 0 && s.seen == 500);    /* the second mark changes nothing, so nobody is told */
    /* the seen date never goes back, an empty log marks "now" */
    s.seen = 900;
    CHECK(tgl_callseen_mark(&s, log, 4, 999) == 0 && s.seen == 900);
    s.seen = 0; s.unseen = 0;
    CHECK(tgl_callseen_mark(&s, log, 0, 777) == 0 && s.seen == 777 && s.unseen == 0);
    /* a newer missed call arrives after the date: counted once, then seen */
    {
        tgl_callseen_entry l2[2] = { { 800, 1 }, { 500, 1 } };
        CHECK(tgl_callseen_recount(&s, l2, 2) == 1 && s.unseen == 1);
        CHECK(tgl_callseen_mark(&s, l2, 2, 900) == 1 && s.unseen == 0 && s.seen == 800);
    }

    /* the crash: the tab is on screen, missed calls arrive; the chain of notifications must end at once */
    memset(&w, 0, sizeof w);
    w.e = log; w.n = 4; w.on_screen = 1;
    CHECK(tgl_callseen_recount(&w.st, w.e, w.n) == 1);
    notify(&w);                                                         /* the log was published while the tab is open */
    CHECK(w.st.unseen == 0 && w.badge == 0);
    CHECK(w.notifications <= 2 && w.max_depth <= 2);
    mark(&w, 1000); mark(&w, 1000);                                     /* viewWillAppear and viewDidAppear on a log that is already seen */
    CHECK(w.notifications <= 2);
    /* another missed call while the tab is open */
    {
        tgl_callseen_entry l3[5] = { { 700, 1 }, { 500, 1 }, { 400, 0 }, { 300, 1 }, { 200, 1 } };
        int before = w.notifications;
        w.e = l3; w.n = 5;
        CHECK(tgl_callseen_recount(&w.st, w.e, w.n) == 1);
        notify(&w);
        CHECK(w.st.unseen == 0 && w.notifications - before <= 2 && w.max_depth <= 2);
    }
    /* and with the tab closed the badge stays until it is opened */
    w.on_screen = 0;
    {
        tgl_callseen_entry l4[2] = { { 900, 1 }, { 700, 1 } };
        w.e = l4; w.n = 2;
        CHECK(tgl_callseen_recount(&w.st, w.e, w.n) == 1);
        notify(&w);
        CHECK(w.badge == 1);
        w.on_screen = 1;
        mark(&w, 1000);
        CHECK(w.badge == 0 && w.max_depth <= 2);
    }
    puts("test_callseen: ok");
    return 0;
}
