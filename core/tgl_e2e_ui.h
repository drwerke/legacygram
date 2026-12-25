/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The parts of the secret chat screens that are arithmetic only, so that they are tested on a PC. */
#ifndef TGL_E2E_UI_H
#define TGL_E2E_UI_H
#include <stddef.h>
#include <stdint.h>

#define TGL_KEY_SIDE  12                                  /* cells of the key picture: TGL_KEY_SIDE x TGL_KEY_SIDE */
#define TGL_KEY_HEX   (4 * (8 * 3) + 1)                   /* room for tgl_key_hex */

/* Cell 0..143 of the picture of the 36 visualisation bytes, row by row: 2 bits each, from the least significant bits of each
 * byte. The value is 0..3; anything outside the picture is 0. */
int tgl_key_cell(const uint8_t vis[36], int cell);
uint32_t tgl_key_color(int value);                        /* 0xRRGGBB */
void tgl_key_hex(const uint8_t vis[36], char out[TGL_KEY_HEX]);   /* the first 32 bytes, 4 lines of 8 */

/* A time left as one number and a unit ('s', 'm', 'h', 'd', 'w'), rounded up: "0 s" is never shown for something still there. */
int tgl_secret_time(int64_t seconds, char *unit);

/* The chat list: `na` ordinary rows (already in order, the pinned ones first) and `nb` secret ones (newest first) by date.
 * out (na + nb entries): i >= 0 is ordinary row i, -(j + 1) is secret row j. Secret chats are never pinned. */
void tgl_merge_rows(const int64_t *a_date, const uint8_t *a_pinned, size_t na, const int64_t *b_date, size_t nb, int32_t *out);
#endif
