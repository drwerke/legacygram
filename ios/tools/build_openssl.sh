#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
# Builds static OpenSSL 3.5 LTS for iOS 6 (armv7 + armv7s): toolchain/openssl35/{include,lib/libssl.a,lib/libcrypto.a}.
# The recipe (version and checksum of OpenSSL, options, patch, checks) is https://github.com/drwerke/openssl-ios6, Apache-2.0, taken at
# one exact commit: git verifies it. To update OpenSSL: update the recipe there, put the new commit here, delete toolchain/openssl35,
# run this script and repeat the tests, on a device too. RECIPE: use a local copy instead. OUT: where the result goes. JOBS: processes.
set -euo pipefail
COMMIT=c4539bd54734f534387d50ee0cf5b092d24cb69e
HERE="$(cd "$(dirname "$0")" && pwd)"; TC="$(cd "$HERE/../../toolchain" && pwd -P)"
OUT="${OUT:-$TC/openssl35}"; WORK="$TC/openssl35-build"; R="${RECIPE:-$TC/openssl-ios6}"
if [ -z "${RECIPE:-}" ]; then
  [ -d "$R/.git" ] || git init -q "$R"
  git -C "$R" cat-file -e "$COMMIT^{commit}" 2>/dev/null ||
    git -C "$R" fetch -q --depth 1 https://github.com/drwerke/openssl-ios6.git "$COMMIT"
  git -C "$R" -c advice.detachedHead=false checkout -q -f "$COMMIT"
fi
# profile full: DTLS and SRTP are needed for calls
export TC OUT_ROOT="$WORK" TARBALL="${TARBALL:-$TC/dl/openssl-$(sed -n 's/^VER=//p' "$R/common.sh").tar.gz}"
rm -rf "$WORK"; mkdir -p "$WORK"
"$R/build.sh" full
"$R/check_symbols.sh" full
diff -r "$WORK/work/full/armv7/include" "$WORK/work/full/armv7s/include" > /dev/null || { echo "armv7 and armv7s headers differ"; exit 1; }
rm -rf "$OUT"; mkdir -p "$(dirname "$OUT")"; mv "$WORK/out/full" "$OUT"
rm -rf "$WORK"
echo "OpenSSL ready: $OUT"
