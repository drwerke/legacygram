/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_callseen.h"

int tgl_callseen_recount(tgl_callseen *s, const tgl_callseen_entry *e, size_t n)
{
    size_t i;
    int c = 0, changed;
    for (i = 0; i < n; i++) if (e[i].missed && (s->seen == 0 || e[i].date > s->seen)) c++;
    changed = c != s->unseen;
    s->unseen = c;
    return changed;
}

int tgl_callseen_mark(tgl_callseen *s, const tgl_callseen_entry *e, size_t n, int64_t now)
{
    int64_t d = n ? e[0].date : now;
    if (s->seen != 0 && s->seen >= d) d = s->seen;
    s->seen = d;
    return tgl_callseen_recount(s, e, n);
}
