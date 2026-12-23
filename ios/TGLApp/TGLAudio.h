/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLAudio: what the voice recorder and the voice player share. ONE serial queue runs every call that touches AVAudioSession or an
 * Audio Queue (and the encoding / decoding that feeds them), so the player giving the session back can never overtake the recorder
 * taking it. The audio callbacks themselves only hand work to this queue. */
#import <Foundation/Foundation.h>

dispatch_queue_t TGLAudioQueue(void);

/* Audio route helpers (queue or main thread). YES when the output is not the phone's own speaker or receiver (headphones, a
 * Bluetooth device, AirPlay, a car dock). */
BOOL TGLAudioRouteIsExternal(void);
/* Only an iPhone has an earpiece: on an iPad or iPod touch a call always uses the loudspeaker (or headphones). */
BOOL TGLAudioHasEarpiece(void);
/* Where the sound goes, for the diagnostics: 0 nowhere, 1 earpiece, 2 loudspeaker, 3 something external. */
int TGLAudioRouteCode(void);

/* The microphone question, shared by the voice recorder and the calls. Main thread; the completion runs on the main thread, exactly
 * once. iOS 7 and later have a permission API (reached through the runtime: it is not in the iOS 6 SDK); on iOS 6 there is none, the
 * system asks by itself the first time audio input is opened, so this answers YES at once and a refusal shows up as silence
 * (the audio layer of the calls reports it). */
void TGLAudioRequestRecordPermission(void (^completion)(BOOL granted));
