/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLVoicePlayer: plays voice messages, ONE at a time. Main thread API. Streaming: a decoder (core/tgl_voice.h) lives on the shared
 * audio queue (TGLAudio.h) and fills six small Audio Queue buffers (50 ms each) from there, so memory is bounded and nothing
 * heavy runs on the main thread or in the audio callback.
 *
 * State is kept HERE, keyed by chat and message id (+keyForPeer:messageID:), never in a cell: a table reload or a recycled cell only
 * asks again. Views listen to the notifications below.
 *
 * Audio behaviour: loudspeaker by default (Playback category: the silent switch does not mute it); with the phone at the ear the
 * proximity sensor switches to the receiver (PlayAndRecord category without the speaker override) and back; headphones and other
 * external routes are never overridden. The sensor is on only while a message plays. An interruption (call), unplugging the
 * headphones and the app going to the background PAUSE, keeping the position. The session is deactivated with the "notify others"
 * option whenever nothing plays, so music of other apps resumes. Leaving the chat, logout and a server switch STOP. The app has no
 * "audio" background mode on purpose. */
#import <Foundation/Foundation.h>
#import "TGLChats.h"

typedef NS_ENUM(NSInteger, TGLVoiceState) {
    TGLVoiceStateIdle = 0,
    TGLVoiceStateLoading,        /* the file is being fetched or opened */
    TGLVoiceStatePlaying,
    TGLVoiceStatePaused          /* position kept */
};

extern NSString *const TGLVoicePlayerDidChangeNotification;     /* state or current message changed */
extern NSString *const TGLVoicePlayerTickNotification;          /* the position moved (10 times a second while loading or playing, and while scrubbing) */
extern NSString *const TGLVoicePlayerFailedNotification;        /* userInfo @"text": a message for the user (already localized) */

@interface TGLVoicePlayer : NSObject
+ (TGLVoicePlayer *)sharedPlayer;
+ (NSString *)keyForPeer:(TGLPeer *)peer messageID:(int32_t)messageID;
@property (nonatomic, readonly, copy) NSString *currentKey;
/* States of one message: Idle for every message but the current one. */
- (TGLVoiceState)stateForKey:(NSString *)key;
/* 0..1 of the current message (position / duration); 0 for any other. */
- (float)fractionForKey:(NSString *)key;
/* Seconds already played of the current message; 0 for any other. */
- (NSTimeInterval)positionForKey:(NSString *)key;
/* The play/pause button: starts this message (stopping any other), pauses it, resumes it, or cancels its download. */
- (void)toggleMessage:(TGLMessage *)message peer:(TGLPeer *)peer;
/* Dragging on the waveform of the CURRENT message: playback is held while the finger moves and resumes at the new place. */
- (BOOL)beginScrubForKey:(NSString *)key;
- (void)scrubToFraction:(float)fraction;
- (void)endScrub;
/* Stops everything and releases the decoder. */
- (void)stop;
- (void)stopForPeer:(TGLPeer *)peer;          /* only when the current message belongs to this chat */
@end
