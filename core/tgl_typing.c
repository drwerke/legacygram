/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_typing.h"
#include <string.h>

static void drop(tgl_typing_table *t, size_t i)
{
    memmove(&t->e[i], &t->e[i + 1], (t->n - i - 1) * sizeof *t->e);
    t->n--;
}

void tgl_typing_set(tgl_typing_table *t, int type, int64_t chat, int64_t user, int action, int64_t now_ms)
{
    size_t i, oldest = 0;
    tgl_typing_entry e;
    int had = 0;
    for (i = 0; i < t->n;) {                                   /* expired entries go whenever something changes */
        if (t->e[i].until <= now_ms) { drop(t, i); t->rev++; }
        else i++;
    }
    for (i = 0; i < t->n; i++)
        if (t->e[i].type == type && t->e[i].chat == chat && t->e[i].user == user) {
            had = t->e[i].action;
            drop(t, i);
            break;
        }
    if (action == TGL_TYPING_NONE) {
        if (had) t->rev++;
        return;
    }
    if (t->n == TGL_TYPING_MAX) {
        for (i = 1; i < t->n; i++)
            if (t->e[i].until < t->e[oldest].until)
                oldest = i;
        drop(t, oldest);
    }
    e.type = type; e.chat = chat; e.user = user; e.action = action; e.until = now_ms + TGL_TYPING_TTL_MS;
    t->e[t->n++] = e;
    t->rev++;                                                  /* also a repetition: the expiry moved */
}

void tgl_typing_message(tgl_typing_table *t, int type, int64_t chat, int64_t user)
{
    size_t i;
    for (i = 0; i < t->n; i++)
        if (t->e[i].type == type && t->e[i].chat == chat && t->e[i].user == user) {
            drop(t, i);
            t->rev++;
            return;
        }
}

size_t tgl_typing_get(const tgl_typing_table *t, int type, int64_t chat, int64_t now_ms, tgl_typing_entry *out, size_t max)
{
    size_t i, n = 0;
    for (i = t->n; i-- > 0;)
        if (t->e[i].type == type && t->e[i].chat == chat && t->e[i].until > now_ms) {
            if (n < max)
                out[n] = t->e[i];
            n++;
        }
    return n;
}

int tgl_typing_due(tgl_typing_out *o, int type, int64_t chat, int action, int64_t now_ms)
{
    int same = o->type == type && o->chat == chat;
    if (action == TGL_TYPING_NONE) {
        int due = same && o->action != TGL_TYPING_NONE && now_ms - o->sent_ms < TGL_TYPING_TTL_MS;
        if (same) o->action = TGL_TYPING_NONE;
        return due;
    }
    if (same && o->action == action && now_ms - o->sent_ms < TGL_TYPING_RESEND_MS)
        return 0;
    o->type = type; o->chat = chat; o->action = action; o->sent_ms = now_ms;
    return 1;
}

void tgl_typing_out_reset(tgl_typing_out *o) { memset(o, 0, sizeof *o); }
