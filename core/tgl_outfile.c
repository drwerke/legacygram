/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Files we send as they are, see tgl_outfile.h. */
#include "tgl_outfile.h"
#include "tgl_common.h"
#include "tgl_jpeg.h"
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static int mime_ok(const char *m)
{
    const char *slash = m ? strchr(m, '/') : NULL;
    size_t i, n = m ? strlen(m) : 0;
    if (!slash || slash == m || !slash[1] || strchr(slash + 1, '/') || n > 60)
        return 0;
    for (i = 0; i < n; i++)
        if (!((m[i] >= 'a' && m[i] <= 'z') || (m[i] >= 'A' && m[i] <= 'Z') || (m[i] >= '0' && m[i] <= '9') || strchr("/.+-_", m[i])))
            return 0;
    return 1;
}

void tgl_mime_for_file(const char *claimed, const char *name, char *out, size_t cap)
{
    static const char *const map[][2] = {
        { "jpg", "image/jpeg" }, { "jpeg", "image/jpeg" }, { "png", "image/png" }, { "gif", "image/gif" }, { "tif", "image/tiff" },
        { "tiff", "image/tiff" }, { "bmp", "image/bmp" }, { "webp", "image/webp" }, { "heic", "image/heic" }, { "pdf", "application/pdf" },
        { "txt", "text/plain" }, { "log", "text/plain" }, { "md", "text/markdown" }, { "csv", "text/csv" }, { "rtf", "application/rtf" },
        { "html", "text/html" }, { "htm", "text/html" }, { "xml", "application/xml" }, { "json", "application/json" },
        { "vcf", "text/vcard" }, { "ics", "text/calendar" },
        { "doc", "application/msword" }, { "docx", "application/vnd.openxmlformats-officedocument.wordprocessingml.document" },
        { "xls", "application/vnd.ms-excel" }, { "xlsx", "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet" },
        { "ppt", "application/vnd.ms-powerpoint" },
        { "pptx", "application/vnd.openxmlformats-officedocument.presentationml.presentation" },
        { "zip", "application/zip" }, { "rar", "application/vnd.rar" }, { "7z", "application/x-7z-compressed" },
        { "gz", "application/gzip" }, { "epub", "application/epub+zip" }, { "mp3", "audio/mpeg" }, { "m4a", "audio/mp4" },
        { "aac", "audio/aac" }, { "wav", "audio/wav" }, { "ogg", "audio/ogg" }, { "mp4", "video/mp4" }, { "m4v", "video/mp4" },
        { "mov", "video/quicktime" }, { "3gp", "video/3gpp" }, { "ipa", "application/octet-stream" },
    };
    const char *dot = name ? strrchr(name, '.') : NULL;
    size_t i, j;
    if (!out || cap == 0)
        return;
    if (mime_ok(claimed) && strlen(claimed) < cap) {
        strcpy(out, claimed);
        return;
    }
    for (i = 0; dot && i < sizeof map / sizeof map[0]; i++) {
        for (j = 0; map[i][0][j] && (dot[1 + j] | 32) == (map[i][0][j] | 32); j++)
            ;
        if (!map[i][0][j] && !dot[1 + j]) {
            snprintf(out, cap, "%s", map[i][1]);
            return;
        }
    }
    snprintf(out, cap, "application/octet-stream");
}

int tgl_outfile_in_inbox(const char *path, const char *home)
{
    char rp[PATH_MAX], rh[PATH_MAX];
    struct stat st;
    const char *rel, *slash;
    size_t n;
    if (!path || !home || lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || !realpath(path, rp) || !realpath(home, rh))
        return 0;
    n = strlen(rh);
    if (strncmp(rp, rh, n) != 0 || rp[n] != '/')
        return 0;
    rel = rp + n + 1;
    if (strncmp(rel, "Documents/Inbox/", 16) == 0)
        return 1;
    if (strncmp(rel, "tmp/", 4) != 0 || !(slash = strchr(rel + 4, '/')))
        return 0;
    return slash - (rel + 4) >= 6 && memcmp(slash - 6, "-Inbox", 6) == 0;
}

/* The orientation tag of the first EXIF block, 1 when there is none or it says nothing usable. */
static int jpeg_orientation(const uint8_t *in, size_t n)
{
    size_t p = 2;
    while (p + 4 <= n && in[p] == 0xff) {
        size_t len = ((size_t)in[p + 2] << 8) | in[p + 3];
        if (in[p + 1] == 0xda || len < 2 || p + 2 + len > n)
            break;
        if (in[p + 1] == 0xe1 && len >= 16 && memcmp(in + p + 4, "Exif\0\0", 6) == 0) {
            const uint8_t *t = in + p + 10;
            size_t tn = len - 8, ifd, i, count;
            int le = t[0] == 'I';
#define U16(o) (le ? (unsigned)(t[o] | (t[(o) + 1] << 8)) : (unsigned)((t[o] << 8) | t[(o) + 1]))
            ifd = le ? (size_t)U16(4) | ((size_t)U16(6) << 16) : ((size_t)U16(4) << 16) | U16(6);
            if (ifd < 8 || ifd > tn - 2)
                return 1;
            count = U16(ifd);
            for (i = 0; i < count && ifd + 2 + 12 * (i + 1) <= tn; i++) {
                size_t e = ifd + 2 + 12 * i;
                if (U16(e) == 0x0112) {
                    unsigned v = U16(e + 8);
                    return v >= 1 && v <= 8 ? (int)v : 1;
                }
            }
#undef U16
            return 1;
        }
        p += 2 + len;
    }
    return 1;
}

int tgl_jpeg_strip_place(const uint8_t *in, size_t n, uint8_t **out, size_t *outn)
{
    static const uint8_t exif[36] = { 0xff, 0xe1, 0, 34, 'E', 'x', 'i', 'f', 0, 0, 'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1,
                                      0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, 1, 0, 0, 0, 0, 0, 0 };
    uint8_t *clean = NULL, *o;
    size_t cn = 0;
    int rc, ori;
    if (!in || !out || !outn)
        return TGL_ERR_ARG;
    *out = NULL;
    *outn = 0;
    rc = tgl_jpeg_sanitize(in, n, &clean, &cn, NULL, NULL);
    if (rc != TGL_OK)
        return rc;
    ori = jpeg_orientation(in, n);
    if (ori == 1) {
        *out = clean;
        *outn = cn;
        return TGL_OK;
    }
    o = (uint8_t *)malloc(cn + sizeof exif);
    if (!o) {
        free(clean);
        return TGL_ERR_MEM;
    }
    memcpy(o, clean, 2);
    memcpy(o + 2, exif, sizeof exif);
    o[2 + 29] = (uint8_t)ori;
    memcpy(o + 2 + sizeof exif, clean + 2, cn - 2);
    free(clean);
    *out = o;
    *outn = cn + sizeof exif;
    return TGL_OK;
}

int tgl_png_strip(const uint8_t *in, size_t n, uint8_t **out, size_t *outn)
{
    static const char *const keep[] = { "IHDR", "PLTE", "IDAT", "IEND", "tRNS", "gAMA", "cHRM", "sRGB", "iCCP", "sBIT", "pHYs" };
    size_t p = 8, on = 8, i;
    uint8_t *o;
    if (!in || !out || !outn)
        return TGL_ERR_ARG;
    *out = NULL;
    *outn = 0;
    if (n < 8 || memcmp(in, "\x89PNG\r\n\x1a\n", 8) != 0)
        return TGL_ERR_ARG;
    o = (uint8_t *)malloc(n);
    if (!o)
        return TGL_ERR_MEM;
    memcpy(o, in, 8);
    while (n - p >= 12) {
        size_t len = ((size_t)in[p] << 24) | ((size_t)in[p + 1] << 16) | ((size_t)in[p + 2] << 8) | in[p + 3];
        if (len > n - p - 12)
            break;
        for (i = 0; i < sizeof keep / sizeof keep[0]; i++)
            if (memcmp(in + p + 4, keep[i], 4) == 0) {
                memcpy(o + on, in + p, len + 12);
                on += len + 12;
                break;
            }
        if (memcmp(in + p + 4, "IEND", 4) == 0) {
            *out = o;
            *outn = on;
            return TGL_OK;
        }
        p += len + 12;
    }
    free(o);
    return TGL_ERR_ARG;
}
