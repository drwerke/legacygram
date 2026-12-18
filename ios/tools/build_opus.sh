#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
# Builds static fixed-point libopus (official 1.5.2 source, verified checksum) for armv7, armv7s and the host.
# Usage: ios/tools/build_opus.sh [armv7 armv7s host]   (default: all three; sequential, niced, no -j on purpose)
#
# Why these options: no float API and fixed point because iOS 6 devices have weak FPUs and we only encode/decode int16;
# no DRED / deep PLC (the neural models are large and need a newer compiler); no intrinsics/rtcd: on iOS there is no
# getauxval, so the runtime NEON probe cannot work, and a build forced to NEON would be wrong on nothing we support
# but untestable here. Plain C fixed-point is plenty for 16 kHz voice. Out-of-tree build: the source folder is untouched.
# -ffile-prefix-map / -fdebug-prefix-map keep the home folder out of the objects.
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$PWD/toolchain"
SRC="$ROOT/dl-opus/src/opus-1.5.2"
[ -f "$SRC/configure" ] || { echo "missing $SRC"; exit 1; }
B="$ROOT/linux/iphone/bin"
SDK="$ROOT/iPhoneOS9.3.sdk"
TARGETS=("$@"); [ ${#TARGETS[@]} -gt 0 ] || TARGETS=(armv7 armv7s host)
COMMON=(--disable-shared --enable-static --enable-fixed-point --disable-float-api --disable-doc --disable-extra-programs
        --disable-intrinsics --disable-asm --disable-rtcd --disable-dred --disable-deep-plc)
for t in "${TARGETS[@]}"; do
  OUT="$ROOT/opus-$t"; WORK="$ROOT/opus-build-$t"
  [ -f "$OUT/lib/libopus.a" ] && { echo "opus-$t already built"; continue; }
  rm -rf "$WORK" "$OUT"; mkdir -p "$WORK"
  MAP="-ffile-prefix-map=$SRC=opus -ffile-prefix-map=$ROOT=tc -ffile-prefix-map=$PWD=app"
  if [ "$t" = host ]; then
    ( cd "$WORK" && CC=gcc CFLAGS="-O2 -g0 $MAP" "$SRC/configure" "${COMMON[@]}" --prefix="$OUT" >/dev/null &&
      nice make >/dev/null && make install >/dev/null )
  else
    FL="-target $t-apple-ios6.0 -arch $t -isysroot $SDK -miphoneos-version-min=6.0 -O2 -g0 $MAP"
    # Hardening off: -D_FORTIFY_SOURCE/-fstack-protector-strong are not worth an untestable link surprise on iOS 6.
    ( cd "$WORK" && CC="$B/clang" AR="$B/llvm-ar" RANLIB="$B/llvm-ranlib" CFLAGS="$FL" LDFLAGS="-target $t-apple-ios6.0 -arch $t -isysroot $SDK" \
      "$SRC/configure" "${COMMON[@]}" --disable-hardening --host=arm-apple-darwin --prefix="$OUT" >/dev/null &&
      nice make >/dev/null && make install >/dev/null )
  fi
  rm -rf "$WORK"
  echo "built $OUT"
done
