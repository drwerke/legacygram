# Changelog

## 0.6.0 (2026-12-25)

- Secret chats (end-to-end encrypted, one to one, text only): start one from a profile or from the new message screen, accept or
  decline requests, reply, delete for both sides, self-destruct timers of the other side are honoured, and a key picture to
  compare. Used on an iPhone 3GS with an official app; the key picture has not been compared yet.
- Send photos and videos to view once or with a 3 to 60 second timer, and voice and round messages to play once, in private chats
  with a person. Off for every new one; once sent, the app keeps no copy of it.

## 0.5.1 (2026-12-24)

- Notifications of reactions: the account's own choice (everybody, contacts, nobody) can be seen and changed in the settings. When it is
  "nobody" Telegram sends no reactions, and the app's switch alone looked broken. More counters in
  the diagnostics.
- Reactions that Telegram tells of by sending the message as edited are announced too.

## 0.5.0 (2026-12-24)

- Send GIFs from a tab of the sticker panel: your saved GIFs and a search through Telegram's @gif bot. Save or remove a GIF with a long
  press. The grid shows still pictures only, to stay light on old devices.
- Comments under channel posts, and reply threads in groups: a bar with the count and the latest faces, a screen to read and write them
  (text and media), unread marks, and a button to join the discussion group where that is needed.
- Fixed: once the cache was loaded, stickers no longer refreshed an expired reference, joined the recent ones or were cleared on logout.

## 0.4.0 (2026-12-24)

- Bots: buttons under messages, bot keyboards, the START button and the command list.
- Polls: see and vote (also quizzes and multiple answers), retract a vote, see who voted in public polls, create polls and stop your own.
- Scheduled messages and reminders (text): hold Send to pick a date, send when the other side is online or send without sound; see, edit,
  move or delete what is waiting.
- Notifications when somebody reacts to your messages (emoji and a quote; follows your account's reaction settings), a heart in the chat
  list, and a Reactions switch.
- Cryptography: OpenSSL 3.5 LTS (3.5.10) instead of 1.1.1w, which no longer receives fixes; built with the openssl-ios6 recipe. The
  crypto, DTLS and SRTP tests pass on an iPhone 3GS and an iPad 4.
- Background: after a call that rang while the app was in background, the app goes back to its connected sleep. Before, it stopped
  listening: no notifications until it was opened, and iOS could kill it for waking up too often.
- Videos and round video messages you send (up to 6 MB) stay on the device: watching them no longer downloads them.
- Background: when the link dies in the moment you leave the app, it reconnects instead of staying offline until opened again.
- Round video messages are smooth on old devices: pictures are cut, turned and scaled by the app and the camera gets its buffers back
  at once (a 3GS recorded 1.6 a second), on devices with one core the screen is hardly redrawn meanwhile, and the recording begins when the encoder and the microphone are ready.
- The app is built without a compiler pass that can swap a write and a read (found in OpenSSL; no case was found in our code).

## 0.3.0 (2026-12-23)

- iPad: two columns, chats on the left and the conversation on the right, in every orientation.
- One-to-one video calls (experimental), VP8 in software; calls after the first one connect again; calls on devices without an earpiece use the loudspeaker.
- Sticker picker.
- Change the chat background: built-in colours, gradients and patterns, or a photo from your library.
- Profiles show shared photos and videos, files, voice and video messages, music and links.
- Photos sent as files are shown as pictures; larger videos and round videos are tried instead of refused.
- A passing key error (-404) is retried silently instead of stopping the app; fewer wake-ups and disk writes.
- Diagnostics screen: the numbers of the last call, and a button that turns the record off and erases it. Nothing is ever sent by itself.
- The list of active sessions shows the real model (iPhone 3GS, iPad 4, ...).
- Calls: fixed cases where a call connected but one or both sides heard nothing.
- Videos and round video messages that the hardware decoder cannot play are decoded on the CPU when small enough (FFmpeg H.264 decoder, LGPL).
- GIFs play in chats (animated MP4 and GIF files): by themselves on iPhone 4S / iPad 2 and later, with a tap on older devices; a setting turns this on or off.
- Long press on your own message: "Seen by" and "Listened by" in small groups, "Read at" in private chats.
- Disappearing and view-once photos, videos, voice and round messages can be opened once, as the sender chose; nothing is saved.
- Video calls: our picture is encoded by the device's hardware (H.264) where iOS allows it, received H.264 is decoded with much less CPU than VP8, and on a weak network the video pauses and comes back by itself.
- Received files can be downloaded, previewed and opened in other apps; HEIC photos sent as files are shown, TIFF and BMP too.
- Record and send round video messages: tap the microphone to switch, hold to record.
- Send videos from the library or the camera, compressed, without location or other metadata.
- Formatted text is shown, and kept when editing, forwarding and copying; write it with **bold**, __italic__, `code` or the selection menu.
- Reactions: see them, add or remove yours, and see who reacted in groups.
- Create groups and channels, with photo and public or private link; manage them: details, members, admins, leave, delete.
- Invite links: copy, share, revoke; preview before joining; Join and Mute in public chats and channels.
- Unread mentions: @ badge and jump button.
- Typing indicators.
- Drafts synced with your other devices.
- Pin chats and messages, mark chats read or unread.
- Search messages in all chats or in one, and jump to them.
- Send any file: from other apps with Open in, or a library original with place and date removed.
- Albums: send up to ten photos and videos together; received albums show as one mosaic you can swipe through.
- Settings > Storage shows what the app keeps on the device, lets you choose the size of the media cache and clear it.
- Calls: a path that goes mute is left in under a second when another one answers, and the call does not go back to it by itself.
- Calls: a busy moment of the phone no longer turns the picture off for the rest of the call; the voice gets its quality back.
- Calls: all the security emoji are drawn as pictures.
- Calls: when the connection path turns bad, the call now moves within a few seconds to another one, relays included.
- Calls tab: names with emoji and accents are right, times and durations line up on the right.
- Calls: the voice runs on its own thread, so a busy app no longer interrupts it; when the other side placed the call, a path that went mute is not used again for two minutes; the diagnostics keep a short diary of the call and how busy the processor was.
- Video calls on the iPhone 3GS: sending is no longer starved by the rest of the app, and sending and receiving together ask less of the processor.
- Calls: the caller hears the ringing tone while the other phone rings.

## 0.2.0

**Voice calls (experimental).** One-to-one calls with protocol version 7.0.0: ringing, accept and decline, four key emoji, Opus audio over ICE /
DTLS-SRTP with a jitter buffer, FEC and concealment, mute, speaker, hold on a phone call, background audio. Tested working on a real iPhone 3GS
(iOS 6.1.6) against an official client: the emoji match and there is voice both ways. Since the first test: the voice engine can run on a thread of its own
(off in the app for now, see `docs/CALLS.md`); consent checks every 1.5 s and the disconnect shown only after 5 s without any
packet (the call fails after 30 s, RFC 7675); "Weak connection" needs two bad seconds in a row and a message about it is only shown when it lasts 2 s;
a compact call screen (smaller avatar, no overlap on 480 and 568 pt screens) and names with emoji drawn correctly; a **Calls** tab (recent calls,
All / Missed, tap to call back, swipe to delete, missed-calls badge); per-call counters (packets per second, gaps over 1 s with a guessed cause,
pair switches, consent failures, TURN refreshes, SRTP auth and replay drops, jitter underruns, governor level) kept in the diagnostics record for
troubleshooting, numbers only. New host tests: a 10-minute call with 10 % loss and 3 s media bursts that must stay "connected", and lossy-relay
ICE tests, and a test with the real engine behind the real call manager (media thread and client thread, also with a stalling client).
The Calls tab no longer recurses when it marks the log as seen (a stack overflow a few seconds after opening it on 0.2.0 builds).
**Also in this version:** archived chats, replies (with quoted previews), video and round video playback, stickers, modern emoji drawn by the app,
German, French and Spanish, and the GPL licence screen and notices.

### 0.2.0 in detail

**Calls, phase 3 (voice, experimental).** Core: `tgl_callaudio` (NegotiateChannels offer and answer as a 7.0.0 peer expects, Opus VOIP 16 kHz 20 kbit/s with inband
FEC, RTP, RTCP SR/RR, a CPU governor), `tgl_jitter` (adaptive 40-200 ms buffer, FEC / PLC, late and duplicate handling), `tgl_resample`, `tgl_ring`;
MediaState both ways (muted, battery low); the call manager reports weak signal. App: `TGLCallAudio` (voice-processing unit with 16 / 48 / 44.1 / 8 kHz
and our resampler, PlayAndRecord / VoiceChat, speaker toggle, interruptions as hold, route changes), `audio` background mode, proximity sensor, no
auto-lock, status-bar banner "Touch to return to call", Speaker button, connection note line, emoji explanation, "Call ended, m:ss", mic-refused alert,
chat lines for calls (outgoing / incoming with duration, missed, cancelled, declined). Tests `resample`, `rtcp`, `jitter`, `callaudio` (loopback over
UDP, loss, jitter); `make bench`. Not tried on a phone. The call-ends-after-30-s "no voice" message is gone.

**Calls, phase 2 (network, still no voice).** Own STUN (RFC 5769 vectors), full ICE agent (host, server-reflexive, relay; regular nomination, consent checks), TURN client,
Telegram reflector framing, DTLS 1.2 on OpenSSL memory BIOs (certificate per call, sha-256 fingerprint pinned from InitialSetup, use_srtp key export), own SRTP / SRTCP
(RFC 3711 vectors) and an RFC 7983 demux, behind `tgl_callnet` (a `tgl_callmedia`; interface for the audio phase: `send_rtp`, `on_rtp`, header extensions, state).
The call screen shows Connecting / Reconnecting from the real network state; a path that never comes up discards the call. The app now links `libssl.a`
(`setup_toolchain.sh` builds it). Tests `stun`, `srtp`, `dtls`, `ice`, `callnet` (fake servers, loss, hostile input). Not tried against a real peer.

**Calls, phase 1 (signalling, no voice yet).** Protocol version "7.0.0" (the simplest one current Telegram apps still register; evidence and
assumptions in `docs/CALLS.md`). Core: `tgl_callsig` (AES-256-CTR signalling packets with msg_key, replay window of 64, the four JSON messages),
`tgl_callmgr` (one call at a time, busy answer, lazy `getDhConfig` / `getCallConfig`, request / received / accept / confirm / discard with reasons,
timeouts, version selection, the plug point `tgl_callmedia` for the network and audio phases), `tgl_call` sends exactly one version in
`confirmCall`. Tests `callsig` and `callmgr` (fake server: incoming accepted and declined, outgoing answered and timed out, busy, errors, signalling
round trip) plus new version cases in `call`. App: full-screen call screen (Accept / Decline, mute, hang up, four key emoji with a numbered fallback),
ring tone and repeated local notifications while ringing in the background, a missed-call notice, call button in the title bar of private chats and
in the profile, the voice recorder and player yield to a call, microphone description updated. 26 new keys in en, it, de, fr, es. A confirmed call
ends after 30 s with "Voice is not available yet in this version". Not tried against a real server or a second phone.

**Replies.** Core: the reply header of every message (`messageReplyHeader.reply_to_msg_id`, also in `updateShortMessage`) is stored as a reply id; a
reply to another chat (`reply_to_peer_id`), a forum topic root and a bad id are not replies, and quote text / offsets are ignored (the whole
original is shown). `tgl_chats_reply_preview` gives sender, text and kind of the original from the open history, a dialog's last message or a
remembered chat; `tgl_chats_reply_fetch` asks for the originals no cache holds with ONE `messages.getMessages` / `channels.getMessages` of at
most 40 ids (rate limited: 1.5 s apart, 15 s after a failure); a message the server returns empty, or one seen deleted, is "gone".
`tgl_chats_send_set_reply` makes a pending text, photo or voice message answer a message (`inputReplyToMessage` on `messages.sendMessage` and
`sendMedia`, repeated with the same random_id on every retry). Snapshot version 10 (one int32 per message and per unsent message; versions 1
to 9 still import, their messages are no replies). The fake server checks the reply (MESSAGE_ID_INVALID for a deleted original) and the new
scenarios cover cached, uncached, deleted and live-deleted originals, groups and channels, text / photo / voice replies, and unsent replies
surviving a restart. UI: "Reply" in the long-press menu (first of the custom items); a panel above the field (coloured line, name, one line,
cross) that opens the keyboard and is dropped when the original disappears or an edit starts; the quoted block at the top of text, photo,
video, voice and sticker bubbles (emoji through `TGLEmojiText`; "Deleted message" / "Loading..." placeholders); a tap on it scrolls to the
original and tints the row for a moment, loading up to 8 older pages first. Six new keys in en, it, de, fr and es. No swipe-to-reply (not
iOS 6 era). Not tried on a device.

**New languages.** German (`de`), French (`fr`) and Spanish (`es`), created with `make newlang` and complete (all 486 keys, plural forms, `InfoPlist.strings`). They are machine-assisted and need review by native speakers (status table in `docs/TRANSLATING.md`).

**Publication preparation.** Every code comment, build-script message, tool output and test message is now in English (user-facing app
strings stay in `*.lproj`; the schema parser's error messages are English, with `tests/test_schema.c` updated). `docs/BUILD_IOS.md` was rewritten
in English as a reproducible build guide; new `docs/ARCHITECTURE.md`, `docs/TESTING.md`, `docs/SECURITY.md`, `docs/PUBLISHING.md`,
`CONTRIBUTING.md`; README rewritten (unofficial notice, status table, quick start); `THIRD_PARTY.md` completed. New tools:
`ios/tools/secret_scan.sh` (pre-publication scan) and `ios/tools/build_lginstall.sh`. `.gitignore` extended (keys file, build folders,
toolchain, packages); `TGLSecrets.example.h` translated. `make test` now also runs `test_call`.

**Localization for contributors.** The app was already free of hardcoded UI text (checked: no user-visible literal left in the Objective-C
code, none returned by the C core, which only returns codes; country names, dates and times come from the system locale through
`NSLocale` / `NSDateFormatter` templates). New: `TGLPlural` + `core/tgl_plural.c` (CLDR plural rules for about 40 languages, integers only,
`tests/test_plural.c`); every count string is now `<base>.count.<one|few|many|other>` (members, subscribers, "last seen N minutes ago",
selected / deleted / forwarded messages, flood-wait minutes and hours, unread, notification summary; Italian wording kept natural).
`TGLLanguage`: Settings > Language ("System" or a bundled language, written in its own language), applied at the next launch by swapping the
class of the main bundle, plus a per-key fallback to English for missing or still-empty strings. `ios/tools/lint_strings.py` now handles any
number of languages (errors: unused key, key only in a translation, placeholder mismatch, plural base without `.other`, `CFBundleLocalizations`
out of step; warnings: missing or empty translations, absent plural forms, text that looks hardcoded; `--strict` turns warnings into errors).
`make -C ios newlang CODE=xx` writes a template. `InfoPlist.strings` also carries `CFBundleDisplayName`. New `docs/TRANSLATING.md` (how to add,
test and send a language, plural table, right-to-left status: strings translate, layout is not mirrored on iOS 6).

**Archived chats (folder 1).** Core: `tgl_chats` keeps the archive in the same dialog array, sorted after every main row (so the list is the
prefix and the archive the rest; archived rows are trimmed first, cap `TGL_CHATS_MAX_ARCHIVED` 200 on top of 500). It is loaded with
`messages.getDialogs` `folder_id = 1` (pinned archived chats come with page 1, as in the main list; `tgl_chats_archive_load_more` pages on) right
behind the main list when that list carries the `dialogFolder` row, whose four counters are the archive's unread totals while the archive is
only partly loaded (a fully loaded archive is counted from its rows, so reads and new messages move the badge at once). `updateFolderPeers`
moves rows between the two lists (another device, or the server auto-unarchiving a chat that got a message); a chat we do not hold makes both
lists stale. `tgl_chats_set_archived` calls `folders.editPeerFolders` (layer 237, `inputFolderPeer`). API: `tgl_chats_archive_count/_at/_info`,
`tgl_dialog_view.archived`. Snapshot version 8 (a flag per row, then archive loaded / row present / counters; versions 1 to 7 import with an
empty archive that is fetched after the first sync; strict reader, 20000-mutation fuzz and round trip in `tests/test_chats.c`). Fake server and
nine scenarios (`archive_*` in `tests/test_chats.py`): load with a pinned and a muted archived chat, archive and unarchive with refusal, remote
moves including a chat the client never held, unread changes (complete and partial archive), notifications, cache restart.
*Notifications:* the rules did not change and are the official ones: a muted chat is silent whether archived or not (the chat's own mute wins),
an unmuted archived chat notifies (the server decides about auto-unarchiving and says so with `updateFolderPeers`). One addition: while an
archive exists that we have not fully read, a live message from a chat we do not hold waits (nothing is shown, nothing is lost) until the
dialog answer says whether it is archived and muted, because the update itself carries no mute state; the answer releases it, once.
App: pulling the chat list down past the top (more than 60 pt on release) brings in an "Archived chats" row under the search bar: an archive
box drawn in code (grey-blue disc, white glyph), the names of the first archived chats and the total unread in a grey badge (muted chats count).
The choice is remembered (`TGLArchiveRowShown`); scrolling until the row is out of sight puts it away again. Decision: unread archived
messages do NOT force the row open (an archive is meant to be out of the way and its chats are mostly muted; a notification takes you to an
unmuted one); the first time a chat is archived the row is shown once so the user sees where it went. Tapping the row opens the same
controller on the archive (same cells, own paging, empty state, title "Archived Chats"). Swipe left on a row (UITableView delete style, iOS 6)
shows "Archive" in the list and "Unarchive" in the archive; nothing leaves the screen until the server answered. Strings in en and it.
*Titles:* the navigation bar titles (`TGLStatusTitleView`, the chat title in `TGLTitleView`) now use `TGLEmojiLabel`, so new emoji in a chat
name are no longer boxes there. Not tried on a device.

**Emoji pictures.** Apple Color Emoji on iOS 6 stops at the Unicode 6.0 era: skin tones, ZWJ sequences (families, professions), most flags and every
emoji after Unicode 7 showed as boxes. New `core/tgl_emoji.{h,c}` (C99, no allocation, UTF-8 and UTF-16) splits text into UTS #51 clusters (ZWJ,
modifiers, VS16, tags, flags, keycaps) and classifies each one: drawn natively, simplified (a made-up sequence keeps its first drawable part) or
needing a picture; its tables (`tgl_emoji_data.c`) are generated by `ios/tools/make_emoji.py` from Unicode 17.0.0 data and Twemoji 17.0.3 (both
pinned by SHA-256; Twemoji is CC-BY 4.0, credited in Settings and `THIRD_PARTY.md`). 3233 pictures, 13 atlas pages at 20 and 40 px, 1.8 MB in
the bundle. New `TGLEmojiText` (CoreText run delegates; `NSTextAttachment` does not exist on iOS 6): message text, names, reply/forward lines,
date pills, dialog titles and previews, contacts, forward picker, profile name and bio, and the large emoji of a sticker. Single emoji of
Unicode 7.0 and older are probed against the system font at run time and use a picture only when it has no glyph. Scrolling cost: text without
emoji takes the old UIKit path unchanged; decoded cells sit in a direct-mapped table (no decode and no allocation per frame); everything is
dropped on a memory warning. `TGL_PIC_SCALE` / `TGL_PIC_ASC` in `TGLEmojiText.h` tune size and baseline. Test: `tests/test_emoji.c` (every Unicode
sequence, tricky cases, hostile UTF-8, fuzz under ASan/UBSan). Documentation: `docs/EMOJI.md`. Not tried on a device.

**Stickers (receiving).** Core: `tgl_chats` parses `documentAttributeSticker` (alt emoji, mask, `inputStickerSetID` / `ShortName`) plus
`documentAttributeImageSize` / `Video` for the size, classifies the mime type (static `image/webp`, Lottie `application/x-tgsticker`, video
`video/webm`) and keeps the document thumbnails (inline stripped + one real size up to 400 px). The alt emoji is the message's media name, so the
dialog list and the notifications show "emoji + Sticker" (en/it). The message view has `has_sticker`, `sticker_*` fields, `tgl_chats_message_sticker`
(only a static WebP up to 512 KB), `_sticker_thumb` and `tgl_sticker_thumb_jpeg`. Snapshot version 7 stores the sticker document (versions 1 to 6
still import; strict reader, fuzzed). `tgl_media` has two new kinds, `TGL_MREF_STICKER` (cap 512 KB, must be a RIFF/WEBP container, size checked) and
`TGL_MREF_STICKER_THUMB` (cap 128 KB, WebP or complete JPEG), with the same chunked download, file reference refresh and sealed cache. Lottie and
WebM files are never downloaded. New `core/tgl_webp.{h,c}`: wrapper over libwebp 1.5.0 (decoder only, built by `ios/tools/build_webp.sh` from the
verified official source, NEON on armv7; licence and PATENTS in `THIRD_PARTY.md`): input at most 512 KB, still images only (animated WebP refused),
at most 512x512 and 262144 pixels, all checked from the header before any pixel memory exists; output premultiplied RGBA. Tests: `tests/test_webp.c`
(lossless, lossy, alpha, forged headers, every truncation and random flips under ASan/UBSan), snapshot v7 test with fuzz, `sticker_receive_download`
scenario. App: a sticker is drawn with no bubble, transparent, at most 160 pt, with the time in a small pill on its corner; the alt emoji is shown
large until the picture arrives (and stays when nothing can be loaded); Lottie and video stickers show their thumbnail and never animate; a tap
shows the emoji and the set name when the server announced one (no set browsing, no picker, no sending yet). Decoded images live in the existing
`NSCache` (dropped on memory warning) and the files in the sealed disk cache, keyed by the document id so a sticker sent many times is fetched once.
Not tried on a device.

**Videos and round video messages (receiving).** Core: `tgl_chats` parses `documentAttributeVideo` (round flag, duration as double, w, h,
streaming), the mime class and the document thumbnails (`photoStrippedSize` inline, one real `photoSize` up to 400 px); the message view has
`has_video`, `video_*` fields, `tgl_chats_message_video` / `_video_thumb` and `tgl_video_thumb_jpeg`. Snapshot version 6 stores them (versions
1 to 5 still import; their video messages show the label only until the server sends the message again; strict reader, fuzzed).
`tgl_media` downloads `TGL_MREF_VIDEO` (24 MB, round 12 MB, announced size over it refused at once) and `TGL_MREF_VIDEO_THUMB` through the same
chunked `upload.getFile`, with progress, cancel and file reference refresh. New `core/tgl_mp4.{h,c}`: hostile-input-safe box reader (codec,
avcC profile and level, size, duration, no decoding) and the decoder policy of three device classes (3GS Baseline 3.0 640x480, A4 Main 3.1
720p, A5+ High 4.1 1080p). App: video bubble with blurred then real thumbnail, duration, play disc, download ring with cancel; round videos
are a small circle without bubble, tap plays them inline with sound (tap again pauses); videos open in `TGLVideoViewController` (AVPlayer).
A file the device cannot decode is never given to AVFoundation: "This video cannot be played on this device." and the thumbnail stays.
Playback: the byte-range AVAssetResourceLoader API that serves memory without a file is iOS 7+ (the SDK marks it so), so on iOS 6 the player
uses the fallback: a temporary file with NSFileProtectionComplete, deleted on stop, in the background and at launch; on iOS 7+ memory is used.
Audio like the voice player (Playback category, one sound at a time, interruption and unplugged headphones pause, background stops).
Videos up to 6 MB go into the sealed cache, larger ones stay in memory. Sending is not implemented. Not tried on a device. Tests:
`tests/test_mp4.c`, snapshot v6 test and `video_receive_download` scenario.

**Notifications, cause found** by reading SpringBoard on the user's iPhone 3GS (iOS 6.1.6): `-[SBPushStore allLocalNotificationEnabledBundleIDs]`
skips system apps (those in /Applications) that are not Apple-internal, so their notifications are stored but never shown, whatever
the Info.plist says (`SBAppUsesLocalNotifications` does not exist on iOS 6). Legacygram is now installed as a USER app through installd
and AppSync Unified: `ios/tools/lginstall` (MobileInstallationInstall, entitlement `com.apple.private.mobileinstall.allowedSPI`) and
`ios/tools/phone_install.sh` (moves an old /Applications copy aside once, removes its entry from installd's cache, installs, restores on
failure). Do not copy the app into /Applications any more. The signature identifier is now the bundle id (`ldid -I`).

Background wake budget: iOS killed the app on a phone (5 crash reports, exception 0xbad22222: resumed too often, about 15 times per
300 s, because busy muted groups and channels woke the VoIP socket continuously). New `core/tgl_wakebudget.{h,c}` (pure logic, host tests
that simulate hours of chatty traffic and prove the limit) and `TGLClient settleBeforeSleep`: sleep with the watcher armed only while
a further wake fits under 8 per 300 s (1 reserved for timer and network wakes); otherwise stay awake in the wake's background task and keep
serving the connection until it does; if the task ends first, `TGLKeepAlive park` leaves the socket unwatched until the 600 s timer. The wake
watchdog now adapts to `backgroundTimeRemaining` and can be extended by the client, never past the task's end. Diagnostics: wakes in the
last 300 s, peak, times held awake, times left disarmed. No protocol change (nothing clean in layer 237 reduces updates of muted channels).
Not tried on a device.

Notifications: `SBAppUsesLocalNotifications` in Info.plist (an app in /Applications is a system app for SpringBoard; suspected reason why
nothing was shown and the app was missing from Settings > Notifications; **not confirmed on a device yet**). New
`ios/tools/phone_report.sh`: reads the diagnostics counters, crashes and notification registration from a jailbroken phone.

Sending photos, end to end (camera or library, preview with caption, upload with progress). Host tests (ASan/UBSan, fake server) pass and
the iOS side builds; **none of the app half has been tried on a device**.

- Core: the voice upload became one outgoing-media path (`tgl_chats.c`: `pend_reserve`, `media_step`); voice behaviour is unchanged.
  `tgl_chats_send_photo_begin(jpeg, caption)` -> `upload.saveFilePart` parts (or `saveBigFilePart`) -> `messages.sendMedia` with
  `inputMediaUploadedPhoto` (constructor and fields taken from `schema/api.tl`, layer 237; flags only, no stickers, no TTL). Same
  random_id fixed at begin and reused by every retry, same resume rules (a dropped connection continues with the parts already
  uploaded; a forgotten upload starts again under a new file id), same progress / discard / cancel. The server's updates turn the pending
  message into an ordinary photo message (reference, sizes, caption) that keeps its local id; a delivered-but-unanswered message is
  adopted from the next history page by kind (photo).
- Metadata: new `core/tgl_jpeg.{h,c}`, a marker walker (no pixel decoding) that keeps only SOI, DQT, DHT, DRI, SOF, SOS + scan data, EOI
  (and a plain JFIF header without thumbnail). Every APPn (EXIF, GPS, XMP, ICC, maker notes), COM and trailing bytes are dropped. The
  core runs it on whatever it is given (what is sent and what is snapshotted is always the stripped copy); the app checks its own output
  with `tgl_jpeg_has_metadata` before handing it over. Tests: `test_jpeg_sanitize` (EXIF with a GPS string, XMP, ICC, comment, trailer,
  JFIF thumbnail, every truncation, 20000 mutations) and the fake server refuses (violation) a JPEG with metadata on the wire.
- Limits (checked before anything is queued): width + height at most 10000 and ratio at most 20 (`TGL_CHATS_ERR_DIMENSIONS`), caption at
  most 1024 UTF-16 units (`TGL_CHATS_ERR_CAPTION`), file at most 10 MB. Server refusals (`PHOTO_INVALID_DIMENSIONS`,
  `IMAGE_PROCESS_FAILED`, `CHAT_SEND_MEDIA_FORBIDDEN`, `CHAT_SEND_PHOTOS_FORBIDDEN`, `MEDIA_CAPTION_TOO_LONG`) leave the message FAILED with
  a localized reason shown in the retry sheet.
- Snapshot version 5 (1 to 4 still import): pending kind 2 = photo (size, caption as the message text, JPEG). Budget: 1 MB of unsent
  photo JPEGs per snapshot (separate from the 1 MB of voice audio), first come first served, a picture is kept whole or not at all. Beyond
  it the message comes back FAILED without picture (`tgl_chats_send_photo_data` returns 0; retry is refused, discard works). On import
  the JPEG must be clean and its size must match; photo kind in a file that says version 4 or less is refused. Fuzz tests for both.
- App: paperclip at the left of the field (hidden for read-only chats, while editing and while recording), action sheet "Take Photo" /
  "Choose from Library" (what the device lacks is not offered), library picker in a popover on iPad. Preview screen with the picture,
  caption field (1024) and Send / Cancel; the picture and the caption live in ivars, so a memory warning or an unloaded view loses
  nothing. Recording and picker never run together; logout and server switch dismiss and wipe everything.
- Image processing (`TGLPhotoPrep`, one background queue): library pictures are read as encoded bytes through `ALAssetRepresentation`
  and decoded by ImageIO straight at 1280 px (EXIF orientation applied by the thumbnail transform); camera pictures are drawn down once
  and released. Always redrawn into a fresh opaque bitmap and re-encoded at quality 0.8, then checked. A photo taken with the camera is
  not saved to the camera roll. Permission status for the library is read (`ALAssetsLibrary`) and a clear text explains where to enable
  it; `NSCameraUsageDescription` added, `NSPhotoLibraryUsageDescription` extended (en/it InfoPlist.strings). `AssetsLibrary` linked.
- Bubble: the local picture at once (decoded at bubble size on the image IO queue), upload ring with a cross (tap cancels), clock, then
  the ordinary photo bubble; the sent JPEG is put into the sealed picture cache under the server's photo id (bubble and viewer sizes) and
  the already decoded bitmap is handed to the new bubble, so there is no flicker and no download. Forward, delete, copy as for received
  photos; caption edit is offered as for any caption. Captions of received photos were already shown in the bubble and in the dialog list.
- Tests: fake-server scenarios `photo_send_basic`, `photo_send_resume_and_duplicates`, `photo_send_cancel_and_errors`,
  `photo_send_restart`, `photo_send_restart_beyond_budget`; host commands `pbegin` / `psend` / `pdata`. The existing voice scenarios are
  untouched (only the "snapshot is version 4" assertions now say 5).

### 0.2.0 in detail, earlier work

Voice messages, app half (recording, sending, bubbles, playback). Host tests pass and the iOS side builds with no warnings; **none of
it has been tried on a device**.

- Core: `tgl_voice_dec_open` accepts a file without the end-of-stream flag when the data ends exactly on a page boundary (other encoders,
  bots); a page or packet cut in the middle is still an error. The test now checks every page boundary and the cuts in between.
- Recording (`TGLVoiceRecorder`): microphone button instead of Send while the field is empty; hold to record, red dot and timer,
  "slide to cancel", release to send; under 1 s nothing is sent (hint). Audio Queue input, 16 kHz mono int16, encoded on a serial queue
  (never in the audio callback). Category Record, then the previous category is restored and the session is deactivated with the
  "notify others" option (music resumes). A call, the app resigning active or going to the background, leaving the chat or a reset of
  the audio server cancel and close the microphone. No microphone, permission refused (iOS 7+, asked through the runtime), session
  errors and the 10-minute limit are handled. No PCM and no OGG on disk.
- Sending (`TGLClient`): `tgl_chats_send_step`, one step per loop turn (the pictures get every second turn), strictly in order with text;
  progress ring in the bubble, cross to cancel, failed mark with retry or discard like text; it carries on when the chat is closed and
  resumes after a lost connection (fixed random id, no duplicates). In the background it continues only during the active phase;
  otherwise it waits for the foreground. The poll no longer waits when a send step is due.
- Bubble: play/pause button, waveform from the 63 bytes in the classic blue/green, length or position, time and ticks, dot for a
  message not listened to yet, download and upload states. Dialog list, notifications and copy say "Voice message" / "Messaggio vocale".
  Edit is not offered (the core never allows it); delete and forward work.
- Playback (`TGLVoicePlayer`): download on tap (sealed cache for files up to 1 MB, memory otherwise), decoder and Audio Queue output
  fed from the shared audio queue (six buffers of 50 ms), one message at a time, seek by dragging the waveform, position kept on pause,
  `tgl_chats_voice_listened` when the sound starts. Loudspeaker (Playback category: the silent switch does not mute it); phone at the
  ear: proximity sensor to the receiver and back, sensor on only while playing. Interruptions, unplugging the headphones and the
  background pause; leaving the chat, logout and a server switch stop. No "audio" background mode.
- Build: `AVFoundation` linked; `ios/TGLApp/TGLCompat.m` defines `memset_pattern16` (the iPhoneOS 9.3 SDK stubs do not list it, libopus
  needs it once it is really linked); `NSMicrophoneUsageDescription`. Host: `build/tgl_voice_tool sample|check`.

Voice messages, core only (no UI yet). Host tests (ASan/UBSan) and fake-server scenarios pass; the iOS side builds with no warnings
but is NOT tried on a device, and the Opus codec is not yet used by the app (a dead-stripped build shows almost no size change).

- Opus 1.5.2 built from the official source by `ios/tools/build_opus.sh` (static, fixed point, no float API, no DRED/deep PLC, no NEON
  or assembly) for armv7, armv7s and the host; linked by `ios/Makefile` and `Makefile`. License notice in `THIRD_PARTY.md`.
- `core/tgl_voice.{h,c}`: OGG/Opus muxer and hardened demuxer written without libogg, streaming encoder, seekable decoder, Telegram
  waveform packing. `tests/test_voice.c`: round trip, seek, known waveform bytes, foreign streams built by an independent muxer
  (stereo, packets across pages, other logical streams, bad headers), truncation and bit-flip fuzz, limits.
- Chats: voice messages are parsed (`TGL_MSG_VOICE` with duration, size, waveform, listened flag), kept in the snapshot (format 4; 1 to 3 still
  import) and downloaded through `tgl_media` (`TGL_MREF_VOICE`). Sending: `tgl_chats_send_voice_begin`, `tgl_chats_send_step` /
  `tgl_chats_send_perform`, `tgl_chats_send_progress` (upload in 32 KB parts, resumable, fixed random id, no duplicates when an answer
  is lost); `tgl_chats_voice_listened`. Fake server and `build/tgl_login repl` got voice commands; 8 new scenarios.

Notifications in background (investigation of "nothing appears once the app is closed"; not tried on a device).

- Active phase: after entering background the client keeps serving the connection for as long as iOS allows (blocking 1 s polls, events
  and local notifications at once), only then arms the VoIP watcher and lets the app suspend; works without VoIP. Expiration handler,
  foreground, server switch, logout and API key change end it cleanly.
- VoIP watcher: streams on the main run loop, a fresh pair on every re-arm, `MSG_PEEK` check for bytes waiting before sleeping.
- Settings > Notifications: Diagnostics screen (counters and times only; copy and reset), Test notification (10 s), text saying that
  quitting from the app switcher stops notifications. Core: `tgl_chats_notify_stats_take` counts events by rule; new host tests.
- Push registration only so that the app is listed in iOS Settings > Notifications (`aps-environment` entitlement, ignored callbacks).

API keys entered by the user. The core tests pass (fake server); the iOS side builds with no warnings but is NOT tried on a
device yet.

- The Telegram `api_id` / `api_hash` are no longer compiled in: the first screen asks for them (explanation, `api_id` field with the
  number pad, `api_hash` field without autocorrect or capitals, paste works, spaces and line breaks removed, local validation with
  clear messages). Sources in order: the pair saved in the Keychain (item `api.keys`, same accessibility as the login keys), the pair
  compiled in from `TGLSecrets.h` (personal builds, so an existing install goes on with no question), none. One pair for both servers.
- Changing the pair does not log out: the authorization keys stay valid, the connection is closed and made again, and
  `initConnection` is sent with the new pair (home connection, picture connections, DC migration). `tgl_client_set_api`,
  `tgl_api_pair_valid`, `tgl_rpc_is_api_invalid` in the core.
- Telegram refusing the pair (`API_ID_INVALID`, `CONNECTION_API_ID_INVALID`, `API_ID_PUBLISHED_FLOOD`), on connect or on
  `auth.sendCode` or later, opens the keys screen with the `api_id` filled in; the session is never deleted. Ways to the screen:
  welcome screen (next to the server line), that error, Settings "API keys" (own or built in; replace; go back to the built-in pair).
  A stored hash is never shown in full again (api_id and last 4 characters only).
- An unreadable Keychain at launch (locked after a reboot) is retried and never taken for "no keys".
- `make -C ios release` now builds a neutral package in `ios/build-release/` (separate, wiped first; `-DTGL_NO_EMBEDDED_KEYS` stops
  the include of `TGLSecrets.h`) and fails if a build marker shows that the embedded-keys path was compiled
  (`ios/tools/check_release.py`: markers only, it never reads or prints the credentials). `make -C ios ipa` is unchanged.
- English and Italian.

Message actions and profiles. Core and fake-server tests pass; the iOS side builds with no warnings but is NOT tried on a
device yet.

- Messages: edit text or caption (`messages.editMessage`), delete (`messages.deleteMessages` with revoke, `channels.deleteMessages`),
  forward one or many (`messages.forwardMessages`, fresh random ids, also across chat types), at most 100 at a time. Never queued
  offline, never repeated by the client: a lost answer to a forward is an error and the target chat is reloaded on the next sync.
  A message leaves the screen only after the server confirmed it.
- Live and catch-up: edits and deletions made elsewhere (updateEditMessage, updateEditChannelMessage, updateDeleteMessages,
  updateDeleteChannelMessages) update messages, last message, unread count and cache; the notifier cancels banners and local
  notifications of deleted messages. "edited" respects `edit_hide`; the forward origin is kept per message. Cache snapshot
  version 3 (versions 1 and 2 are still read).
- Rights per message, computed in the core from the server config (`edit_time_limit`, `revoke_time_limit`, `revoke_pm_time_limit`,
  `revoke_pm_inbox`, `forwarded_count_max`), the chat and `noforwards`; the UI only shows what is allowed. Server refusals
  (MESSAGE_EDIT_TIME_EXPIRED, MESSAGE_DELETE_FORBIDDEN, CHAT_FORWARDS_RESTRICTED, CHAT_WRITE_FORBIDDEN, USER_IS_BLOCKED,
  FLOOD_WAIT, ...) have readable texts; MESSAGE_NOT_MODIFIED counts as success.
- Limit: the store keeps no entities (bold, links, ...), only a flag. Editing sends plain text, so the formatting of the message
  is lost; the screen warns first and an unchanged text sends nothing.
- UI: long press menu (Copy, Forward, Edit, Delete, More...), edit bar above the composer (the draft comes back afterwards),
  delete sheet (for everyone / for me; one choice in channels and supergroups), forward picker with search (Saved Messages,
  recent chats where you can write, contacts) and a confirmation naming the chat, selection mode with a bottom toolbar,
  "edited" and "Forwarded from" in bubbles. English and Italian.
- Profiles: `users.getFullUser`, `messages.getFullChat`, `channels.getFullChannel`, `photos.getUserPhotos` (paged),
  `account.updateNotifySettings` (mute 1 h / 8 h / 2 days / forever / unmute). Profile screen (grouped style) from the
  conversation title, the contact (i) button, Settings (own account) and a member's name in a group bubble; big picture opens the
  photo viewer, which now takes a list of pictures (swipe for older ones; save and copy as before). Offline it shows what is
  known and says the rest needs a connection. Nothing is ever marked as read from a profile.

Notifications for new messages. NOT tried on a device yet: compiled, and the core (event queue, socket hook, keep-alive) is
tested on the host against the fake server.

- Core: a bounded queue of "message worth notifying" events (never own messages, service messages, Saved Messages, history,
  the first load, duplicates, read or muted chats; silent messages get no sound; more than 5 at once collapse into one summary;
  overflow drops the oldest; texts are wiped when taken). Class defaults (users/groups/channels) are read and kept up to date.
  Muted chats stay silent even for mentions (the schema has no per-chat mention override).
- Foreground: a banner at the top (not for the open chat, not over login, the photo viewer or an alert), tap opens the chat.
  Background: local notifications with sound (at most one every few seconds), tap opens the chat and is checked against
  server and account. Icon badge = unread of non-muted chats, zero on logout.
- Stay connected in background (UIBackgroundModes voip): the main socket is wrapped in a CFStream pair marked VoIP so iOS wakes
  the app when data arrives; a 10-minute keep-alive handler checks the link. Our own thread does all the reading; the streams
  only signal. The session asks the server for a 900 s disconnect delay in background (60 s ping / 75 s in foreground).
  If anything fails the app behaves as before (disconnect, ~10 min background task).
- Settings > Notifications: Notifications, Stay connected in background, Message preview, Sound (English and Italian).
- Limits: nothing arrives after the app is killed from the app switcher or before the first unlock after a restart; the server
  may clamp the disconnect delay; removing already delivered notifications from the Notification Centre is best effort;
  the background mode costs battery.

## 0.1.0

First release. Unofficial Telegram client for iOS 6 (armv7/armv7s), talking MTProto 2.0 directly to Telegram.

Features
- Login with code (app, SMS, call, e-mail code), two-step verification, DC migration, logout.
- Chat list, history, sending text, live updates, encrypted local cache (last chats shown without a network).
- Contacts: list, username search, add by number. Opt-in address book sync (off by default, undoable).
- Photos: download only (bubbles, full-screen viewer, profile pictures, own picture in Settings).
- Server choice: public Telegram servers (default) or the test servers, at first launch and in Settings, switchable in place;
  each server keeps its own login and data.
- English and Italian.

Known limits
- Tested on a real device only against the test servers (login, chats, photos, address book, as reported by the tester).
  The public servers have been reached anonymously (handshake, help.getConfig) but a login on them has NOT been tried yet.
- Not implemented: sending photos, other media (shown as a label), notifications, secret chats, calls, channels management.
- Accounts that need a login e-mail setup or a paid verification cannot sign in here.
- iOS 6 no longer gets security updates. The release package contains no api_id/api_hash: every user enters their own.
