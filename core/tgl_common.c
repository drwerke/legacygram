/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#include "tgl_common.h"
#include <string.h>

static void *(*volatile tgl_memset_v)(void *, int, size_t) = memset;

void tgl_wipe(void *p, size_t n) {
    if (p == NULL || n == 0) return;
    tgl_memset_v(p, 0, n);
}

int tgl_ct_equal(const void *a, const void *b, size_t n) {
    const volatile uint8_t *x = (const volatile uint8_t *)a;
    const volatile uint8_t *y = (const volatile uint8_t *)b;
    uint8_t acc = 0;
    size_t i;
    for (i = 0; i < n; i++) acc |= (uint8_t)(x[i] ^ y[i]);
    return acc == 0;
}
