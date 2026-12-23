#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
# Builds a static libvpx with ONLY the VP8 encoder and decoder, for armv7, armv7s and the host (video calls, core/tgl_video.c).
# Source: official libvpx, tag v1.17.0 of https://chromium.googlesource.com/webm/libvpx (commit and tarball hash pinned below).
# Usage: ios/tools/build_vpx.sh [armv7 armv7s host hostbench]   (default: all four; sequential and niced, no -j on purpose)
#   host      : generic C with AddressSanitizer, for the tests (hostile streams must show out-of-bounds accesses inside the codec too)
#   hostbench : generic C without it, for the CPU figures
# The host builds are "generic-gnu" (no x86 assembler needed); the devices use NEON (every armv7 iPhone has it), runtime CPU
# detection off. configure finds the iOS tools through xcrun, which does not exist on Linux: small shims answer for it.
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$PWD/toolchain"
DL="$ROOT/dl-vpx"
SRC="$DL/libvpx-1.17.0"
commit=6df3ec34557879fff673706f4a1d9fbd0f3a6f0e
want=294c81ca3ba7fd7e03839d9abff21b4b04190d20a77ef0be8de1b4f75a62c9cd
mkdir -p "$DL"
if [ ! -f "$DL/libvpx-1.17.0.tar" ]; then
  [ -d "$DL/src" ] || git -c advice.detachedHead=false clone -q --depth 1 --branch v1.17.0 https://chromium.googlesource.com/webm/libvpx "$DL/src"
  [ "$(git -C "$DL/src" rev-parse HEAD)" = "$commit" ] || { echo "libvpx commit mismatch"; exit 1; }
  git -C "$DL/src" archive --format=tar --prefix=libvpx-1.17.0/ HEAD > "$DL/libvpx-1.17.0.tar"
fi
[ "$(sha256sum "$DL/libvpx-1.17.0.tar" | cut -d' ' -f1)" = "$want" ] || { echo "libvpx archive checksum mismatch"; exit 1; }
[ -d "$SRC" ] || tar -C "$DL" -xf "$DL/libvpx-1.17.0.tar"

B="$ROOT/linux/iphone/bin"
SDK="$ROOT/iPhoneOS9.3.sdk"
TARGETS=("$@"); [ ${#TARGETS[@]} -gt 0 ] || TARGETS=(armv7 armv7s host hostbench)
COMMON=(--disable-vp9 --enable-vp8 --enable-realtime-only --disable-examples --disable-tools --disable-docs --disable-unit-tests
        --disable-postproc --disable-multithread --disable-webm-io --disable-libyuv --disable-temporal-denoising
        --disable-multi-res-encoding --disable-runtime-cpu-detect --enable-size-limit --size-limit=1920x1920)

SHIM="$ROOT/vpx-build-shim"
mkdir -p "$SHIM"
cat > "$SHIM/xcrun" <<SH
#!/bin/sh
# stands in for Apple's xcrun: only the questions libvpx's configure asks
case "\$*" in
  *--show-sdk-path*) echo "$SDK" ;;
  *--show-sdk-version*) echo 8.0 ;;
  *"--find clang++"*) echo "$B/clang++" ;;
  *"--find clang"*) echo "$B/clang" ;;
  *"--find ar"*) echo "$B/llvm-ar" ;;
  *"--find as"*) echo "$B/clang" ;;
  *"--find strip"*) echo "$B/strip" ;;
  *"--find ld"*) echo "$B/clang" ;;
  *) exit 1 ;;
esac
SH
printf '#!/bin/sh\necho "Xcode 8.0"\necho "Build version 8A218a"\n' > "$SHIM/xcodebuild"
chmod +x "$SHIM/xcrun" "$SHIM/xcodebuild"

for t in "${TARGETS[@]}"; do
  OUT="$ROOT/vpx-$t"; WORK="$ROOT/vpx-build-$t"
  [ -f "$OUT/lib/libvpx.a" ] && { echo "vpx-$t already built"; continue; }
  rm -rf "$WORK" "$OUT"; mkdir -p "$WORK" "$OUT/lib" "$OUT/include/vpx"
  MAP="-ffile-prefix-map=$SRC=vpx -ffile-prefix-map=$ROOT=tc -ffile-prefix-map=$PWD=app"
  (
    cd "$WORK"
    case "$t" in
      armv7|armv7s)
        PATH="$SHIM:$PATH" LDFLAGS="-target $t-apple-ios6.0" nice "$SRC/configure" --target="$t-darwin-gcc" --enable-neon "${COMMON[@]}" \
          --extra-cflags="-target $t-apple-ios6.0 -miphoneos-version-min=6.0 $MAP" \
          --extra-cxxflags="-target $t-apple-ios6.0 -stdlib=libc++" > configure.out &&
        # iOS 6 has no clock_gettime (libvpx times itself with it): without "OS support" its timers are empty. The generated
        # configuration is changed, not the source.
        sed -i 's/^#define CONFIG_OS_SUPPORT 1$/#define CONFIG_OS_SUPPORT 0/' vpx_config.h && grep -q "CONFIG_OS_SUPPORT 0" vpx_config.h &&
        PATH="$SHIM:$PATH" nice make AR="$B/llvm-ar" NM="$B/llvm-nm" \
          AS="$B/clang -target $t-apple-ios6.0 -miphoneos-version-min=6.0 -c" libvpx.a > make.out 2>&1 ;;
      host)
        LDFLAGS="-fsanitize=address" nice "$SRC/configure" --target=generic-gnu "${COMMON[@]}" --extra-cflags="-g -fsanitize=address -fno-omit-frame-pointer $MAP" \
          --extra-cxxflags="-fsanitize=address" > configure.out &&
        nice make libvpx.a > make.out 2>&1 ;;
      hostbench)
        nice "$SRC/configure" --target=generic-gnu "${COMMON[@]}" --extra-cflags="$MAP" > configure.out &&
        nice make libvpx.a > make.out 2>&1 ;;
      *) echo "unknown target $t"; exit 1 ;;
    esac
  ) || { for f in "$WORK"/make.out "$WORK"/configure.out "$WORK"/config.log; do tail -n 20 "$f"; done; exit 1; }
  cp "$WORK/libvpx.a" "$OUT/lib/libvpx.a"
  for h in vpx_codec.h vpx_decoder.h vpx_encoder.h vpx_image.h vpx_integer.h vpx_frame_buffer.h vpx_ext_ratectrl.h vpx_tpl.h vp8.h vp8cx.h vp8dx.h; do
    [ -f "$SRC/vpx/$h" ] && cp "$SRC/vpx/$h" "$OUT/include/vpx/"
  done
  cp "$SRC/LICENSE" "$SRC/PATENTS" "$OUT/"
  rm -rf "$WORK"
  echo "built $OUT"
done
rm -rf "$SHIM"
