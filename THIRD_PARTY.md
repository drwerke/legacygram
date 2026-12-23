# Third-party software

Legacygram itself is **GPL-3.0-or-later** (`LICENSE`) with an additional OpenSSL linking permission (`LICENSE-EXCEPTION`).
Compatibility conclusions (checked 2026-12):

| Component | Licence | Compatible with GPLv3-or-later |
|---|---|---|
| Call emoji table (Telegram for Android `EncryptionKeyEmojifier.java`) | DrKLO/Telegram: `LICENSE` is the GPLv2 text and the source headers say "licensed under GNU GPL v. 2 or later" (e.g. `MessagesController.java`); the file itself has only an authorship comment (grishka), so the repository licence applies | yes (GPLv2-or-later allows v3); Telegram Desktop is GPLv3 with OpenSSL exception |
| Opus | BSD 3-clause plus royalty-free patent licences | yes |
| libwebp | BSD 3-clause plus the WebM patent grant | yes |
| libvpx (VP8 only) | BSD 3-clause plus the WebM patent grant | yes |
| FFmpeg libavcodec and libavutil (H.264 and HEVC decoders only) | LGPL-2.1-or-later | yes (LGPL 2.1 "or later" allows use under GPLv3; no GPL, version-3 or nonfree part is configured; LGPL code may be linked with OpenSSL) |
| Twemoji graphics / code | CC-BY 4.0 / MIT | yes as separate image data files that keep their own licence, with attribution and a note of the changes (shown in the app); not mixed into GPL source code |
| Unicode data and CLDR rules | Unicode License v3 | yes (permissive) |
| OpenSSL 1.1.1w | OpenSSL + SSLeay licence | NOT compatible with the GPL without a permission: covered by `LICENSE-EXCEPTION` |
| zlib | zlib licence | yes |
| Telegram TL schema, RSA public keys | published protocol data (core.telegram.org; the keys are public constants) | yes; the schema is protocol description, and Telegram's own open-source clients that carry it are GPL |

Not legal advice.

## Opus 1.5.2 (libopus), BSD 3-clause

Used for voice messages (OGG/Opus), built as a static, fixed-point library by `ios/tools/build_opus.sh` from the official
source (`toolchain/dl-opus/`, SHA-256 checked) and linked into the app and into the host tests. The source is not modified. No DNN
features (DRED, deep PLC), no float API, no NEON/assembly.

    Copyright 2001-2023 Xiph.Org, Skype Limited, Octasic,
                        Jean-Marc Valin, Timothy B. Terriberry,
                        CSIRO, Gregory Maxwell, Mark Borgerding,
                        Erik de Castro Lopo, Mozilla, Amazon

    Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
    following conditions are met:

    - Redistributions of source code must retain the above copyright notice, this list of conditions and the following
      disclaimer.
    - Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the following
      disclaimer in the documentation and/or other materials provided with the distribution.
    - Neither the name of Internet Society, IETF or IETF Trust, nor the names of specific contributors, may be used to
      endorse or promote products derived from this software without specific prior written permission.

    THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
    INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
    DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
    SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES;
    LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN
    CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE,
    EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

    Opus is subject to royalty-free patent licenses (Xiph.Org Foundation, Microsoft Corporation, Broadcom Corporation; see the
    COPYING file of the source).

The app must show this notice (for instance in an About / licenses screen) when it is distributed.

## libvpx 1.17.0 (VP8 encoder and decoder), BSD 3-clause and patent grant

Used for video calls, built as a static VP8-only library by `ios/tools/build_vpx.sh` from the official source
(`https://chromium.googlesource.com/webm/libvpx`, tag `v1.17.0`, commit `6df3ec34557879fff673706f4a1d9fbd0f3a6f0e`, `git archive`
SHA-256 `294c81ca3ba7fd7e03839d9abff21b4b04190d20a77ef0be8de1b4f75a62c9cd`; the GitHub mirror `webmproject/libvpx` has the same commit)
and linked into the app and into the host tests. The source is not modified. No VP9, no runtime CPU detection; NEON on armv7.

    Copyright (c) 2010, The WebM Project authors. All rights reserved.

    Redistribution and use in source and binary forms, with or without
    modification, are permitted provided that the following conditions are
    met:

      * Redistributions of source code must retain the above copyright
        notice, this list of conditions and the following disclaimer.

      * Redistributions in binary form must reproduce the above copyright
        notice, this list of conditions and the following disclaimer in
        the documentation and/or other materials provided with the
        distribution.

      * Neither the name of Google, nor the WebM Project, nor the names
        of its contributors may be used to endorse or promote products
        derived from this software without specific prior written
        permission.

    THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
    "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
    LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
    A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
    HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
    SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
    LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
    DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
    THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
    (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
    OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

Patent grant (file `PATENTS` of the source):

    Additional IP Rights Grant (Patents)
    ------------------------------------

    "These implementations" means the copyrightable works that implement the WebM
    codecs distributed by Google as part of the WebM Project.

    Google hereby grants to you a perpetual, worldwide, non-exclusive, no-charge,
    royalty-free, irrevocable (except as stated in this section) patent license to
    make, have made, use, offer to sell, sell, import, transfer, and otherwise
    run, modify and propagate the contents of these implementations of WebM, where
    such license applies only to those patent claims, both currently owned by
    Google and acquired in the future, licensable by Google that are necessarily
    infringed by these implementations of WebM. This grant does not include claims
    that would be infringed only as a consequence of further modification of these
    implementations. If you or your agent or exclusive licensee institute or order
    or agree to the institution of patent litigation or any other patent
    enforcement activity against any entity (including a cross-claim or
    counterclaim in a lawsuit) alleging that any of these implementations of WebM
    or any code incorporated within any of these implementations of WebM
    constitute direct or contributory patent infringement, or inducement of
    patent infringement, then any patent rights granted to you under this License
    for these implementations of WebM shall terminate as of the date such
    litigation is filed.

## FFmpeg 7.1.6 (libavcodec, libavutil: H.264 and HEVC decoders), LGPL-2.1-or-later

Used to play, on the CPU, received videos that the hardware decoder of the device refuses (H.264), and to show HEIC / HEIF pictures
received as files, which iOS 6 cannot read (HEVC; the HEIF container is read by our own `core/tgl_heif.c`). One static build with
these two decoders and nothing else, by `ios/tools/build_ffmpeg.sh`, from the official release
`https://ffmpeg.org/releases/ffmpeg-7.1.6.tar.xz` (SHA-256 `d1406dea139dba8b99409d78222272fe25fe30cc5dad7e11c70874f45e4ed17f`;
signature checked with the FFmpeg release signing key `FCF9 86EA 15E6 E293 A564 4F10 B432 2F04 D676 58D8`), linked into the app and
into the host tests. The script changes the source in one way (function `eight_bit`): pictures of more than 8 bits are refused when
their parameters are read and the code for them is left out. NEON assembly on armv7. Configuration: `--disable-everything
--enable-decoder=h264,hevc`, with `CONFIG_GPL`, `CONFIG_VERSION3` and `CONFIG_NONFREE` all 0 (the script fails otherwise).

Copyright (c) the FFmpeg developers. The library is free software; you can redistribute it and/or modify it under the terms of the
GNU Lesser General Public License as published by the Free Software Foundation; either version 2.1 of the License, or (at your
option) any later version. It is distributed WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
FOR A PARTICULAR PURPOSE. The licence text is in `COPYING.LGPLv2.1` of the release (copied beside the built libraries). The complete
source of this app and the build script are published, so the app can be rebuilt with a changed version of the library.

H.264 and HEVC are covered by patents in some countries, held by others than the FFmpeg developers; the licence above grants no patent rights.

## libwebp 1.5.0 (WebP decoder), BSD 3-clause

Used to show stickers (static WebP), built as a static DECODER-only library by `ios/tools/build_webp.sh` from the official source
(`toolchain/dl-webp/`, tarball SHA-256 `7d6fab70cf844bf6769077bd5d7a74893f8ffd4dfb42861745750c63c2a5c92c`, GPG signature checked
against the WebP release key 6B0E6B70976DE303EDF2F601F9C3D6BDB8232B5D) and linked into the app and into the host tests. The source is
not modified. Only `src/dec`, the decoding part of `src/dsp` and `src/utils` are compiled (no encoder, mux, demux; NEON on armv7,
no threads). The code that calls it is `core/tgl_webp.c`, which refuses animation and caps the size before decoding.

    Copyright (c) 2010, Google Inc. All rights reserved.

    Redistribution and use in source and binary forms, with or without
    modification, are permitted provided that the following conditions are
    met:

      * Redistributions of source code must retain the above copyright
        notice, this list of conditions and the following disclaimer.

      * Redistributions in binary form must reproduce the above copyright
        notice, this list of conditions and the following disclaimer in
        the documentation and/or other materials provided with the
        distribution.

      * Neither the name of Google nor the names of its contributors may
        be used to endorse or promote products derived from this software
        without specific prior written permission.

    THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
    "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
    LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
    A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
    HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
    SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
    LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
    DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
    THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
    (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
    OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

PATENTS file of the same release (the additional IP rights grant):

    Additional IP Rights Grant (Patents)
    ------------------------------------

    "These implementations" means the copyrightable works that implement the WebM
    codecs distributed by Google as part of the WebM Project.

    Google hereby grants to you a perpetual, worldwide, non-exclusive, no-charge,
    royalty-free, irrevocable (except as stated in this section) patent license to
    make, have made, use, offer to sell, sell, import, transfer, and otherwise
    run, modify and propagate the contents of these implementations of WebM, where
    such license applies only to those patent claims, both currently owned by
    Google and acquired in the future, licensable by Google that are necessarily
    infringed by these implementations of WebM. This grant does not include claims
    that would be infringed only as a consequence of further modification of these
    implementations. If you or your agent or exclusive licensee institute or order
    or agree to the institution of patent litigation or any other patent
    enforcement activity against any entity (including a cross-claim or
    counterclaim in a lawsuit) alleging that any of these implementations of WebM
    or any code incorporated within any of these implementations of WebM
    constitute direct or contributory patent infringement, or inducement of
    patent infringement, then any patent rights granted to you under this License
    for these implementations of WebM shall terminate as of the date such
    litigation is filed.

The app must show this notice (for instance in an About / licenses screen) when it is distributed.

## OpenSSL 1.1.1w

Apache-style OpenSSL/SSLeay license (the dual OpenSSL and SSLeay licence of the 1.1.1 series), linked statically into the app
(`toolchain/openssl`, built by `ios/tools/setup_toolchain.sh`; source archive SHA-256 `cf3098950cb4d853ad95c0841f1f9c6d3dc102dccfcacd521d93925208b76ac8`).
Its licence text must be reproduced when the app is distributed: the OpenSSL / SSLeay notice is in the `LICENSE` file of the OpenSSL
1.1.1w source tree, https://www.openssl.org/source/license-openssl-ssleay.txt. The OpenSSL 1.1.1 series is end of life. On the host,
the tests link the system OpenSSL 3 (Apache-2.0) dynamically.

## Twemoji 17.0.3 (jdecked/twemoji), graphics CC-BY 4.0, code MIT

The emoji pictures that Apple Color Emoji on iOS 6 cannot draw (`ios/Resources/emoji/*.png`) are scaled and re-packed from the 72x72 PNGs of
Twemoji, https://github.com/jdecked/twemoji (tag v17.0.3, archive SHA-256 `a0855654b633045ae2337537e77f1bb4361162f7fcd910e613eaab1d6d9c5fca`).
Graphics: Copyright 2014-2021 Twitter, Inc. and other contributors, Copyright 2022-present Jason Sofonia and Justine De Caires, licensed under
CC-BY 4.0 (https://creativecommons.org/licenses/by/4.0/). Changes: resized to 20 and 40 px, packed into atlases, colours reduced to 256 per page.
The generator `ios/tools/make_emoji.py` only reads the files. The app shows the credit in Settings (About). See `docs/EMOJI.md`.

## Unicode emoji data 17.0.0

`core/tgl_emoji_data.c` is generated from `emoji-test.txt`, `emoji-data.txt` and `DerivedAge.txt` of Unicode 17.0.0
(https://www.unicode.org/Public/17.0.0/), used under the Unicode License v3 (https://www.unicode.org/license.txt),
Copyright 1991-2025 Unicode, Inc.

## Call key emoji table

Call key emoji table (`core/tgl_call_emoji.c`): the 333-entry list of code points used by the official Telegram clients to display the call key,
taken from Telegram for Android (EncryptionKeyEmojifier.java, GPL) and Telegram Desktop (calls_emoji_fingerprint.cpp, GPLv3 with OpenSSL
exception). Both peers must use the identical ordered list, so it is a protocol constant. Treated as GPL-derived (GPLv3 or later); see `docs/CALLS.md`.

Ring tone (`ios/Resources/ring.wav`): our own synthesis (`ios/tools/make_ring.py`), no third-party sound. The call signalling format was written from reading tgcalls (LGPL-3.0), Telegram-iOS, Telegram Desktop and Telegram for Android as protocol references; no code was copied.

## Telegram TL schema and server public keys

- `schema/api.tl` is a reduced copy of Telegram's published TL API schema (layer 237, https://core.telegram.org/schema), read at run time.
  Protocol descriptions are public.
- `docs/telegram_public_keys.txt` and `core/tgl_auth.c` embed Telegram's two public RSA keys (production and test), which are public
  protocol constants taken from the official Telegram Desktop binary.

## Other

- Plural rules in `core/tgl_plural.c` follow the Unicode CLDR plural rules (Unicode License v3, see the Unicode data entry above).
- zlib: linked from the system (`-lz`), used for gzip_packed.
- Test vectors in `tests/` come from public specifications (NIST AES-GCM vectors, RFC 3526 and RFC 7919 DH groups) and from
  independent tools run during development; the fake servers in `tests/*.py` are original code.
- Image assets in `ios/Resources` are drawn by `ios/tools/make_assets.py` (original artwork, no Telegram assets). The emoji atlases
  are Twemoji (above).
- Build tools that are downloaded but not redistributed: the Theos iOS toolchain (clang/ld64/ldid, various licences) and the
  iPhoneOS 9.3 SDK from the `theos/sdks` repository. The SDK is Apple's property and must not be added to this repository.
- Reference only, no code copied except where stated above: Telegram-iOS, Telegram Desktop, Telegram for Android, tgcalls, Telethon.
