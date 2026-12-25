# Architecture

Legacygram is a native MTProto 2.0 client for iOS 6 (armv7 / armv7s). All protocol logic is portable C99 in `core/`, tested on a
Linux host; the iOS app in `ios/TGLApp/` is Objective-C with ARC and plain UIKit. There is no server in between: data goes only
between the device and Telegram. Telegram's official clients are used as protocol references only; no TDLib, no Swift.

```
 UI (UIKit, iOS 6)          ios/TGLApp/*ViewController, TGLChatViews, TGLTheme ...
   |  main thread, immutable snapshots
 App model                  TGLClient (the one client thread), TGLChats, TGLImages, TGLCache, TGLNotifier ...
   |  one NSThread owns every core object
 Core API                   tgl_client  tgl_chats  tgl_media  tgl_book  tgl_call  tgl_callmgr  tgl_voice  tgl_webp  tgl_mp4  tgl_emoji
   |
 Session / TL               tgl_session  tgl_schema (dynamic TL)  tgl_tl
   |
 Crypto                     tgl_crypto (OpenSSL 3.5)    tgl_auth (key exchange)  tgl_cache (AES-GCM)
   |
 Transport                  tgl_transport (TCP, abridged framing)
```

## Core layers (`core/`)

| Layer | Files | Notes |
|---|---|---|
| Transport | `tgl_transport.c` | TCP "abridged" framing, `poll()` with deadlines on a monotonic clock, 16 MiB packet cap, 4-byte transport errors (`-404`, `-429`) reported as such. POSIX only. |
| Crypto | `tgl_crypto.c`, `tgl_openssl.h` | Everything goes through OpenSSL libcrypto (3.5 LTS on the device, the system 3.x on the host). AES-256-IGE built on AES-ECB, RSA_PAD, SHA-1/SHA-256, MTProto 2.0 `msg_key`, DH parameter validation, 2FA SRP. No home-made primitives. |
| Key exchange | `tgl_auth.c` | `req_pq_multi` -> `req_DH_params` -> `set_client_DH_params`; embedded RSA keys (`docs/telegram_public_keys.txt`); test DC uses `dc + 10000`. |
| Session | `tgl_session.c` | Encrypted session: auth_key, salt, session_id, msg_id/seq_no rules, acks, containers, gzip, resend after `bad_msg_notification` / `bad_server_salt` / new session, duplicate window. Blocking, one thread. |
| TL | `tgl_tl.c`, `tgl_schema.c`, `schema/api.tl` | Read/write buffers with sticky errors; a **dynamic schema**: `api.tl` (layer 237, reduced) is parsed at run time and values are encoded/decoded from it, so a new layer needs no generated code. Hostile-input limits: depth 64, node budget, gzip expansion caps. |
| Client | `tgl_client.c` | DC selection and migration (`*_MIGRATE_X`), login (code, 2FA, sign-up), named secret storage through a callback (`tgl_storage`), media connections, `help.getConfig` limits. |
| Chats | `tgl_chats.c` | In-memory store: dialogs, archive (folder 1), history, sending, pending/failed messages, updates and gap recovery, contacts, edit/delete/forward, profiles, notification decisions, snapshot export/import. |
| Chat extras | `tgl_chats_more.inc`, `tgl_chats_search.inc`, `tgl_typing.c` | Included into the store: typing, drafts, pinned chats and messages, unread mark, search in messages and the window of history around one of them. The app reads them through `TGLMore`. |
| Media | `tgl_media.c`, `tgl_jpeg.c`, `tgl_webp.c`, `tgl_mp4.c`, `tgl_heif.c`, `tgl_heic.c`, `tgl_filename.c`, `tgl_swdec.c`, `tgl_gif.c` | Bounded download queue (photos, profile pictures, voice, video, stickers, and any file straight to disk; HEIC container reader and tile-by-tile HEVC decode; received file names; other DCs through `auth.importAuthorization`), JPEG metadata stripper for outgoing photos, WebP sticker decoder wrapper with limits (animation refused), MP4 box reader that decides whether this device class can play a video (no decoding). |
| Voice | `tgl_voice.c` | OGG/Opus muxer and hardened demuxer, streaming encoder, decoder with seek, Telegram waveform packing (libopus, fixed point). |
| Emoji | `tgl_emoji.c`, `tgl_emoji_data.c` | UTS #51 cluster segmentation; says which clusters iOS 6 cannot draw so the app can use Twemoji pictures. See [EMOJI.md](EMOJI.md). |
| Calls (signalling, network and audio; experimental) | `tgl_call.c`, `tgl_callsig.c`, `tgl_callmgr.c`, `tgl_call_emoji.c` | `phone.*` state machine, DH for the call key, encrypted signalling packets (tgcalls 7.0.0), the call manager (one call, busy, timeouts, media plug point), key-verification emoji. Network layer: `tgl_stun.c`, `tgl_ice.c` (ICE, TURN, reflector framing), `tgl_dtls.c` (DTLS 1.2, OpenSSL memory BIOs, needs libssl.a), `tgl_srtp.c`, `tgl_callnet.c` (UDP sockets, demux, RTP interface). Audio: `tgl_callaudio.c` (negotiation, Opus, RTP, owns the callnet), `tgl_jitter.c`, `tgl_resample.c`, `tgl_rtcp.c`, `tgl_ring.h` (lock-free ring); the app side is `TGLCallAudio.m` (voice-processing unit, session) and `TGLCalls.m`. See [CALLS.md](CALLS.md). |
| Secret chats | `tgl_e2e.c`, `tgl_e2e_store.c`, `tgl_chats_e2e.inc` | The protocol with no network or files (keys, numbers, envelope, inner messages, re-keying, state as bytes); the sealed state file; the updates, qts queue and requests on the chat store. |
| Address book | `tgl_book.c` | Opt-in contact sync in bounded batches; sealed local state. |
| Cache | `tgl_cache.c` | AES-256-GCM sealed files (`LGC1`: nonce, ciphertext, tag; magic and context authenticated). |
| Wake budget | `tgl_wakebudget.c` | Pure decision logic for background wakeups (below). |
| Chat background | `tgl_wallpaper.c` | Table of built-in backgrounds, fallback, pill opacity, aspect-fill and picture size arithmetic (the app side is `TGLWallpaper.m`: one stored JPEG, one decoded copy, never redrawn while scrolling). |
| Plurals | `tgl_plural.c` | CLDR plural categories for about 40 languages (iOS 6 has no stringsdict). |

Every core header starts with a comment stating purpose, ownership and thread rules. The core never logs keys, codes or message
content, never touches the disk by itself (the app passes a storage callback), and returns codes (`TGL_ERR_*`), never UI text.

## Threading model

- `TGLClient` owns **one `NSThread`** that runs the blocking C client. Every core object (`tgl_client`, `tgl_chats`, `tgl_media`,
  `tgl_book`) is created and used on that thread only; none is thread-safe.
- Commands from the UI are queued; each has a completion block called on the main thread **exactly once** (with an error if the
  connection drops or the command is cancelled). *Local* commands (open/close a chat, begin a send, delete a pending message)
  never wait for the network and also run in the background. Network commands without a connection fail at once.
- Between commands the thread runs `tgl_client_poll` (a long slice that a pipe or incoming messages end early), then in this order: one step of a pending send, chat sync if
  needed, one media step, one address-book step. Anything big (uploads, downloads, book sync) advances **one step per loop turn**
  so that messages and updates are never starved.
- The UI never sees mutable core data: after each turn the thread compares revision counters and publishes **immutable
  snapshots** (`TGLChats.h`: `TGLDialog`, `TGLMessage`) to the main thread. Unchanged objects are reused (64-bit field hash).
  Each chat open has a generation number; late snapshots and completions of a closed chat are dropped.
- Foreground / background and "I want a connection" are plain state variables read on every turn, so a start request during a
  stop cannot be lost. Network errors reconnect with backoff 1, 2, 4 ... 30 s, never in the background.
- A transport-level `-404` is not authenticated, so the app never deletes a key because of it. A lone one is usually a passing server
  fault: it is retried on a new connection with the usual backoff (`reject_strikes`), and the user is asked only when it lasts.
- `TGLImages` (main thread API) does ImageIO and file work on **one serial queue** (decrypt, decode, resize, write).

## Snapshots (the chat cache)

`tgl_chats_export` / `tgl_chats_import` serialise the whole store: magic `LGS1`, then a version, bound to the user id and the
environment (test or production). The import is strict (hostile until proven otherwise; any malformed byte leaves the store
empty) and is fuzzed in `tests/test_chats.c`. The app seals the result with `tgl_cache` and writes it to
`Library/Caches/org.legacygram/chats.lgc` (`test-chats.lgc` on the test servers). It is rewritten at most once a minute while the account is busy (15 s when unsent messages are involved), and on going to background. Current version: **8**. Versions 1 to 8 are all
read.

| Version | Adds |
|---|---|
| 1 | dialogs, users, messages (no pictures) |
| 2 | photos and profile pictures |
| 3 | edit date, forward origin, noforwards and delete-right bits |
| 4 | voice messages (document, waveform, listened flag) and unsent voice audio (sealed, up to 1 MB in total) |
| 5 | unsent photos (JPEG sealed, up to a budget; beyond it the message returns FAILED without picture) |
| 6 | video and round-video fields |
| 7 | sticker document (kind, set, thumbnails) |
| 8 | archive: a flag per dialog, archive loaded, row present, unread counters |
| 14 | formatting of messages and unsent messages, reactions |

Older files import with the missing parts empty and fetched again after the first sync. The key (32 bytes from the system
random source) lives in the Keychain as blob `cache.key`; losing it or failing to open the file just means "no cache".
Saves happen 5 s after the last change (at most 15 s after the first), never more often than every 15 s, and always when the app is
suspended. Logout, reset and "logged out by the server" delete the files and the key.

## Storage rules (Settings > Storage)
`TGLStorage` with `core/tgl_diskuse.c`. The media cache has a size chosen by the user (20, 40 default, 100, 250, 500 MB), trimmed
to 80 % of it, least recently used first; with less than 200 MB free on the device it does not grow. "Clear cache" removes the
media folder of the server in use, the pictures in memory and the temporary files listed as removable and held by no player or
opener. It never touches keys, chats, drafts, files being sent, call files, wallpapers or the other server's folder. A new kind
of temporary file must be added to `tgl_du_temp_kind`, or it is neither counted nor removed.

## iOS app structure (`ios/TGLApp/`)

- **Entry and shell:** `main.m`, `TGLAppDelegate`, `TGLRootViewController` (login flow, then a tab bar: Contacts, Chats, Settings),
  `TGLLaunchViewController`, `TGLCompat.m` (runtime checks for APIs newer than iOS 6).
- **Login:** welcome, phone with country list, code, 2FA password, sign-up, API keys, server choice.
- **Chats:** `TGLDialogsViewController` (one custom-drawn view per row, 73 pt, cheap on 400 MHz CPUs; archive row revealed by
  pulling down), `TGLConversationViewController` (bubbles in `TGLChatViews`, CoreText layout in `TGLTextLayout`, row heights computed
  once per width, scroll anchoring, selection mode), `TGLForwardPickerViewController`, `TGLProfileViewController`.
- **Media:** `TGLImages` (memory `NSCache`, then the sealed disk cache `Library/Caches/org.legacygram/img/`, LRU, size chosen by the user, then the
  network; requests are merged and cancellable), `TGLPhotoViewerController`, `TGLPhotoPrep` + `TGLPhotoPreviewViewController` (send),
  `TGLVoiceRecorder` / `TGLVoicePlayer` / `TGLAudio` (Audio Queue Services, AVAudioSession), `TGLVideoPlayer` /
  `TGLVideoViewController` (AVPlayer; the MP4 policy of `tgl_mp4` decides before playing; what the hardware refuses goes to `TGLSoftVideo`: `tgl_swdec` over libavcodec's H.264 decoder on a low priority thread, OpenGL ES 2, AAC through an Audio Queue that leads the clock; both shown by `TGLVideoSurface`), sticker bubbles (static WebP only), `TGLGifPlayer` / `TGLGifView` (GIFs: one at a time, silent MP4 through AVPlayer or image/gif frame by
  frame with ImageIO; bounds and timing in `tgl_gif`).
- **Emoji:** `TGLEmojiText` draws what iOS 6 cannot, from Twemoji atlases (`ios/Resources/emoji`), through CoreText run delegates.
- **Storage:** `TGLKeychain` implements `tgl_storage` (service `org.legacygram.app`, accessible after first unlock, this device only),
  `TGLCache`, `TGLBook` (+ consent screen).
- **Notifications:** `TGLNotifier`, `TGLNotifySettings`, `TGLKeepAlive`, `TGLDiagnostics` (below).
- **Localisation:** `TGLLanguage`, `TGLPlural`, `TGLErrorText`, `TGLFormat`; strings in `en.lproj` / `it.lproj`. See
  [TRANSLATING.md](TRANSLATING.md). No user-visible literal is hard-coded in Objective-C; the core returns codes only.
- **Privacy details:** the only things written to disk are the sealed cache files and the app's preferences; when the app leaves
  the foreground an opaque view covers the window so the app-switcher snapshot shows no text; nothing is logged.

## Formatting and reactions
`tgl_fmt` keeps the entities of a text as one validated flat blob (UTF-16 offsets, never outside the text or inside a surrogate
pair). Markers typed in the composer become entities when sending; an edit moves the old entities along with the text
(`tgl_fmt_adjust`); copying a message remembers its formatting in memory (the pasteboard stays plain text). `TGLTextLayout` draws
them and answers taps: only http, https, mailto and tel are opened, and an address that differs from what is shown is confirmed.
`tgl_react` and `tgl_chats_react` hold the reactions: a choice is shown at once and undone if the server refuses it; counts of
groups and channels are also asked for while the chat is open.

## Shared media of a chat
The profile's photos, videos, files, voice messages, music and links come from `messages.search` with a media filter and
`messages.getSearchCounters`. They sit in the chat store but apart from the open history: one peer at a time, a bounded list per
category, in memory only, not in the snapshot, freed when the profile closes. A message there is addressed by an index from
`TGL_SHARED_BASE` up, so the media getters and the file-reference refresh work on it unchanged. Self-destructing media is not
listed. Short updates carry no media object, so such a new message appears at the next load.

## Secret chats

`tgl_e2e.c` holds the whole state and is driven with time and randomness as arguments, so it is tested alone.
`tgl_chats_e2e.inc` connects it to the chat store: `tgl_chats_e2e_enable(store, path)` loads or creates the file (never in
`Library/Caches`: it cannot be rebuilt), updates only change memory, and `tgl_chats_e2e_sync` does the owed work in this order:
catch up with `updates.getDifference` from the stored qts, save, `messages.receivedQueue`, then per chat the discards, accepts,
re-keying, the send queue (one message at a time, saved before it leaves) and read receipts. The chat snapshot is not involved.
The app (`TGLSecretChats`) enables the engine on the client thread and builds plain copies of what is shown for the main thread;
no key crosses except the 36 bytes of the key picture, on demand. Reads, sends and deletes go through the same command queue as
the rest, and the core's `needs_sync` makes the client loop send at once. The file is in Application Support
(`secret-test.box` / `secret-prod.box`), excluded from backups and readable after the first unlock; every logout path removes it
and its key. The screens are their own classes (`TGLSecretChatViewController` reuses the bubbles and input bar) with the pure parts
(key picture, remaining time, order of the chat list) in `core/tgl_e2e_ui.c`.

## Background connection and the wake budget

iOS 6 has no push for an app without a server and a real signature, so Legacygram keeps its connection by other means:

- **Active phase.** On entering the background the app holds a `UIBackgroundTask` and keeps serving the connection for as long as iOS
  allows (about 10 minutes): blocking 1 s polls, updates and local notifications at once, a long `ping_delay_disconnect`.
- **VoIP socket watcher.** `UIBackgroundModes` = `voip`. `TGLKeepAlive` registers a CFStream pair on the main connection's fd (never reads
  or closes it); data on the socket, a 600 s keep-alive timer or a network change wake the app for a short, bounded job.
- **Wake budget.** iOS kills a VoIP app that is resumed too often (about 15 wakes in 300 s). `tgl_wakebudget` keeps a sliding window
  of 300 s with a limit of 8 (one reserved for timer and network wakes). At the end of a job it decides **SLEEP** (watcher armed),
  **HOLD** (stay awake in the same task and serve the connection while old wakes leave the window) or **DISARMED** (tear the watcher
  down until the next timer). Late notifications are better than a killed app.
- **Calls.** A call that lives in the background (ringing included) runs the client loop as in the foreground, under a task of its own.
  When it ends the background is entered again from the start; without that the VoIP streams stay open with nobody listening, and each
  packet is a wake that is neither served nor counted.
- Limits: nothing after the app is killed from the app switcher or before the first unlock after a restart. No APNs.
- **Diagnostics** (Settings > Notifications > Diagnostics) shows counters and times only (no names, text, numbers or ids), with a
  test notification and a copyable report.

## Status

What works and what has been tried on a device is listed in the [README](../README.md) and the [CHANGELOG](../CHANGELOG.md).
The 3-line summary: the protocol stack, login, chats, text, contacts, notifications scaffolding and most media are tested against
the local fake servers; only part of it has run on a real device.
