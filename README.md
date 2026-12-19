# Legacygram

An **unofficial** Telegram client for iOS 6 on 32-bit devices. It speaks MTProto 2.0 directly to Telegram's servers: no bridge,
no third-party server, no TLS dependency, no TDLib.

> **Legacygram is not affiliated with, endorsed by or sponsored by Telegram.** "Telegram" is a trademark of its owner. This project
> uses Telegram's public API under its terms: every user needs their **own** `api_id` / `api_hash` from https://my.telegram.org.
> The project does not use Telegram's logo. See [docs/PUBLISHING.md](docs/PUBLISHING.md) for the API terms and branding rules.

<!-- Screenshots: add real device screenshots here (login, chat list, conversation, photo viewer).
     docs/preview_chats.png is only a drawn illustration with made-up names, not a screenshot. -->
*Screenshots: to be added.*

## Supported devices

| | |
|---|---|
| Devices | iPhone 3GS, 4, 4S, 5 and iPad 2, 3, 4 (armv7 / armv7s) |
| iOS | Deployment target 6.0; newer APIs are checked at run time. Developed and tried on iOS 6.1.6 (iPhone 3GS) |
| Not supported | arm64 devices (they can run newer clients), armv6 devices, iOS 5 and earlier |

## Features and status

"Tried on a device" means someone ran it on real iOS 6 hardware. "Host tests" means the core logic passes `make test` against the
local fake servers, but the app side has not been verified on hardware yet.

| Feature | Status |
|---|---|
| Login: phone number, code, two-step verification (password), DC migration, sign-up, logout | Tried on a device (test servers and, as reported by the owner, production) |
| Chat list, history, sending and receiving text, live updates, unread counts | Tried on a device |
| Contacts (list, search, add), opt-in address-book sync | Host tests; reported working on a device against the test servers |
| Encrypted local cache (last chats visible offline) | Host tests |
| Photos: receive, full-screen viewer, profile pictures, send (EXIF/GPS stripped) | Receive reported working on a device (test servers); sending: host tests only |
| Voice messages: record, play, waveform (Opus in OGG) | Host tests; not tried on a device |
| Video and round video: receive and play (codec policy per device class) | Host tests; not tried on a device. Sending is not implemented |
| Stickers: static WebP; animated ones show their thumbnail | Host tests; not tried on a device |
| Emoji that iOS 6 cannot draw (skin tones, ZWJ, new flags, Unicode 7+) | Host tests; not tried on a device |
| Message actions (edit, delete, forward, select) and profiles | Host tests; not tried on a device |
| Replies (reply menu and panel, quoted block, jump to the original, previews fetched on demand) | Host tests; not tried on a device |
| Archived chats | Host tests; not tried on a device |
| Notifications and background connection (no push: VoIP socket mechanism, wake budget) | Host tests for the logic; behaviour on a device is only partly confirmed |
| Calls | One-to-one voice calls (protocol version 7.0.0): ringing, accept, decline, four key emoji, Opus audio over ICE / DTLS-SRTP, mute, speaker, hold on a phone call, background audio. **Experimental**: voice tested working between an iPhone 3GS (iOS 6.1.6) and an official client; a Calls tab lists recent and missed calls ([docs/CALLS.md](docs/CALLS.md)) |
| Languages | English, Italian, German, French and Spanish (de/fr/es machine-assisted, native review wanted); more can be added without a Mac ([docs/TRANSLATING.md](docs/TRANSLATING.md)) |
| Not implemented | Secret chats, animated stickers, sending files or videos, group and video calls, other media (shown as a label) |

The detailed history is in [CHANGELOG.md](CHANGELOG.md).

## Quick start

1. **Get your own API keys.** Sign in at https://my.telegram.org, open *API development tools* and create an application (any name
   except "Telegram"). You get an `api_id` (a number) and an `api_hash` (32 hex characters). Keep them private.
2. **Build** (Linux, no Mac needed; details in [docs/BUILD_IOS.md](docs/BUILD_IOS.md)):

       ios/tools/setup_toolchain.sh        # downloads and verifies the cross toolchain, SDK and OpenSSL (once)
       # place the Opus and libwebp sources under toolchain/ and run ios/tools/build_opus.sh and build_webp.sh (see BUILD_IOS.md)
       make -C ios ipa                     # -> ios/build/Legacygram.ipa

3. **Keys.** Either enter the pair on the "API keys" screen at first launch (stored in the Keychain; nothing to compile in), or for a
   personal build copy `ios/TGLApp/TGLSecrets.example.h` to `ios/TGLApp/TGLSecrets.h` and fill it in. `TGLSecrets.h` is git-ignored:
   never commit it or share a package built with it. `make -C ios release` builds a **neutral** package that contains no keys.
4. **Install.**
   - *Jailbroken:* install AppSync Unified, then `ios/tools/phone_install.sh root@PHONE_ADDRESS` (uses the `lginstall` helper) or copy
     the `.app` to `/Applications` and run `uicache`.
   - *Not jailbroken:* sideload with your own Apple ID using a tool that still supports iOS 6 (Legacy iOS Kit, Plumesign, AltServer).
     The fake `ldid` signature is not enough. Free IDs must re-sign every 7 days.

Run the host tests with `make all test` ([docs/TESTING.md](docs/TESTING.md)).

## Security notice

iOS 6 **no longer receives security updates** (since 2014) and the OpenSSL 1.1.1 series is end of life. Anyone with access to the
device or malware on it can read your session. A jailbroken device is weaker still. Use a secondary account, keep the device off
untrusted networks, do not expose SSH, and terminate the session from another device if you lose the phone. This project has had no
external security review. Details: [docs/SECURITY.md](docs/SECURITY.md).

## Documentation

| | |
|---|---|
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | Layers, threading model, snapshot format, app structure, background connection |
| [docs/BUILD_IOS.md](docs/BUILD_IOS.md) | Reproducible build from a clean Linux box, install, neutral release |
| [docs/TESTING.md](docs/TESTING.md) | Host tests, fake servers, scenarios, fuzzing, what only a device can test |
| [docs/SECURITY.md](docs/SECURITY.md) | MTProto checks, key storage, sealed cache, limits, reporting |
| [docs/TRANSLATING.md](docs/TRANSLATING.md) | Adding a language |
| [docs/EMOJI.md](docs/EMOJI.md), [docs/CALLS.md](docs/CALLS.md), [docs/VIDEO_SEND.md](docs/VIDEO_SEND.md) | Emoji pipeline, calls plan, video sending research |
| [docs/PUBLISHING.md](docs/PUBLISHING.md) | Rules, checks and release build |
| [CONTRIBUTING.md](CONTRIBUTING.md) | Code style, iOS 6 rules, tests |
| [THIRD_PARTY.md](THIRD_PARTY.md) | Third-party software and licences |

## Layout

    core/       portable C99: transport, crypto, key exchange, session, TL, client, chats, media, voice, emoji, calls signalling
    ios/        Makefile, Objective-C app (TGLApp/), resources, build and install tools (tools/)
    host/       command-line tools that run the core on Linux (probe, login, voice tool)
    tests/      host tests and the fake MTProto servers (Python)
    schema/     api.tl (TL schema, layer 237, read at run time)
    docs/       documentation

## Licence

Legacygram is free software under the **GNU General Public License, version 3 or (at your option) any later version**
(SPDX: `GPL-3.0-or-later`); see [LICENSE](LICENSE). As an additional permission under GPLv3 section 7 you may link it with
OpenSSL 1.1.1; see [LICENSE-EXCEPTION](LICENSE-EXCEPTION). Contributions come under the same licence.
Third-party components keep their own licences ([THIRD_PARTY.md](THIRD_PARTY.md)); the app lists them in Settings > About > Licences.
