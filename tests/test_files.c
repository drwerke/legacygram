/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Tests for tgl_filename: names made by strangers, and the kinds that ask first. */
#include "tgl_filename.h"
#include "tgl_outfile.h"
#include "tgl_common.h"
#include "tgl_jpeg.h"
#include <sys/stat.h>
#include <unistd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

static int is(const char *in, const char *want)
{
    char out[TGL_FILENAME_MAX + 8];
    tgl_filename_sanitize(in, out, sizeof out);
    if (strcmp(out, want) != 0) { fprintf(stderr, "got \"%s\", wanted \"%s\"\n", out, want); return 0; }
    return 1;
}

static void safe(const char *in)
{
    char out[TGL_FILENAME_MAX + 8];
    size_t i, n;
    tgl_filename_sanitize(in, out, sizeof out);
    n = strlen(out);
    CHECK(n > 0 && n <= TGL_FILENAME_MAX && out[0] != '.' && out[0] != ' ' && out[n - 1] != '.' && out[n - 1] != ' ');
    for (i = 0; i < n; i++)
        CHECK((unsigned char)out[i] >= 0x20 && out[i] != '/' && out[i] != '\\' && out[i] != ':' && out[i] != 0x7f);
}

/* A JPEG of one 8x8 MCU worth of bytes with an EXIF block (orientation, and something to hide) and a comment. */
static size_t exif_jpeg(uint8_t *b, int orientation, int little)
{
    static const uint8_t sof[] = { 0xff, 0xc0, 0, 11, 8, 0, 8, 0, 8, 1, 1, 0x11, 0 };
    static const uint8_t sos[] = { 0xff, 0xda, 0, 8, 1, 1, 0, 0, 63, 0, 0x12, 0x34, 0xff, 0xd9 };
    uint8_t tiff[26] = { 'M', 'M', 0, 42, 0, 0, 0, 8, 0, 1, 0x01, 0x12, 0, 3, 0, 0, 0, 1, 0, 0, 0, 0, 'G', 'P', 'S', '!' };
    size_t n = 0;
    tiff[19] = (uint8_t)orientation;
    if (little) {
        static const uint8_t le[22] = { 'I', 'I', 42, 0, 8, 0, 0, 0, 1, 0, 0x12, 0x01, 3, 0, 1, 0, 0, 0, 0, 0, 0, 0 };
        memcpy(tiff, le, sizeof le);
        tiff[18] = (uint8_t)orientation;
    }
    b[n++] = 0xff; b[n++] = 0xd8;
    b[n++] = 0xff; b[n++] = 0xe1; b[n++] = 0; b[n++] = 2 + 6 + sizeof tiff;
    memcpy(b + n, "Exif\0\0", 6); n += 6;
    memcpy(b + n, tiff, sizeof tiff); n += sizeof tiff;
    b[n++] = 0xff; b[n++] = 0xfe; b[n++] = 0; b[n++] = 6; memcpy(b + n, "home", 4); n += 4;
    memcpy(b + n, sof, sizeof sof); n += sizeof sof;
    memcpy(b + n, sos, sizeof sos); n += sizeof sos;
    return n;
}

static int has(const uint8_t *b, size_t n, const char *word)
{
    size_t i, w = strlen(word);
    for (i = 0; i + w <= n; i++)
        if (!memcmp(b + i, word, w)) return 1;
    return 0;
}

static void touch(const char *p) { FILE *f = fopen(p, "wb"); CHECK(f); fputc('x', f); fclose(f); }

static void test_outfile(void)
{
    char m[64], dir[] = "/tmp/tgl_inbox_XXXXXX", p[600], link_[600];
    uint8_t j[200], *o = NULL;
    size_t n, on = 0, k;
    int ori, le;

    tgl_mime_for_file("image/png", "a.pdf", m, sizeof m); CHECK(!strcmp(m, "image/png"));
    tgl_mime_for_file("no slash", "a.PDF", m, sizeof m); CHECK(!strcmp(m, "application/pdf"));
    tgl_mime_for_file("a/b\nc", "x", m, sizeof m); CHECK(!strcmp(m, "application/octet-stream"));
    tgl_mime_for_file(NULL, "clip.MOV", m, sizeof m); CHECK(!strcmp(m, "video/quicktime"));
    tgl_mime_for_file("", "a.jp", m, sizeof m); CHECK(!strcmp(m, "application/octet-stream"));

    for (le = 0; le < 2; le++)
        for (ori = 1; ori <= 8; ori++) {
            n = exif_jpeg(j, ori, le);
            CHECK(tgl_jpeg_strip_place(j, n, &o, &on) == TGL_OK);
            CHECK(!has(o, on, "GPS!") && !has(o, on, "home") && (ori == 1 ? !has(o, on, "Exif") : has(o, on, "Exif")));
            if (ori != 1) CHECK(o[2 + 29] == ori);
            { uint8_t *again = NULL; size_t an = 0;          /* the result is itself a good JPEG, and stripping it again changes nothing */
              CHECK(tgl_jpeg_strip_place(o, on, &again, &an) == TGL_OK && an == on && !memcmp(again, o, on)); free(again); }
            free(o); o = NULL;
        }
    n = exif_jpeg(j, 6, 0);
    for (k = 0; k < n; k++) {                                /* truncated and damaged input */
        if (tgl_jpeg_strip_place(j, k, &o, &on) == TGL_OK) { free(o); o = NULL; }
        j[k] ^= 0xff;
        if (tgl_jpeg_strip_place(j, n, &o, &on) == TGL_OK) { free(o); o = NULL; }
        j[k] ^= 0xff;
    }

    {
        static const uint8_t png[] = "\x89PNG\r\n\x1a\n" "\0\0\0\x01IHDRxCRC0" "\0\0\0\x04tEXthomeCRC1" "\0\0\0\x04" "eXIfGPS!CRC2"
                                     "\0\0\0\x01IDATyCRC3" "\0\0\0\0IENDCRC4" "tail";
        CHECK(tgl_png_strip(png, sizeof png - 1, &o, &on) == TGL_OK);
        CHECK(has(o, on, "IHDR") && has(o, on, "IDAT") && has(o, on, "IEND") && !has(o, on, "home") && !has(o, on, "GPS!") && !has(o, on, "tail"));
        free(o); o = NULL;
        CHECK(tgl_png_strip(png, 30, &o, &on) == TGL_ERR_ARG && !o);
    }

    CHECK(mkdtemp(dir));
    snprintf(p, sizeof p, "%s/Documents", dir); mkdir(p, 0700);
    snprintf(p, sizeof p, "%s/Documents/Inbox", dir); mkdir(p, 0700);
    snprintf(p, sizeof p, "%s/tmp", dir); mkdir(p, 0700);
    snprintf(p, sizeof p, "%s/tmp/org.x.y-Inbox", dir); mkdir(p, 0700);
    snprintf(p, sizeof p, "%s/Documents/Inbox/a", dir); touch(p); CHECK(tgl_outfile_in_inbox(p, dir));
    snprintf(p, sizeof p, "%s/tmp/org.x.y-Inbox/a", dir); touch(p); CHECK(tgl_outfile_in_inbox(p, dir));
    snprintf(p, sizeof p, "%s/secret", dir); touch(p); CHECK(!tgl_outfile_in_inbox(p, dir));
    snprintf(p, sizeof p, "%s/Documents/Inbox/../../secret", dir); CHECK(!tgl_outfile_in_inbox(p, dir));
    snprintf(p, sizeof p, "%s/secret", dir); snprintf(link_, sizeof link_, "%s/Documents/Inbox/l", dir);
    CHECK(symlink(p, link_) == 0 && !tgl_outfile_in_inbox(link_, dir));
    snprintf(p, sizeof p, "%s/Documents/Inbox", dir); CHECK(!tgl_outfile_in_inbox(p, dir));
    CHECK(!tgl_outfile_in_inbox("/etc/hostname", dir));
    unlink(link_);
    {
        static const char *const rm[] = { "Documents/Inbox/a", "tmp/org.x.y-Inbox/a", "secret", "Documents/Inbox", "tmp/org.x.y-Inbox",
                                          "Documents", "tmp", "" };
        for (k = 0; k < sizeof rm / sizeof rm[0]; k++) { snprintf(p, sizeof p, "%s/%s", dir, rm[k]); remove(p); }
    }
}

int main(void)
{
    char big[5000];
    uint32_t r = 99;
    int i, k;

    CHECK(is("report.pdf", "report.pdf"));
    CHECK(is("caff\xc3\xa8 \xf0\x9f\x98\x80.txt", "caff\xc3\xa8 \xf0\x9f\x98\x80.txt"));
    CHECK(is("../../etc/passwd", "_.._etc_passwd"));
    CHECK(is("/var/mobile/x", "_var_mobile_x"));
    CHECK(is("a\\b:c", "a_b_c"));
    CHECK(is(".hidden", "hidden"));
    CHECK(is("...", "file"));
    CHECK(is("", "file"));
    CHECK(is(NULL, "file"));
    CHECK(is("  x.txt . ", "x.txt"));
    CHECK(is("a\nb\x01" "c\x7f.txt", "abc.txt"));
    CHECK(is("photo\xe2\x80\xae" "gpj.ipa", "photogpj.ipa"));       /* right-to-left override */
    CHECK(is("a\xe2\x81\xa6" "b\xe2\x80\x8b" "c\xef\xbb\xbf" "d\xc2\x85" ".x", "abcd.x"));
    CHECK(is("bad\xff\xc0\xaf.bin", "bad___.bin"));                  /* invalid and overlong bytes */
    CHECK(is("sur\xed\xa0\x80.bin", "sur___.bin"));

    memset(big, 'a', sizeof big);
    strcpy(big + 3000, ".ipa");
    { char out[TGL_FILENAME_MAX + 8];
      tgl_filename_sanitize(big, out, sizeof out);
      CHECK(strlen(out) == TGL_FILENAME_MAX && !strcmp(out + TGL_FILENAME_MAX - 4, ".ipa") && tgl_filename_risky(out, "")); }
    for (i = 0; i < 80; i++) memcpy(big + 2 * i, "\xc3\xa9", 2);    /* the cut falls between characters */
    strcpy(big + 160, ".pdf");
    { char out[TGL_FILENAME_MAX + 8];
      tgl_filename_sanitize(big, out, sizeof out);
      CHECK(strlen(out) <= TGL_FILENAME_MAX && strlen(out) % 2 == 0 && !strcmp(out + strlen(out) - 4, ".pdf")); }

    for (k = 0; k < 20000; k++) {
        size_t n;
        r = r * 1664525u + 1013904223u;
        n = (r >> 8) % (k % 50 == 0 ? 2000 : 40);
        for (i = 0; i < (int)n; i++) { r = r * 1664525u + 1013904223u; big[i] = (r >> 9) % 4 == 0 ? "./\\ :\xe2\x80\xae"[(r >> 16) % 8] : (char)(r >> 20); }
        big[n] = 0;
        safe(big);
    }

    CHECK(tgl_filename_risky("x.IPA", NULL) && tgl_filename_risky("x.deb", "") && tgl_filename_risky("a.mobileconfig", NULL));
    CHECK(tgl_filename_risky("page.html", NULL) && tgl_filename_risky("notes.txt", "text/html") && tgl_filename_risky("x", "image/svg+xml"));
    CHECK(!tgl_filename_risky("a.pdf", "application/pdf") && !tgl_filename_risky("ipa", NULL) && !tgl_filename_risky("a.zip", "application/zip"));
    CHECK(!tgl_filename_risky("a.p", "text") && !tgl_filename_risky("a.tar", NULL));
    CHECK(tgl_filename_previewable("a.PDF", NULL) && tgl_filename_previewable("a.docx", NULL) && tgl_filename_previewable("a.mp3", ""));
    CHECK(!tgl_filename_previewable("a.html", NULL) && !tgl_filename_previewable("a.txt", "text/html") &&
          !tgl_filename_previewable("a.zip", NULL) && !tgl_filename_previewable("pdf", NULL) && !tgl_filename_previewable(NULL, NULL));

    test_outfile();
    printf("files: ok\n");
    return 0;
}
