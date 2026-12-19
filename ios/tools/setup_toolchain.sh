#!/bin/bash
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Legacygram contributors
# Prepares toolchain/ (Linux x86_64): Theos toolchain, iPhoneOS 9.3 SDK, OpenSSL 1.1.1w for armv7 and armv7s.
# Needs no root. Downloads about 100 MB; the hashes are those of the files used for the first successful build.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)/toolchain"
mkdir -p "$ROOT/dl"; cd "$ROOT"
get() { # url file sha256
  [ -f "dl/$2" ] || curl -fL -o "dl/$2" "$1"
  echo "$3  dl/$2" | sha256sum -c -
}
get https://github.com/L1ghtmann/llvm-project/releases/download/test-210562a/iOSToolchain-x86_64.tar.xz iOSToolchain-x86_64.tar.xz \
    a72a7a577e2fbe2838b6b5e9c72034fa7d114af96f0e1d4b016f18730ce4056e
get https://github.com/theos/sdks/releases/download/master-146e41f/iPhoneOS9.3.sdk.tar.xz sdk93.tar.xz \
    39df195271aadab894e740ae957005b9af8090593399dffc9aa6204008de3cc1
get https://github.com/openssl/openssl/releases/download/OpenSSL_1_1_1w/openssl-1.1.1w.tar.gz openssl-1.1.1w.tar.gz \
    cf3098950cb4d853ad95c0841f1f9c6d3dc102dccfcacd521d93925208b76ac8
[ -d linux ] || tar xJf dl/iOSToolchain-x86_64.tar.xz
[ -d iPhoneOS9.3.sdk ] || tar xJf dl/sdk93.tar.xz
# The package mentions liblaunch.dylib but does not ship its .tbd: ld64 would stop.
sed -i 's# /usr/lib/system/liblaunch.dylib,##' iPhoneOS9.3.sdk/usr/lib/libSystem.B.tbd
# The libsystem_c stub omits the functions resolved at run time (memcpy & co.), present on every iOS.
C=iPhoneOS9.3.sdk/usr/lib/system/libsystem_c.tbd
for f in _memchr _memcmp _memcpy _memmove _memset _strchr _strcmp _strncmp; do
  grep -qE "[ ,]$f[ ,]" "$C" || sed -i "0,/symbols: *\[ /s//&$f, /" "$C"
done
mkdir -p cross/SDKs openssl/lib; ln -sfn "$ROOT/iPhoneOS9.3.sdk" cross/SDKs/iPhoneOS9.3.sdk
B="$ROOT/linux/iphone/bin"; export CROSS_TOP="$ROOT/cross" CROSS_SDK=iPhoneOS9.3.sdk
for a in armv7 armv7s; do
  if [ ! -f "ossl-$a/libcrypto.a" ]; then
    rm -rf "ossl-$a" openssl-1.1.1w; tar xzf dl/openssl-1.1.1w.tar.gz; mv openssl-1.1.1w "ossl-$a"
    ( cd "ossl-$a"
      CC="$B/clang" AR="$B/llvm-ar" RANLIB="$B/llvm-ranlib" ./Configure ios-cross no-shared no-tests no-ui-console no-dso no-ssl3 no-comp
      sed -i "s/-arch armv7 /-arch $a /g; s/-mios-version-min=6.0.0/-target $a-apple-ios6.0/g" Makefile
      make -j"$(nproc)" build_generated; make -j"$(nproc)" libcrypto.a )
  fi
done
"$B/lipo" -create ossl-armv7/libcrypto.a ossl-armv7s/libcrypto.a -output openssl/lib/libcrypto.a
# libssl.a: needed since the voice-call network layer (core/tgl_dtls.c: DTLS 1.2 + use_srtp). Nothing about DTLS or SRTP is
# configured out above (no-ssl3 only removes SSLv3), so the same configured tree just needs one more target. The generated Makefile
# has an unusable ar/ranlib prefix, hence the explicit llvm tools. The Apple linker only reads a Darwin-style (__.SYMDEF) index, which
# llvm-ranlib does not write for this archive, so the members are repacked with llvm-ar --format=darwin.
for a in armv7 armv7s; do
  if [ ! -f "ossl-$a/libssl.a" ]; then
    ( cd "ossl-$a"; make -j"$(nproc)" libssl.a AR="$B/llvm-ar r" RANLIB="$B/llvm-ranlib" ) || true
    if [ -f "ossl-$a/libssl.a" ]; then
      t="$(mktemp -d)"; abs="$PWD/ossl-$a/libssl.a"
      ( cd "$t" && "$B/llvm-ar" x "$abs" && "$B/llvm-ar" --format=darwin rcs new.a *.o ) && cp "$t/new.a" "$abs"
      rm -rf "$t"
    fi
  fi
done
"$B/lipo" -create ossl-armv7/libssl.a ossl-armv7s/libssl.a -output openssl/lib/libssl.a
rm -rf openssl/include; cp -r ossl-armv7/include openssl/include
echo "Pronto: cd ios && make ipa"
