/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Bot buttons and keyboards in the repl of tgl_login (used by tests/test_bots.py); included by tgl_login.c only. */
#include "tgl_chats_bots.h"

typedef struct { tgl_chats *s; } bot_scan_ctx;

static const tgl_markup *bot_scan_msg(void *ctx, size_t i, int *id, int *out)
{
    tgl_message_view v;
    if (!tgl_chats_message_at(((bot_scan_ctx *)ctx)->s, i, &v))
        return NULL;
    *id = v.id;
    *out = v.out;
    return v.markup;
}

/* b markup ID | b kb | b cb ID ROW COL | b phone REPLY | b cmds : all in the open chat */
static void bot_cmd(tgl_chats *s, char *line)
{
    char *tok[4], *save = NULL, a[900], b[1100];
    int nt = 0, r, c, rc;
    tgl_peer p = tgl_chats_opened(s);
    for (tok[0] = strtok_r(line, " ", &save); tok[nt] && ++nt < 4; )
        tok[nt] = strtok_r(NULL, " ", &save);
    if (nt == 2 && !strcmp(tok[0], "markup")) {
        const tgl_markup *m = NULL;
        tgl_message_view v;
        size_t i, n = tgl_chats_message_count(s);
        char ph[TGL_MK_MAX_TEXT + 1];
        for (i = 0; i < n; i++)
            if (tgl_chats_message_at(s, i, &v) && v.id == atoi(tok[1]))
                m = v.markup;
        tgl_markup_placeholder(m, ph);
        say("MARKUP kind=%d flags=%d rows=%d bot=%lld\tph=%s", tgl_markup_kind(m), tgl_markup_flags(m), tgl_markup_rows(m),
            (long long)tgl_markup_bot(m), oneline(ph, a, sizeof a));
        for (r = 0; r < tgl_markup_rows(m); r++)
            for (c = 0; c < tgl_markup_row_count(m, r); c++) {
                tgl_button bt;
                if (tgl_markup_button(m, r, c, &bt))
                    say("BUTTON row=%d col=%d type=%d flags=%d len=%lu\ttext=%s\tdata=%s", r, c, bt.type, bt.flags,
                        (unsigned long)bt.len, oneline(bt.text, a, sizeof a), oneline((const char *)bt.data, b, sizeof b));
            }
    } else if (nt == 1 && !strcmp(tok[0], "kb")) {
        bot_scan_ctx ctx;
        tgl_markup_state st;
        ctx.s = s;
        tgl_markup_scan(bot_scan_msg, &ctx, tgl_chats_message_count(s), p.type != TGL_PEER_USER, &st);
        say("KB kb=%d force=%d", st.kb_id, st.force_id);
    } else if (nt == 4 && !strcmp(tok[0], "cb")) {
        static tgl_bot_answer ans;
        rc = tgl_chats_bot_callback(s, p, atoi(tok[1]), atoi(tok[2]), atoi(tok[3]), &ans);
        say("CB rc=%d timeout=%d alert=%d\tmessage=%s\turl=%s", rc, ans.timeout, ans.alert,
            oneline(ans.message, a, sizeof a), oneline(ans.url, b, sizeof b));
    } else if (nt == 2 && !strcmp(tok[0], "phone")) {
        say("PHONE rc=%d", tgl_chats_bot_share_phone(s, p, atoi(tok[1])));
    } else if (nt == 1 && !strcmp(tok[0], "cmds")) {
        static tgl_bot_command list[TGL_BOT_CMDS_MAX];
        rc = tgl_chats_bot_commands_load(s, p);
        r = tgl_chats_bot_commands(s, p, list, TGL_BOT_CMDS_MAX);
        say("CMDS rc=%d n=%d", rc, r);
        for (c = 0; c < r; c++)
            say("CMD bot=%lld\tname=%s%s\tdesc=%s", (long long)list[c].bot, list[c].command, list[c].suffix,
                oneline(list[c].description, a, sizeof a));
    }
}
