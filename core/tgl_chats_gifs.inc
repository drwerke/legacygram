/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Part of tgl_chats.c (see tgl_gifs.h): the store side of sending GIFs. A pending GIF is a message of its own kind that lives in
 * memory only, like a pending sticker (the snapshot does not keep it). */

/* A document -> the fields a message holds, or NULL: not an animation we can send. */
static voice_t *parse_animation(const tgl_value *doc, int *mp4)
{
    const tgl_value *va, *isz;
    voice_t *v;
    int gif;
    if (!is(doc, "document") || doc_attr(doc, "documentAttributeSticker"))
        return NULL;
    va = doc_attr(doc, "documentAttributeVideo");
    gif = image_mime(doc) == TGL_IMAGE_GIF;
    if (!(v = parse_video(doc, va)))
        return NULL;
    *mp4 = v->vmime == 1 && doc_attr(doc, "documentAttributeAnimated") != NULL;
    if ((!*mp4 && !gif) || !v->id || v->dc <= 0 || v->size <= 0 || v->size > TGL_MEDIA_MAX_VIDEO) {
        free(v);
        return NULL;
    }
    if (!v->vw && (isz = doc_attr(doc, "documentAttributeImageSize")) != NULL) {
        int w = ival(vi(isz, "w", 0)), h = ival(vi(isz, "h", 0));
        if (w > 0 && h > 0 && w <= PH_MAX_DIM && h <= PH_MAX_DIM) { v->vw = w; v->vh = h; }
    }
    return v;
}

static void gif_from_vc(const voice_t *v, int mp4, tgl_gif_doc *d)
{
    memset(d, 0, sizeof *d);
    doc_from_vc(v, NULL, &d->doc);
    d->mp4 = (uint8_t)mp4;
    if (v->nthumb > 0 && v->nthumb <= (int)sizeof d->thumb) {
        memcpy(d->thumb, v->thumb, (size_t)v->nthumb);
        d->nthumb = (uint16_t)v->nthumb;
    }
}

int tgl_chats_x_gif_doc(const tgl_value *doc, tgl_gif_doc *out)
{
    int mp4 = 0;
    voice_t *v = parse_animation(doc, &mp4);
    if (!v)
        return 0;
    gif_from_vc(v, mp4, out);
    free(v);
    return 1;
}

/* May the GIF of this message be saved? Protected chats and view-once or self-destructing content may not. */
static int gif_savable(const msg_t *m, const peer_t *chat)
{
    return m->kind == TGL_MSG_GIF && m->vc && m->id > 0 && chat && !chat->noforwards && !m->noforwards && !m->ttl && !m->expired &&
           (gif_movie(m) || m->vc->ikind == TGL_IMAGE_GIF);
}

int tgl_chats_message_gif_doc(const tgl_chats *s, size_t i, tgl_gif_doc *out)
{
    const msg_t *m;
    tgl_peer key;
    int pi;
    if (!s || !out || !(m = ref_msg(s, i, &key)) || m->kind != TGL_MSG_GIF)
        return TGL_ERR_ARG;
    pi = ht_find(s, key.type, key.id);
    if (!gif_savable(m, pi >= 0 ? &s->peers[pi] : NULL))
        return TGL_CHATS_ERR_RIGHTS;
    gif_from_vc(m->vc, gif_movie(m), out);
    return TGL_OK;
}

/* The pending GIF as a message holds it (the bubble, and the message made from updateShortSentMessage). */
static voice_t *vc_from_gif(const tgl_gif_doc *d)
{
    voice_t *v = vc_from_doc(&d->doc);
    if (!v)
        return NULL;
    v->vmime = d->mp4 ? 1 : 4;
    v->ikind = d->mp4 ? TGL_IMAGE_OTHER : TGL_IMAGE_GIF;     /* see gif_movie() */
    v->nthumb = d->nthumb <= PH_MAX_THUMB ? d->nthumb : 0;
    memcpy(v->thumb, d->thumb, (size_t)v->nthumb);
    return v;
}

static void gif_pend_view(const pend_t *p, tgl_message_view *o)
{
    const tgl_gif_doc *d = &p->gif->d;
    o->kind = TGL_MSG_GIF;
    o->has_gif = 1;
    o->gif_id = d->doc.id;
    o->video_w = d->doc.w; o->video_h = d->doc.h; o->video_size = d->doc.size; o->video_mime = 1;
    if (d->nthumb >= 4) { o->video_thumb = d->thumb; o->video_thumb_len = d->nthumb; }
}

int64_t tgl_chats_send_gif_begin(tgl_chats *s, const tgl_gif_doc *doc, int64_t query_id, const char *result_id)
{
    int pi, rc;
    int64_t rid = 0, local;
    gifp_t *g;
    if (!s || !doc || !doc->doc.id || s->open.type == TGL_PEER_NONE || (result_id && strlen(result_id) >= sizeof g->result_id))
        return TGL_ERR_ARG;
    pi = ht_find(s, s->open.type, s->open.id);
    if (pi < 0 || !can_gifs(s, &s->peers[pi]))
        return TGL_CHATS_ERR_RIGHTS;
    rc = pend_reserve(s, &rid);
    if (rc != TGL_OK)
        return rc;
    g = (gifp_t *)calloc(1, sizeof *g);
    if (!g)
        return TGL_ERR_MEM;
    g->d = *doc;
    g->query_id = result_id ? query_id : 0;
    if (result_id)
        memcpy(g->result_id, result_id, strlen(result_id) + 1);
    local = pend_add_media(s, NULL, NULL, rid);
    if (local > 0) {
        pend_t *p = &s->pd[s->npd - 1];
        p->gif = g;
        p->silent = s->next_silent ? 1 : 0;
        s->next_silent = 0;
    } else
        free(g);
    return local;
}

/* The bot's answer cannot be used any more (or bots may not be used here): the document itself can still be sent. */
static int gif_query_dead(const tgl_rpc_error *e)
{
    return e && (strcmp(e->message, "QUERY_ID_INVALID") == 0 || strcmp(e->message, "RESULT_ID_INVALID") == 0 ||
                 strcmp(e->message, "CHAT_SEND_INLINE_FORBIDDEN") == 0 || strncmp(e->message, "FILE_REFERENCE_", 15) == 0);
}

/* A refused request delivered nothing, so the fallback and the refreshed reference go with the same random_id. Each happens once. */
static int gif_send(tgl_chats *s, int64_t local_id)
{
    int pi = pend_find(s, local_id), rc, refreshed = 0;
    tgl_peer key = s->pd[pi].key;
    for (;;) {
        tgl_value *ip, *q, *res = NULL;
        const tgl_rpc_error *e;
        gifp_t g;
        pi = pend_find(s, local_id);
        if (pi < 0 || s->pd[pi].done || !s->pd[pi].gif)
            return TGL_ERR_ARG;
        g = *s->pd[pi].gif;
        ip = input_peer(s, key);
        if (!ip)
            return send_fail(s, local_id, TGL_ERR_ARG);
        s->pd[pi].state = TGL_SEND_PENDING;
        bump_m(s);
        if (g.query_id || g.result_id[0]) {
            q = vobj(s, "messages.sendInlineBotResult", "peer", ip, "random_id", tgl_v_int(s->pd[pi].random_id),
                     "query_id", tgl_v_int(g.query_id), "id", tgl_v_str(g.result_id), "hide_via", tgl_v_bool(1), END);
        } else {
            tgl_value *id = vobj(s, "inputDocument", "id", tgl_v_int(g.d.doc.id), "access_hash", tgl_v_int(g.d.doc.access_hash),
                                 "file_reference", tgl_v_bytes(g.d.doc.file_ref, (size_t)g.d.doc.file_ref_len), END);
            q = vobj(s, "messages.sendMedia", "peer", ip, "media", vobj(s, "inputMediaDocument", "id", id, END),
                     "message", tgl_v_str(""), "random_id", tgl_v_int(s->pd[pi].random_id), END);
        }
        q = add_reply(s, q, s->pd[pi].reply_id, s->pd[pi].thread);
        if (q && s->pd[pi].silent && tgl_v_set(q, "silent", tgl_v_bool(1)) != TGL_OK) {
            tgl_value_free(q);
            q = NULL;
        }
        rc = call(s, q, &res);
        e = rc == TGL_ERR_RPC ? tgl_client_last_rpc_error(s->c) : NULL;
        if (g.result_id[0] && gif_query_dead(e)) {
            pi = pend_find(s, local_id);
            if (pi < 0 || !s->pd[pi].gif)
                return TGL_ERR_ARG;
            s->pd[pi].gif->query_id = 0;
            s->pd[pi].gif->result_id[0] = 0;
            continue;
        }
        if (!refreshed && !g.result_id[0] && e && strncmp(e->message, "FILE_REFERENCE_", 15) == 0 && s->gifs.refresh) {
            int r2 = s->gifs.refresh(s->gifs.ctx, &g.d.doc);
            if (r2 == TGL_ERR_LOGGED_OUT)
                return r2;
            refreshed = 1;
            pi = pend_find(s, local_id);
            if (pi < 0 || !s->pd[pi].gif)
                return TGL_ERR_ARG;
            if (r2 != TGL_OK)
                return send_fail(s, local_id, r2);
            s->pd[pi].gif->d.doc = g.d.doc;
            continue;
        }
        return send_result(s, local_id, key, rc, res);
    }
}

void tgl_chats_x_set_gif_hooks(tgl_chats *s, const tgl_gif_hooks *h)
{
    if (!s)
        return;
    if (h)
        s->gifs = *h;
    else
        memset(&s->gifs, 0, sizeof s->gifs);
}
