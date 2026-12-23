/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* When the message menu offers "Seen by", "Listened by" or "Read at". */
#include "../core/tgl_seen.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    tgl_seen_limits l;
    tgl_seen_query base = { TGL_PEER_GROUP, 0, 0, 0, 0, 1, 1, 0, 0, 0, 1000000, 1000100 }, q;
    tgl_seen_defaults(&l);
    assert(l.size_threshold == 100 && l.expire_period == 604800 && !l.loaded);
    assert(tgl_seen_offer(&l, &base) == TGL_SEEN_OFFER_SEEN);
#define IS(field, value, result) do { q = base; q.field = (value); assert(tgl_seen_offer(&l, &q) == (result)); } while (0)
    IS(voice, 1, TGL_SEEN_OFFER_LISTENED);
    IS(out, 0, TGL_SEEN_OFFER_NONE);
    IS(sent, 0, TGL_SEEN_OFFER_NONE);
    IS(service, 1, TGL_SEEN_OFFER_NONE);
    IS(members, 100, TGL_SEEN_OFFER_SEEN);
    IS(members, 101, TGL_SEEN_OFFER_NONE);
    IS(date, 1000100 - 604800, TGL_SEEN_OFFER_SEEN);
    IS(date, 1000100 - 604801, TGL_SEEN_OFFER_NONE);
    IS(type, TGL_PEER_CHANNEL, TGL_SEEN_OFFER_SEEN);                  /* supergroup */
    q = base; q.type = TGL_PEER_CHANNEL; q.broadcast = 1;
    assert(tgl_seen_offer(&l, &q) == TGL_SEEN_OFFER_NONE);
    IS(type, TGL_PEER_USER, TGL_SEEN_OFFER_NONE);                     /* not read yet */
    base.type = TGL_PEER_USER; base.read = 1;
    assert(tgl_seen_offer(&l, &base) == TGL_SEEN_OFFER_READ_DATE);
    IS(bot, 1, TGL_SEEN_OFFER_NONE);
    IS(self_chat, 1, TGL_SEEN_OFFER_NONE);
    IS(voice, 1, TGL_SEEN_OFFER_READ_DATE);
    printf("test_seen OK\n");
    return 0;
}
