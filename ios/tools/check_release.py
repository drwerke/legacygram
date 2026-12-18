#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
"""Verifies that a release build carries no embedded api_id / api_hash (standard library only).

Usage: check_release.py APP_BINARY [IPA]

The check looks for BUILD MARKERS only (see TGLApiKeys.m): the neutral build has the "no-embedded-keys" marker, a build that
included TGLSecrets.h has the "embedded-keys-compiled" one. It never reads, prints or searches for the credentials themselves,
and prints nothing taken from the binary. Exit 1 when the release is not provably neutral.
"""
import os
import sys
import zipfile

NEUTRAL = b"LGRAM-BUILD-MARK:no-embedded-keys"
EMBEDDED = b"LGRAM-BUILD-MARK:embedded-keys-compiled"


def verdict(name, data):
    ok = True
    if EMBEDDED in data:
        print("FAIL %s: the embedded-keys path was compiled (TGLSecrets.h was included)" % name)
        ok = False
    if NEUTRAL not in data:
        print("FAIL %s: the 'no embedded keys' marker is missing (not built with TGL_NO_EMBEDDED_KEYS, or not an app binary)" % name)
        ok = False
    home = os.path.expanduser("~").encode()          # paths of the build machine name its user: not for a public package
    if len(home) > 1 and home in data:
        print("FAIL %s: contains paths of the home folder of this computer" % name)
        ok = False
    if ok:
        print("ok   %s: built without embedded keys" % name)
    return ok


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    good = True
    with open(sys.argv[1], "rb") as f:
        good = verdict(sys.argv[1], f.read()) and good
    if len(sys.argv) > 2:
        with zipfile.ZipFile(sys.argv[2]) as z:
            names = z.namelist()
            bins = [n for n in names if n.count("/") == 2 and n.startswith("Payload/") and n.endswith(".app/Legacygram")]
            if len(bins) != 1:
                print("FAIL %s: expected one app binary in the package, found %d" % (sys.argv[2], len(bins)))
                return 1
            if any("TGLSecrets" in n for n in names):
                print("FAIL %s: the package contains a TGLSecrets file" % sys.argv[2])
                good = False
            good = verdict(sys.argv[2] + " (inside)", z.read(bins[0])) and good
    return 0 if good else 1


if __name__ == "__main__":
    sys.exit(main())
