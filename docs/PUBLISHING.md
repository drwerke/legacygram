# Publishing a release

## Rules

- Legacygram is an **unofficial** client. Do not use "Telegram" in the app or repository name in a way that suggests it is
  official, and do not use the Telegram logo.
- Every user registers their own `api_id` / `api_hash` at https://my.telegram.org. Never commit one and never ship one inside a
  package.
- Follow the Telegram API terms (https://core.telegram.org/api/terms) and the MTProto security guidelines
  (https://core.telegram.org/mtproto/security_guidelines).
- The project is GPL-3.0-or-later with a linking exception for OpenSSL 1.1.1 (`LICENSE`, `LICENSE-EXCEPTION`), no longer needed since OpenSSL 3.5. Whoever receives a binary must
  be able to get the matching source. Keep `THIRD_PARTY.md` accurate.

## Checks before every commit and release

    ios/tools/secret_scan.sh
    git ls-files | grep -i secrets        # only TGLSecrets.example.h

`ios/tools/secret_scan.sh` never opens `TGLSecrets.h`. Explain or remove every hit it reports.

## Building the release package

    nice make all test
    nice make -C ios release              # -> ios/build-release/Legacygram-<version>.ipa

`make -C ios release` builds from scratch with `-DTGL_NO_EMBEDDED_KEYS`, so `TGLSecrets.h` is never included. It then runs
`ios/tools/check_release.py`, which fails if keys or build paths are found. Publish only packages built by this target, never one from
`make ipa`.

Before tagging:

- Bump `VERSION` in `ios/Makefile` and `CFBundleShortVersionString` / `CFBundleVersion` in `ios/TGLApp/Info.plist` together.
- Add a `CHANGELOG.md` entry.

The package carries only a fake `ldid` signature. It needs AppSync on a jailbroken device, or re-signing for sideloading. Mention this
in the release notes, together with the security notice in [SECURITY.md](SECURITY.md).
