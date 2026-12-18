#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
# Last check before publishing: lists anything in the tracked/publishable tree that looks personal or secret. Read-only.
# Usage: ios/tools/secret_scan.sh            (run from anywhere; scans the repository root)
# With git: run `git ls-files -z | xargs -0 grep ...` yourself for the exact published set; this script walks the folder and skips the
# same paths as .gitignore. It never opens ios/TGLApp/TGLSecrets.h (git-ignored, may hold your real pair).
# Every hit must be explained or removed. Known harmless hits are synthetic test data (see docs/PUBLISHING.md).
cd "$(dirname "$0")/../.." || exit 2
EX="--exclude=TGLSecrets.h --exclude=*.png --exclude=*.ipa --exclude=*.o --exclude=*.a --exclude-dir=.git --exclude-dir=toolchain \
 --exclude-dir=build --exclude-dir=build-release --exclude-dir=prova --exclude-dir=__pycache__"
rc=0
scan() { # label, extended regex
  out=$(grep -rnIE $EX -e "$2" . 2>/dev/null | grep -v 'ios/tools/secret_scan.sh') || true
  if [ -n "$out" ]; then echo "== $1"; echo "$out" | cut -c1-200; rc=1; fi
}
scan "api_hash / api_id with a value"        '(api_?hash|API_?HASH)["'"'"' :=]+[0-9a-fA-F]{32}\b|(api_?id|API_?ID)["'"'"' :=]+[1-9][0-9]{4,}'
scan "private keys, tokens, session files"   'BEGIN (RSA |EC |OPENSSH )?PRIVATE KEY|auth_key *= *[0-9a-f]{64}|\.session\b'
scan "home paths"                            '/home/[a-z_][a-z0-9_-]*|/Users/[A-Za-z_][A-Za-z0-9_-]*'
scan "private network addresses"             '\b(192\.168|10\.[0-9]+|172\.(1[6-9]|2[0-9]|3[01]))\.[0-9]+\.[0-9]+\b'
scan "e-mail addresses"                      '[A-Za-z0-9._%+-]+@[A-Za-z][A-Za-z0-9-]*\.[A-Za-z]{2,}'
scan "device names"                          'iPhone-di|iPad-di|iPhone di [A-Z]|iPad di [A-Z]'
scan "phone numbers (+ and 9 to 15 digits)"  '\+[0-9]{9,15}\b'
[ $rc = 0 ] && echo "secret scan: nothing found" || echo "secret scan: review the hits above"
exit $rc
