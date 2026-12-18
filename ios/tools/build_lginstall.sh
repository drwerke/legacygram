#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
# Builds the on-device installer helper (ios/tools/lginstall/lginstall.c) into build/lginstall/lginstall, armv7, fake-signed with the
# entitlements it needs. Used by ios/tools/phone_install.sh. Needs the toolchain from ios/tools/setup_toolchain.sh.
# Usage: ios/tools/build_lginstall.sh [OUTPUT]   (default build/lginstall/lginstall)
set -eo pipefail
cd "$(dirname "$0")/../.."
TC="$PWD/toolchain"
B="$TC/linux/iphone/bin"
SDK="$TC/iPhoneOS9.3.sdk"
[ -x "$B/clang" ] && [ -d "$SDK" ] || { echo "toolchain missing: run ios/tools/setup_toolchain.sh"; exit 1; }
OUT="${1:-build/lginstall/lginstall}"
mkdir -p "$(dirname "$OUT")"
"$B/clang" -target armv7-apple-ios6.0 -arch armv7 -isysroot "$SDK" -miphoneos-version-min=6.0 -O2 -Wall -Wextra \
    -Wl,-dead_strip -fuse-ld="$B/ld" \
    -framework CoreFoundation -o "$OUT" ios/tools/lginstall/lginstall.c 2>&1 | { grep -v "built for iOS Simulator" || true; }
"$B/ldid" -Sios/tools/lginstall/entitlements.plist "$OUT"
echo "built $OUT"
