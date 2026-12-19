/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The "missed calls seen" bookkeeping of the Calls tab, kept in C so it is tested on the host. The tab marks the log as seen when it opens
 * and again whenever the log changes while it is on screen; marking is announced to the listeners (the tab itself and the tab bar badge)
 * ONLY when the badge really changed. 0.2.0 announced every mark, the tab's own listener marked again, and the app died in the recursion. */
#ifndef TGL_CALLSEEN_H
#define TGL_CALLSEEN_H
#include <stddef.h>
#include <stdint.h>

typedef struct { int64_t date; int missed; } tgl_callseen_entry;        /* date: seconds, any epoch, newest first in the array */
typedef struct { int64_t seen; int unseen; } tgl_callseen;              /* seen: 0 = the tab was never opened */

/* Recounts the missed calls newer than s->seen. Returns 1 when the number changed. */
int tgl_callseen_recount(tgl_callseen *s, const tgl_callseen_entry *e, size_t n);
/* The tab was opened or its log changed on screen: seen becomes the newest entry (or `now` for an empty log), never older than before,
 * then recounts. Returns 1 when the badge changed and the listeners must be told; 0 means: say nothing. */
int tgl_callseen_mark(tgl_callseen *s, const tgl_callseen_entry *e, size_t n, int64_t now);
#endif
