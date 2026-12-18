# Voice calls: feasibility study (Part 1)
Date: 2026-12-17. Method: web reading of public sources through a page-summarising fetch tool. No line numbers were available from the tool, so citations name file + the quoted line.
Everything marked FACT was quoted from a fetched source; ASSUMPTION is my inference.
## Verdict (short)
Current official clients most probably REFUSE a call with a peer that only speaks the old libtgvoip
protocol ("2.4.4", layers 65-92). The smallest version they still register is tgcalls "4.0.0"
(InstanceV2Impl), which is built on WebRTC internals (webrtc::Call, RTP, ICE/DTLS-SRTP).
That is not realistic in C/C++11 on iOS 6 / 3GS without porting a large part of WebRTC.
Recommendation: STOP here (as requested for a refusing verdict). Not verified on the wire.

## (a) Do current clients accept a "2.4.4"-only peer?

### Facts: what the API documents
- core.telegram.org/api/calls : phoneCallProtocol has udp_p2p, udp_reflector, min_layer, max_layer,
  library_versions. library_versions = ordered list of supported tgcalls versions, preferred first.
  min_layer/max_layer are "hardcoded to 65 and 92", deprecated, used "only if the other end still
  uses libtgvoip", "should not be passed to tgcalls". udp_* deprecated, always true.
- Same page: connections are phoneConnectionWebrtc (turn, stun, id, ip, ipv6, port, username,
  password); signalling after the DH phase uses phone.sendSignalingData / updatePhoneCallSignalingData.
  The page does not define a required minimum set of versions.
- core.telegram.org/api/end-to-end/voice-calls is explicitly only for apps below 7.0 (before
  2020-08-14): that is the libtgvoip-era document (DH, g_a_hash, emoji, UDP reflectors, MTProto
  encrypted voice blocks). It no longer describes what current apps do.

### Facts: what the clients do
iOS, https://github.com/TelegramMessenger/Telegram-iOS
- submodules/TelegramCore/Sources/State/CallSessionManager.swift:
  `private let minLayer: Int32 = 65`; protocol built as
  `.phoneCallProtocol(.init(flags: (1 << 0) | (1 << 1), minLayer: minLayer, maxLayer: maxLayer, libraryVersions: versions))`.
  On phoneCallAccepted the caller runs `selectVersionOnAccept`, which keeps only local versions
  contained in the remote list; if there is no common version the else-branch calls
  `self.drop(... reason: .disconnect ...)`. Empty remote list -> `.failed` / drop.
  Server error `PARTICIPANT_VERSION_OUTDATED` -> `.notSupportedByPeer`.
  minLayer is sent but never compared with the peer's maxLayer.
- submodules/TelegramVoip/Sources/OngoingCallContext.swift: `OngoingCallContext.versions(...)`
  returns only `OngoingCallThreadLocalContextWebrtc.versions(withIncludeReference:)`.
- submodules/TgVoipWebrtc/Sources/OngoingCallThreadLocalContext.mm: registers
  `tgcalls::Register<tgcalls::InstanceV2Impl>()`, `...V2ReferenceImpl`, `...V2CompatImpl`,
  `...V2PumpImpl`; `maxLayer` returns 92. No InstanceImplLegacy registration and no "2.4.4" in the
  parts I read (the file is 122k chars; I read all of it in two slices).
Desktop, https://github.com/telegramdesktop/tdesktop
- Telegram/SourceFiles/calls/calls_call.cpp: `constexpr auto kMinLayer = 65;`,
  `const auto kDefaultVersion = "2.4.4"_q;`, `Register<InstanceV2Impl>()`, `Register<InstanceV2ReferenceImpl>()`,
  versions sent = `tgcalls::Meta::Versions() | reverse`. The peer's version is
  `...library_versions...value(0, MTP_bytes(kDefaultVersion))` (first entry, or "2.4.4" if the list is
  empty), then `tgcalls::Meta::Create(versionString, descriptor)`; if null -> log
  "Call Error: Wrong library version" and `FinishType::Failed`. No InstanceImplLegacy registration in
  that file.
Android, https://github.com/DrKLO/Telegram
- TMessagesProj/jni/voip/org_telegram_messenger_voip_Instance.cpp: only
  `Register<InstanceV2Impl>()` and `Register<InstanceV2ReferenceImpl>()`; `getAllVersions` returns
  `tgcalls::Meta::Versions()`; instance created with `tgcalls::Meta::Create(v, descriptor)`.
  (Instance.java still has a leftover `"2.4.4".equals(version)` check, but the native side has no legacy.)
tgcalls, https://github.com/TelegramMessenger/tgcalls
- tgcalls/Instance.cpp: `Meta::Versions()` = keys of the registry, filled only by `RegisterOne`
  (called from `Register<X>()`); `Meta::Create` special-cases "2.7.7" and "3.0.0" protocol versions.
- tgcalls/legacy/InstanceImplLegacy.cpp: `GetVersions()` = {"2.4.4"}; it has its own `Register<>`
  specialisation, which the three clients above do not call (in the files I read).
- tgcalls/v2/InstanceV2Impl.cpp: `GetVersions()` = {"4.0.0"}; `GetConnectionMaxLayer()` = 92;
  uses `webrtc::Call`, `cricket::ChannelManager`, `SignalingEncryption` (no PeerConnection).

### Inference (not proven)
Since no current client registers the legacy engine, `Meta::Versions()` of each of them never contains
"2.4.4". iOS: no common version -> drop. Desktop: `Meta::Create("2.4.4")` returns null -> Failed.
Android: same Meta::Create path. So an outgoing call announcing only ["2.4.4"] (or an empty list)
should fail on all three. The server may also answer PARTICIPANT_VERSION_OUTDATED.
Gaps: (1) I did not read every file that could call Register<InstanceImplLegacy>() (e.g. other
tdesktop files, Android Java side, iOS build rules); (2) iOS's actual advertised list (4.0.0 plus the
18.0.0/19.0.0 mentioned in an iOS comment, which I could not read in full) is unverified;
(3) server-side behaviour is unknown. Status: "most probably refused", not "proven".

### Smallest accepted version
"4.0.0" (InstanceV2Impl) is the lowest I found registered. ASSUMPTION: still advertised by current
iOS/Android/Desktop (the same tgcalls tree). Its wire format is NOT documented publicly; it would
have to be reverse-read from tgcalls/v2 (NativeNetworking, ICE, DTLS, SRTP, RTP/RTCP, signalling
messages encrypted with SignalingEncryption, WebRTC call/channel manager behaviours).

## (b) libtgvoip vs. own subset
Moot for the old protocol (refused), but for the record:
- libtgvoip (https://github.com/grishka/libtgvoip, original TelegramMessenger/libtgvoip): C++11,
  public domain licence (ASSUMPTION from memory: Unlicense-style, to be re-checked before use).
  Uses Opus, OpenSSL or CommonCrypto, optional WebRTC AEC/NS/AGC, AudioUnit on iOS. It would likely
  build with our Theos toolchain (C++11 OK), but iOS 6 AudioUnit/AudioSession details are untested.
- Own subset in C would be ~ MTProto voice blocks over UDP reflectors + Opus + jitter buffer.
  CPU (ASSUMPTION): Opus 16 kHz mono encode ~15-25 % of a 600 MHz A8-class core at complexity 2-3,
  decode ~5 %; AEC from WebRTC AECM is the main extra cost (~10-20 %); feasible but tight on a 3GS.
  Use headset or the receiver without AEC as a fallback.
- NAT: legacy path = Telegram UDP reflectors (peer_tag), no ICE needed. The "4.0.0" path needs
  ICE/STUN/TURN with phoneConnectionWebrtc credentials plus DTLS-SRTP: far more work.
- Neither helps if the peers do not accept "2.4.4".

## (c) Feasibility and cheapest experiment
Verdict: NOT feasible on the old protocol (refused, probable); feasible-in-theory only by
implementing tgcalls V2 "4.0.0" from source reading: ICE + DTLS-SRTP (OpenSSL 1.1.1 has DTLS) +
SRTP + RTP/RTCP/Opus + encrypted signalling, with iOS 6 CPU limits. Estimated months, high risk of
breakage with each tgcalls update (versions rotate: 4.0.0 may be removed any time).

Risks: undocumented wire format; Telegram deprecating older tgcalls versions; no way to test
without two real accounts; CPU on a 3GS; iOS 6 audio session quirks; GPL/licence of tgcalls (GPLv3
for Telegram clients; tgcalls is LGPL-like, ASSUMPTION, check) if code is derived.

Cheapest real experiment that settles (a) before any audio code: with two TEST accounts (or the
user's own two accounts), send phone.requestCall with
`protocol = {udp_p2p, udp_reflector, min_layer 65, max_layer 92, library_versions ["2.4.4"]}` to a
current official client and observe: updatePhoneCall(phoneCallWaiting/Requested), whether the peer rings,
and what discard reason/error is returned (PARTICIPANT_VERSION_OUTDATED, phoneCallDiscarded with
disconnect/missed, or acceptance). Needs only signalling (no audio): about 100 lines on top of the
planned core/tgl_call.c. It requires talking to real Telegram servers, which was not allowed for me
now. Second cheap check: grep the full current trees for `InstanceImplLegacy` / `legacy` registrations
(needs a local clone, not done: not allowed to clone).

## Addendum: third-party projects (web reading only)
### pytgcalls (https://github.com/pytgcalls/pytgcalls)
- FACT: "simple and elegant client" for group voice calls ("Work with voice chats in channels and
  chats"), backend NTgCalls, MTProto + WebRTC; LGPL-3.0. Its README does not mention private calls.
### ntgcalls (https://github.com/pytgcalls/ntgcalls)
- FACT: README lists "Group and private call support"; C++ with Boost and libwebrtc (WebRTC is a core
  dependency); LGPL-3.0; prebuilt for macOS arm64, Linux x86_64/arm64, Windows, Android; bindings for
  Python, Node, Rust, Go, C/C++, Java. No protocol/library version is named in the README; the
  source file that sets it (private-call signalling) was not reachable (guessed path 404).
- ASSUMPTION: it wraps current tgcalls-compatible versions (it must, to talk to official apps), so a
  private call works with current apps only through the WebRTC stack. Not portable to iOS 6.
### gotgcall (https://github.com/annihilatorrrr/gotgcall)
- FACT: Go, pion v4, no cgo, needs ffmpeg at runtime. FAQ: supports "only group calls and channel RTMP
  livestreams"; 1-on-1 calls "require a different signalling path that this library does not
  currently target". Licence unclear (README MIT vs GPL-3.0 in sidebar).
- Relevance: shows group calls can be done without libwebrtc, with pion (Go) as a pure ICE/DTLS/SRTP
  implementation. Go is not usable on iOS 6 armv7; it is only a protocol reference.
### MarshalX/tgcalls (https://github.com/MarshalX/tgcalls)
- FACT: pybind11 binding of Telegram's own tgcalls; group calls yes; private calls "already there
  and working, but not in the release version"; no private-call example; LGPL-3.0; needs libwebrtc.
### Answers
1. Private 1:1: only ntgcalls (and MarshalX, unreleased) claim it, both through full libwebrtc /
   tgcalls. gotgcall and pytgcalls do group only. The versions they announce could not be read; no
   evidence that any of them speaks the legacy "2.4.4" protocol. Acceptance by official apps is
   implied by being a working product, not verified by me.
2. Lighter path: none found for private calls. Only gotgcall proves a non-libwebrtc stack (pion) for
   group calls. ASSUMPTION: a C port needs ICE-lite/STUN, DTLS-SRTP (OpenSSL 1.1.1), SRTP (AES-CM +
   HMAC-SHA1), RTP/RTCP with Opus and header extensions; plausible on armv7 but large and without a
   spec for tgcalls 4.0.0+ signalling.
3. Group voice chats: ASSUMPTION: feasible in principle without libwebrtc (gotgcall's existence, join
   via phone.joinGroupCall with ICE/DTLS parameters, receive-only is cheapest); same ICE/DTLS-SRTP/RTP
   work as above, and the group path is better documented in public code than the 1:1 one. Still
   weeks of work; mixing many Opus streams on a 3GS is an extra CPU risk.
Updated verdict: unchanged. 1:1 with the legacy protocol is probably refused; every working
alternative needs a WebRTC-class stack. Cheapest next step: the signalling-only experiment above
(needs your go-ahead), or read gotgcall's group-call join code to size a C port.

## Addendum 2: tgcalls versions, Rust crate, signalling core
FACT (tgcalls, https://github.com/TelegramMessenger/tgcalls): tgcalls/ has legacy/ (InstanceImplLegacy, "2.4.4",
libtgvoip), InstanceImpl.cpp ("2.7.7", "3.0.0": WebRTC PeerConnection engine; EncryptedConnection.cpp),
v2/ (InstanceV2Impl "4.0.0": webrtc::Call + NativeNetworkingImpl + Signaling + SignalingEncryption) and group/.
The InstanceV2ReferenceImpl source was not reachable (404); its versions are unknown.
FACT (tgcalls/EncryptedConnection.cpp): packets = msg_key(16) + AES-CTR(seq u32 BE | messages), msg_key = SHA256(key[88+x..+32] || plain)[8..24],
x = direction bit (0/8) + 128 for signalling; 64-counter replay window; ACK/resend timers 300/1000 ms (transport), 3/5 s (signalling).
The AES key/IV derivation lives in CryptoHelper, not read. This framing is SIMPLE (C-writable) but belongs to the "2.7.7"/"3.0.0" engine,
which still sits on a WebRTC PeerConnection (ICE + DTLS-SCTP data channel); no simple transport exists in any version found.
FACT: no current client registers InstanceImplLegacy (see above); only V2 and V2Reference (desktop/Android), V2 family (iOS).
Hence NO version that is both simple and still accepted was found. Smallest accepted: "4.0.0" (needs ICE/DTLS-SRTP/RTP, not simple).
FACT (https://docs.rs/crate/tgcalls/latest): crate tgcalls 0.3.0 (MIT/Apache-2.0) is a Rust wrapper over ntgcalls/ntgcalls-sys
(=3.0.5) + ferogram + FFmpeg; it has group and p2p examples but no protocol code of its own; docs.rs build failed. Not a model for C
beyond API shape. Verdict unchanged: audio calls to official apps need a WebRTC-class stack; not planned.
Signalling core written anyway (needed by any path, including an "incoming call" notice and the decline/busy answer):
core/tgl_call.{h,c}, tests/test_call.c. All phone.* constructors already exist in schema/api.tl (layer 237); the test re-derives each
id as the CRC32 of the normalised line without its #id (same code as the schema parser) and compares it with the published one.
Official TL schema reference: https://core.telegram.org/schema (phone.* methods) and https://core.telegram.org/api/calls.
ASSUMPTIONS in the code: default timeouts 20/90/30/10 s and the four JSON key names (call_*_timeout_ms) come from memory of the
official clients, not from a doc.
Emoji (CONFIRMED, no longer assumed): https://core.telegram.org/api/end-to-end/video-calls says fingerprint_hash = SHA256(key || g_a)
(32 bytes) and defers to https://core.telegram.org/api/end-to-end/group-calls#emoji-fingerprint-generation: four consecutive 8-byte
chunks, clear the top bit of each chunk's first byte, big-endian u64, modulo 333. Android emojifyForCall does `emojis[bytesToLong(sha256,
8*i) % emojis.length]`; tdesktop calls_emoji_fingerprint.cpp masks the first byte with 0x7F, builds big-endian, % 333. tgl_call matches.
Table: core/tgl_call_emoji.{h,c}, 333 entries as UTF-8, copied (code points, read through a page summariser and cross-checked at index
168/169/238/239/240/332 against the source) from DrKLO/Telegram commit d62d2ed5, EncryptionKeyEmojifier.java; tdesktop holds the same list.
THIRD_PARTY.md paragraph (to merge): "Call key emoji table (core/tgl_call_emoji.c): the 333-entry list of code points used by the
official Telegram clients to display the call key, taken from Telegram for Android (EncryptionKeyEmojifier.java, GPL) and Telegram
Desktop (calls_emoji_fingerprint.cpp, GPLv3 with OpenSSL exception). Both peers must use the identical ordered list, so it is
a protocol constant."
Licence: Telegram Desktop is GPLv3 with an OpenSSL exception (verify the LICENSE files; not re-read here). The list is 333 Unicode
code points in a fixed order, which is arguably a protocol fact and not creative code, but treat it as GPL-derived. It does not force a
choice beyond what CLAUDE.md already accepts: GPLv3 (or later) is compatible with all of it; do NOT pick "GPLv2 only" (tdesktop is v3).
iOS 6 emoji: of the 333 entries 329 are Unicode <= 6.0 (Apple Color Emoji of iOS 6 covers 6.0), 3 are Unicode 6.1 (idx 2 U+1F61B, 7 U+1F634,
10 U+1F62C: may be missing on iOS 6) and 1 is a ZWJ family (idx 57, drawn as three glyphs). None is newer than 6.1 (ages from the Unicode
15.0 UCD). Not verified on a real iOS 6 font. Helpers: tgl_call_emoji_ios6_ok(idx) / tgl_call_emoji_ios6_class(idx).
Test compile (no make): nice gcc -std=c99 -D_GNU_SOURCE -DTGL_OPENSSL_MIN -Wall -Wextra -Werror -g -O1 -Icore -fsanitize=address,undefined
 -fno-sanitize-recover=undefined -o build/call/test_call tests/test_call.c core/tgl_call.c core/tgl_call_emoji.c core/tgl_crypto.c core/tgl_tl.c core/tgl_schema.c
 core/tgl_common.c <libcrypto.so.3> -lz -lm   (run from the repo root; the test reads schema/api.tl)

## Sources
- core.telegram.org/api/calls and /api/end-to-end/voice-calls; github.com/TelegramMessenger/{Telegram-iOS,tgcalls}; github.com/telegramdesktop/tdesktop (calls_call.cpp); github.com/DrKLO/Telegram (jni/voip/org_telegram_messenger_voip_Instance.cpp); github.com/grishka/libtgvoip
