/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCompat.m: one libc function the build SDK does not export.
 *
 * clang turns some fill loops of libopus into calls to memset_pattern16. iOS 6 has it in libSystem, but the iPhoneOS 9.3 SDK that
 * this project links against (see docs/BUILD_IOS.md) lists no such symbol in its stub libraries, so the link fails once the Opus
 * code is really used. This is the same function (fills `len` bytes with the 16-byte pattern, repeated): when the system library
 * has one, ours is simply the one used, with identical results. optnone + noinline: the optimizer must not turn this very loop
 * back into a call to memset_pattern16. */
#include <string.h>

__attribute__((noinline, optnone))
void memset_pattern16(void *b, const void *pattern16, size_t len)
{
    unsigned char *d = (unsigned char *)b;
    const unsigned char *p = (const unsigned char *)pattern16;
    size_t i;
    for (i = 0; i < len; i++) d[i] = p[i & 15];
}
