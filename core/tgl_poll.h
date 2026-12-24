/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* A poll as the store keeps it with its message: the question, the options and what is known of the results. Pure. */
#ifndef TGL_POLL_H
#define TGL_POLL_H
#include "tgl_schema.h"

#define TGL_POLL_MAX_OPTIONS 32          /* options kept (a new poll has 2 to 10) */
#define TGL_POLL_QUESTION 1024           /* bytes of the question, NUL excluded */
#define TGL_POLL_TEXT 512                /* bytes of one option's text */
#define TGL_POLL_DATA 100                /* bytes of one option's identifier */
#define TGL_POLL_SOLUTION 1024           /* bytes of a quiz's explanation */

enum { TGL_POLL_CLOSED = 1, TGL_POLL_PUBLIC = 2 /* who voted is visible */, TGL_POLL_MULTIPLE = 4, TGL_POLL_QUIZ = 8,
       TGL_POLL_NO_REVOTE = 16, TGL_POLL_HIDE_RESULTS = 32 /* until closed */, TGL_POLL_MIN = 64 /* our choice is not told */ };
#define TGL_POLL_FLAGS 127
enum { TGL_POLL_CHOSEN = 1, TGL_POLL_CORRECT = 2 };

typedef struct {
    int32_t voters;                /* -1 unknown */
    uint16_t text, data;           /* offsets of the strings (tgl_poll_text / tgl_poll_data) */
    uint8_t data_len, flags;
} tgl_poll_option;

/* One zero-filled allocation of `size` bytes (options, then strings): copy with tgl_poll_dup, release with free. */
typedef struct {
    int64_t id, hash;
    uint32_t size;
    int32_t total;                 /* voters, -1 unknown */
    int32_t close_date, close_period;
    uint16_t flags, question, solution;
    uint8_t n;
    tgl_poll_option opt[];
} tgl_poll;

const char *tgl_poll_question(const tgl_poll *p);
const char *tgl_poll_text(const tgl_poll *p, int i);
const uint8_t *tgl_poll_data(const tgl_poll *p, int i);
const char *tgl_poll_solution(const tgl_poll *p);            /* "" when none */
tgl_poll *tgl_poll_dup(const tgl_poll *p);
int tgl_poll_equal(const tgl_poll *a, const tgl_poll *b);
/* messageMediaPoll -> poll; NULL: not a poll, or without a usable definition. */
tgl_poll *tgl_poll_parse(const tgl_value *media);
/* The poll after updateMessagePoll: `poll` (Poll, may be NULL) replaces the definition, `results` (PollResults) the counts.
 * Our choice survives "min" results. NULL: out of memory or nothing known. */
tgl_poll *tgl_poll_update(const tgl_poll *old, const tgl_value *poll, const tgl_value *results);
/* A "min" copy says nothing about our choice: take it from what was known. Consumes fresh. */
tgl_poll *tgl_poll_keep_mine(tgl_poll *fresh, const tgl_poll *old);

unsigned tgl_poll_chosen(const tgl_poll *p);                 /* bit i: we chose option i */
/* now = unix time: a poll with a close_date in the past takes no votes even before the server says it is closed. */
int tgl_poll_can_vote(const tgl_poll *p, int64_t now);
int tgl_poll_can_retract(const tgl_poll *p, int64_t now);
int tgl_poll_shows_results(const tgl_poll *p);               /* percentages and bars */
/* What the poll looks like right after we vote `mask` (0 = retract). NULL: not allowed. */
tgl_poll *tgl_poll_choose(const tgl_poll *p, unsigned mask, int64_t now);
/* Whole percents, out[p->n]. One choice: they add up to 100 and equal counts get equal numbers (which may then add up to
 * 99); several choices: each option against the number of voters. */
void tgl_poll_percents(const tgl_poll *p, int *out);
/* Snapshot form; out = NULL returns the size. unpack is strict (*bad), n = 0 is "none". */
size_t tgl_poll_pack(const tgl_poll *p, uint8_t *out);
tgl_poll *tgl_poll_unpack(const uint8_t *b, size_t n, int *bad);
#endif
