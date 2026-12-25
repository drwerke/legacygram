/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Secret chats in the repl of tgl_login (used by tests/test_e2e.py); included by tgl_login.c only.
 * e on | list | msgs ID | request USERID | accept ID | discard ID [history] | send ID TEXT | reply ID RID TEXT | read ID |
 * ttl ID SECONDS | del ID RID | flush ID | sync | tick | stats | clock SECONDS | rekey ID | nosend 0|1 | wipe | reset */

static void e2e_print_chat(const tgl_e2e_chat *c)
{
    char vis[73];
    unsigned i, pending = 0;
    for (i = 0; i < c->nsq; i++)
        pending += !c->sq[i].service;
    for (i = 0; i < sizeof c->vis; i++)
        snprintf(vis + 2 * i, 3, "%02x", c->vis[i]);
    say("CHAT id=%d peer=%lld state=%d end=%d orig=%d layer=%d ttl=%d pending=%u queue=%u log=%u wait=%u msgs=%u rk=%d old=%d "
        "newer=%d shot=%d typing=%d keyfp=%016llx vis=%s", (int)c->id, (long long)c->peer_id, c->state, c->end, c->originator,
        (int)c->peer_layer, (int)c->ttl, pending, (unsigned)c->nsq, (unsigned)c->nlog, (unsigned)c->nwq, (unsigned)c->nmsg, c->rk,
        c->have_old, c->newer_layer, c->screenshot_date != 0, c->typing_until != 0, (unsigned long long)c->key_fp, vis);
}

static void e2e_cmd(tgl_chats *s, const char *dir, char *line)
{
    char sub[16] = "";
    long long a = 0, b = 0;
    int used = 0, n, rc;
    const tgl_e2e_chat *c;
    size_t i;
    n = sscanf(line, "%15s %lld%n", sub, &a, &used);
    if (!strcmp(sub, "on")) {
        char path[1200];
        snprintf(path, sizeof path, "%s/e2e.lgc", dir);
        rc = tgl_chats_e2e_enable(s, path);
        say("EON rc=%d status=%d", rc, (int)tgl_chats_e2e_status(s));
    } else if (!strcmp(sub, "list")) {
        say("E2E status=%d count=%lu needs=%d", (int)tgl_chats_e2e_status(s), (unsigned long)tgl_chats_e2e_count(s),
            tgl_chats_e2e_needs_sync(s));
        for (i = 0; (c = tgl_chats_e2e_at(s, i)) != NULL; i++)
            e2e_print_chat(c);
    } else if (!strcmp(sub, "sync")) {
        say("ESYNC rc=%d", tgl_chats_e2e_sync(s));
    } else if (!strcmp(sub, "show")) {               /* show ID: the chat on screen, 0 none */
        tgl_chats_e2e_set_shown(s, (int32_t)a);
        say("ESHOW");
    } else if (!strcmp(sub, "tick")) {
        tgl_chats_e2e_tick(s);
        say("ETICK");
    } else if (!strcmp(sub, "stats")) {
        unsigned st[TGL_E2E_STAT_COUNT];
        tgl_chats_e2e_stats(s, st);
        say("ESTATS length=%u key=%u msgkey=%u v1=%u inner=%u padding=%u tl=%u dup=%u chat=%u gap=%u aborted=%u ended=%u endrefused=%u endalready=%u byserver=%u", st[0], st[1], st[2],
            st[3], st[4], st[5], st[6], st[7], st[8], st[9], st[10], st[11], st[12], st[13], st[14]);
    } else if (!strcmp(sub, "wipe")) {
        tgl_chats_e2e_wipe(s);
        say("EWIPE");
    } else if (!strcmp(sub, "reset")) {
        tgl_chats_e2e_reset(s);
        say("ERESET status=%d", (int)tgl_chats_e2e_status(s));
    } else if (n < 2) {
        say("EERR");
    } else if (!strcmp(sub, "request")) {
        int32_t id = 0;
        rc = tgl_chats_e2e_request(s, a, &id);
        say("EREQUEST rc=%d id=%d", rc, (int)id);
    } else if (!strcmp(sub, "accept")) {
        say("EACCEPT rc=%d", tgl_chats_e2e_accept(s, (int32_t)a));
    } else if (!strcmp(sub, "discard")) {
        say("EDISCARD rc=%d", tgl_chats_e2e_discard(s, (int32_t)a, strstr(line + used, "history") != NULL));
    } else if (!strcmp(sub, "send") || !strcmp(sub, "reply")) {
        const char *text = line + used;
        int64_t rid = 0;
        if (!strcmp(sub, "reply")) {
            int more = 0;
            if (sscanf(text, "%lld%n", &b, &more) != 1) {
                say("EERR");
                return;
            }
            text += more;
        }
        while (*text == ' ')
            text++;
        rc = tgl_chats_e2e_send(s, (int32_t)a, text, b, &rid);
        say("ESEND rc=%d rid=%lld", rc, (long long)rid);
    } else if (!strcmp(sub, "msgs")) {
        c = tgl_chats_e2e_find(s, (int32_t)a);
        say("EMSGS count=%d", c ? (int)c->nmsg : -1);
        for (i = 0; c && i < c->nmsg; i++) {
            const tgl_e2e_msg *m = &c->msg[i];
            char t[9000], f[600] = "";
            size_t k;
            for (k = 0; m->fmt && k < m->fmt->n; k++)
                snprintf(f + strlen(f), sizeof f - strlen(f), "%s%d:%u:%u:%s", k ? "," : "", m->fmt->e[k].type, m->fmt->e[k].off,
                         m->fmt->e[k].len, tgl_fmt_str(m->fmt, k));
            say("EMSG rid=%lld out=%d kind=%d sent=%d read=%d ttl=%d timer=%d media=%08x reply=%lld fmt=%s\ttext=%s",
                (long long)m->random_id, m->out, m->kind, m->sent, m->read, (int)m->ttl, m->expire_at != 0, (unsigned)m->media,
                (long long)m->reply_to, f, oneline(m->text, t, sizeof t));
        }
    } else if (!strcmp(sub, "read")) {
        say("EREAD rc=%d", tgl_chats_e2e_read(s, (int32_t)a));
    } else if (!strcmp(sub, "ttl") && sscanf(line + used, "%lld", &b) == 1) {
        say("ETTL rc=%d", tgl_chats_e2e_set_ttl(s, (int32_t)a, (int32_t)b));
    } else if (!strcmp(sub, "del") && sscanf(line + used, "%lld", &b) == 1) {
        int64_t rid = b;
        say("EDEL rc=%d", tgl_chats_e2e_delete(s, (int32_t)a, &rid, 1));
    } else if (!strcmp(sub, "flush")) {
        say("EFLUSH rc=%d", tgl_chats_e2e_flush(s, (int32_t)a));
    } else if (!strcmp(sub, "clock")) {
        tgl_chats_e2e_test_clock(s, a);
        say("ECLOCK");
    } else if (!strcmp(sub, "rekey")) {
        tgl_chats_e2e_test_rekey(s, (int32_t)a);
        say("EREKEY");
    } else if (!strcmp(sub, "nosend")) {
        tgl_chats_e2e_test_no_send(s, (int)a);
        say("ENOSEND");
    } else {
        say("EERR");
    }
}
