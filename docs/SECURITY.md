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
  the network, so the app never deletes a stored login because of it: it retries silently on new connections and asks the user only
  when the error lasts (5 times in a row over at least 20 s).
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

## Secret chats

One-to-one end-to-end encrypted **text** chats. Tested on a PC against a fake server whose other side is a separate Python
implementation (`tests/test_e2e.py`, `tests/test_e2e.c`); used on an iPhone 3GS with an official app, and the screens
have no automated test. The key picture (12x12 cells and the first 32 bytes in hex) has not been compared with an official app.

- MTProto 2.0 only. Messages of the old 1.0 format are never accepted or sent; they are counted, as every undecryptable message
  is, by reason (numbers only).
- `p` and `g` from a fresh `messages.getDhConfig` before each new key, `g_a`/`g_b` checked on both sides, key fingerprint checked.
  A request is accepted only by an explicit call.
- After decryption nothing is believed before key fingerprint, length, `msg_key` (constant time), inner length, padding, layer and
  the parity of both sequence numbers are checked. One gap is filled with one `Resend`; a second one, or numbers that cannot be
  true, end the chat.
- Re-keying after 100 messages or a week. The old key is wiped once nothing sent under it can still arrive.
- The state (keys, numbers, up to 200 messages per chat within 96 KB, the queue to send) is one AES-256-GCM sealed file, bound to
  account and environment, written atomically. Nothing is acknowledged to the server, and nothing sent, before it is on disk.
  A file that cannot be opened is never overwritten by itself. Logout deletes it.
- A self-destruct timer received from the other side is honoured: it starts when the text is marked read and then wipes it here.
  Deleting does not overwrite flash, and the other side may not honour anything.
- Not implemented: media (shown as "unsupported"), sending a self-destruct timer, screenshot notices (iOS 6 does not report
  screenshots). A request is never accepted by itself. Drafts live in memory only; secret chats are not in search, archive or
  forwarding. Notifications only say that there is a new secret message or request, never who or what. A secret chat lives on this
  device only. The names of the people, as of every contact, are in the sealed chat cache.
- The picture iOS saves of the screen in the background shows no text: the whole app is covered first, as said above.
- The screens copy message texts into the memory of the app to draw them; copying a text puts it on the system pasteboard.
- A peer that announces a layer below 73 is refused.

## Disappearing media

- Sending: the choice (once, or 3 to 60 seconds) is fixed on the message before its first byte leaves, is part of every retry and of
  the sealed cache, and a message that cannot carry it is not sent at all. Once sent, the app keeps neither the content nor a preview
  on the disk; a preview may stay in memory until iOS needs it. The original in the photo library is not touched.

- Received media with a time limit (`ttl_seconds`) is never downloaded, cached or written to the chat cache before the user taps:
  the store keeps only the kind, the limit and whether it expired. No thumbnail, not even the blurred one, and no file reference.
- On the tap the message is read again from the server and the file goes into memory only. `messages.readMessageContents` is sent
  when the content is really on screen or audible, not at download. Offline, only the chat and message ids are kept, in the
  Keychain ("secret.seen", at most 128), until the server accepted the mark; they also stop the message from being opened again.
- It cannot be saved, copied, forwarded or opened in another app, and it is not listed in shared media or the photo viewer. A
  call, the lock button or leaving the app closes it at once; logout too.
- Wiping: the app overwrites the buffers it owns (download, decoded pixels, audio). Copies made inside the network layer, ImageIO,
  CoreAnimation and the media server are freed but cannot be overwritten. A video needs a file on iOS 6: in tmp, random name,
  `NSFileProtectionComplete`, deleted on close, on leaving the app and at the next launch. Deleting a file does not overwrite flash.
- Screenshots cannot be prevented, and iOS 6 has no public notification for them, so the sender is not told. Another camera can
  always photograph the screen. A modified client can ignore all of this: it is a courtesy, not a protection.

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
- MTProto 2.0 does not use TLS: the security rests on the cryptography of the core. The app uses OpenSSL 3.5 LTS (fixes until April 2030); a fix reaches users only with a new build.
- **Cloud chats only in the app.** Ordinary chats are encrypted between device and Telegram only;
  secret chats are end to end, text only (see [below](#secret-chats)). Calls (voice and video, one to one) are encrypted end to end; compare the four emoji.
- No push notifications: background delivery is best effort and stops when the app is killed or before the first unlock.
- The device clock can be wrong; the core corrects with `time_offset`, which is not a substitute for NTP.
- Most of the app side has not been tried on a device, and the project has had no external security review. Treat it as
  experimental software.
