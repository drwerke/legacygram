#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
# Builds a static libwebp DECODER (official 1.5.0 source, signature and SHA-256 verified before this script) for armv7, armv7s and
# the host. Usage: ios/tools/build_webp.sh [armv7 armv7s host]   (default: all three; sequential and niced, no -j on purpose)
#
# Why not the project's own build files: configure / CMake / iosbuild.sh are scripts of an archive we only treat as data. We list the
# decoder sources ourselves (src/dec, the decoding half of src/dsp and src/utils) and compile them with our own flags. Not built:
# encoder, mux, demux (stickers are never animated WebP: tgl_webp refuses animation), sharpyuv, MIPS/MSA code.
# NEON: the *_neon.c files are compiled for every target; they are guarded by the headers' own macros (__ARM_NEON__), so an armv7
# build uses NEON (every armv7 iPhone has it) and any other target gets harmless stubs. SSE2 the same on the x86 host.
# No threads (WEBP_USE_THREAD is not defined: thread_utils.c is the single-thread stub). The host library is built with
# AddressSanitizer so the hostile-input tests also see out-of-bounds accesses inside libwebp; device libraries are plain -O2.
# -ffile-prefix-map keeps the home folder out of the objects.
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$PWD/toolchain"
SRC="$ROOT/dl-webp/src/libwebp-1.5.0"
[ -f "$SRC/src/dec/webp_dec.c" ] || { echo "missing $SRC"; exit 1; }
want=7d6fab70cf844bf6769077bd5d7a74893f8ffd4dfb42861745750c63c2a5c92c
have=$(sha256sum "$ROOT/dl-webp/libwebp-1.5.0.tar.gz" | cut -d' ' -f1)
[ "$have" = "$want" ] || { echo "libwebp archive checksum mismatch"; exit 1; }
B="$ROOT/linux/iphone/bin"
SDK="$ROOT/iPhoneOS9.3.sdk"
TARGETS=("$@"); [ ${#TARGETS[@]} -gt 0 ] || TARGETS=(armv7 armv7s host)

sources() {
  local f
  for f in "$SRC"/src/dec/*.c; do echo "$f"; done
  for f in "$SRC"/src/dsp/*.c; do
    case "$(basename "$f")" in
      *mips*|*msa*|*_enc*|enc*|cost*|ssim*|lossless_enc*) ;;      # encoder and other CPUs
      *) echo "$f";;
    esac
  done
  for f in "$SRC"/src/utils/*.c; do
    case "$(basename "$f")" in
      bit_writer_utils.c|huffman_encode_utils.c|quant_levels_utils.c) ;;   # encoder only
      *) echo "$f";;
    esac
  done
}

for t in "${TARGETS[@]}"; do
  OUT="$ROOT/webp-$t"; WORK="$ROOT/webp-build-$t"
  [ -f "$OUT/lib/libwebpdecoder.a" ] && { echo "webp-$t already built"; continue; }
  rm -rf "$WORK" "$OUT"; mkdir -p "$WORK" "$OUT/lib" "$OUT/include/webp"
  MAP="-ffile-prefix-map=$SRC=webp -ffile-prefix-map=$ROOT=tc -ffile-prefix-map=$PWD=app"
  if [ "$t" = host ]; then
    CC=(gcc); AR=(ar); FL="-O2 -g0 -fsanitize=address -fno-omit-frame-pointer"
  else
    CC=("$B/clang" -target "$t-apple-ios6.0" -arch "$t" -isysroot "$SDK" -miphoneos-version-min=6.0); AR=("$B/llvm-ar"); FL="-O2 -g0"
  fi
  i=0
  while read -r f; do
    i=$((i+1))
    nice "${CC[@]}" -std=c99 $FL $MAP -w -DNDEBUG -I"$SRC" -I"$SRC/src" -c "$f" -o "$WORK/$(printf %03d $i)_$(basename "$f" .c).o"
  done < <(sources)
  rm -f "$OUT/lib/libwebpdecoder.a"
  "${AR[@]}" rcs "$OUT/lib/libwebpdecoder.a" "$WORK"/*.o
  cp "$SRC"/src/webp/decode.h "$SRC"/src/webp/types.h "$SRC"/src/webp/format_constants.h "$OUT/include/webp/"
  cp "$SRC/COPYING" "$SRC/PATENTS" "$OUT/"
  rm -rf "$WORK"
  echo "built $OUT"
done
