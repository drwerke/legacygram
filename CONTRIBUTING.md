# Contributing

Thank you for helping. This is an **unofficial** client for iOS 6 on 32-bit devices; please read the README first.

## Ground rules

- **Never commit** an `api_id`, `api_hash`, `auth_key`, session file, `TGLSecrets.h`, phone number, device name, IP address of your
  network, home path, or real chat content (fixtures must be synthetic). `.gitignore` covers the common cases, but check your diff.
  Run the secret scan in [docs/PUBLISHING.md](docs/PUBLISHING.md) before opening a pull request.
- Do not use the Telegram name or logo as the app's identity, and keep the "unofficial" notices. Do not add a server or a bridge:
  data goes only between the device and Telegram.
- Do not add dependencies that cannot run on iOS 6 (TDLib, Swift, anything that needs C++17, TLS stacks, `NSURLSession`).

## Code style

- **C core (`core/`)**: C99, no platform headers except where documented (the tgl_ prefix on every public symbol), no global
  mutable state, no `rand()`, no logging of secrets or content, every length checked before use, treat all network bytes as hostile.
  Crypto goes through `tgl_openssl.h` using only APIs present in OpenSSL 1.1.1 **and** 3.x. Return `TGL_ERR_*` codes, never UI text.
- **Objective-C (`ios/TGLApp/`)**: ARC, class prefix `TGL`, deployment target **iOS 6.0**. The compiler does not warn about APIs
  newer than iOS 6 when the SDK is newer, so use `-Werror=unguarded-availability` (already on) and runtime checks
  (`respondsToSelector:`, `NSClassFromString`, weak linking) for anything later. No `NSURLSession`, no modern Auto Layout, no blocks
  on APIs that do not exist (GCD itself is available). No user-visible string in code: use `Localizable.strings`.
- **Threads:** only `TGLClient`'s thread touches core objects; the UI reads immutable snapshots on the main thread.
- **Comments** explain *why* (constraints, protocol rules, iOS quirks), in English, not what the next line does. Each header in
  `core/` and each main class starts with a short comment on purpose and threading. Keep that true when you change behaviour.
- Zero compiler warnings (`-Wall -Wextra -Werror` on the host, clang with `-Wall -Wextra` for the device).
- Keep files and scripts free of personal data and Italian or other non-English comments (user-facing strings live in `.lproj`).

## Tests are required

- Every change to `core/` comes with a test in `tests/` (host test, and a fake-server scenario for protocol behaviour). Write the
  expected values from the specification, not from the code under test. Hostile-input cases (truncation, flipped bits, huge
  lengths) are expected for parsers.
- Run before you push (one heavy job at a time, no `-j`):

      nice make all test
      nice make -C ios release        # needs the toolchain, see docs/BUILD_IOS.md

  See [docs/TESTING.md](docs/TESTING.md). State clearly in the pull request what you did **not** test on a real device.

## Translations

Adding or fixing a language needs no Mac: see [docs/TRANSLATING.md](docs/TRANSLATING.md) (`make -C ios newlang CODE=xx`,
`make -C ios lint`).

## Pull requests

Small and focused, with a description of the behaviour change and the tests. Update the `CHANGELOG.md` and the relevant document
in `docs/`. By contributing you agree that your contribution is published under the same licence as the project (see the licence
file once the owner has chosen it).
