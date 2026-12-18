/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLVideoPlayer: downloads, checks and plays the videos and round video messages of the open chat, ONE at a time (a voice message
 * stops it and the other way round). Main thread API.
 *
 * Flow of a tap (-tapMessage:...): fetch the file through TGLImages (sealed cache up to 6 MB, else memory only; progress for the ring),
 * read the MP4 boxes in core (tgl_mp4_probe: codec, profile, level, size) and compare with what THIS device's decoder can do. A file it
 * cannot decode is never given to AVFoundation: the user gets "cannot be played on this device" and the thumbnail stays. There is no
 * software decoder. Then AVPlayer plays it:
 *   - the bytes are served from memory through an AVAssetResourceLoader with a private URL scheme (iOS 6.0 API): no file on disk;
 *   - if AVFoundation refuses that source, ONE retry with a temporary file in tmp with NSFileProtectionComplete, deleted on stop, on
 *     entering the background and at launch (+removeTemporaryFiles).
 * Videos open full screen (TGLVideoViewController); round videos play inline in their circle, with sound; a tap pauses and resumes.
 *
 * Audio: Playback category (the silent switch does not mute it, like the voice player: the user asked for the sound), session
 * released with "notify others" when nothing plays. An interruption and unplugging the headphones PAUSE; the app going to the
 * background, leaving the chat, logout and a server switch STOP. */
#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>
#import "TGLChats.h"

typedef NS_ENUM(NSInteger, TGLVideoState) {
    TGLVideoStateIdle = 0,
    TGLVideoStateDownloading,    /* the file is on its way: the ring shows the progress, a tap cancels */
    TGLVideoStatePreparing,      /* checked and handed to AVFoundation, waiting for it to be ready */
    TGLVideoStatePlaying,
    TGLVideoStatePaused
};

extern NSString *const TGLVideoPlayerDidChangeNotification;     /* state, current message or download progress changed */
extern NSString *const TGLVideoPlayerTickNotification;          /* the position moved (4 times a second while playing) */
extern NSString *const TGLVideoPlayerFailedNotification;        /* userInfo @"text": a message for the user (already localized) */

@interface TGLVideoPlayer : NSObject
+ (TGLVideoPlayer *)sharedPlayer;
+ (NSString *)keyForPeer:(TGLPeer *)peer messageID:(int32_t)messageID;
/* Launch: removes what a crash or a kill left in tmp (the temporary file of the fallback path). */
+ (void)removeTemporaryFiles;
@property (nonatomic, readonly, copy) NSString *currentKey;
@property (nonatomic, readonly, strong) AVPlayer *player;       /* nil when idle or still downloading */
@property (nonatomic, readonly) BOOL currentIsRound;
- (TGLVideoState)stateForKey:(NSString *)key;
/* Download progress 0..1 of the current message while Downloading; -1 = size unknown or not downloading. */
- (float)downloadFractionForKey:(NSString *)key;
/* YES when this device was found unable to play the message (probe or decoder said no): the bubble shows it. */
- (BOOL)isUnplayableKey:(NSString *)key;
- (NSTimeInterval)positionForKey:(NSString *)key;
- (NSTimeInterval)durationForKey:(NSString *)key;
/* What a tap on the bubble does: start (download, check, play), cancel the download, pause or resume a round video. */
- (void)tapMessage:(TGLMessage *)message peer:(TGLPeer *)peer presenter:(UIViewController *)presenter;
/* The full-screen controls. */
- (void)togglePause;
- (void)seekToFraction:(float)fraction;
- (void)stop;
- (void)stopForPeer:(TGLPeer *)peer;          /* only when the current message belongs to this chat */
@end
