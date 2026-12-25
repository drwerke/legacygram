/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Albums we send, a part of tgl_chats.c (included there once: it works on the pending messages, which are private to the store).
 * Each item is an ordinary pending photo or video with a common album number. Item after item: the parts, then
 * messages.uploadMedia, which leaves the media on the server without sending anything. Only when every item still in the album is
 * there does one messages.sendMultiMedia send them all: the album goes whole, or not at all. */

static int album_count(const tgl_chats *s, int64_t album)
{
    size_t i;
    int n = 0;
    for (i = 0; i < s->npd; i++)
        if (!s->pd[i].done && s->pd[i].album == album)
            n++;
    return n;
}

int tgl_chats_send_set_album(tgl_chats *s, int64_t local_id, int64_t album)
{
    int pi;
    size_t i;
    if (!s || album <= 0)
        return TGL_ERR_ARG;
    pi = pend_find(s, local_id);
    if (pi < 0 || s->pd[pi].done || !s->pd[pi].vu || (s->pd[pi].vu->kind != UP_PHOTO && s->pd[pi].vu->kind != UP_VIDEO) ||
        s->pd[pi].vu->round || s->pd[pi].vu->ttl || s->pd[pi].album || album_count(s, album) >= TGL_ALBUM_MAX)
        return TGL_ERR_ARG;
    for (i = 0; i < s->npd; i++)
        if (!s->pd[i].done && s->pd[i].album == album && !peq(s->pd[i].key, s->pd[pi].key))
            return TGL_ERR_ARG;
    s->pd[pi].album = album;
    bump_m(s);
    return TGL_OK;
}

int64_t tgl_chats_send_album_of(const tgl_chats *s, int64_t local_id)
{
    int pi;
    return s && (pi = pend_find(s, local_id)) >= 0 && !s->pd[pi].done ? s->pd[pi].album : 0;
}

/* The media must be uploaded again from the first part. */
static void album_item_reset(vup_t *v)
{
    v->ready = 0;
    v->file_id = 0;
    free(v->mref);
    v->mref = NULL;
    v->mreflen = 0;
}

/* What uploadMedia answered (messageMediaPhoto / messageMediaDocument) is kept as the id sendMultiMedia names. */
static int album_keep(vup_t *v, const tgl_value *res)
{
    int photo = v->kind == UP_PHOTO;
    const tgl_value *m = photo ? vget(res, "photo") : vget(res, "document"), *ref;
    if (!is(res, photo ? "messageMediaPhoto" : "messageMediaDocument") || !is(m, photo ? "photo" : "document"))
        return TGL_ERR_PROTO;
    ref = vget(m, "file_reference");
    if (!vi(m, "id", 0) || !ref || ref->kind != TGL_V_BYTES || ref->nbytes > TGL_MEDIA_MAX_FILEREF)
        return TGL_ERR_PROTO;
    free(v->mref);
    v->mref = (uint8_t *)malloc(ref->nbytes ? ref->nbytes : 1);       /* binary: not a string */
    if (!v->mref)
        return TGL_ERR_MEM;
    if (ref->nbytes)
        memcpy(v->mref, ref->bytes, ref->nbytes);
    v->mreflen = (int)ref->nbytes;
    v->mid = vi(m, "id", 0);
    v->mhash = vi(m, "access_hash", 0);
    v->ready = 1;
    return TGL_OK;
}

static int album_fail_all(tgl_chats *s, const int64_t *ids, int n, int rc)
{
    int i;
    for (i = 0; i < n; i++)
        (void)send_fail(s, ids[i], rc);
    return rc;
}

/* The item local_id is on the server. Send the album if every other item is too: 1 sent, TGL_CHATS_ALBUM_WAIT not yet. */
static int album_send(tgl_chats *s, int64_t local_id)
{
    int64_t ids[TGL_ALBUM_MAX], album;
    int pi = pend_find(s, local_id), n = 0, i, rc, reply = 0, top = 0;
    size_t k;
    tgl_peer key;
    tgl_value *ip, *vec, *q, *res = NULL;
    if (pi < 0)
        return TGL_ERR_ARG;
    album = s->pd[pi].album;
    key = s->pd[pi].key;
    for (k = 0; k < s->npd; k++)
        if (!s->pd[k].done && s->pd[k].album == album) {
            if (!s->pd[k].vu->ready || n >= TGL_ALBUM_MAX)
                return TGL_CHATS_ALBUM_WAIT;
            if (n == 0)
                reply = s->pd[k].reply_id, top = s->pd[k].thread;
            ids[n++] = s->pd[k].local_id;
        }
    ip = input_peer(s, key);
    vec = tgl_v_vector();
    if (!ip || !vec) {
        tgl_value_free(ip); tgl_value_free(vec);
        return send_fail(s, local_id, TGL_ERR_ARG);
    }
    for (i = 0; i < n; i++) {
        const pend_t *p = &s->pd[pend_find(s, ids[i])];
        const vup_t *v = p->vu;
        tgl_value *id, *media;
        id = vobj(s, v->kind == UP_PHOTO ? "inputPhoto" : "inputDocument", "id", tgl_v_int(v->mid), "access_hash",
                  tgl_v_int(v->mhash), "file_reference", tgl_v_bytes(v->mref, (size_t)v->mreflen), END);
        media = vobj(s, v->kind == UP_PHOTO ? "inputMediaPhoto" : "inputMediaDocument", "id", id, END);
        media = vobj(s, "inputSingleMedia", "media", media, "random_id", tgl_v_int(p->random_id), "message", tgl_v_str(cs(p->text)), END);
        if (tgl_v_push(vec, add_entities(s, media, p->fmt)) != TGL_OK) {
            tgl_value_free(ip); tgl_value_free(vec);
            return send_fail(s, local_id, TGL_ERR_MEM);
        }
    }
    for (i = 0; i < n; i++)
        s->pd[pend_find(s, ids[i])].state = TGL_SEND_PENDING;
    bump_m(s);
    q = vobj(s, "messages.sendMultiMedia", "peer", ip, "multi_media", vec, END);
    q = add_reply(s, q, reply, top);
    rc = call(s, q, &res);
    if (rc == TGL_ERR_LOGGED_OUT)
        return rc;
    if (rc != TGL_OK) {
        if (rc == TGL_ERR_RPC) {
            const tgl_rpc_error *e = tgl_client_last_rpc_error(s->c);
            if (e && strcmp(e->message, "RANDOM_ID_DUPLICATE") == 0) {      /* an earlier try got through */
                for (i = 0; i < n; i++)
                    if ((pi = pend_find(s, ids[i])) >= 0)
                        s->pd[pi].dup = 1;
                if (peq(s->open, key) && s->hist_loaded)
                    mark_hist_stale(s);
                dialogs_stale(s);
            } else if (e && (strncmp(e->message, "FILE_", 5) == 0 || strncmp(e->message, "MEDIA_", 6) == 0)) {
                for (i = 0; i < n; i++)
                    if ((pi = pend_find(s, ids[i])) >= 0 && s->pd[pi].vu)
                        album_item_reset(s->pd[pi].vu);
            }
        }
        return album_fail_all(s, ids, n, rc);
    }
    apply_updates(s, res, 0);
    tgl_value_free(res);
    rc = 1;
    for (i = 0; i < n; i++) {
        pi = pend_find(s, ids[i]);
        if (pi < 0 || s->pd[pi].done)
            continue;
        if (s->pd[pi].hint) {
            s->pd[pi].done = 1;
            continue;
        }
        s->pd[pi].dup = 1;                        /* answered, but we cannot tell what happened */
        dialogs_stale(s);
        if (peq(s->open, key) && s->hist_loaded)
            mark_hist_stale(s);
        rc = send_fail(s, ids[i], TGL_ERR_PROTO);
    }
    pend_purge(s);
    bump_m(s);
    return rc;
}

int64_t tgl_chats_send_album_discard(tgl_chats *s, int64_t local_id)
{
    int64_t album = tgl_chats_send_album_of(s, local_id), next = 0;
    char *caption = NULL;
    tgl_fmt *fmt = NULL;
    size_t k;
    int pi, n, rc, ready = 1;
    if (!s || (pi = pend_find(s, local_id)) < 0)
        return TGL_ERR_ARG;
    if (album && s->pd[pi].text && s->pd[pi].text[0] && (caption = xdup(s->pd[pi].text)))
        fmt = tgl_fmt_dup(s->pd[pi].fmt);
    rc = tgl_chats_send_discard(s, local_id);
    if (rc != TGL_OK || !album) {
        free(caption); free(fmt);
        return rc;
    }
    n = album_count(s, album);
    for (k = 0; k < s->npd; k++) {
        pend_t *p = &s->pd[k];
        if (p->done || p->album != album)
            continue;
        if (caption) {                            /* the words of the album move to what is now its first item */
            sfree(&p->text);
            p->text = caption;
            free(p->fmt);
            p->fmt = fmt;
            caption = NULL; fmt = NULL;
        }
        if (n == 1) {                             /* alone: an ordinary message from here, uploaded again */
            p->album = 0;
            album_item_reset(p->vu);
            if (p->state != TGL_SEND_FAILED)
                next = p->local_id;
        } else if (!p->vu->ready) {
            ready = 0;
        } else if (p->state != TGL_SEND_FAILED) {
            next = p->local_id;
        }
    }
    free(caption); free(fmt);
    bump_m(s);
    return n == 1 || ready ? next : 0;
}

int tgl_chats_send_album_retry(tgl_chats *s, int64_t local_id)
{
    int64_t album = tgl_chats_send_album_of(s, local_id);
    size_t k;
    if (!album)
        return TGL_ERR_ARG;
    for (k = 0; k < s->npd; k++)
        if (!s->pd[k].done && s->pd[k].album == album && (s->pd[k].vu->ready || s->pd[k].local_id == local_id))
            s->pd[k].state = TGL_SEND_PENDING;
    bump_m(s);
    return TGL_OK;
}
