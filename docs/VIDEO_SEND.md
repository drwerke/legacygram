# Sending videos and round video messages: research and plan

Research only, nothing implemented. Legend: [V] verified in a source read for this document, [M] from memory of the official clients or Apple
docs and NOT checked here (check before relying on it), [D] to be decided or measured on a device.

## 1. What the official clients send

Sources read: Telegram-iOS `LegacyComponents/Sources/TGVideoMessageCaptureController.m`, `TGMediaVideoConverter.m`, `TGVideoCameraPipeline.m`;
core.telegram.org/api/files; `schema/api.tl` (layer 237) in this repo. `TelegramCore` file names I guessed returned 404, so the attribute
building of the modern Swift code is [M].

Round video message (iOS):
- Container MP4 (temp file `cam_%x.mp4`) [V]. mime `video/mp4` [M].
- Capture at 640x480 (`AVCaptureSessionPreset640x480`, fallback Medium), 30 fps, BGRA frames, front camera mirrored [V]. The recorder is fed
  rendered, cropped frames; the final picture is square [V: 240x240 in the capture controller, preset max 384].
- Conversion preset `VideoMessage`: max 384 px, 1000 kbps video, AAC 64 kbps mono 44.1 kHz [V]. H.264 with `AVVideoProfileLevelH264HighAutoLevel`
  and CABAC for the converter [V] (the live recorder uses the same settings table; level/profile of the live path not shown). Sizes are
  multiples of 16 [V]. Max duration 60 s [V]. Duration is trimmed by 0.1 s at each end [V].
- Thumbnail: square 240 px JPEG quality 0.8, from the first frame (blurred placeholder while recording) [V].
- Attributes [M, matches schema]: `documentAttributeVideo#43c57c48` with `round_message`, `supports_streaming`, `duration` (double), `w`=`h`
  (square). `nosound` (flags.3) only for videos with no audio track; `preload_prefix_size` (flags.2) and `video_codec` (flags.5) are set by
  newer clients, and are optional [M]. Nothing in the schema requires them.
- `messages.sendMedia` with `inputMediaUploadedDocument` [V fields]: `file` (inputFile or inputFileBig), `mime_type`, `attributes`, optional
  `thumb` (an uploaded JPEG InputFile), flags `nosound_video`, `force_file` (must be unset for a video), `spoiler`, `ttl_seconds` (self-
  destruct round video: do not use), `video_cover`, `video_timestamp`. Layer 237 has these; verify each name in `schema/api.tl` before use.
- Normal video: same container and attribute (no `round_message`), presets from VeryLow 480 px/400 kbps to VeryHigh 1920 px/6600 kbps [V],
  AAC 32-64 kbps, mono or stereo, dimensions snapped to 16 [V]. Thumbnail JPEG of at most 320 px [M].

Does an official client play a Baseline 3.0 240x240 round video? Not verifiable here. All clients decode with the platform H.264 decoder, so
Baseline 3.0 is the lowest common denominator and should play [M]; the server does not re-encode round videos [M]. The recipient needs
`round_message`, a square size, AAC audio (or `nosound`) and `supports_streaming` for the circle. [D] test with a second real account.
Recommended output of Legacygram: 240x240 (iPhone 4 front camera is VGA, so no upscaling), H.264 Baseline 3.0, about 600-800 kbps,
AAC-LC 44.1 kHz mono 48-64 kbps, 30 fps (15-24 fps if the 3GS-class decoder on the receiver is a concern: the 3GS plays 640x480 Baseline 3.0
so 240x240 is safe), MP4 with `moov` at the front (see 2) and a key frame every 1-2 s.

## 2. Capture and encode on iOS 6

- Front camera: `AVCaptureDevice devices` filtered by `AVCaptureDevicePositionFront`. iPhone 4 and 4S front camera is VGA (640x480); iPhone 5
  and iPad 3 and later 720p; iPad 2 VGA [M]. The 3GS has no front camera: offer the rear camera (`AVCaptureDevicePositionBack`) or hide the
  button [D; the rear camera of the 3GS records VGA].
- Pipeline: `AVCaptureSession` + `AVCaptureVideoDataOutput` (BGRA or 420YpCbCr) and `AVCaptureAudioDataOutput`, both into one `AVAssetWriter`
  (iOS 4.1+) with an H.264 `AVAssetWriterInput` (`AVVideoCodecH264`) and an AAC input (`kAudioFormatMPEG4AAC`, 44100 Hz, 1 channel,
  `AVEncoderBitRateKey` 64000). `expectsMediaDataInRealTime = YES`. Frames are cropped to the centre square on the way in (a 240x240
  `CVPixelBuffer` from a pool, `vImage`/`CoreGraphics` scale, or simply set `AVVideoWidthKey/HeightKey` 240 with
  `AVVideoScalingModeKey = AVVideoScalingModeResizeAspectFill`, which does crop and is hardware assisted [M]).
- Profile/level: `AVVideoProfileLevelKey` inside `AVVideoCompressionPropertiesKey` exists since iOS 4.0 with the constants
  `AVVideoProfileLevelH264Baseline30`, `Baseline31`, `Main30`, `Main31`, ...; the `...AutoLevel` constants are iOS 7 [M]: do not use them
  on iOS 6, so the official `HighAutoLevel` cannot be copied. Use `Baseline30` (decodes everywhere; CABAC is not allowed in Baseline,
  do not set the entropy key). A4 (iPhone 4, iPad 1) and A5 hardware encoders accept Baseline and Main [M]; High is only reliable from A5 [D].
  If the writer rejects the settings (`canApplyOutputSettings:` is NO, or `startWriting` fails), step down to Baseline 3.0 without keys.
  Validate every produced file with `tgl_mp4_probe` (already in core) before sending, as a safety net: profile, level, size, audio present.
- Writer output is "fragmented" only if requested; a normal AVAssetWriter MP4 puts `moov` at the END. For streaming playback on receivers
  set `shouldOptimizeForNetworkUse = YES` (moves `moov` to the front when finishing, needs a second pass over the file, fine for 1 MB).
  Our own `tgl_mp4_probe` handles both orders.
- Live circular preview: `AVCaptureVideoPreviewLayer` (gravity AspectFill) in a view with `cornerRadius = width/2`, `masksToBounds`. Cheap, the
  GPU does it. Mirror the front camera preview (connection `videoMirrored`), but record un-mirrored like official clients mirror only the
  preview [M, D]. Ring that fills with the elapsed time (CAShapeLayer strokeEnd). Orientation: iOS 6 `AVCaptureConnection videoOrientation`.
- Memory/heat on an iPhone 4 (512 MB, A4): 240x240 at 30 fps with the hardware encoder is light; the risk is the extra BGRA copy and the
  crop. Keep one capture session, a small buffer pool, max 60 s, stop on memory warning, background and interruption; no software
  scaling of VGA frames per frame at full rate if the writer can crop itself [D measure with Instruments on a real iPhone 4].
- Permissions: iOS 6 asks camera and microphone on first use ([AVCaptureDevice authorizationStatusForMediaType:] is iOS 7: check
  `respondsToSelector:` as `TGLPhotoPrep` already does). Audio session: `PlayAndRecord` while recording, release afterwards (shared with
  the voice recorder rules, one recording at a time, `TGLAudio` queue).
- Sealed-storage rule of the project: the recorded file is the user's video. Write it to tmp with `NSFileProtectionComplete`, upload it,
  delete it right after delivery or cancel, on background and at launch (same cleanup as the playback fallback, `tglvideo-` prefix style).

## 3. Upload

- `upload.saveFilePart` up to 10 MB total, `upload.saveBigFilePart` above [V]; streamed uploads must always use `saveBigFilePart` with
  `file_total_parts = -1` on every part but the last, and the real count on the last [V]. Part size: equal for all parts, a multiple of 1 KB
  and a divisor of 512 KB [V]. Our code already uses 32 KB parts (`UP_PART`) and switches at 10 MB (`UP_BIG`), one part per client-loop turn,
  with a 15 minute part TTL and a resumable `local_id` pending message (`tgl_chats_send_voice_begin` / `send_perform`). A 60 s round video
  at 800 kbps is about 6 MB, so the small-file path is enough; the 10 MB boundary only matters for normal videos.
- Live upload while recording (official `liveUpload`): in the code read the per-frame feed is commented out and the final `fileUpdated`
  is what returns [V], so the official client effectively uploads while/after finishing. A streamed upload needs `saveBigFilePart` with
  unknown total, which is more complex; the saving is a few seconds of 60. Recommendation: upload AFTER recording (phase 1), live upload
  only if measured to matter [D].
- Fit with existing code (reuse, little new):
  - `core/tgl_chats.c`: a pending message of kind video (like the photo `UP_PHOTO` kind: `vup_t` already holds a byte buffer, caption, local id,
    snapshot budget `SNAP_*_BUDGET`). New kind `UP_VIDEO` with the MP4 bytes in memory (limit about 12 MB round, 24 MB video, matching the
    download caps) plus a second upload for the thumbnail JPEG (a photo-sized `inputFile`, `thumb` field), then `messages.sendMedia` with
    `inputMediaUploadedDocument(file, thumb, mime_type="video/mp4", attributes=[documentAttributeVideo{round_message, supports_streaming, duration, w, h},
    documentAttributeFilename?])`. Same random_id retry rule as voice/photo. The snapshot keeps unsent videos under a budget and comes
    back FAILED beyond it (a new snapshot version, version 6 is taken by received videos, so this is 7).
  - The file bytes must be validated in core before sending: `tgl_mp4_probe` (MP4, H.264, AAC, size, duration within limits, `moov` present).
  - UI: `TGLVideoRecorder` (new, capture + writer), a record overlay on the conversation screen (new circle button next to the mic, as the
    official client toggles mic/camera by tap), `TGLChats sendVideoData:...`, pending bubble reusing `TGLChatVideoView` with the upload ring
    (`TGLUploadRing` already exists) and a failed state that can be retried or discarded.
  - Gallery videos (normal video from the library): `AVAssetExportSession` with `AVAssetExportPreset640x480` / `Preset960x540` / `1280x720`
    (iOS 4+), `shouldOptimizeForNetworkUse = YES`; the 3GS can only export up to 640x480. A picker `UIImagePickerController` with
    `mediaTypes` public.movie and `videoMaximumDuration`. Separate phase.

## 4. Plan

| Phase | Content | Estimate | Main risks |
|---|---|---|---|
| 0 | Device measurements: record 240x240 Baseline 3.0 on an iPhone 4/4S, run `tgl_mp4_probe` on it, send the file through a second Telegram account in the official apps (does it show as a circle? plays on iOS/Android/desktop?) using a throwaway script outside the app | 0.5 day + a device | Server or clients rejecting Baseline 3.0 or the attributes; front camera availability per model |
| 1 | Core: `UP_VIDEO` pending kind, `send_video_begin`, thumb + file upload, `inputMediaUploadedDocument`, snapshot v7, fake-server scenario (accepts upload, checks attributes and flags) | 3-4 days | Snapshot budget, memory (12 MB held), flags names of layer 237 |
| 2 | `TGLVideoRecorder` (AVCaptureSession + AVAssetWriter + AAC, square crop, preview circle, ring, 60 s limit, cancel by sliding, interruption and background handling) | 4-6 days | iOS 6 encoder settings, memory and heat on iPhone 4, orientation and mirroring bugs, mic/camera permission flow |
| 3 | Conversation UI: record button, pending bubble, retry, delete; localization; accessibility | 2 days | UI regressions around the mic button |
| 4 | Library videos: picker, export preset, size limits, `video` bubble | 2-3 days | 3GS export limits, long exports in background |
| 5 | Optional: live upload while recording, `preload_prefix_size`, `nosound` | 2 days | Streamed `saveBigFilePart` complexity |

Testable on the host: everything in the core (pending kind, upload step sequence, big/small part threshold, `file_total_parts`, attributes
and flags, thumbnail upload, snapshot v7 strictness and fuzz, retry with the same `random_id`, cancel mid-upload, expired parts) with the
fake server and a synthetic MP4 from `tests/test_mp4.c` style builders; plus `tgl_mp4_probe` on produced files. Needs a device: camera,
writer, encoder acceptance of the settings, preview, heat, memory, and how real official clients show the result.

## Not verified here
Exact live-recorder bitrate/profile in Telegram-iOS, the Swift attribute builder (`documentAttributeVideo` flags actually set), Android/
desktop round video settings (not read), A4/A5 encoder profile support on iOS 6, front-camera resolutions per model.
