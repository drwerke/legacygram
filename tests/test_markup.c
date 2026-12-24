/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Unit tests of core/tgl_markup.c with hostile input (the rest: tests/test_bots.py). */
#include "tgl_markup.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

static tgl_schema *sc;

static tgl_value *o(const char *name) { return tgl_v_object(sc, name); }
static void set(tgl_value *v, const char *k, tgl_value *x) { CHECK(tgl_v_set(v, k, x) == TGL_OK); }
static tgl_value *str(const char *p, size_t n) { return tgl_v_bytes(p, n); }

static tgl_value *button(const char *text, size_t n, tgl_value *type)
{
    tgl_value *b = o("keyboardInlineButton");
    set(b, "text", str(text, n));
    set(b, "type", type);
    return b;
}

static tgl_value *callback(const char *d, size_t n)
{
    tgl_value *t = o("inlineButtonTypeCallback");
    set(t, "data", str(d, n));
    return t;
}

static tgl_value *inline_of(int rows, int per_row, const char *text, size_t tn, const char *url)
{
    tgl_value *m = o("replyInlineMarkup"), *rv = tgl_v_vector();
    int i, j;
    for (i = 0; i < rows; i++) {
        tgl_value *r = o("keyboardInlineButtonRow"), *bv = tgl_v_vector();
        for (j = 0; j < per_row; j++) {
            tgl_value *t;
            if (url) {
                t = o("inlineButtonTypeUrl");
                set(t, "url", tgl_v_str(url));
            } else {
                t = callback("d", 1);
            }
            tgl_v_push(bv, button(text, tn, t));
        }
        set(r, "buttons", bv);
        tgl_v_push(rv, r);
    }
    set(m, "rows", rv);
    return m;
}

static void walk(const tgl_markup *m)                     /* every access of a block that was accepted stays inside it */
{
    char ph[TGL_MK_MAX_TEXT + 1];
    int r, c;
    size_t i, sum = 0;
    tgl_markup_placeholder(m, ph);
    for (r = 0; r <= tgl_markup_rows(m); r++)
        for (c = 0; c <= tgl_markup_row_count(m, r); c++) {
            tgl_button b;
            if (tgl_markup_button(m, r, c, &b)) {
                sum += strlen(b.text);
                for (i = 0; i <= b.len; i++) sum += b.data[i];
            }
        }
    (void)sum;
}

static void test_caps(void)
{
    char big[5000], url[TGL_MK_MAX_URL + 10];
    tgl_value *v;
    tgl_markup *m, *u;
    tgl_button b;
    int i, n = 0, bad = 0;
    memset(big, 'x', sizeof big);
    v = inline_of(100, 20, big, sizeof big, NULL);
    m = tgl_markup_parse(v, 7, 0);
    CHECK(m != NULL && tgl_markup_rows(m) <= TGL_MK_MAX_ROWS && m->len <= TGL_MK_MAX_BYTES && tgl_markup_bot(m) == 7);
    for (i = 0; i < tgl_markup_rows(m); i++) {
        CHECK(tgl_markup_row_count(m, i) <= TGL_MK_MAX_PER_ROW);
        n += tgl_markup_row_count(m, i);
    }
    CHECK(n > 0 && n <= TGL_MK_MAX_BUTTONS);
    CHECK(tgl_markup_button(m, 0, 0, &b) && strlen(b.text) == TGL_MK_MAX_TEXT && b.type == TGL_BTN_CALLBACK && b.len == 1);
    walk(m);
    free(m);
    tgl_value_free(v);
    /* an address too long is not cut */
    memset(url, 'a', sizeof url);
    memcpy(url, "https://", 8);
    url[sizeof url - 1] = 0;
    v = inline_of(1, 1, "u", 1, url);
    m = tgl_markup_parse(v, 0, 0);
    CHECK(m && tgl_markup_button(m, 0, 0, &b) && b.type == TGL_BTN_UNSUPPORTED && b.len == 0);
    free(m);
    tgl_value_free(v);
    /* bad UTF-8, newlines and NUL in a label */
    v = inline_of(1, 1, "a\n\0\xff\xc3", 5, NULL);
    m = tgl_markup_parse(v, 0, 0);
    CHECK(m && tgl_markup_button(m, 0, 0, &b) && !strcmp(b.text, "a  ??"));
    /* snapshot form: round trip, truncations, random damage */
    if (m) {
        uint8_t *p = (uint8_t *)malloc(tgl_markup_pack(m, NULL)), *q;
        size_t len = tgl_markup_pack(m, p), k;
        unsigned it, seed = 12345;
        u = tgl_markup_unpack(p, len, &bad);
        CHECK(!bad && tgl_markup_equal(m, u));
        free(u);
        for (k = 1; k < len; k++) {
            bad = 0;
            q = (uint8_t *)malloc(k);
            memcpy(q, p, k);
            CHECK(tgl_markup_unpack(q, k, &bad) == NULL && bad);
            free(q);
        }
        q = (uint8_t *)malloc(len);
        for (it = 0; it < 200000; it++) {
            memcpy(q, p, len);
            for (k = 0; k < 1 + it % 3; k++) {
                seed = seed * 1103515245u + 12345u;
                q[(seed >> 8) % len] = (uint8_t)(seed >> 20);
            }
            bad = 0;
            u = tgl_markup_unpack(q, len, &bad);
            CHECK((u != NULL) == !bad);
            if (u) walk(u);
            free(u);
        }
        free(q);
        free(p);
    }
    free(m);
    tgl_value_free(v);
    /* empty markups */
    v = inline_of(0, 0, "", 0, NULL);
    CHECK(tgl_markup_parse(v, 0, 0) == NULL);
    tgl_value_free(v);
    v = o("replyKeyboardHide");
    m = tgl_markup_parse(v, 0, 1);
    CHECK(tgl_markup_kind(m) == TGL_MK_HIDE && (tgl_markup_flags(m) & TGL_MKF_FOR_ME) && tgl_markup_rows(m) == 0);
    free(m);
    tgl_value_free(v);
    CHECK(tgl_markup_parse(NULL, 0, 0) == NULL && tgl_markup_kind(NULL) == 0 && !tgl_markup_button(NULL, 0, 0, &b));
}

static void test_urls(void)
{
    char n[33];
    CHECK(tgl_markup_url_ok("https://example.com/x?y=1", n) == 1);
    CHECK(tgl_markup_url_ok("HTTP://Example.com", n) == 1);
    CHECK(tgl_markup_url_ok("tg://resolve?domain=some_bot", n) == 2 && !strcmp(n, "some_bot"));
    CHECK(!tgl_markup_url_ok("tg://resolve?domain=x&start=1", n));
    CHECK(!tgl_markup_url_ok("tg://login?token=abc", n) && !tgl_markup_url_ok("tg://join?invite=a", n));
    CHECK(!tgl_markup_url_ok("javascript:alert(1)", n) && !tgl_markup_url_ok("file:///etc/passwd", n));
    CHECK(!tgl_markup_url_ok("tel:+39", n) && !tgl_markup_url_ok("https:///x", n) && !tgl_markup_url_ok("https://", n));
    CHECK(!tgl_markup_url_ok("https://a b", n) && !tgl_markup_url_ok("https://a\nb", n) && !tgl_markup_url_ok(NULL, n));
}

int main(void)
{
    char err[128], *text;
    long len;
    FILE *f = fopen("schema/api.tl", "rb");
    if (!f) { printf("markup: no schema\n"); return 1; }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    text = (char *)calloc(1, (size_t)len + 1);
    CHECK(text && fread(text, 1, (size_t)len, f) == (size_t)len);
    fclose(f);
    sc = tgl_schema_parse(text, (size_t)len, err, sizeof err);
    free(text);
    if (!sc) { printf("markup: schema: %s\n", err); return 1; }
    test_caps();
    test_urls();
    tgl_schema_free(sc);
    printf("markup: %s\n", fails ? "FAILED" : "ok");
    return fails != 0;
}
