/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* HEIF container reader, see tgl_heif.h. */
#include "tgl_heif.h"
#include "tgl_client.h"            /* the error codes */
#include <string.h>

#define MAX_ITEMS  1024
#define MAX_PROPS  256
#define MAX_ASSOC  16                       /* properties of one item we keep */

typedef struct { const uint8_t *p; size_t n; } box_t;

static uint32_t be16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }
static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

/* An unsigned big endian number of `size` bytes (0, 4 or 8) at *pos; 0 on overrun or above 32 bits. */
static int num(box_t b, size_t *pos, unsigned size, uint64_t *out)
{
    uint64_t v = 0;
    unsigned i;
    if (size > 8 || b.n - *pos < size)
        return 0;
    for (i = 0; i < size; i++)
        v = (v << 8) | b.p[*pos + i];
    *pos += size;
    *out = v;
    return v <= 0xffffffffu;
}

/* The next box of `in` from *pos: its type and payload. 0 at the end, -1 when malformed. */
static int next_box(box_t in, size_t *pos, char type[4], box_t *body)
{
    size_t left = in.n - *pos, head = 8;
    uint64_t size;
    const uint8_t *p = in.p + *pos;
    if (left == 0)
        return 0;
    if (left < 8)
        return -1;
    size = be32(p);
    if (size == 1) {
        if (left < 16 || be32(p + 8) != 0)
            return -1;
        size = be32(p + 12);
        head = 16;
    } else if (size == 0) {
        size = left;
    }
    if (size < head || size > left)
        return -1;
    memcpy(type, p + 4, 4);
    body->p = p + head;
    body->n = (size_t)size - head;
    *pos += (size_t)size;
    return 1;
}

static int find_box(box_t in, const char *want, box_t *out)
{
    size_t pos = 0;
    char t[4];
    box_t b;
    while (next_box(in, &pos, t, &b) == 1)
        if (memcmp(t, want, 4) == 0) {
            *out = b;
            return 1;
        }
    return 0;
}

int tgl_heif_sniff(const uint8_t *file, size_t n)
{
    static const char *brands[] = { "heic", "heix", "heim", "heis", "hevc", "mif1", "msf1" };
    size_t size, i, k;
    if (!file || n < 16 || memcmp(file + 4, "ftyp", 4) != 0)
        return 0;
    size = be32(file);
    if (size < 16 || size > n || size > 512)
        return 0;
    for (i = 8; i + 4 <= size; i += 4) {
        if (i == 12)
            continue;                                 /* minor version */
        if (memcmp(file + i, "avif", 4) == 0)
            return 0;                                 /* AV1 pictures: not for this decoder */
        for (k = 0; k < sizeof brands / sizeof brands[0]; k++)
            if (memcmp(file + i, brands[k], 4) == 0)
                return 1;
    }
    return 0;
}

typedef struct {
    box_t file, iinf, iloc, iref, ipco, ipma, idat;
    box_t prop[MAX_PROPS];
    char ptype[MAX_PROPS][4];
    int nprop;
} heif_ctx;

/* The type of item `id` (infe version 2 or 3). */
static int item_type(const heif_ctx *c, uint32_t id, char type[4])
{
    box_t in = c->iinf, b;
    size_t pos, skip;
    char t[4];
    int count = 0;
    if (in.n < 6)
        return 0;
    skip = in.p[0] == 0 ? 6 : 8;
    if (in.n < skip)
        return 0;
    in.p += skip; in.n -= skip;
    pos = 0;
    while (count++ < MAX_ITEMS && next_box(in, &pos, t, &b) == 1) {
        size_t at;
        uint32_t iid;
        if (memcmp(t, "infe", 4) != 0 || b.n < 4 || (b.p[0] != 2 && b.p[0] != 3))
            continue;
        at = b.p[0] == 2 ? 6 : 8;
        if (b.n < at + 6)
            continue;
        iid = b.p[0] == 2 ? be16(b.p + 4) : be32(b.p + 4);
        if (iid != id)
            continue;
        memcpy(type, b.p + at + 2, 4);
        return 1;
    }
    return 0;
}

/* Where the bytes of item `id` are. One extent only (cameras write one); construction by another item is not supported. */
static int item_data(const heif_ctx *c, uint32_t id, tgl_heif_span *out)
{
    box_t b = c->iloc;
    size_t pos = 6;
    unsigned ver, os, ls, bs, is;
    uint32_t count, i;
    if (b.n < 8)
        return TGL_ERR_PROTO;
    ver = b.p[0];
    if (ver > 2)
        return TGL_ERR_UNSUPPORTED;
    os = b.p[4] >> 4; ls = b.p[4] & 15; bs = b.p[5] >> 4; is = ver ? b.p[5] & 15 : 0;
    if ((os != 0 && os != 4 && os != 8) || (ls != 4 && ls != 8) || (bs != 0 && bs != 4 && bs != 8) || (is != 0 && is != 4 && is != 8))
        return TGL_ERR_PROTO;
    if (ver < 2) {
        count = be16(b.p + pos); pos += 2;
    } else {
        if (b.n < pos + 4)
            return TGL_ERR_PROTO;
        count = be32(b.p + pos); pos += 4;
    }
    if (count > MAX_ITEMS)
        return TGL_ERR_UNSUPPORTED;
    for (i = 0; i < count; i++) {
        uint64_t iid, cm = 0, dref, base, ext, idx, off = 0, len = 0;
        uint32_t e;
        if (!num(b, &pos, ver < 2 ? 2 : 4, &iid) || (ver && !num(b, &pos, 2, &cm)) || !num(b, &pos, 2, &dref) ||
            !num(b, &pos, bs, &base) || !num(b, &pos, 2, &ext) || ext > MAX_ITEMS)
            return TGL_ERR_PROTO;
        for (e = 0; e < ext; e++) {
            uint64_t o, l;
            if (!num(b, &pos, is, &idx) || !num(b, &pos, os, &o) || !num(b, &pos, ls, &l))
                return TGL_ERR_PROTO;
            off = o; len = l;
        }
        if ((uint32_t)iid != id)
            continue;
        if (ext != 1 || dref != 0 || (cm & 15) > 1)
            return TGL_ERR_UNSUPPORTED;
        {
            box_t src = (cm & 15) == 1 ? c->idat : c->file;
            uint64_t at = base + off;
            if (!src.p || at > src.n || len > src.n - at || len == 0)
                return TGL_ERR_PROTO;
            out->p = src.p + (size_t)at;
            out->n = (size_t)len;
            return TGL_OK;
        }
    }
    return TGL_ERR_PROTO;
}

/* The property boxes of item `id`, in association order (indexes into c->prop). Returns how many. */
static int item_props(const heif_ctx *c, uint32_t id, int idx[MAX_ASSOC])
{
    box_t b = c->ipma;
    size_t pos = 8;
    uint32_t count, i;
    int wide, n = 0;
    if (b.n < 8 || b.p[0] > 1)
        return 0;
    wide = b.p[3] & 1;
    count = be32(b.p + 4);
    if (count > MAX_ITEMS)
        return 0;
    for (i = 0; i < count; i++) {
        uint64_t iid, na, v;
        uint32_t k;
        if (!num(b, &pos, b.p[0] ? 4 : 2, &iid) || !num(b, &pos, 1, &na))
            return 0;
        for (k = 0; k < na; k++) {
            int p;
            if (!num(b, &pos, wide ? 2 : 1, &v))
                return 0;
            p = (int)(v & (wide ? 0x7fff : 0x7f));
            if ((uint32_t)iid == id && p >= 1 && p <= c->nprop && n < MAX_ASSOC)
                idx[n++] = p - 1;
        }
        if ((uint32_t)iid == id)
            return n;
    }
    return 0;
}

static const box_t *prop_of(const heif_ctx *c, const int *idx, int n, const char *type)
{
    int i;
    for (i = 0; i < n; i++)
        if (memcmp(c->ptype[idx[i]], type, 4) == 0)
            return &c->prop[idx[i]];
    return NULL;
}

static int ispe_of(const heif_ctx *c, const int *idx, int n, int *w, int *h)
{
    const box_t *b = prop_of(c, idx, n, "ispe");
    uint32_t uw, uh;
    if (!b || b->n < 12)
        return 0;
    uw = be32(b->p + 4); uh = be32(b->p + 8);
    if (uw == 0 || uh == 0 || uw > TGL_HEIF_MAX_SIDE || uh > TGL_HEIF_MAX_SIDE)
        return 0;
    *w = (int)uw; *h = (int)uh;
    return 1;
}

/* One hvc1 item as tile `t`: its data and configuration; every tile must have the size and configuration of the first. */
static int add_tile(const heif_ctx *c, uint32_t id, tgl_heif *out, int t)
{
    char type[4];
    int idx[MAX_ASSOC], n, w, h, rc;
    const box_t *cfg;
    if (!item_type(c, id, type))
        return TGL_ERR_PROTO;
    if (memcmp(type, "hvc1", 4) != 0)
        return TGL_ERR_UNSUPPORTED;
    n = item_props(c, id, idx);
    cfg = prop_of(c, idx, n, "hvcC");
    if (!cfg || cfg->n < 23 || cfg->n > 65536 || !ispe_of(c, idx, n, &w, &h))
        return TGL_ERR_PROTO;
    if (t == 0) {
        out->tile_w = w; out->tile_h = h;
        out->config.p = cfg->p; out->config.n = cfg->n;
    } else if (w != out->tile_w || h != out->tile_h || cfg->n != out->config.n || memcmp(cfg->p, out->config.p, cfg->n) != 0) {
        return TGL_ERR_UNSUPPORTED;
    }
    rc = item_data(c, id, &out->data[t]);
    return rc;
}

/* The tiles of grid `id` (iref "dimg", in order). */
static int grid_tiles(const heif_ctx *c, uint32_t id, tgl_heif *out)
{
    box_t in = c->iref, b;
    size_t pos = 0;
    char t[4];
    int wide, count = 0;
    if (in.n < 4)
        return TGL_ERR_PROTO;
    wide = in.p[0] != 0;
    in.p += 4; in.n -= 4;
    while (count++ < MAX_ITEMS && next_box(in, &pos, t, &b) == 1) {
        size_t at = 0;
        uint64_t from, refs, to;
        int i, rc;
        if (memcmp(t, "dimg", 4) != 0)
            continue;
        if (!num(b, &at, wide ? 4 : 2, &from) || !num(b, &at, 2, &refs))
            return TGL_ERR_PROTO;
        if ((uint32_t)from != id)
            continue;
        if (refs != (uint64_t)out->ntiles)
            return TGL_ERR_PROTO;
        for (i = 0; i < out->ntiles; i++) {
            if (!num(b, &at, wide ? 4 : 2, &to))
                return TGL_ERR_PROTO;
            rc = add_tile(c, (uint32_t)to, out, i);
            if (rc != TGL_OK)
                return rc;
        }
        return TGL_OK;
    }
    return TGL_ERR_PROTO;
}

/* The clean aperture: centred on the picture, moved by the offsets (fractions). Rounding as libheif does it: size to the nearest
 * pixel, position downwards. A box that does not lie inside the picture is ignored. */
static void read_clap(const box_t *p, tgl_heif *out)
{
    uint32_t wn, wd, hn, hd, xd, yd;
    int64_t xn, yn, w, h, x2, y2, x, y;
    if (p->n < 32)
        return;
    wn = be32(p->p); wd = be32(p->p + 4); hn = be32(p->p + 8); hd = be32(p->p + 12);
    xn = (int32_t)be32(p->p + 16); xd = be32(p->p + 20); yn = (int32_t)be32(p->p + 24); yd = be32(p->p + 28);
    if (!wd || !hd || !xd || !yd || xd > (1u << 20) || yd > (1u << 20))
        return;
    w = ((int64_t)wn + wd / 2) / wd;
    h = ((int64_t)hn + hd / 2) / hd;
    if (w < 1 || h < 1 || w > out->width || h > out->height)
        return;
    x2 = 2 * xn + (out->width - w) * (int64_t)xd;           /* twice the left edge, in units of 1/xd */
    y2 = 2 * yn + (out->height - h) * (int64_t)yd;
    if (x2 < 0 || y2 < 0)
        return;
    x = x2 / (2 * (int64_t)xd);
    y = y2 / (2 * (int64_t)yd);
    if (x + w > out->width || y + h > out->height)
        return;
    out->crop_x = (int)x; out->crop_y = (int)y; out->crop_w = (int)w; out->crop_h = (int)h;
}

int tgl_heif_parse(const uint8_t *file, size_t n, tgl_heif *out)
{
    heif_ctx c;
    box_t meta, pitm, iprp, b;
    size_t pos = 0;
    uint32_t primary;
    char type[4], t[4];
    int idx[MAX_ASSOC], np, i, rc, seen_rot = 0;

    if (!out)
        return TGL_ERR_ARG;
    memset(out, 0, sizeof *out);
    if (!tgl_heif_sniff(file, n))
        return TGL_ERR_PROTO;
    memset(&c, 0, sizeof c);
    c.file.p = file; c.file.n = n;
    if (!find_box(c.file, "meta", &meta) || meta.n < 4)
        return TGL_ERR_PROTO;
    meta.p += 4; meta.n -= 4;                     /* full box */
    if (!find_box(meta, "pitm", &pitm) || pitm.n < 6 || !find_box(meta, "iinf", &c.iinf) || !find_box(meta, "iloc", &c.iloc) ||
        !find_box(meta, "iprp", &iprp) || !find_box(iprp, "ipco", &c.ipco) || !find_box(iprp, "ipma", &c.ipma))
        return TGL_ERR_PROTO;
    if (!find_box(meta, "iref", &c.iref)) c.iref.n = 0;
    if (!find_box(meta, "idat", &c.idat)) c.idat.p = NULL;
    while (c.nprop < MAX_PROPS) {
        rc = next_box(c.ipco, &pos, t, &b);
        if (rc < 0)
            return TGL_ERR_PROTO;
        if (rc == 0)
            break;
        memcpy(c.ptype[c.nprop], t, 4);
        c.prop[c.nprop++] = b;
    }
    if (pitm.p[0] == 0) primary = be16(pitm.p + 4);
    else if (pitm.n >= 8) primary = be32(pitm.p + 4);
    else return TGL_ERR_PROTO;
    if (!item_type(&c, primary, type))
        return TGL_ERR_PROTO;
    np = item_props(&c, primary, idx);

    if (memcmp(type, "grid", 4) == 0) {
        tgl_heif_span g;
        int large, w, h;
        rc = item_data(&c, primary, &g);
        if (rc != TGL_OK)
            return rc;
        if (g.n < 8 || g.p[0] != 0)
            return TGL_ERR_PROTO;
        large = g.p[1] & 1;
        if (large && g.n < 12)
            return TGL_ERR_PROTO;
        out->rows = g.p[2] + 1;
        out->cols = g.p[3] + 1;
        w = large ? (int)(be32(g.p + 4) & 0x7fffffff) : (int)be16(g.p + 4);
        h = large ? (int)(be32(g.p + 8) & 0x7fffffff) : (int)be16(g.p + 6);
        if (out->rows * out->cols > TGL_HEIF_MAX_TILES || w <= 0 || h <= 0 || w > TGL_HEIF_MAX_SIDE || h > TGL_HEIF_MAX_SIDE ||
            (uint64_t)w * (uint64_t)h > TGL_HEIF_MAX_PIXELS)
            return TGL_ERR_UNSUPPORTED;
        out->width = w; out->height = h;
        out->ntiles = out->rows * out->cols;
        rc = grid_tiles(&c, primary, out);
        if (rc != TGL_OK)
            return rc;
        if ((uint64_t)out->tile_w * (uint64_t)out->tile_h > TGL_HEIF_MAX_TILE)
            return TGL_ERR_UNSUPPORTED;
        /* The tiles cover the picture, and no row or column of them is wholly outside it. */
        if ((int64_t)out->tile_w * out->cols < w || (int64_t)out->tile_h * out->rows < h ||
            (int64_t)out->tile_w * (out->cols - 1) >= w || (int64_t)out->tile_h * (out->rows - 1) >= h)
            return TGL_ERR_PROTO;
    } else if (memcmp(type, "hvc1", 4) == 0) {
        out->rows = out->cols = out->ntiles = 1;
        rc = add_tile(&c, primary, out, 0);
        if (rc != TGL_OK)
            return rc;
        if ((uint64_t)out->tile_w * (uint64_t)out->tile_h > TGL_HEIF_MAX_SINGLE)
            return TGL_ERR_UNSUPPORTED;
        out->width = out->tile_w; out->height = out->tile_h;
    } else {
        return TGL_ERR_UNSUPPORTED;
    }

    /* Rotation and mirror in the order they are associated. The orientation a camera also writes into the EXIF data describes the
     * same turn and is not applied a second time (the container's properties are the normative ones). */
    out->crop_w = out->width; out->crop_h = out->height;
    for (i = 0; i < np; i++) {
        const box_t *p = &c.prop[idx[i]];
        if (memcmp(c.ptype[idx[i]], "clap", 4) == 0 && !seen_rot && !out->mirror) {
            read_clap(p, out);                      /* the usual order; one that follows a turn is ignored */
        } else if (memcmp(c.ptype[idx[i]], "irot", 4) == 0 && p->n >= 1) {
            out->rotation = p->p[0] & 3;
            seen_rot = 1;
        } else if (memcmp(c.ptype[idx[i]], "imir", 4) == 0 && p->n >= 1) {
            out->mirror = (p->p[0] & 1) ? 1 : 2;
            out->mirror_first = !seen_rot;
        }
    }
    {
        const box_t *p = prop_of(&c, idx, np, "colr");
        if (p && p->n >= 11 && memcmp(p->p, "nclx", 4) == 0) {
            out->has_nclx = 1;
            out->matrix = (int)be16(p->p + 8);
            out->full_range = p->p[10] >> 7;
        }
    }
    return TGL_OK;
}
