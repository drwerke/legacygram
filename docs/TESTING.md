# Testing

Most of the project is testable on a Linux host because the protocol logic is portable C99 and the servers are fakes written
from Telegram's documentation. Nothing in the test suite talks to Telegram; no phone, no account and no download is needed
once the toolchain is in place ([BUILD_IOS.md](BUILD_IOS.md): the host tests need the `opus-host` and `webp-host` libraries).

```bash
make all test        # builds host tools + every test with -Wall -Wextra -Werror, ASan and UBSan, then runs all of it
make probe           # (optional, uses the network) key exchange + help.getConfig against Telegram's TEST DC
make -C ios lint     # localisation checks
```

Builds are sequential and use `-fsanitize=address,undefined -fno-sanitize-recover=undefined`: any memory error, leak (LeakSanitizer)
or undefined behaviour aborts the test. Expect a few minutes (each test binary links the whole core).

## C unit and integration tests (`tests/test_*.c`)

| Test | Covers |
|---|---|
| `crypto` | SHA, AES-IGE, RSA_PAD, DH parameter and range checks, SRP (2FA), known prime, `msg_key`. Vectors come from independent tools (Python `hashlib`, `openssl` CLI). |
| `tl`, `schema` | TL buffers, truncation at every length, the dynamic schema parser and codec, gzip bombs, vector and depth limits, randomised fuzzing; expected bytes come from an independent Python script. |
| `session` | Transport and encrypted session against a fake server in a forked child (socketpair): resend rules, bad salt/time, duplicates, malformed containers, fragmented packets. |
| `client` | Login state machine, DC migration, storage failure handling, name length limits. |
| `chats`, `media`, `book`, `voice`, `webp`, `mp4`, `emoji`, `plural`, `call`, `wakebudget`, `cache` | The chat store (updates, gaps, sending, snapshots), downloads, address book sync, OGG/Opus, sticker decoding, MP4 policy, emoji segmentation, plural rules, call signalling, wake budget decisions, AES-GCM cache (NIST test vector). |

Hostile input is a first-class case: every parser that reads network bytes is run on truncations at every length, random bit flips,
forged headers and decompression bombs. `tests/test_chats.c` fuzzes the snapshot importer (20000 mutations plus a round trip),
and the voice, WebP, MP4 and emoji tests have their own fuzz loops.

## Fake servers and end-to-end scenarios (Python, standard library + libcrypto through ctypes)

| Script | Fake server | What it drives |
|---|---|---|
| `tests/test_handshake.py` | `tests/mtproto_server.py`: a strict MTProto 2.0 server written from the spec **without reading `core/`**; it records every client violation and offers hostile "mutations" (wrong nonces, unsafe primes, corrupt `msg_key`, bad padding ...) | `build/tgl_probe`: key exchange, ping, `help.getConfig`, and that every hostile server makes the client stop with the right error |
| `tests/test_login.py` | `tests/login_server.py`: multi-DC login (codes, 2FA, sign-up, migration, flood waits) | `build/tgl_login` |
| `tests/test_chats.py` | `tests/chats_server.py`: a chat server model (dialogs, history, updates, uploads, folders, address book, faults injected per method) | `build/tgl_login repl`, one scenario per feature (about 100 scenarios) |

Useful options: `-v` (verbose), `-k SUBSTRING` (select scenarios), `-j N` (parallel scenarios; default 3 for the chat tests).
The expected values come from the documented protocol and the server model, never from the C code under test.

## Other checks

- `./build/test_plural --masks | python3 ios/tools/lint_strings.py --check-masks`: the plural table in the C core and the lint tool must agree.
- `make -C ios lint`: every `*.lproj` against English (keys, placeholders, plural forms, `CFBundleLocalizations`; `--strict` turns warnings into errors).
- `make -C ios release`: builds the neutral package and runs `ios/tools/check_release.py` (markers, no home paths). See [BUILD_IOS.md](BUILD_IOS.md).
- Host tools for manual runs: `build/tgl_login` (login and chat commands on the test DC; needs your api_id/api_hash through the
  environment, never printed), `build/tgl_voice_tool sample|check` (encode a tone, check an Ogg file).

## What only a device can test

The Objective-C app compiles with zero warnings in the release build, but none of this runs on the host: layout on 3.5", 4" and
iPad; keyboard and input-bar resizing; scrolling performance and memory on 256 MB devices; ImageIO, CoreText and AVFoundation
behaviour on iOS 6; camera, photo library and microphone permissions; Audio Queue recording and playback with interruptions;
video playback and its fallbacks; background tasks, the VoIP socket watcher and the wake budget in practice; notifications;
Keychain behaviour after a restart with the device locked; AddressBook access; installing and signing. The README marks each
feature with whether it has been tried on a device.

Pass `ios/tools/phone_report.sh root@PHONE_ADDRESS` after a device run to collect a privacy-safe report (counters, iOS version,
crash reasons).
