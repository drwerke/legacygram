# Voice calls: plan and interfaces

Status (phase 3 of 3): **calls are experimental.** Signalling (phase 1), network (phase 2) and audio (phase 3) are written and pass the host tests,
including two complete call stacks talking Opus over real UDP. The app has the audio unit, the in-call screen with speaker, mute, hold and the
status-bar banner. **Tried once on a phone:** an iPhone 3GS (iOS 6.1.6) and an official app on a real account: the emoji matched and voice flowed both ways. See "Reliability" at the end for what was changed after that call and "Assumptions" / section 8 for what is still open.

This file replaces the earlier feasibility study, whose verdict ("only the 4.0.0 engine is accepted, so impossible") was based on a stale
`master` branch of tgcalls. The default branch is `development`, and it lists older, simpler versions that current apps still register.

Evidence below is cited as `file, lines` in the public sources named in "Sources". Line numbers are those of the files as read on 2026-12-19
(`development` branch of tgcalls, default branches of the others) and drift with every upstream commit: search by the quoted name.
**FACT** = read in a source. **ASSUMPTION** = inferred or from memory, not verified on the wire.

## 1. Chosen version: "7.0.0"

### Facts
- Versions registered by the tgcalls engines (preferred first is the order of the list we send):
  - `tgcalls/v2/InstanceV2Impl.cpp`, `GetVersions()` (about lines 2412-2420): 7.0.0, 8.0.0, 9.0.0, 12.0.0, 13.0.0.
  - `tgcalls/v2/InstanceV2ReferenceImpl.cpp` (about 2623-2624): 10.0.0, 11.0.0.
  - `tgcalls/v2/InstanceV2CompatImpl.cpp` (about 2274): 14.0.0.
  - Telegram-iOS `submodules/TgVoipWebrtc/Sources/OngoingCallThreadLocalContext.mm` (about 1761-1771): additionally InstanceV2PumpImpl 18.0.0 and 19.0.0;
    a comment there says the server reconciles the version lists of both ends and returns one.
- Android (`TMessagesProj/jni/voip/org_telegram_messenger_voip_Instance.cpp`, lines 43-44) and Telegram Desktop
  (`Telegram/SourceFiles/calls/calls_call.cpp`, lines 75-78) register InstanceV2Impl and InstanceV2ReferenceImpl, so both accept 7.0.0.
  Desktop: `kMinLayer = 65` (line 53); protocol flags udp_p2p | udp_reflector and `max_layer = tgcalls::Meta::MaxLayer()` (lines 397-401, 531-535,
  1097-1101); "2.4.4" is used only when the peer's list is empty (line 1173).
- iOS `submodules/TelegramCore/Sources/State/CallSessionManager.swift`: `minLayer = 65` (line 7); flags `(1<<0)|(1<<1)`; `selectVersionOnAccept`
  (about 512-519) keeps the first of OUR versions that the peer lists, and drops the call (reason disconnect) if there is none; accept (about 1624),
  request (about 1702) and confirm (about 1742) build the protocol; `PARTICIPANT_VERSION_OUTDATED` becomes "not supported by peer" (about 1721);
  the version that is used at the end is `library_versions[0]` of the final `phoneCall` (about 1232, 1261, 1658). confirmCall carries ONE version.
- Signalling framing per version, `tgcalls/v2/InstanceV2Impl.cpp`, `signalingProtocolVersion()` (lines 76-96) and `v2/CompatSignalingFraming.h`:
  7.0.0 = framing V1 (every message is one encrypted packet, no gzip, no SCTP), 8.0.0 and 9.0.0 = V2 (reliable messages with acks and resends),
  12.0.0 and 13.0.0 = V3 (gzip, and the SCTP data channel unless the custom parameter `network_signaling_nosctp` is set). The custom parameter
  `network_kcp_experiment` forces V3 even for 7.0.0 (lines 985-987). Parameters arrive in `phoneCall.custom_parameters` (a DataJSON).
- core.telegram.org/api/calls: `library_versions` is the ordered list of supported tgcalls versions; `min_layer`/`max_layer` are hardcoded to 65 and 92,
  deprecated, "only if the other end still uses libtgvoip"; `udp_*` are deprecated and always true; `phoneConnectionWebrtc` carries TURN/STUN servers;
  signalling after the DH phase goes through `phone.sendSignalingData` / `updatePhoneCallSignalingData`.

### Why 7.0.0
It is the lowest version in the lists above and the only one with framing V1: signalling is plain encrypted JSON, one packet per message, with no
resend layer, no compression and no data channel. That is the least code that can talk to the official apps. 8.0.0 and 9.0.0 add a reliability layer
(see section 6); 12.0.0 and up need gzip and SCTP just to exchange the first message.

### Assumptions (cannot be checked without a real call)
- A1. The server and current apps still accept 7.0.0. It is in the lists of the code read above, which is the current tree, but the server's own policy
  is not public. If a peer is refused, the call ends with "The other person's app cannot take this call" and the log of the signalling shows which side said no.
- A2. A peer that lists several versions is matched against ours in OUR order (as iOS does). If both sides list 7.0.0 the call uses it.
- A3. Incoming calls from peers whose list has no 7.0.0 are refused by us at once (discard reason disconnect, no ring). Calling those peers is not possible either.
- A4. Timeouts (receive 20 s, ring 90 s, connect 30 s, packet 10 s) come from `help.getConfig` (`call_*_timeout_ms`) when present, else from memory of the official clients.

## 2. Signalling packet (framing V1), as implemented in `core/tgl_callsig.{h,c}`

Facts: `tgcalls/EncryptedConnection.cpp` (development): `encryptRawPacket` (about 102-118), `decryptRawPacket` (about 120-156), `encryptPrepared`
(about 407-430), `registerIncomingCounter` (about 432-456), constants (about 12-37); `tgcalls/CryptoHelper.cpp` (`PrepareAesKeyIv`, `AesProcessCtr`);
`tgcalls/v2/SignalingEncryption.cpp`; `EncryptionKey` is the 256-byte call key plus "is outgoing" (`Instance.h`, about 122-133).

```
packet   = msg_key(16) || AES-256-CTR( seq u32 big-endian || payload )
x        = 128 + (8 if the SENDER is the callee else 0)           (the caller is the side that sent phone.requestCall)
msg_key  = SHA256( key[88+x .. 88+x+32] || seq || payload )[8 .. 24]
a        = SHA256( msg_key || key[x .. x+36] )
b        = SHA256( key[40+x .. 40+x+36] || msg_key )
aes_key  = a[0:8] || b[8:24] || a[24:32]
iv(16)   = b[0:4] || a[8:16] || b[24:28]                           (the CTR counter starts at this value)
```
- The sender's seq starts at 1 and grows by one per packet. The receiver: size 21 .. 128 KiB, compares msg_key in constant time BEFORE looking at the
  counter, then `counter = seq & 0x3fffffff` against a window of the 64 newest values (older than the window or seen = dropped).
  A packet that fails any check is dropped silently (the call is not ended: anyone can send garbage through the server).
- Largest signalling packet 16 KiB. Payload of 7.0.0 = UTF-8 JSON (below).
- Test: `tests/test_callsig.c`. Telegram publishes no test vector. The two vectors in the test were computed independently with Python `hashlib` and
  `openssl enc -aes-256-ctr` from the rules above (key[i] = (i*7+3) and 255); they prove that the code matches OUR reading, not that the reading is right.
  The first check against reality is the first call between two phones (section 8).

## 3. Signalling messages (JSON), `core/tgl_callsig.c` (`tgl_sig_msg`)

Facts: `tgcalls/v2/Signaling.cpp` / `Signaling.h` (json11: keys sorted, separators ", " and ": "), flow in `v2/InstanceV2Impl.cpp`:
`sendRawSignalingMessage` (about 1285-1330), `beginSignaling` (about 1369: the OUTGOING side sends InitialSetup and an offer), `onSignalingData`
(about 1677-1710), callee answers InitialSetup when it receives one (about 1753), `sendCandidate` (about 1955-1973: one Candidates message per ICE candidate).

| `@type` | Fields | Used in phase |
|---|---|---|
| `InitialSetup` | `ufrag`, `pwd`, `renomination`, `fingerprints` [{`hash`, `setup`, `fingerprint`}] (parse requires ufrag, pwd, fingerprints) | 2 (ICE + DTLS) |
| `NegotiateChannels` | `exchangeId` (string or number), `contents` [media descriptions: ssrc, ssrcGroups, payloadTypes, rtpExtensions] | 2/3 (audio description) |
| `Candidates` | `candidates` [{`sdpString`}] | 2 (ICE) |
| `MediaState` | `muted`, `lowBattery`, `videoState`, `videoRotation`, `screencastState` | 1 (mute indicator), 3 |

Phase 1 builds and parses all four (bounded hand-written scanner: depth 24, string escapes, surrogates; unknown messages reach the media layer as raw JSON
with `msg == NULL`). `contents` is kept as JSON text because its content belongs to phase 3.

## 4. Code map and interfaces

```
core/tgl_call.{h,c}      phone.* state machine of ONE call (host-tested, no I/O). Protocol now {"7.0.0"}, layers 65-92, udp_p2p|udp_reflector.
                         New: version selection (confirmCall carries one version; no common version -> FAILED, TGL_ERR_UNSUPPORTED_VERSION),
                         custom_parameters, p2p_allowed.
core/tgl_callsig.{h,c}   cipher, replay window and JSON messages of section 2 and 3.
core/tgl_callmgr.{h,c}   THE call of the app: inbox for updatePhoneCall / updatePhoneCallSignalingData (safe inside a request), lazy
                         messages.getDhConfig / phone.getCallConfig, requestCall, receivedCall, accept, confirm, discard (busy / hangup / missed),
                         timeouts, one call at a time (a second caller gets "busy"), signalling forwarding, and the media plug point.
ios/TGLApp/TGLClient.m   glue: rpc adapter (tgl_client_call), mailbox for the user's commands, callStep() at the start of every
                         deliverNotifyEvents (so it runs in foreground and in every background path), snapshot publication.
ios/TGLApp/TGLCalls.*    main thread: current snapshot, ring tone (foreground) / repeated local notifications (background), presents the screen.
ios/TGLApp/TGLCallViewController.*   full-screen call UI.
```
Thread rule: one thread (the client thread) calls the manager. `tgl_callmgr_on_updates` only copies; everything happens in `tgl_callmgr_step`
(call it at least every 250 ms while a call exists: the client polls with a 200 ms slice in the foreground and 250 ms in the background serve loop).

### The media plug point (phases 2 and 3 implement this; `tgl_callmgr.h`)
```
tgl_callmgr_set_media(m, &(tgl_callmedia){ ctx, start, on_signal, tick, set_muted, stop })
start(ctx, m, params, now)    call confirmed, key final. params: call_id, outgoing, video, p2p_allowed, key[256] (copy, wipe; valid only inside
                              start), version "7.0.0", custom_parameters (DataJSON text), conn[] (reflectors with peer_tag, TURN/STUN credentials).
on_signal(ctx, m, msg, raw, n)   a packet from the peer that opened and parsed (msg NULL for unknown JSON).
tick(ctx, m, now)             every step while confirmed: returns CONNECTING / CONNECTED (stops the 30 s connect timeout, starts the talking
                              clock; phase ACTIVE) / FAILED (ends the call, cause NETWORK).
set_muted(ctx, muted)         local mute (the manager already sends MediaState).
stop(ctx)                     once, whenever the call ends. The key must be gone afterwards.
tgl_callmgr_send_message(m, &msg)   build + seal + phone.sendSignalingData.
```
Without a media layer the manager ends a confirmed call after the connect timeout with cause `NO_MEDIA`.
The main thread sees only an immutable `TGLCallSnapshot` (phase, names, four emoji, cause, duration). Audio session ownership: phase 3 must take the
session through `TGLAudioQueue()` (as `TGLVoiceRecorder` does), and `TGLCalls.inCall` already makes the voice recorder refuse to start and stops the
voice player when a call rings or starts.

## 5. What phase 1 does, in the app
- Incoming call: foreground = full-screen screen with Accept / Decline, ring tone (`Resources/ring.wav`, own synthesis, `ios/tools/make_ring.py`) and
  vibration; background = a local notification "Incoming call from X" repeated every 5 s (12 times, with the ring sound), and a "Missed call" notice.
  The VoIP socket kept alive by `TGLKeepAlive` is what delivers the update while the app sleeps (as for messages).
- Outgoing: call button in the title bar of a private chat and "Voice Call" row in the profile (people only: not ourselves, bots or deleted accounts).
- Screen: "Calling...", "Ringing...", "Connecting..." with the four emoji and the hint to compare them, mute, hang up, end cause texts. Emoji that iOS 6
  cannot draw (`tgl_call_emoji_ios6_ok`) show as `#<entry number>`; the other phone shows the same entry as a picture, so it can still be compared.
- Microphone: `TGLAudioRequestRecordPermission` (iOS 7+ asks through the runtime; on iOS 6 there is no API and the system asks by itself the first time audio
  input opens, which is in phase 3, so the answer "denied" appears as silence there). `NSMicrophoneUsageDescription` now mentions calls.

## 6. Phase 2 (network): DONE, `core/tgl_{stun,ice,dtls,srtp,callnet}.{h,c}`
Code map: `tgl_stun` (STUN codec, HMAC-SHA1 integrity, CRC32 fingerprint, TURN long-term key), `tgl_ice` (full ICE agent + TURN client + reflector framing; no I/O of
its own), `tgl_dtls` (DTLS 1.2 on OpenSSL 1.1.1 memory BIOs), `tgl_srtp` (own SRTP/SRTCP on OpenSSL AES-CTR and HMAC-SHA1), `tgl_callnet` (sockets, glue, RFC 7983
demux, the `tgl_callmedia` that plugs into the manager). The app links `libssl.a` next to `libcrypto.a` (`ios/tools/setup_toolchain.sh` builds it; DTLS and
SRTP are not configured out of OpenSSL 1.1.1w).

Confirmed from the 7.0.0 sources (tgcalls `v2/NativeNetworkingImpl`, the reflector port, the Swift / ObjC connection glue):
- Plain FULL ICE over UDP (TCP disabled); the outgoing side is controlling; DTLS 1.2 with an ECDSA certificate per call, fingerprint hash "sha-256".
- `InitialSetup.setup`: caller "actpass", callee "passive"; remote "active" makes us the DTLS server, "passive" the client, otherwise caller = client, callee = server.
  We implement exactly that (caller = DTLS client). The caller sends InitialSetup first; the callee answers with its own.
- Remote candidates are held until InitialSetup arrived; each candidate travels in its own Candidates message in the peer (we batch up to 4 per message, accepted by the
  parser on both sides); candidate strings are `candidate:F 1 udp PRIO ADDR PORT typ T [raddr X rport P] generation 0 ufrag U network-id 1 network-cost 10`.
- `phoneConnection` becomes a reflector: user name "reflector", password hex(peer_tag), ids sorted ascending and numbered 1..n. A reflector is a RELAY candidate whose
  host name is `reflector-<id>-<tag as decimal>.reflector`; only a remote candidate with the same id pairs with it. `phoneConnectionWebrtc` gives STUN (hasStun) and
  TURN (hasTurn, login / password).
- Reflector wire format: hello `tag12 || ourTag(4 LE, random nonzero) || 12x0xFF 0xFE 3x0xFF u64BE(123)` padded to 4, every 500 ms until the first valid reply, then every
  10 s; data `tag12 || destTag(4) || ourTag(4) || u32BE size || payload`, padded to 4; replies are accepted only when the first 12 bytes equal our tag.
- No p2p (`p2p_allowed` false): no host, srflx or STUN traffic at all, only relay candidates, and only relay candidates are accepted from the peer.
- Connection timeout 20 s in tgcalls; ours is 25 s (`fail_ms`, tests lower it). Media stays silent until phase 3.
- Custom parameters we do not support make `start()` fail with a protocol error (the call ends cleanly): `network_use_mtproto`, `network_standalone_reflectors`,
  `network_kcp_experiment` (V3 / SCTP).

Assumptions (cannot be proven without a real peer): that a real 7.0.0 peer accepts our candidate line (field order and `network-cost`), our batched Candidates
messages and ICE-lite-free regular nomination; that the reflector accepts the hello exactly as modelled above; that real TURN servers of Telegram accept
CreatePermission + Send / Data indications without ChannelBind (we never use ChannelBind); TCP reflectors (`tcp` flag) are skipped; no ICE restart; no SCTP.

Layers and the demux (RFC 7983, one 5-tuple): first byte 0-3 STUN, 20-63 DTLS, 128-191 RTP or RTCP (RTCP when the second byte is 192-223). Everything else is dropped.
STUN from the peer is authenticated with the ICE password; data from a pair is delivered only after the pair has been proven by a check. DTLS pins the peer
certificate to the sha-256 fingerprint from InitialSetup (no fingerprint or a mismatch = FAILED, no keys). SRTP keys come from the DTLS exporter
("EXTRACTOR-dtls_srtp", profile AES128_CM_SHA1_80 or _32); our send keys are the local ones, the receive keys the remote ones.

State for the UI (`TGL_NET_*`, exported by the manager as `tgl_callmgr_info.net_state` and shown by the call screen): CONNECTING (ICE or DTLS running), CONNECTED
(SRTP ready, path alive), RECONNECTING (SRTP ready, nothing received for 6 s; consent checks every 2.5 s), FAILED (never connected for 25 s, disconnected for 20 s,
DTLS failure, a bad fingerprint or a role clash). FAILED makes the manager discard the call with the network reason. The poll of the client loop is 20 ms while a call lives.

What phase 3 receives (`core/tgl_callnet.h`):
- `tgl_callnet_set_ssrc(n, ssrc)`, then `tgl_callnet_send_rtp(n, payload, len, pt, ts, marker, ext, ext_len, now_ms)` (builds the header, next sequence number,
  SRTP protect, sends through the selected path; `ext` = RFC 8285 one-byte elements, profile 0xBEDE, as negotiated in NegotiateChannels) and `tgl_callnet_send_rtcp`.
  Both return an error while media cannot flow.
- Callbacks `tgl_callnet_cb`: `on_rtp(tgl_rtp_packet: ssrc, pt, seq, ts, marker, ext, payload)`, `on_rtcp`, `on_state`, and `on_message` for the peer's
  NegotiateChannels / MediaState (forwarded untouched). Replayed, forged and unauthenticated packets never reach them.
- `tgl_callnet_state`, `tgl_callnet_fds` (to poll), `tgl_callnet_stats_get`, `tgl_callnet_selected` (types of the chosen pair, relay or not).
The audio side still has to: send our own NegotiateChannels (`tgl_callmgr_send_message`), packetise Opus, jitter buffer, AudioUnit, mute.

## 7. Phase 3 (audio): DONE on the host, `core/tgl_{callaudio,jitter,resample,rtcp,ring}`, `ios/TGLApp/TGLCallAudio.m`

### Negotiation (FACT from tgcalls `InstanceV2Impl`, `ContentNegotiation`, `Signaling`)
- Each side offers ONLY its own send channel: `NegotiateChannels {exchangeId, contents:[{type:audio, ssrc, payloadTypes, rtpExtensions}]}`; the answer
  repeats the exchangeId and the accepted contents. The caller sends InitialSetup, then its offer; the callee offers only after it answered. In a race the
  caller wins (the callee drops its pending offer and answers; the caller ignores the peer's offer). Then MediaState (mute, battery low).
- Our offer: one Opus payload (pt 111, 48000 Hz, 2 channels as libwebrtc names it, `minptime=10`, `useinbandfec=1`), NO feedback types, NO header
  extensions. Reason: not offering transport-cc / abs-send-time means nobody owes TWCC feedback, which we do not implement (a sender without it may
  lower its bitrate). Our answer echoes the offered ssrc / payload id / name / clock / channels and only the parameters the peer offered.
  ASSUMPTION: a 7.0.0 peer accepts an offer without extensions (the tgcalls code does not require them).
- The peer may send 20 or 60 ms packets (tgcalls sets ptime=60 locally): the depacketiser reads the length from the Opus TOC.

### Send and receive
- Mic -> 16 kHz mono (resampled on the audio thread if the hardware refuses 16 kHz) -> 20 ms frames -> Opus VOIP, VBR constrained, inband FEC, loss 5%,
  wideband, 20 kbit/s, complexity 2 -> RTP (ts step 960, 48 kHz clock) -> `tgl_callnet_send_rtp`. DTX is OFF (7.0.0 does not signal usedtx); the receiver
  still copes with timestamp gaps. A CPU governor steps down every 2 s while (encode+decode)/20 ms > 35%: complexity 1, 0, 16 kbit/s, 12 kbit/s narrowband.
- RTP -> adaptive jitter buffer (`tgl_jitter`, 40-200 ms, RFC 3550 jitter based, grows 20 ms on trouble, shrinks 20 ms per 8 s, duplicates and late
  packets dropped, FEC from the next packet, PLC otherwise) -> Opus decoder -> lock-free ring -> speaker.
- RTCP: SR/RR once a second with one report block (reduced size, no SDES); read for round trip and peer loss, which tunes the encoder's FEC share.
  Transport-cc: not implemented, not offered.
- "Weak signal": more than 15% of the frames lost or concealed in a second, or no RTP for 2 s while the peer is not muted, for 3 s.

### iOS 6 (app)
- `TGLCallAudio`: AVAudioSession PlayAndRecord, mode VoiceChat (respondsToSelector), 20 ms IO buffer, `overrideOutputAudioPort` for the speaker; ONE
  voice-processing I/O unit (Remote I/O when the system has none) asking for 16 kHz, then 48, 44.1, 8 kHz with our resampler. Callbacks only touch rings.
- Interruptions: began = hold (mute, the peer is told, 60 s then hang up); ended with "should resume" = back; route changes rebuild the unit.
- `UIBackgroundModes` has `audio` next to `voip`, so a call goes on with the screen off or in another app. The proximity sensor is on at the ear
  (not on the speaker or with headphones); auto-lock is off while the call screen is up.
- Microphone refused: iOS 6 has no permission query for recording, so a microphone that delivers only zeros for 3 s shows the "no access" alert.
- Call screen: name, avatar, timer, the four emoji (tap: explanation), Mute / Speaker / Hang Up, a line for connecting / weak / reconnecting / peer muted /
  peer battery low, a Back button; a green "Touch to return to call" strip over the status bar when the screen is left (portrait only).
  After the call: "Call ended, m:ss". The chat shows the service message (Outgoing / Incoming call (m:ss), Missed, Cancelled, Declined).

### CPU (host, `-O2`, fixed-point Opus 1.5.2; `make bench`)
| Work per 20 ms frame | Host |
|---|---|
| Encode 16 kHz WB, 20 kbit/s, complexity 0 / 1 / 2 | 57 / 63 / 94 us |
| Encode 8 kHz NB 12 kbit/s, complexity 0 | 32 us |
| Decode 16 kHz (PLC, FEC) | 11 us (10, 8.5) |
| Decode fullband 32 kbit/s to 16 / 48 kHz | 25 / 32 us |
| Resampler | 0.3-0.4 ms per second of audio |

ASSUMPTION: a 600 MHz Cortex-A8 without NEON is 25-30 times slower: encode at complexity 2 about 14% of a frame, decode about 4%, about 20% in total.
Measure it first on the phone (section 8); the governor is there for the case that it is wrong.

## 8. First real call: checklist
1. iPhone 3GS (iOS 6.1.6) and a second account on a current official app. Install, allow the microphone when asked.
2. Official app calls the 3GS: ring, accept, check the four emoji match, talk in both directions for a minute. Then the other way round.
3. If the peer refuses at once, A1 (version 7.0.0) is wrong; if it connects but is silent, look at the note line: "Connecting" forever = ICE/DTLS, "Connected"
   but no sound = negotiation (our offer without extensions) or RTP; `TGLDiagnostics` shows the packet counts (no content, no addresses).
4. Mute on each side (the peer sees "muted"), speaker toggle, headphones in and out, lock the screen mid-call, go to the home screen (the banner),
   a normal phone call during the call (hold, then back), airplane mode for 5 s (reconnecting, then back), cancel before it rings, let it ring out, decline.
5. Note the CPU: Instruments or the device log of the load figure; if "Weak signal" appears on a good network the governor is stepping down.
6. Decline the microphone in Settings > Privacy and call: the alert must appear within 5 s.
7. Check the chat service lines after each call.

## 9. Emoji, licence, tests
Emoji (confirmed): https://core.telegram.org/api/end-to-end/video-calls says fingerprint_hash = SHA256(key || g_a); the group-call page defines the emoji
fingerprint: four consecutive 8-byte chunks, clear the top bit of each chunk's first byte, big-endian u64, modulo 333. Android `emojifyForCall` does
`emojis[bytesToLong(sha256, 8*i) % emojis.length]`; tdesktop `calls_emoji_fingerprint.cpp` masks the first byte with 0x7F. `tgl_call` matches.
Table: `core/tgl_call_emoji.{h,c}`, 333 UTF-8 entries copied from DrKLO/Telegram commit d62d2ed5, `EncryptionKeyEmojifier.java` (tdesktop holds the same list); see THIRD_PARTY.md.
It is a protocol constant (both peers need the identical ordered list), treated as GPL-derived: GPLv3 or later is compatible, do NOT choose "GPLv2 only".
iOS 6 emoji: of the 333 entries 329 are Unicode <= 6.0, 3 are 6.1 (idx 2 U+1F61B, 7 U+1F634, 10 U+1F62C: may be missing) and 1 is a ZWJ family (idx 57, drawn as
three glyphs). Helpers `tgl_call_emoji_ios6_ok(idx)` / `tgl_call_emoji_ios6_class(idx)`. Not verified on a real iOS 6 font.

Tests (`make test`): `test_call` (state machine, TL ids re-derived from the schema, versions), `test_callsig` (vectors, replay, tamper, JSON, fuzz), `test_callmgr`
(fake server: incoming accepted / declined, outgoing answered / timed out, call while busy, request errors, signalling round trip, re-entrant updates, tampered key).
Single test compile (no make): `nice gcc -std=c99 -D_GNU_SOURCE -DTGL_OPENSSL_MIN -Wall -Wextra -Werror -g -O1 -Icore -fsanitize=address,undefined -fno-sanitize-recover=undefined
-o build/call/test_call tests/test_call.c core/tgl_call.c core/tgl_call_emoji.c core/tgl_crypto.c core/tgl_tl.c core/tgl_schema.c core/tgl_common.c <libcrypto.so.3> -lz -lm`
(from the repo root; the test reads schema/api.tl). The real list is the `T=` variable of the Makefile.

## Sources (public)
core.telegram.org/api/calls, /api/end-to-end/video-calls, /api/end-to-end/group-calls; github.com/TelegramMessenger/tgcalls (LGPL-3.0, `development` branch);
github.com/TelegramMessenger/Telegram-iOS; github.com/telegramdesktop/tdesktop; github.com/DrKLO/Telegram. Read as protocol references; no code was copied.

## Reliability and diagnostics (0.2.0)
- **Own media thread (OFF in the app).** The first 0.2.0 build on a real iPhone 3GS never left "Connecting" with it on (the counters showed no
  STUN answer, no consent, no packet in 14 s; the same engine connects on the host, with and without the thread, also while the client thread stalls:
  `test_callmgr`, "real engine"). The cause on the phone was not found, so `TGLClient` sets `media_thread = 0` and the client thread ticks the engine
  every 10 ms as in the build that worked. The code stays, tested on the host, for a later try. The counters `call.net_state`, `call.stun_packets_in`,
  `call.ice_answers`, `call.dtls_packets_in`, `call.rtp_packets_in`, `call.audio_negotiated` say how far a call got. `tgl_callaudio` runs sockets, ICE, DTLS, Opus, the jitter buffer and RTCP on a thread of its own (5 ms steps, one mutex). The
  client thread keeps the signalling (candidates, offers, MediaState). Before this, any slow request on the client thread (a history page on a bad
  network, an avatar) stopped the voice both ways.
- **Liveness rules.** A consent check goes out every 1.5 s on the selected pair, retried every 500 ms (RFC 7675), without waiting for the previous one to
  give up. Any packet from the peer (media or answer) counts. DISCONNECTED (shown as "Reconnecting") after 5 s without any; FAILED after 30 s.
  "Weak connection" needs two seconds in a row with more than 15 % lost, or 4 s of silence; the call screen shows weak / reconnecting only after the
  state has held for 2 s (cosmetic: audio is never touched by it).
- **Diagnostics.** `tgl_callaudio_diag` (numbers only) is copied into `TGLDiagnostics` every 2 s under `call.*`: seconds, packets per second in and out,
  gaps over 1 s (count, longest, last with cause: 1 our thread stalled, 2 packets rejected, 3 pair switched, 4 path silent, 5 path alive but nothing came,
  6 could not send, 7 no microphone samples), pair switches, consent sent / failed, TURN and permission refreshes, SRTP auth failures and replay drops,
  jitter and speaker underruns, governor level (now and highest), longest pause of the media thread and of the client thread.
- **Tests.** `test_callaudio`: 10 simulated minutes at 10 % loss with a 3 s media burst every 15 s (state stays connected, 40 gaps seen, none above 4.5 s),
  15 % loss for 5 minutes (no gap), a call on the media thread in real time. `test_ice`: 30 % loss and 3 s outages with the state staying connected for
  two minutes; a 9 s outage shows DISCONNECTED and recovers.

## Call log
The Calls tab is `messages.search` with `inputPeerEmpty` and `inputMessagesFilterPhoneCalls`, 40 per page, newest first (`tgl_chats_calls_load`);
entries are the `messageActionPhoneCall` service messages. Delete is `messages.deleteMessages` for us only. The list is reloaded 2.5 s after a call ends and
on every connect; the badge counts incoming missed / busy calls newer than the last time the tab was open. Not cached on disk.
