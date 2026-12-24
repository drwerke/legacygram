/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Saved GIFs and GIF search in the repl of tgl_login (used by tests/test_gifs.py); included by tgl_login.c only.
 * gf load | list | save ID | unsave ID | msg INDEX | msgsave INDEX [1] | caps TYPE ID | query TYPE ID TEXT... | search GEN | more GEN
 * | send saved|results ID [REPLYTO] | begin ... | silent | dl ID FILE */
#include "tgl_gifs.h"

static tgl_gifs *g_gifs;

static void gif_print(const char *tag, tgl_gifs_src src)
{
    tgl_gif_doc d;
    size_t i;
    for (i = 0; tgl_gifs_at(g_gifs, src, i, &d); i++)
        say("%s i=%lu id=%lld mp4=%d w=%d h=%d stripped=%d thumb=%s saved=%d", tag, (unsigned long)i, (long long)d.doc.id, d.mp4,
            d.doc.w, d.doc.h, d.nthumb, d.doc.thumb_type[0] ? d.doc.thumb_type : "-", tgl_gifs_is_saved(g_gifs, d.doc.id));
}

static void gif_cmd(tgl_client *c, const char *line)
{
    char sub[16] = "", a[32] = "", b[64] = "", type[16] = "";
    long long id = 0, reply = 0;
    int n, rc = TGL_OK;
    tgl_peer p;
    if (!g_gifs)
        g_gifs = tgl_gifs_new(g_chats);
    if (sscanf(line, "%15s", sub) != 1)
        return;
    line += strlen(sub);
    while (*line == ' ')
        line++;
    n = sscanf(line, "%31s %63s %lld", a, b, &reply);
    if (!strcmp(sub, "load")) {
        rc = tgl_gifs_load_saved(g_gifs);
    } else if (!strcmp(sub, "list")) {
        say("GFLIST loaded=%d stale=%d saved=%lu results=%lu searched=%d complete=%d bot=%s", tgl_gifs_saved_loaded(g_gifs),
            tgl_gifs_saved_stale(g_gifs), (unsigned long)tgl_gifs_count(g_gifs, TGL_GIFS_SAVED),
            (unsigned long)tgl_gifs_count(g_gifs, TGL_GIFS_RESULTS), tgl_gifs_searched(g_gifs), tgl_gifs_complete(g_gifs),
            tgl_gifs_bot_name(g_gifs));
        gif_print("GFSAVED", TGL_GIFS_SAVED);
        gif_print("GFRESULT", TGL_GIFS_RESULTS);
    } else if ((!strcmp(sub, "save") || !strcmp(sub, "unsave")) && n >= 1) {
        rc = tgl_gifs_save(g_gifs, atoll(a), sub[0] == 'u');
    } else if (!strcmp(sub, "msg") && n >= 1) {
        tgl_message_view v;
        if (tgl_chats_message_at(g_chats, (size_t)atoll(a), &v))
            say("GFMSG id=%d local=%lld kind=%d gif=%d savable=%d gifid=%lld state=%d thumb=%lu", v.id, (long long)v.local_id, (int)v.kind,
                v.has_gif, v.gif_savable, (long long)v.gif_id, (int)v.send_state, (unsigned long)v.video_thumb_len);
    } else if (!strcmp(sub, "msgsave") && n >= 1) {
        rc = tgl_gifs_save_message(g_gifs, (size_t)atoll(a), n >= 2);
    } else if (!strcmp(sub, "caps") && n >= 2 && parse_peer(a, b, &p)) {
        tgl_dialog_view dv;
        say("GFCAPS gifs=%d", tgl_chats_peer_info(g_chats, p, &dv) ? dv.can_gifs : -1);
    } else if (!strcmp(sub, "query") && sscanf(line, "%15s %31s %n", type, a, &n) >= 2 && parse_peer(type, a, &p)) {
        say("GFQUERY gen=%u", tgl_gifs_query(g_gifs, p, line + n));
    } else if ((!strcmp(sub, "search") || !strcmp(sub, "more")) && n >= 1) {
        rc = tgl_gifs_search(g_gifs, (unsigned)atoll(a), sub[0] == 'm');
    } else if ((!strcmp(sub, "send") || !strcmp(sub, "begin")) && n >= 2) {
        int64_t local = tgl_gifs_send_begin(g_gifs, !strcmp(a, "saved") ? TGL_GIFS_SAVED : TGL_GIFS_RESULTS, atoll(b));
        if (local > 0 && n >= 3 && reply > 0)
            (void)tgl_chats_send_set_reply(g_chats, local, (int)reply);
        rc = local < 0 ? (int)local : !strcmp(sub, "send") ? tgl_chats_send_perform(g_chats, local) : TGL_OK;
        say("GFSEND local=%lld", (long long)local);
    } else if (!strcmp(sub, "silent")) {
        tgl_chats_next_silent(g_chats);
    } else if (!strcmp(sub, "dl") && n >= 2) {
        tgl_media_ref ref;
        tgl_media *m = media_get(c);
        id = atoll(a);
        rc = tgl_gifs_thumb_ref(g_gifs, id, &ref);
        if (rc == TGL_OK && m) {
            int64_t r = tgl_media_request(m, &ref, 1);
            say("REQ id=%lld", (long long)r);
            if (r > 0) { mreq_set(r, b); media_run(m, 100000); }
        }
    } else {
        rc = TGL_ERR_ARG;
    }
    say("GF rc=%d", rc);
    if (rc != TGL_OK)
        report(c, rc);
}
