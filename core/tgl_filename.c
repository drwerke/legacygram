/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Received file names, see tgl_filename.h. */
#include "tgl_filename.h"
#include <stdint.h>
#include <string.h>

/* One UTF-8 character at s: its length and code point, or 0 when the bytes are not well formed. */
static int utf8_next(const unsigned char *s, uint32_t *cp)
{
    static const uint32_t min[5] = { 0, 0, 0x80, 0x800, 0x10000 };
    int n, i;
    uint32_t c = s[0];
    if (c < 0x80) { *cp = c; return 1; }
    n = (c & 0xe0) == 0xc0 ? 2 : (c & 0xf0) == 0xe0 ? 3 : (c & 0xf8) == 0xf0 ? 4 : 0;
    if (!n)
        return 0;
    c &= 0x7fu >> n;
    for (i = 1; i < n; i++) {
        if ((s[i] & 0xc0) != 0x80)
            return 0;
        c = (c << 6) | (s[i] & 0x3f);
    }
    if (c < min[n] || c > 0x10ffff || (c >= 0xd800 && c <= 0xdfff))
        return 0;
    *cp = c;
    return n;
}

/* Characters that draw nothing or change the order in which the rest is drawn ("photo\u202Egpj.ipa"). The zero width joiner stays:
 * emoji are made of it. */
static int invisible(uint32_t c)
{
    return c < 0x20 || (c >= 0x7f && c <= 0x9f) || c == 0xad || c == 0x61c || c == 0x180e || c == 0x200b || c == 0x200c ||
           c == 0x200e || c == 0x200f || (c >= 0x2028 && c <= 0x202e) || (c >= 0x2060 && c <= 0x2069) || c == 0xfeff ||
           (c >= 0xfff0 && c <= 0xffff) || (c >= 0xe0000 && c <= 0xe007f);
}

/* Cuts s to at most `max` bytes on a character boundary. */
static void cut(char *s, size_t max)
{
    size_t n = strlen(s);
    if (n <= max)
        return;
    while (max > 0 && ((unsigned char)s[max] & 0xc0) == 0x80)
        max--;
    s[max] = 0;
}

void tgl_filename_sanitize(const char *name, char *out, size_t cap)
{
    char buf[1024], ext[24] = "";
    const unsigned char *s = (const unsigned char *)(name ? name : "");
    size_t n = 0, start = 0;
    char *dot;
    if (!out || cap == 0)
        return;
    while (*s && n + 5 < sizeof buf) {
        uint32_t c;
        int len = utf8_next(s, &c);
        if (!len) { buf[n++] = '_'; s++; continue; }
        if (c == '/' || c == '\\' || c == ':') buf[n++] = '_';
        else if (c == 0xa0 || c == 0x3000) buf[n++] = ' ';
        else if (!invisible(c)) { memcpy(buf + n, s, (size_t)len); n += (size_t)len; }
        s += len;
    }
    buf[n] = 0;
    if (*s) {                                   /* absurdly long: keep the ending of the original */
        const char *e = strrchr(name, '.');
        if (e && strlen(e) <= 16 && !strpbrk(e, "/\\: ")) {
            size_t el = strlen(e), i;
            for (i = 1; i < el && (unsigned char)e[i] > 0x20 && (unsigned char)e[i] < 0x7f; i++) ;
            if (i == el) { n = n > sizeof buf - 20 ? sizeof buf - 20 : n; buf[n] = 0; cut(buf, n ? n - 1 : 0); strcat(buf, e); }
        }
    }
    while (buf[start] == '.' || buf[start] == ' ')
        start++;
    n = strlen(buf + start);
    memmove(buf, buf + start, n + 1);
    while (n > 0 && (buf[n - 1] == '.' || buf[n - 1] == ' '))
        buf[--n] = 0;
    dot = strrchr(buf, '.');
    if (dot && dot != buf && strlen(dot) <= 16) {
        strcpy(ext, dot);
        *dot = 0;
    }
    cut(buf, TGL_FILENAME_MAX - strlen(ext));
    if (!buf[0])
        strcpy(buf, "file");
    strcat(buf, ext);
    n = strlen(buf);
    if (n >= cap) { cut(buf, cap - 1); n = strlen(buf); }
    while (n > 0 && (buf[n - 1] == '.' || buf[n - 1] == ' '))       /* a cut can uncover one again */
        buf[--n] = 0;
    memcpy(out, buf, n + 1);
}

static void lower_ext(const char *name, char ext[20])
{
    const char *dot = name ? strrchr(name, '.') : NULL;
    size_t i;
    ext[0] = 0;
    if (!dot || strlen(dot + 1) >= 20)
        return;
    for (i = 0; dot[1 + i]; i++)
        ext[i] = (char)(dot[1 + i] >= 'A' && dot[1 + i] <= 'Z' ? dot[1 + i] + 32 : dot[1 + i]);
    ext[i] = 0;
}

/* Is `word` one of the space separated words of `list`? */
static int in_list(const char *list, const char *word)
{
    size_t n = strlen(word);
    const char *p = list;
    while (n && (p = strstr(p, word)) != NULL) {
        if ((p == list || p[-1] == ' ') && (p[n] == ' ' || p[n] == 0))
            return 1;
        p += n;
    }
    return 0;
}

int tgl_filename_risky(const char *name, const char *mime)
{
    static const char *exts = "ipa deb apk exe msi bat cmd com scr jar dmg pkg app sh command bash zsh py rb pl php js mjs vbs ps1 "
                              "mobileconfig mobileprovision provisionprofile html htm xhtml xht shtml svg svgz mht mhtml hta "
                              "webarchive webloc url desktop dylib so";
    static const char *mimes = "text/html application/xhtml+xml image/svg+xml text/javascript application/javascript "
                               "application/x-javascript application/x-apple-aspen-config application/vnd.debian.binary-package "
                               "application/x-debian-package application/x-deb application/vnd.android.package-archive "
                               "application/x-msdownload application/x-sh text/x-shellscript application/x-itunes-ipa "
                               "application/x-webarchive multipart/related application/java-archive";
    char ext[20];
    lower_ext(name, ext);
    return in_list(exts, ext) || (mime && !strchr(mime, ' ') && in_list(mimes, mime));
}

int tgl_filename_previewable(const char *name, const char *mime)
{
    static const char *exts = "pdf doc docx xls xlsx ppt pptx pages numbers key rtf txt text log csv md json xml c h m jpg jpeg png "
                              "gif tif tiff bmp mp3 m4a aac wav caf aif aiff mp4 m4v mov 3gp";
    char ext[20];
    lower_ext(name, ext);
    return in_list(exts, ext) && !tgl_filename_risky(name, mime);
}
