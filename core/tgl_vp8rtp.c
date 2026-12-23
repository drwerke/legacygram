/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_vp8rtp.h"
#include "tgl_h264rtp.h"
#include <stdlib.h>
#include <string.h>

#define NACK_TRIES 4                /* then the packet is given up: a link that lost it four times will not deliver a fifth in time */
#define NACK_STALE_MS 1500          /* nothing is asked for that has been missing this long */
#define NACK_PER_S 60               /* requests in one second, all packets together: recovery must not crowd out the voice */
#define NACK_GAP_MAX 120            /* more than this missing at once is a blackout: a new key frame, not a hundred requests */

size_t tgl_vp8_packetize(const uint8_t *frame, size_t n, unsigned pid, int idx, uint8_t *out, size_t cap, int *last)
{
    const size_t room = TGL_VP8_MAX_PAYLOAD - TGL_VP8_DESC;
    size_t off, len;
    if (!frame || !out || idx < 0 || cap < TGL_VP8_MAX_PAYLOAD || n == 0) return 0;
    off = (size_t)idx * room;
    if (off >= n) return 0;
    len = n - off < room ? n - off : room;
    out[0] = (uint8_t)(0x80 | (idx == 0 ? 0x10 : 0));        /* X, and S on the first packet, partition 0 */
    out[1] = 0x80;                                           /* I */
    out[2] = (uint8_t)(0x80 | ((pid >> 8) & 0x7F));
    out[3] = (uint8_t)pid;
    memcpy(out + TGL_VP8_DESC, frame + off, len);
    if (last) *last = off + len >= n;
    return TGL_VP8_DESC + len;
}

int tgl_vp8_keyframe(const uint8_t *f, size_t n, int *w, int *h)
{
    if (!f || n < 10 || (f[0] & 1) || f[3] != 0x9d || f[4] != 0x01 || f[5] != 0x2a) return 0;
    if (w) *w = (f[6] | (f[7] << 8)) & 0x3fff;
    if (h) *h = (f[8] | (f[9] << 8)) & 0x3fff;
    return 1;
}

/* Length of the payload descriptor, -1 when it runs past the packet. *start: first packet of a frame. */
static int desc_len(const uint8_t *p, size_t n, int *start)
{
    size_t h = 1;
    if (n < 1) return -1;
    *start = (p[0] & 0x10) && (p[0] & 0x07) == 0;
    if (p[0] & 0x80) {
        uint8_t x;
        if (n < 2) return -1;
        x = p[1]; h = 2;
        if (x & 0x80) { if (h >= n) return -1; h += (p[h] & 0x80) ? 2 : 1; }
        if (x & 0x40) h += 1;
        if (x & 0x30) h += 1;
    }
    return h <= n ? (int)h : -1;
}

typedef struct {
    int64_t seq;                  /* extended sequence number this slot currently stands for, -1 = none */
    uint8_t have, start, marker, tries;
    uint16_t len;
    uint32_t ts;
    int64_t missed_at, asked_at;
    uint8_t data[TGL_VP8_SLOT_DATA];
} slot;

struct tgl_vp8rx {
    int started, need_key, h264;
    int64_t next, high;           /* first sequence number not yet delivered; highest seen */
    int64_t hole_at;              /* since when `next` cannot move, 0 = not stuck */
    int64_t ask_window; int asked;
    tgl_vp8rx_stats st;
    slot s[TGL_VP8_SLOTS];
};

tgl_vp8rx *tgl_vp8rx_new(void)
{
    tgl_vp8rx *r = (tgl_vp8rx *)malloc(sizeof *r);
    if (r) { r->h264 = 0; tgl_vp8rx_reset(r); }
    return r;
}
void tgl_vp8rx_free(tgl_vp8rx *r) { free(r); }

void tgl_vp8rx_reset(tgl_vp8rx *r)
{
    int i;
    r->started = 0; r->need_key = 1; r->next = r->high = 0; r->hole_at = 0; r->ask_window = 0; r->asked = 0;
    memset(&r->st, 0, sizeof r->st);
    for (i = 0; i < TGL_VP8_SLOTS; i++) { r->s[i].seq = -1; r->s[i].have = 0; }
}

void tgl_vp8rx_set_h264(tgl_vp8rx *r, int h264)
{
    h264 = h264 != 0;
    if (r->h264 == h264) return;
    r->h264 = h264;
    tgl_vp8rx_reset(r);
}

static slot *at(tgl_vp8rx *r, int64_t seq) { return &r->s[(uint64_t)seq % TGL_VP8_SLOTS]; }
static slot *got(tgl_vp8rx *r, int64_t seq) { slot *s = at(r, seq); return s->seq == seq && s->have ? s : NULL; }

void tgl_vp8rx_put(tgl_vp8rx *r, uint16_t seq, uint32_t ts, int marker, const uint8_t *p, size_t n, int64_t now)
{
    int64_t ext, i;
    int start = 0, h = 0;
    slot *s;
    if (n) {
        if (r->h264) h = tgl_h264_peek(p, n, &start);        /* the payload is kept whole; start: may open a key picture */
        else h = desc_len(p, n, &start);
        if (h < 0 || n - (size_t)h > TGL_VP8_SLOT_DATA) { r->st.bad++; return; }
    }
    if (!r->started) {
        r->started = 1; r->next = 0x10000 + seq; r->high = r->next - 1;
        if (r->h264) r->next -= 32;                          /* the parameter sets may have been overtaken: still take them */
    }
    ext = r->high + (int16_t)(uint16_t)(seq - (uint16_t)r->high);
    if (ext < r->next) { r->st.late++; return; }
    if (ext - r->next >= TGL_VP8_SLOTS) {                   /* too far ahead: the stream jumped or most of it was lost */
        r->st.resets++;
        for (i = 0; i < TGL_VP8_SLOTS; i++) { r->s[i].seq = -1; r->s[i].have = 0; }
        r->next = ext; r->high = ext - 1; r->need_key = 1; r->hole_at = 0;
    }
    for (i = r->high + 1; i < ext; i++) {                   /* remember what is missing */
        s = at(r, i);
        s->seq = i; s->have = 0; s->tries = 0; s->missed_at = now; s->asked_at = 0;
    }
    s = at(r, ext);
    if (s->seq == ext && s->have) { r->st.duplicate++; return; }
    s->seq = ext; s->have = 1; s->ts = ts; s->marker = (uint8_t)(marker != 0); s->start = (uint8_t)start;
    s->len = (uint16_t)(n ? n - (size_t)h : 0);
    if (s->len) memcpy(s->data, p + h, s->len);
    if (ext > r->high) r->high = ext;
    r->st.packets++;
}

/* A frame starting at `from`: its last sequence number, or -1 when incomplete (*hole = first missing) or malformed (*hole = -1). */
static int64_t frame_end(tgl_vp8rx *r, int64_t from, int64_t *hole)
{
    int64_t i;
    uint32_t ts = at(r, from)->ts;
    *hole = -1;
    for (i = from; i <= r->high; i++) {
        slot *s = got(r, i);
        if (!s) { *hole = i; return -1; }
        if (r->h264) { if (s->ts != ts) return i - 1; }        /* a new time stamp closes a frame as surely as the marker */
        else if (s->ts != ts || (i > from && s->start)) return -1;   /* the frame changed without its marker */
        if (s->marker) return i;
    }
    *hole = i;
    return -1;
}

/* The first complete key frame at or after r->next, -1 when none. */
static int64_t find_key(tgl_vp8rx *r)
{
    int64_t i, hole;
    for (i = r->next; i <= r->high; i++) {
        slot *s = got(r, i);
        if (!s || !s->start || !s->len) continue;
        if (r->h264) {                       /* an SPS, or an IDR right after the end of the picture before: never mid picture */
            slot *b = got(r, i - 1);
            if (s->start != 2 && !(b && (b->ts != s->ts || b->marker))) continue;
        } else if (!tgl_vp8_keyframe(s->data, s->len, NULL, NULL)) continue;
        if (frame_end(r, i, &hole) >= 0) return i;
    }
    return -1;
}

static int hole_wait(int rtt_ms)
{
    int w = rtt_ms > 0 ? rtt_ms * 2 + 100 : 300;
    return w < 150 ? 150 : w > 900 ? 900 : w;
}

void tgl_vp8rx_lose(tgl_vp8rx *r) { r->need_key = 1; }
int tgl_vp8rx_need_key(const tgl_vp8rx *r) { return r->started && r->need_key; }
void tgl_vp8rx_stats_get(const tgl_vp8rx *r, tgl_vp8rx_stats *out) { *out = r->st; }

int tgl_vp8rx_pop(tgl_vp8rx *r, int64_t now, int rtt_ms, uint8_t *out, size_t cap, size_t *n, int *key, uint32_t *ts, uint16_t *last_seq)
{
    int guard;
    if (!r->started) return 0;
    for (guard = 0; guard < 2 * TGL_VP8_SLOTS; guard++) {
        int64_t end, hole = -1, i;
        slot *s;
        size_t len = 0;
        if (r->need_key) {
            int64_t k = find_key(r);
            if (k < 0) {
                if (r->high - r->next > TGL_VP8_SLOTS / 2) r->next = r->high - TGL_VP8_SLOTS / 4;    /* stay inside the window */
                return 0;
            }
            r->next = k; r->need_key = 0; r->hole_at = 0;
        }
        if (r->next > r->high) return 0;
        s = got(r, r->next);
        if (s && s->len == 0) { r->next++; r->hole_at = 0; continue; }        /* padding */
        if (s && !r->h264 && !s->start) { r->need_key = 1; r->st.lost_frames++; r->next++; continue; }
        if (s) {
            end = frame_end(r, r->next, &hole);
            if (end >= 0) {
                int skip = 0;
                size_t fu = (size_t)-1;
                for (i = r->next; i <= end; i++) {
                    slot *x = got(r, i);
                    if (r->h264) {
                        if (x->len && tgl_h264_append(x->data, x->len, out, cap < TGL_VP8_MAX_FRAME ? cap : TGL_VP8_MAX_FRAME, &len, &fu) != 0) { skip = 1; break; }
                        continue;
                    }
                    if (len + x->len > cap || len + x->len > TGL_VP8_MAX_FRAME) { skip = 1; break; }
                    memcpy(out + len, x->data, x->len);
                    len += x->len;
                }
                if (skip || fu != (size_t)-1 || !len) { r->need_key = 1; r->st.lost_frames++; r->next = end + 1; continue; }
                *n = len; *ts = s->ts; *last_seq = (uint16_t)end;
                *key = r->h264 ? tgl_h264_is_idr(out, len) : tgl_vp8_keyframe(out, len, NULL, NULL);
                r->next = end + 1; r->hole_at = 0; r->st.frames++;
                return 1;
            }
            if (hole < 0) { r->need_key = 1; r->st.lost_frames++; r->next++; continue; }
        }
        /* a hole at or after `next`: wait for the retransmission, unless a later key frame makes it pointless */
        if (s && hole > r->high) return 0;                                    /* the rest has simply not arrived yet */
        if (!r->hole_at) r->hole_at = now;
        {
            int64_t k = find_key(r);
            if (k > r->next) { r->next = k; r->hole_at = 0; r->st.lost_frames++; continue; }
        }
        if (now - r->hole_at < hole_wait(rtt_ms)) return 0;
        r->st.lost_frames++; r->need_key = 1; r->hole_at = 0;
        r->next = (hole > r->next ? hole : r->next) + 1;
    }
    return 0;
}

int tgl_vp8rx_nacks(tgl_vp8rx *r, int64_t now, int rtt_ms, uint16_t *out, int max)
{
    int64_t i, from;
    int n = 0, missing = 0, again = rtt_ms > 0 ? rtt_ms + 20 : 120;
    if (!r->started) return 0;
    from = r->next;
    if (r->need_key) {                                       /* only a key frame helps: ask for its pieces, not for older ones */
        from = r->high - 24 > from ? r->high - 24 : from;
        for (i = r->high; i >= r->next; i--) {
            slot *s = got(r, i);
            if (s && s->start && s->len && tgl_vp8_keyframe(s->data, s->len, NULL, NULL)) { from = i; break; }
        }
    }
    for (i = from; i < r->high; i++) { slot *s = at(r, i); if (s->seq == i && !s->have) missing++; }
    if (missing > NACK_GAP_MAX) { r->need_key = 1; return 0; }
    if (now - r->ask_window >= 1000) { r->ask_window = now; r->asked = 0; }
    for (i = from; i < r->high && n < max && r->asked < NACK_PER_S; i++) {
        slot *s = at(r, i);
        if (s->seq != i || s->have || s->tries >= NACK_TRIES || now - s->missed_at < 10 || now - s->missed_at > NACK_STALE_MS) continue;
        if (s->asked_at && now - s->asked_at < (int64_t)again << (s->tries - 1)) continue;     /* each time twice as patient */
        s->asked_at = now; s->tries++; r->asked++;
        out[n++] = (uint16_t)i;
    }
    return n;
}
