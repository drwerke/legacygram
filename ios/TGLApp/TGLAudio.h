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
