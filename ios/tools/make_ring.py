#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Writes Resources/ring.wav: the ring tone of an incoming call, our own synthesis (two soft bell-like tones, 2.2 s, 16-bit mono).
Local notifications and AudioServices play this format on iOS 6 without any decoder. Standard library only."""
import math, struct, sys, wave

RATE = 22050
LEN = 2.2
NOTES = [(0.00, 659.25), (0.18, 880.00), (0.60, 659.25), (0.78, 880.00)]   # start second, Hz: two short pairs, then silence


def sample(t):
    v = 0.0
    for start, f in NOTES:
        d = t - start
        if 0 <= d < 0.45:
            env = min(d / 0.01, 1.0) * math.exp(-d * 7.0)          # fast attack, bell-like decay
            v += env * (math.sin(2 * math.pi * f * d) + 0.35 * math.sin(2 * math.pi * 2 * f * d) * math.exp(-d * 6.0))
    return v


def main(path):
    n = int(RATE * LEN)
    data = [sample(i / RATE) for i in range(n)]
    peak = max(abs(x) for x in data) or 1.0
    with wave.open(path, 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(b''.join(struct.pack('<h', int(x / peak * 0.8 * 32767)) for x in data))


if __name__ == '__main__':
    main(sys.argv[1] if len(sys.argv) > 1 else 'Resources/ring.wav')
