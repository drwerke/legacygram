# Security

Legacygram is an **unofficial** Telegram client for a platform that no longer receives security updates. Read the limits below
before you use a real account.

## Reporting a problem

Please report vulnerabilities **privately** to the repository owner (use the platform's private security advisory feature or the
contact address in the repository profile) and do not open a public
issue with exploit details, keys, session data, `api_hash` values or logs from a real account. Include the version, the device and
iOS version, and steps to reproduce. For problems in Telegram's protocol or servers, use Telegram's own channels
(https://core.telegram.org/mtproto/security_guidelines).

## What the client checks (MTProto 2.0)

Verified by the host tests and the hostile fake server (`tests/mtproto_server.py`, see [TESTING.md](TESTING.md)):

- **Key exchange:** `nonce` and `server_nonce` echoes, RSA fingerprint of an embedded key only, SHA-1 of the inner data and of
  `new_nonce_hash{1,2,3}`, `p`/`q` factorisation of `pq`, DH prime must be a safe prime (the one known Telegram prime is accepted
  only after a full byte-for-byte comparison; any other prime goes through the complete primality test), `g` must satisfy the
  quadratic residue condition mod `4p`, and both `g_a` and `g_b` must lie in `[2^1984, p - 2^1984]`. A failure closes the connection
  (`TGL_ERR_SECURITY`).
- **Encrypted messages (SHA-256 `msg_key`):** `msg_key` is computed over the **whole** plaintext including padding and compared in
  constant time; padding length 12..1024 and total length a multiple of 4 / 16; `auth_key_id`, `session_id` and `salt` must match;
  server `msg_id` must be odd (mod 4 = 1 or 3), inside the time window, not older than the duplicate registry and not seen before
  (a 512-entry window; content-related duplicates are acknowledged but not processed twice); `seq_no` rules for what the client sends;
  containers are validated completely before any inner message is processed (nesting, length, even inner ids, leftover bytes).
- **Time and salts:** `bad_msg_notification` and `bad_server_salt` are only acted on when they refer to a recent request of ours;
  the clock offset is corrected from server time but a wrong clock never makes the client accept old messages.
- **Hostile input everywhere:** TL decoding has depth, node, vector and gzip-expansion limits; the JPEG, WebP, MP4, OGG/Opus and
  snapshot parsers are bounds-checked and fuzzed. Images and audio from other people are checked (type, size, headers) before any
  system decoder sees them; animated stickers and oversize pictures are refused.
- **Transport errors:** a 4-byte transport error (for example `-404`) is **not authenticated** and can be forged by anyone who controls
  the network, so the app never deletes a stored login because of it: it asks the user.
- Randomness comes from the system (`SecRandomCopyBytes` on iOS, `getrandom` on Linux), never from `rand()`. No cryptographic
  primitive is implemented by the project except the AES-IGE mode, built on OpenSSL's AES-ECB and tested against independent vectors.

## Storage

- The `auth_key` and login state live only in the iOS **Keychain** (service `org.legacygram.app`, accessible after the first unlock,
  this device only, never in backups). A read error other than "not found" (for example the device is locked after a restart) is
  reported as an error, never as "no login".
- Your `api_id` / `api_hash` are stored in the Keychain too and are never written to files or logs. A release package contains none.
- **Sealed cache:** the only user data written to disk are the chat snapshot, downloaded pictures and files up to 1 MB, and the
  address-book sync state. They are encrypted and authenticated with **AES-256-GCM** (random 96-bit nonce per file, the file
  magic and a context of environment + account are authenticated). The 32-byte key is in the Keychain, never next to the files. The
  files are in `Library/Caches` (rebuildable, iOS may delete them), excluded from backup and protected until first unlock.
  Logout, reset and a server-side logout delete the files and the key. If the key cannot be read or saved, nothing is written.
- Voice messages and unsent photos are kept in memory or in the sealed cache; nothing is written in clear. Outgoing photos are
  re-encoded and their JPEG metadata (EXIF, GPS, maker notes) is stripped in the C core, so what is checked is exactly what is sent.
- The address book is read only if you turn the sync on, after an explanation screen; names and numbers go only to Telegram.
- The app-switcher snapshot is covered by an opaque view.

## No logging

Nothing logs keys, login codes, passwords, message text, phone numbers or names: the core never logs, the app has no `NSLog`
of content, and the Diagnostics screen shows counters and times only. Host tools print protocol state lines but never secrets.

## Known limits

- **iOS 6 has not been patched since 2014.** Known kernel, WebKit and library vulnerabilities remain; malware on the device can read
  the session key (equivalent to a logged-in session) and messages in memory. The Keychain protects a locked device, not against an
  attacker with root.
- A **jailbroken** device is more exposed (default SSH `root` password `alpine`, weakened sandbox, third-party tweaks). A device
  that is not jailbroken is preferable but needs sideloading with periodic re-signing. Change the root password, do not expose
  SSH on untrusted networks.
- **Use a secondary account** for experiments, and terminate the session from another device if you lose the phone.
- MTProto 2.0 does not use TLS: the security rests on the cryptography of the core. The OpenSSL 1.1.1 series is end of life.
- **Cloud chats only.** Secret chats (end-to-end encrypted) are not implemented. Calls are signalling-only (no audio).
- No push notifications: background delivery is best effort and stops when the app is killed or before the first unlock.
- The device clock can be wrong; the core corrects with `time_offset`, which is not a substitute for NTP.
- Most of the app side has not been tried on a device, and the project has had no external security review. Treat it as
  experimental software.
