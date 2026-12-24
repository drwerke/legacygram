# Building and installing Legacygram for iOS 6 (from Linux)

Legacygram is an **unofficial** client. It is not affiliated with Telegram and must not be called "Telegram".
See [ARCHITECTURE.md](ARCHITECTURE.md) for how the app is organised and [SECURITY.md](SECURITY.md) for the risks of iOS 6.

> **Status.** The build is verified on Debian 13 x86_64 and produces an `.ipa` with armv7 + armv7s slices and a minimum of iOS 6.0.
> Login, chat list, history and sending text were tried on a real jailbroken iOS 6 device. Other features are marked in
> the README; the install steps in section 4 are not all verified on every device.

## 0. Requirements

- A 64-bit Linux box (tested: Debian 13), `bash`, `curl`, `tar`, `xz`, `sha256sum`, `make`, `gcc`, `python3` (3.8+) and `zip`.
  No autotools are needed (the Opus tarball ships its own `configure`).
- About 3 GB of free disk space for `toolchain/` and build output, and a network connection for the first setup only.
- `git`, which also fetches the OpenSSL recipe, `perl` and `patch`.
- For the host tests: the OpenSSL 3 runtime library (`libcrypto.so.3`, package `libssl3`), `zlib` and Python 3. Pillow is only
  needed to regenerate artwork or emoji atlases.
- No Mac, no Xcode. Nothing in the app needs root.

All downloads are verified with SHA-256 (and a GPG signature for libwebp). `toolchain/` is git-ignored: it holds downloaded
archives and unpacked binaries, never anything you should commit.

## 1. Toolchain (once, no root)

```bash
ios/tools/setup_toolchain.sh
```

This downloads into `toolchain/` and checks the hashes of:

| Item | Notes |
|---|---|
| Theos toolchain for Linux | clang 11, ld64 609, lipo, ldid. A classic linker is needed: the linker of recent Xcode versions produces armv7 binaries that crash on iOS 5/6 (https://theos.dev/docs/32-bit-deployment). |
| iPhoneOS 9.3 SDK from `theos/sdks` | A community copy, not distributed by Apple. |
| OpenSSL 3.5.10 | LTS, supported until April 2030. Built from source for armv7 and armv7s, with ARM assembly, by `ios/tools/build_openssl.sh` with the recipe [openssl-ios6](https://github.com/drwerke/openssl-ios6) at a fixed commit (also run by the setup script) into `toolchain/openssl35`. Options, patch and checks are in the recipe. To update OpenSSL, change it there, put the new commit into the script, delete `toolchain/openssl35`, rebuild, and try a login and a call on a device. |

The script also fixes two defects of the SDK stubs: a reference to `liblaunch` without a file, and eight functions
(`memcpy`, `strcmp`, ...) missing from the `libsystem_c` stub.

### 1b. Opus and libwebp (needed by the app and by the host tests)

The two libraries are built from the official source trees, which you place under `toolchain/` first. The scripts do not download
them (the archives are treated as data and never executed):

```bash
mkdir -p toolchain/dl-opus/src toolchain/dl-webp/src
# Opus 1.5.2: https://downloads.xiph.org/releases/opus/opus-1.5.2.tar.gz  (check the SHA-256 on https://opus-codec.org/downloads/)
tar xzf opus-1.5.2.tar.gz -C toolchain/dl-opus/src            # gives toolchain/dl-opus/src/opus-1.5.2/configure
# libwebp 1.5.0: https://storage.googleapis.com/downloads.webmproject.org/releases/webp/libwebp-1.5.0.tar.gz
cp libwebp-1.5.0.tar.gz toolchain/dl-webp/
tar xzf libwebp-1.5.0.tar.gz -C toolchain/dl-webp/src         # gives toolchain/dl-webp/src/libwebp-1.5.0/src/dec/...
ios/tools/build_opus.sh      # toolchain/opus-armv7, opus-armv7s, opus-host
ios/tools/build_webp.sh      # toolchain/webp-armv7, webp-armv7s, webp-host
```

- `build_webp.sh` refuses to run unless the tarball SHA-256 equals `7d6fab70cf844bf6769077bd5d7a74893f8ffd4dfb42861745750c63c2a5c92c`
  (verify the GPG signature too, key `6B0E6B70976DE303EDF2F601F9C3D6BDB8232B5D`, see `THIRD_PARTY.md`).
- Opus is built as a static fixed-point library (no float API, no DRED, no deep PLC, no NEON or assembly); libwebp only as a
  decoder (`src/dec`, the decoding half of `src/dsp`, `src/utils`; NEON on armv7, no threads). The `host` variants are used by
  `make test` (the libwebp one with AddressSanitizer). Both scripts are sequential and niced on purpose (no `-j`).
- The sources are not modified; no home path ends up in the binaries (`-ffile-prefix-map`).

The H.264 decoder of the CPU video fallback and the HEVC decoder for HEIC pictures (both from FFmpeg's libavcodec, needed by the app
and by the host tests) are built together:

```bash
mkdir -p toolchain/dl-ffmpeg
# https://ffmpeg.org/releases/ffmpeg-7.1.6.tar.xz into toolchain/dl-ffmpeg/ (check the .asc signature too, see THIRD_PARTY.md)
JOBS=3 ios/tools/build_ffmpeg.sh       # toolchain/ffmpeg-av-armv7, ffmpeg-av-armv7s, ffmpeg-av-host; checks the SHA-256 and unpacks
```

It builds those two decoders and nothing else (LGPL configuration, NEON on armv7, ARM rather than Thumb assembly, 8-bit pictures only).

### 1c. Emoji tables and atlases (only to regenerate them)

`core/tgl_emoji_data.c` and `ios/Resources/emoji/*.png` are checked in. To regenerate them (Unicode 17.0.0 data, Twemoji 17.0.3,
Pillow required):

```bash
python3 -I ios/tools/make_emoji.py --fetch      # downloads the pinned inputs into toolchain/dl-unicode and dl-twemoji, SHA-256 checked
```

See [EMOJI.md](EMOJI.md). Other generated files: `ios/tools/make_assets.py` redraws `ios/Resources/*.png` deterministically;
`ios/tools/make_preview.py` draws `docs/preview_chats.png` (an illustration with made-up names, not a screenshot).

## 2. Build

```bash
make -C ios ipa
```

Result: `ios/build/Legacygram.app` and `ios/build/Legacygram.ipa`. The bundle is reassembled from scratch on every build, so a
resource removed from `ios/Resources` does not stay in the `.app`. It contains the fat executable, `Info.plist`, `api.tl` (a copy of
`schema/api.tl`, read at run time by the client), every PNG of `ios/Resources` (icons, launch images, theme artwork) and the `*.lproj`
folders (`ios/TGLApp/en.lproj`, `it.lproj`, plus any `ios/Resources/*.lproj`).

Other targets (`make -C ios help` lists them): `check` (toolchain sanity), `plists` (validates the plists and runs `lint`),
`lint` (compares every `*.lproj` with English: keys, placeholders, plural forms, `CFBundleLocalizations`), `newlang CODE=xx`
(see [TRANSLATING.md](TRANSLATING.md)), `release` (section 5), `clean`.

The host build and the tests (`make all test` at the top level) are described in [TESTING.md](TESTING.md).

## 3. Things to know

- **SDK 9.3, target 6.0.** Using an API later than iOS 6 is a compile error (`-Werror=unguarded-availability`). Weak linking and
  `respondsToSelector:` are still your job for classes that exist in the SDK but not on iOS 6.
- **ARC.** The link step runs without `-fobjc-arc`, otherwise clang looks for `libarclite`, which only iOS 6 needs.
- **Hidden warnings.** The Makefile filters "built for iOS Simulator" (the stubs also list i386/x86_64) and
  "iOS 6.0.0 is deprecated" from the link output. The full link log is `ios/build/<arch>/Legacygram.log`.
- The SDK stubs lost the `$ld$` rules for classes that moved between frameworks. If the app dies at launch with
  "Symbol not found" in the device log, this is the cause.

## 4. Installing

Replace `PHONE_ADDRESS` with the address of your device on your own network.

### Jailbroken device

1. Install **AppSync Unified** (or its iOS 6 equivalent) and `ldid` from the package manager; respring.
2. Install as a normal user app (recommended; iOS 6 does not show notifications of system apps that are not its own):

       make -C ios ipa                                  # build the app
       mkdir -p ios/prova && cp -R ios/build/Legacygram.app ios/prova/     # phone_install.sh installs ios/prova/Legacygram.app
       ios/tools/build_lginstall.sh                     # on-device installer helper -> build/lginstall/lginstall
       ios/tools/phone_install.sh root@PHONE_ADDRESS    # copies the package, runs lginstall on the device, prints a short report

   `ios/prova/` and `build/` are git-ignored scratch folders. Set `TGL_SOCK=/path/to/ssh/ControlPath` to reuse an
   open SSH connection instead of typing the password. The scripts enable the old `ssh-rsa` / `group14-sha1` algorithms that
   an iOS 6 sshd needs.
3. Manual alternative: `scp -r ios/build/Legacygram.app root@PHONE_ADDRESS:/Applications/`, then on the device
   `chmod -R 755`, `ldid -S/path/to/entitlements.plist /Applications/Legacygram.app/Legacygram` and `uicache`
   (an `.ipa` can also be installed with `ipainstaller` or iFile). Change the default `root` password (`alpine`) first.
4. `ios/tools/phone_report.sh root@PHONE_ADDRESS` prints a privacy-safe report (counters, iOS version, crash reasons) that helps
   to see why notifications do not appear. It changes nothing on the phone and prints no messages, names, numbers or keys.

### Without a jailbreak (sideload)

The fake `ldid` signature is **not** enough: the app must be re-signed with a valid certificate through your Apple ID
(Legacy iOS Kit, Plumesign, AltServer; a tool that supports iOS 6 is needed). With a free ID the signature expires in 7 days.
Change the bundle id `org.legacygram.app` in `Info.plist` and `entitlements.plist` to your own (for free IDs the tool rewrites
it). The Keychain access group must match the team prefix.

**Not verified:** every install step on every device; whether the Keychain works with the fake `ldid` signature (with
`keychain-access-groups` and `application-identifier` in the entitlements); compatibility of the sideload tools with iOS 6.

## 5. Your own api_id / api_hash, and the neutral release package

Telegram requires every app to identify itself with a pair created by its user.

1. Sign in at https://my.telegram.org, open *API development tools* and create an application (any name except "Telegram").
2. **Normal way (no secret file):** build without `TGLSecrets.h`. At first launch the app shows the "API keys" screen and asks for
   `api_id` and `api_hash`; they go into the Keychain and are used for both servers. Change them in Settings > API keys without
   logging out. If Telegram rejects them (`API_ID_INVALID`...) the screen reopens by itself; the session is never deleted.
3. **Personal build (optional):** `cp ios/TGLApp/TGLSecrets.example.h ios/TGLApp/TGLSecrets.h` and fill in `TGL_API_ID` and
   `TGL_API_HASH`. `TGLSecrets.h` is in `.gitignore`: **never commit it, never paste it into an issue or a log**. `make ipa` embeds it
   (a pair saved in the Keychain wins). It is only included, never printed.
4. **Server at run time.** There is no compile-time option: the server (Telegram's public servers by default, or the test servers
   with separate accounts) is a setting of the app (`NSUserDefaults`, key `org.legacygram.server`), switchable on the welcome screen
   and in Settings without logging out. Each server has its own Keychain keys, cache, picture folder and address-book state.

### Neutral release package

```bash
make -C ios release
```

creates `ios/build-release/Legacygram-0.3.0.ipa` (the Makefile checks that `Info.plist` says the same version). It is compiled from
scratch in a separate folder (`build-release/`, wiped first; `ios/build/` is never touched, so no object of a personal build can end up
inside) with `-DTGL_NO_EMBEDDED_KEYS`, which prevents the `#include` of `TGLSecrets.h`. The binary is stripped, paths of the build
machine are neutralised (`ios/tools/neutral_paths.py`), and `ios/tools/check_release.py` verifies, with constant **markers** (never the
credentials themselves), that the binary and the ipa carry the "no embedded keys" marker and not the "embedded keys" one, and that
they name no home folder. If the check fails, `make` fails. `make ipa` stays the personal build.

## 6. Verification checklist (device only)

Nothing below can be tested on the host; see [TESTING.md](TESTING.md) for the list of what is device-only. Build with the
release target before publishing a binary, and test on a real device: layout on 3.5", 4" and iPad, keyboard and bar resizing,
scrolling with many photos on 256 MB devices, decoding time on 400 MHz CPUs, camera and microphone permissions, background
behaviour and notifications, and the Keychain after a restart with the device locked.
