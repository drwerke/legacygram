#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Replaces paths of this computer's home folder inside a binary, keeping every length (standard library only).

Usage: neutral_paths.py BINARY

Why: a libcrypto.a built in the home folder carries its OPENSSLDIR ("/home/<user>/.../ssl"), and a public package must not name
the person who built it. The folder never exists on the phone, so nothing depends on it. Run BEFORE signing (ldid).
The whole path becomes "/nonexistentxxx..." of the same length.
"""
import os
import re
import sys

home = os.path.expanduser("~").encode()
if len(home) < 3:
    sys.exit("no usable home folder")
with open(sys.argv[1], "rb") as f:
    data = f.read()


def blank(m):
    return (b"/nonexistent" + b"x" * len(m.group(0)))[:len(m.group(0))]


out, n = re.subn(re.escape(home) + rb"[^\0\"]*", blank, data)
assert len(out) == len(data)
if n:
    with open(sys.argv[1], "wb") as f:
        f.write(out)
print("neutral paths: %d replaced" % n)
