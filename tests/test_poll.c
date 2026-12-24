/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* core/tgl_poll.c: parsing, merging of "min" results, choosing, percents and the snapshot form, with hostile data. */
#include "tgl_poll.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(int line, const char *expr)
{
    fprintf(stderr, "FAIL test_poll.c:%d: %s\n", line, expr);
    exit(1);
}
#define CHECK(c) do { if (!(c)) check_fail(__LINE__, #c); } while (0)

static tgl_schema *S;

static void load_schema(void)
{
    char err[200], *text;
    size_t n;
    FILE *f = fopen("schema/api.tl", "rb");
    CHECK(f && fseek(f, 0, SEEK_END) == 0);
    n = (size_t)ftell(f);
    CHECK(fseek(f, 0, SEEK_SET) == 0);
    text = calloc(1, n + 1);
    CHECK(text && fread(text, 1, n, f) == n);
    fclose(f);
    S = tgl_schema_parse(text, n, err, sizeof err);
    CHECK(S != NULL);
    free(text);
}

static tgl_value *vobj(const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(S, name);
    const char *k;
    CHECK(o != NULL);
    va_start(ap, name);
    while ((k = va_arg(ap, const char *)) != NULL) {
        tgl_value *v = va_arg(ap, tgl_value *);
        CHECK(v && tgl_v_set(o, k, v) == TGL_OK);
    }
    va_end(ap);
    return o;
}
#define END ((const char *)NULL)

static tgl_value *vec(void) { tgl_value *v = tgl_v_vector(); CHECK(v != NULL); return v; }
static void add(tgl_value *v, tgl_value *x) { CHECK(x && tgl_v_push(v, x) == TGL_OK); }
static tgl_value *twe(const char *s) { return vobj("textWithEntities", "text", tgl_v_str(s), "entities", vec(), END); }

static tgl_value *poll_def(int64_t id, const char *q, const char **texts, int n, const char *flag)
{
    tgl_value *a = vec(), *p;
    int i;
    for (i = 0; i < n; i++) {
        uint8_t d = (uint8_t)('0' + i);
        add(a, vobj("pollAnswer", "text", twe(texts[i]), "option", tgl_v_bytes(&d, 1), END));
    }
    p = vobj("poll", "id", tgl_v_int(id), "question", twe(q), "answers", a, "hash", tgl_v_int(5), END);
    if (flag)
        CHECK(tgl_v_set(p, flag, tgl_v_bool(1)) == TGL_OK);
    return p;
}

/* voters[i] < 0: the option is left out */
static tgl_value *results(const int *voters, int n, int total, unsigned chosen, int min, unsigned correct)
{
    tgl_value *a = vec(), *r;
    int i;
    for (i = 0; i < n; i++) {
        uint8_t d = (uint8_t)('0' + i);
        tgl_value *e;
        if (voters[i] < 0)
            continue;
        e = vobj("pollAnswerVoters", "option", tgl_v_bytes(&d, 1), "voters", tgl_v_int(voters[i]), "recent_voters", vec(), END);
        if (chosen & (1u << i))
            CHECK(tgl_v_set(e, "chosen", tgl_v_bool(1)) == TGL_OK);
        if (correct & (1u << i))
            CHECK(tgl_v_set(e, "correct", tgl_v_bool(1)) == TGL_OK);
        add(a, e);
    }
    r = vobj("pollResults", "total_voters", tgl_v_int(total), END);
    if (a->count)
        CHECK(tgl_v_set(r, "results", a) == TGL_OK);
    else
        tgl_value_free(a);
    if (min)
        CHECK(tgl_v_set(r, "min", tgl_v_bool(1)) == TGL_OK);
    return r;
}

static tgl_value *media(tgl_value *p, tgl_value *r) { return vobj("messageMediaPoll", "poll", p, "results", r, END); }

static const char *ABC[] = { "a", "b", "c" };

static void test_parse_and_choose(void)
{
    int v0[] = { 1, 1, 1 };
    tgl_value *m = media(poll_def(7, "Q?", ABC, 3, NULL), results(v0, 3, 3, 0, 0, 0));
    tgl_poll *p = tgl_poll_parse(m), *x, *y;
    int pct[TGL_POLL_MAX_OPTIONS];
    tgl_value_free(m);
    CHECK(p && p->n == 3 && p->id == 7 && p->hash == 5 && p->total == 3 && p->flags == 0);
    CHECK(strcmp(tgl_poll_question(p), "Q?") == 0 && strcmp(tgl_poll_text(p, 2), "c") == 0 && !tgl_poll_solution(p)[0]);
    CHECK(tgl_poll_can_vote(p, 0) && !tgl_poll_can_retract(p, 0) && !tgl_poll_shows_results(p));
    tgl_poll_percents(p, pct);
    CHECK(pct[0] == 33 && pct[1] == 33 && pct[2] == 33);      /* equal counts, equal numbers */
    CHECK(!tgl_poll_choose(p, 3, 0) && !tgl_poll_choose(p, 8, 0) && !tgl_poll_choose(p, 0, 0));
    x = tgl_poll_choose(p, 1, 0);
    CHECK(x && tgl_poll_chosen(x) == 1 && x->total == 4 && x->opt[0].voters == 2 && tgl_poll_shows_results(x));
    tgl_poll_percents(x, pct);
    CHECK(pct[0] == 50 && pct[1] == 25 && pct[2] == 25);
    y = tgl_poll_choose(x, 0, 0);
    CHECK(y && tgl_poll_equal(y, p));
    free(y);
    CHECK(!tgl_poll_choose(x, 2, 0));
    free(x);
    free(p);
}

static void test_min_and_update(void)
{
    int v0[] = { 0, 0, 0 }, v1[] = { 4, 1, 0 }, v2[] = { 4, 2, 0 };
    tgl_value *m = media(poll_def(9, "Q", ABC, 3, "multiple_choice"), results(v1, 3, 5, 5, 0, 0)), *r, *d;
    tgl_poll *p = tgl_poll_parse(m), *x, *y;
    int pct[TGL_POLL_MAX_OPTIONS];
    tgl_value_free(m);
    CHECK(p && tgl_poll_chosen(p) == 5);
    r = results(v2, 3, 6, 0, 1, 0);                             /* min: our choice is not in it */
    x = tgl_poll_update(p, NULL, r);
    CHECK(x && tgl_poll_chosen(x) == 5 && x->opt[1].voters == 2 && x->total == 6 && (x->flags & TGL_POLL_MIN));
    tgl_poll_percents(x, pct);
    CHECK(pct[0] == 67 && pct[1] == 33 && pct[2] == 0);       /* several choices: against the voters */
    tgl_value_free(r);
    d = poll_def(9, "Q", ABC, 3, "closed");                    /* the poll closes: counts and choice stay */
    y = tgl_poll_update(x, d, NULL);
    CHECK(y && (y->flags & TGL_POLL_CLOSED) && y->opt[0].voters == 4 && tgl_poll_chosen(y) == 5 && !tgl_poll_can_vote(y, 0));
    tgl_value_free(d);
    free(y);
    r = results(v0, 0, 0, 0, 0, 0);                             /* non-min without a list: all gone */
    y = tgl_poll_update(x, NULL, r);
    CHECK(y && tgl_poll_chosen(y) == 0 && y->total == 0 && y->opt[0].voters == 0);
    tgl_value_free(r);
    free(y);
    free(x);
    m = media(poll_def(9, "Q", ABC, 3, "multiple_choice"), results(v1, 3, 5, 0, 1, 0));
    x = tgl_poll_keep_mine(tgl_poll_parse(m), p);
    CHECK(x && tgl_poll_chosen(x) == 5);
    tgl_value_free(m);
    free(x);
    free(p);
    CHECK(tgl_poll_update(NULL, NULL, NULL) == NULL);
}

static void test_quiz_and_dates(void)
{
    int v[] = { 1, 2 };
    tgl_value *r = results(v, 2, 3, 1, 0, 2), *m;
    tgl_poll *p;
    CHECK(tgl_v_set(r, "solution", tgl_v_str("because")) == TGL_OK &&
          tgl_v_set(r, "solution_entities", vec()) == TGL_OK);
    m = media(poll_def(3, "Q", ABC, 2, "quiz"), r);
    p = tgl_poll_parse(m);
    tgl_value_free(m);
    CHECK(p && p->opt[1].flags == TGL_POLL_CORRECT && p->opt[0].flags == TGL_POLL_CHOSEN);
    CHECK(strcmp(tgl_poll_solution(p), "because") == 0 && !tgl_poll_can_retract(p, 0));
    p->opt[0].flags = 0;
    p->close_date = 100;
    CHECK(tgl_poll_can_vote(p, 99) && !tgl_poll_can_vote(p, 100) && !tgl_poll_choose(p, 1, 100));
    free(p);
}

static void test_hostile(void)
{
    char big[5000];
    const char *many[60];
    tgl_value *m;
    tgl_poll *p, *q;
    size_t n, i;
    uint8_t *b, *t;
    int bad, round;
    uint32_t seed = 12345;
    memset(big, 'x', sizeof big - 1);
    big[sizeof big - 1] = 0;
    for (i = 0; i < 60; i++)
        many[i] = big;
    CHECK(!tgl_poll_parse(NULL));
    m = vobj("messageMediaEmpty", END);
    CHECK(!tgl_poll_parse(m));
    tgl_value_free(m);
    m = media(poll_def(1, big, many, 40, NULL), results((int[]){ 1 }, 1, -0, 0, 0, 0));
    p = tgl_poll_parse(m);                                       /* too many options, too long texts */
    tgl_value_free(m);
    CHECK(p && p->n == TGL_POLL_MAX_OPTIONS && strlen(tgl_poll_question(p)) == TGL_POLL_QUESTION &&
          strlen(tgl_poll_text(p, 0)) == TGL_POLL_TEXT && p->size <= UINT16_MAX);
    free(p);
    m = media(poll_def(1, "q", ABC, 0, NULL), results(NULL, 0, 0, 0, 0, 0));
    CHECK(!tgl_poll_parse(m));                                  /* no options */
    tgl_value_free(m);
    {
        int v[] = { 2000000000, 2000000000, 1 }, pct[TGL_POLL_MAX_OPTIONS];
        m = media(poll_def(2, "q\xc3\xa9", ABC, 3, "public_voters"), results(v, 3, 2000000000, 2, 0, 0));
        p = tgl_poll_parse(m);
        tgl_value_free(m);
        CHECK(p);
        tgl_poll_percents(p, pct);
        CHECK(pct[0] >= 0 && pct[0] <= 100 && pct[1] == pct[0]);
    }
    n = tgl_poll_pack(p, NULL);
    b = malloc(n);
    CHECK(b && tgl_poll_pack(p, b) == n);
    q = tgl_poll_unpack(b, n, &bad);
    CHECK(q && !bad && tgl_poll_equal(p, q));
    free(q);
    for (i = 1; i < n; i++) {                                   /* every truncation, in a buffer of that size */
        t = malloc(i);
        memcpy(t, b, i);
        CHECK(!tgl_poll_unpack(t, i, &bad) && bad);
        free(t);
    }
    CHECK(!tgl_poll_unpack(b, 0, &bad) && !bad);
    for (round = 0; round < 20000; round++) {                  /* mutations never read out of bounds */
        t = malloc(n);
        memcpy(t, b, n);
        for (i = 0; i < 4; i++) {
            seed = seed * 1103515245u + 12345u;
            t[(seed >> 8) % n] = (uint8_t)seed;
        }
        q = tgl_poll_unpack(t, n, &bad);
        if (q) {
            CHECK(q->n >= 1 && q->n <= TGL_POLL_MAX_OPTIONS);
            free(q);
        }
        free(t);
    }
    free(b);
    free(p);
}

int main(void)
{
    load_schema();
    test_parse_and_choose();
    test_min_and_update();
    test_quiz_and_dates();
    test_hostile();
    tgl_schema_free(S);
    printf("test_poll: all passed\n");
    return 0;
}
