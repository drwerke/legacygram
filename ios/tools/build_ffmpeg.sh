#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
# Builds static libavcodec + libavutil with ONLY the H.264 and HEVC decoders (LGPL-2.1-or-later: no GPL, version-3-only or nonfree part), for
# armv7, armv7s and the host: the CPU fallback for received videos the hardware decoder refuses (core/tgl_swdec.c) and the pictures
# inside HEIC files (core/tgl_heic.c). Installs toolchain/ffmpeg-av-<target>.
# Source: official FFmpeg 7.1.6 release tarball, https://ffmpeg.org/releases/, SHA-256 pinned below; its signature was verified with
# the FFmpeg release key FCF986EA15E6E293A5644F10B4322F04D67658D8 (put the .asc and ffmpeg-devel.asc beside it to check it again).
# Usage: ios/tools/build_ffmpeg.sh [armv7 armv7s host]   (default: all three; sequential and niced unless JOBS is set, at most 3)
#
# Why these options: two decoders and nothing else (size, and less code that reads hostile bytes); no threads (the devices that need
# this decoder have one or two cores and the app runs it on its own low priority thread); NEON assembly on the devices; no network,
# programs or autodetected libraries. The assembly is ARM, not Thumb: in Thumb mode one local label of the loop filter is not marked
# as Thumb and Apple's linker would call it in the wrong mode. Position independent, as the app is. The host build is plain C with
# AddressSanitizer for the tests. The generated config.h gets a neutral configuration string, so that no path of the build machine
# ends up in the app.
# FFmpeg rather than libheif + libde265 for HEVC: C (no C++ runtime) and the same library as for H.264.
# One change to the source, made on a fresh copy for every build (function eight_bit below): pictures of more than 8 bits are refused
# when their parameters are read, and the code for 9 to 14 bit pictures is not compiled. That halves what the decoders add to the app
# and leaves less code that reads hostile bytes; no device here would show such a video, and such a HEIC keeps its thumbnail.
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT="$PWD/toolchain"
DL="$ROOT/dl-ffmpeg"
VER=7.1.6
TAR="$DL/ffmpeg-$VER.tar.xz"
want=d1406dea139dba8b99409d78222272fe25fe30cc5dad7e11c70874f45e4ed17f
[ -f "$TAR" ] || { echo "missing $TAR (download it from https://ffmpeg.org/releases/)"; exit 1; }
[ "$(sha256sum "$TAR" | cut -d' ' -f1)" = "$want" ] || { echo "ffmpeg archive checksum mismatch"; exit 1; }
B="$ROOT/linux/iphone/bin"
SDK="$ROOT/iPhoneOS9.3.sdk"
TARGETS=("$@"); [ ${#TARGETS[@]} -gt 0 ] || TARGETS=(armv7 armv7s host)
J=${JOBS:-1}; [ "$J" -le 3 ] || J=3
COMMON=(--disable-everything --disable-autodetect --disable-programs --disable-doc --disable-network --disable-avdevice
        --disable-avformat --disable-avfilter --disable-swscale --disable-swresample --disable-postproc --disable-pthreads
        --disable-debug --disable-error-resilience --disable-pixelutils --enable-decoder=h264,hevc)
eight_bit() {   # $1: the libavcodec folder
  sed -i -e 's/sps->bit_depth_luma   < 8 || sps->bit_depth_luma   > 14 ||/sps->bit_depth_luma   < 8 || sps->bit_depth_luma   > 8 ||/' \
         -e 's/sps->bit_depth_chroma < 8 || sps->bit_depth_chroma > 14) {/sps->bit_depth_chroma < 8 || sps->bit_depth_chroma > 8) {/' "$1/h264_ps.c"
  sed -i '/^    case 9:$/,/^    }$/{/^    }$/!d}' "$1/h264qpel.c"
  sed -i '/^        case 9:$/,/^        default:$/{/^        default:$/!d}' "$1/h264pred.c"
  sed -i '/^    case 9:$/,/^    default:$/{/^    default:$/!d}' "$1/h264dsp.c"
  sed -i 's/if (bit_depth > 8 \&\& bit_depth <= 16) {/if (0) {/' "$1/h264dsp.c" "$1/h264chroma.c"
  grep -q 'sps->bit_depth_luma   > 8 ||' "$1/h264_ps.c" && grep -q 'sps->bit_depth_chroma > 8)' "$1/h264_ps.c" &&
    ! grep -qE 'SET_QPEL\((9|10|12|14)\);|H264_PRED\((9|10|12|14)\)$|H264_DSP\((9|10|12|14)\);' "$1/h264qpel.c" "$1/h264pred.c" "$1/h264dsp.c" ||
    { echo "the 8-bit change (H.264) did not apply"; exit 1; }
  sed -i '/^#define BIT_DEPTH \(9\|10\|12\)$/,/^#undef BIT_DEPTH$/d' "$1/hevc/dsp.c" "$1/hevc/pred.c"
  sed -i '/^    case 9:$/,/^    default:$/{/^    default:$/!d}' "$1/hevc/dsp.c" "$1/hevc/pred.c"
  sed -i '/^static int map_pixel_format(/,/^    default:$/{/^    case 9:$/,/^    default:$/{/^    default:$/!d}}' "$1/hevc/ps.c"
  ! grep -qE 'BIT_DEPTH (9|10|12)|HEVC_(DSP|PRED)\((9|10|12)\)' "$1/hevc/dsp.c" "$1/hevc/pred.c" && ! grep -q 'AV_PIX_FMT_YUV420P10;' "$1/hevc/ps.c" ||
    { echo "the 8-bit change (HEVC) did not apply"; exit 1; }
}
for t in "${TARGETS[@]}"; do
  OUT="$ROOT/ffmpeg-av-$t"; WORK="$ROOT/ffmpeg-av-build-$t"
  [ -f "$OUT/lib/libavcodec.a" ] && { echo "ffmpeg-av-$t already built"; continue; }
  rm -rf "$WORK" "$OUT"; mkdir -p "$WORK/build"
  tar -C "$WORK" -xJf "$TAR"
  SRC="$WORK/ffmpeg-$VER"
  eight_bit "$SRC/libavcodec"
  MAP="-ffile-prefix-map=$SRC=ffmpeg -ffile-prefix-map=$ROOT=tc -ffile-prefix-map=$PWD=app"
  (
    cd "$WORK/build"
    case "$t" in
      armv7|armv7s)
        CC="$B/clang -target $t-apple-ios6.0 -arch $t -isysroot $SDK -miphoneos-version-min=6.0"
        CPU=cortex-a8; [ "$t" = armv7s ] && CPU=cortex-a9
        "$SRC/configure" --prefix="$OUT" --enable-cross-compile --target-os=darwin --arch=arm --cpu="$CPU" --enable-neon \
          --cc="$CC" --as="$CC -marm" --ld="$CC" --enable-pic --disable-thumb --host-cc=gcc --ar="$B/llvm-ar" --ranlib="$B/llvm-ranlib" --nm="$B/llvm-nm" \
          --strip="$B/strip" --extra-cflags="$MAP" "${COMMON[@]}" > configure.out ;;
      host)
        "$SRC/configure" --prefix="$OUT" --cc=gcc --disable-x86asm --disable-stripping \
          --extra-cflags="-g -fsanitize=address -fno-omit-frame-pointer $MAP" --extra-ldflags=-fsanitize=address \
          "${COMMON[@]}" > configure.out ;;
      *) echo "unknown target $t"; exit 1 ;;
    esac
    sed -i -e 's|^#define FFMPEG_CONFIGURATION .*|#define FFMPEG_CONFIGURATION "h264 and hevc decoders only (ios/tools/build_ffmpeg.sh)"|' \
           -e 's|^#define FFMPEG_DATADIR .*|#define FFMPEG_DATADIR "."|' config.h
    grep -q '^#define CONFIG_GPL 0' config.h && grep -q '^#define CONFIG_NONFREE 0' config.h && grep -q '^#define CONFIG_VERSION3 0' config.h
    if [ "$t" != host ]; then grep -q '^#define HAVE_NEON 1' config.h; fi
    nice make -j"$J" > make.out 2>&1 && make install > install.out 2>&1
  ) || { for f in "$WORK"/build/make.out "$WORK"/build/configure.out "$WORK"/build/ffbuild/config.log; do tail -n 20 "$f"; done; exit 1; }
  cp "$SRC/COPYING.LGPLv2.1" "$SRC/LICENSE.md" "$OUT/"
  if [ "$t" != host ]; then
    for c in h264 hevc; do
      [ "$("$B/llvm-nm" "$OUT/lib/libavcodec.a" 2>/dev/null | grep -c "T _ff_${c}_.*_neon\$")" -gt 10 ] || { echo "NEON code missing for $c in $t"; exit 1; }
    done
  fi
  rm -rf "$WORK" "$OUT/share" "$OUT/lib/pkgconfig"
  echo "built $OUT"
done
