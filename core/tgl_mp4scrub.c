/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Removes from an MP4 we are about to send everything that is not needed to play it: the location, device and date tags that the
 * system writer and exporter may carry over from the original. It works on the file in place: a removed box becomes a "free" box
 * of the same size filled with zeros, so no offset in the sample tables moves and the media data is never held in memory.
 * Inside moov it keeps an ALLOW list, so a box nobody thought of is removed too; a track that is neither picture nor sound (timed
 * metadata) is removed together with its samples. A file this cannot be done to with certainty (fragmented, malformed) is refused. */
#include "tgl_mp4.h"
#include "tgl_common.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOOV_MAX (16u << 20)
#define CC(s) TGL_MP4_FOURCC((s)[0], (s)[1], (s)[2], (s)[3])

typedef struct {
    FILE *f;
    uint64_t size;
    int write, found;           /* found: something that should not be there */
    uint8_t *moov; size_t nmoov;
} scrub;

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static uint64_t be64(const uint8_t *p) { return ((uint64_t)be32(p) << 32) | be32(p + 4); }

static int all_zero(const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (p[i])
            return 0;
    return 1;
}

/* Zeros [off, off + n) of the file (or, when only looking, notes that they are not zero). */
static int zero_range(scrub *s, uint64_t off, uint64_t n)
{
    uint8_t buf[4096];
    if (off > s->size || n > s->size - off)
        return TGL_ERR_PROTO;
    while (n) {
        size_t k = n < sizeof buf ? (size_t)n : sizeof buf;
        if (fseek(s->f, (long)off, SEEK_SET) != 0 || fread(buf, 1, k, s->f) != k)
            return TGL_ERR_PROTO;
        if (!all_zero(buf, k)) {
            s->found = 1;
            memset(buf, 0, k);
            if (s->write && (fseek(s->f, (long)off, SEEK_SET) != 0 || fwrite(buf, 1, k, s->f) != k))
                return TGL_ERR_PROTO;
        }
        off += k;
        n -= k;
    }
    return TGL_OK;
}

/* Box header at p (n bytes available): total size and header length. 0 when it does not fit. */
static int box_at(const uint8_t *p, size_t n, size_t *size, size_t *hdr, uint32_t *type)
{
    uint64_t sz;
    if (n < 8)
        return 0;
    sz = be32(p);
    *type = be32(p + 4);
    *hdr = 8;
    if (sz == 1) {
        if (n < 16)
            return 0;
        sz = be64(p + 8);
        *hdr = 16;
    } else if (sz == 0) {
        sz = n;
    }
    if (sz < *hdr || sz > n)
        return 0;
    *size = (size_t)sz;
    return 1;
}

static const uint8_t *child(const uint8_t *p, size_t n, const char *name, size_t *len)
{
    size_t o = 0, size, hdr;
    uint32_t type;
    while (o < n && box_at(p + o, n - o, &size, &hdr, &type)) {
        if (type == CC(name)) {
            *len = size - hdr;
            return p + o + hdr;
        }
        o += size;
    }
    return NULL;
}

/* Zeros the media data of a track that is being removed: its chunks, from stco / co64, stsc and stsz. */
static int zero_samples(scrub *s, const uint8_t *trak, size_t n)
{
    const uint8_t *mdia, *minf, *stbl, *stco, *stsc, *stsz, *p;
    size_t nmdia, nminf, nstbl, nco, nsc, nsz, len;
    uint32_t chunks, runs, count, fixed, c, r = 0, sample = 0;
    int big = 0, rc;
    if (!(mdia = child(trak, n, "mdia", &nmdia)) || !(minf = child(mdia, nmdia, "minf", &nminf)) ||
        !(stbl = child(minf, nminf, "stbl", &nstbl)))
        return TGL_ERR_PROTO;
    stco = child(stbl, nstbl, "stco", &nco);
    if (!stco) {
        stco = child(stbl, nstbl, "co64", &nco);
        big = 1;
    }
    stsc = child(stbl, nstbl, "stsc", &nsc);
    stsz = child(stbl, nstbl, "stsz", &nsz);
    if (!stco || !stsc || !stsz || nco < 8 || nsc < 8 || nsz < 12)
        return TGL_ERR_PROTO;
    chunks = be32(stco + 4);
    runs = be32(stsc + 4);
    fixed = be32(stsz + 4);
    count = be32(stsz + 8);
    if (chunks > (nco - 8) / (big ? 8 : 4) || runs > (nsc - 8) / 12 || (!fixed && count > (nsz - 12) / 4) || count > (1u << 22))
        return TGL_ERR_PROTO;
    for (c = 0; c < chunks && sample < count; c++) {
        uint64_t off = big ? be64(stco + 8 + 8 * (size_t)c) : be32(stco + 8 + 4 * (size_t)c), total = 0;
        uint32_t per, i;
        while (r + 1 < runs && be32(stsc + 8 + 12 * (size_t)(r + 1)) <= c + 1)
            r++;
        if (!runs)
            return TGL_ERR_PROTO;
        p = stsc + 8 + 12 * (size_t)r;
        per = be32(p + 4);
        for (i = 0; i < per && sample < count; i++, sample++) {
            len = fixed ? fixed : be32(stsz + 12 + 4 * (size_t)sample);
            total += len;
        }
        rc = zero_range(s, off, total);
        if (rc != TGL_OK)
            return rc;
    }
    return TGL_OK;
}

/* 1 when the track is picture or sound. */
static int av_track(const uint8_t *trak, size_t n)
{
    const uint8_t *mdia, *hdlr;
    size_t nm, nh;
    if (!(mdia = child(trak, n, "mdia", &nm)) || !(hdlr = child(mdia, nm, "hdlr", &nh)) || nh < 12)
        return 0;
    return be32(hdlr + 8) == CC("vide") || be32(hdlr + 8) == CC("soun");
}

static int allowed(uint32_t parent, uint32_t type)
{
    static const struct { const char *parent, *kids; } t[] = {
        { "moov", "mvhd trak iods" },
        { "trak", "tkhd mdia edts tapt" },
        { "edts", "elst" },
        { "mdia", "mdhd hdlr minf elng" },
        { "minf", "vmhd smhd hdlr dinf stbl" },
        { "dinf", "dref" },
        { "stbl", "stsd stts ctts stss stsc stsz stz2 stco co64 sdtp sbgp sgpd cslg stps subs" },
    };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        const char *k;
        if (CC(t[i].parent) != parent)
            continue;
        for (k = t[i].kids; *k; k += k[4] ? 5 : 4)
            if (CC(k) == type)
                return 1;
    }
    return 0;
}

static int container(uint32_t type)
{
    return type == CC("trak") || type == CC("edts") || type == CC("mdia") || type == CC("minf") || type == CC("dinf") ||
           type == CC("stbl");
}

/* Turns the box into a zeroed "free" box in the moov buffer. */
static void blank(scrub *s, uint8_t *box, size_t size, size_t hdr)
{
    if (be32(box + 4) != CC("free") || !all_zero(box + hdr, size - hdr))
        s->found = 1;
    memcpy(box + 4, "free", 4);
    memset(box + hdr, 0, size - hdr);
}

static int walk(scrub *s, uint8_t *p, size_t n, uint32_t parent, int depth)
{
    size_t o = 0, size, hdr;
    uint32_t type;
    int rc;
    if (depth > TGL_MP4_MAX_DEPTH)
        return TGL_ERR_PROTO;
    while (o < n) {
        uint8_t *b = p + o;
        if (!box_at(b, n - o, &size, &hdr, &type))
            return TGL_ERR_PROTO;
        if (type == CC("mvex"))
            return TGL_ERR_PROTO;                                    /* fragmented: samples we cannot account for */
        if (type == CC("trak") && parent == CC("moov") && !av_track(b + hdr, size - hdr)) {
            rc = zero_samples(s, b + hdr, size - hdr);
            if (rc != TGL_OK)
                return rc;
            s->found = 1;
            blank(s, b, size, hdr);
        } else if (!allowed(parent, type)) {
            blank(s, b, size, hdr);
        } else if (type == CC("mvhd") || type == CC("tkhd") || type == CC("mdhd")) {
            /* creation and modification times */
            size_t len = size - hdr >= 4 && b[hdr] == 1 ? 16 : 8;
            if (size - hdr < 4 + len)
                return TGL_ERR_PROTO;
            if (!all_zero(b + hdr + 4, len)) {
                s->found = 1;
                memset(b + hdr + 4, 0, len);
            }
        } else if (container(type)) {
            rc = walk(s, b + hdr, size - hdr, type, depth + 1);
            if (rc != TGL_OK)
                return rc;
        }
        o += size;
    }
    return TGL_OK;
}

static int run(scrub *s, int *moov_first)
{
    uint64_t off = 0;
    int seen_moov = 0, seen_mdat = 0, boxes = 0, rc;
    long end;
    if (fseek(s->f, 0, SEEK_END) != 0 || (end = ftell(s->f)) <= 0)
        return TGL_ERR_PROTO;
    s->size = (uint64_t)end;
    while (off < s->size) {
        uint8_t h[16];
        uint64_t size;
        size_t hdr = 8, got = s->size - off < 16 ? (size_t)(s->size - off) : 16;
        uint32_t type;
        if (++boxes > TGL_MP4_MAX_BOXES || got < 8 || fseek(s->f, (long)off, SEEK_SET) != 0 || fread(h, 1, got, s->f) != got)
            return TGL_ERR_PROTO;
        size = be32(h);
        type = be32(h + 4);
        if (size == 1) {
            if (got < 16)
                return TGL_ERR_PROTO;
            size = be64(h + 8);
            hdr = 16;
        } else if (size == 0) {
            size = s->size - off;
        }
        if (size < hdr || size > s->size - off)
            return TGL_ERR_PROTO;
        if (type == CC("moov")) {
            if (seen_moov || size - hdr > MOOV_MAX)
                return TGL_ERR_PROTO;
            seen_moov = 1;
            if (moov_first)
                *moov_first = !seen_mdat;
            s->nmoov = (size_t)(size - hdr);
            s->moov = (uint8_t *)malloc(s->nmoov ? s->nmoov : 1);
            if (!s->moov)
                return TGL_ERR_MEM;
            if (fseek(s->f, (long)(off + hdr), SEEK_SET) != 0 || fread(s->moov, 1, s->nmoov, s->f) != s->nmoov)
                return TGL_ERR_PROTO;
            rc = walk(s, s->moov, s->nmoov, CC("moov"), 1);
            if (rc != TGL_OK)
                return rc;
            if (s->write && (fseek(s->f, (long)(off + hdr), SEEK_SET) != 0 || fwrite(s->moov, 1, s->nmoov, s->f) != s->nmoov))
                return TGL_ERR_PROTO;
        } else if (type == CC("mdat")) {
            seen_mdat = 1;
        } else if (type != CC("ftyp")) {
            if (type == CC("moof"))
                return TGL_ERR_PROTO;
            /* udta, meta, uuid, free, wide and anything unknown */
            rc = zero_range(s, off + hdr, size - hdr);
            if (rc != TGL_OK)
                return rc;
            if (type != CC("free") && type != CC("wide")) {
                s->found = 1;
                if (s->write && (fseek(s->f, (long)(off + 4), SEEK_SET) != 0 || fwrite("free", 1, 4, s->f) != 4))
                    return TGL_ERR_PROTO;
            }
        }
        off += size;
    }
    return seen_moov && seen_mdat ? TGL_OK : TGL_ERR_PROTO;
}

static int scrub_path(const char *path, int write, int *found, int *moov_first)
{
    scrub s;
    int rc;
    memset(&s, 0, sizeof s);
    s.write = write;
    s.f = path ? fopen(path, write ? "r+b" : "rb") : NULL;
    if (!s.f)
        return TGL_ERR_ARG;
    rc = run(&s, moov_first);
    free(s.moov);
    if (fclose(s.f) != 0 && rc == TGL_OK)
        rc = TGL_ERR_PROTO;
    if (found)
        *found = s.found;
    return rc;
}

int tgl_mp4_scrub_file(const char *path)
{
    int found = 0, rc = scrub_path(path, 1, NULL, NULL);
    if (rc != TGL_OK)
        return rc;
    /* Looked at again: a damaged table could have pointed the zeroing somewhere it was then written over. */
    rc = scrub_path(path, 0, &found, NULL);
    return rc != TGL_OK ? rc : found ? TGL_ERR_PROTO : TGL_OK;
}

int tgl_mp4_file_clean(const char *path, int *moov_first)
{
    int found = 0, rc;
    if (moov_first)
        *moov_first = 0;
    rc = scrub_path(path, 0, &found, moov_first);
    return rc != TGL_OK ? -1 : found;
}
