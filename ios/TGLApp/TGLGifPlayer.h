/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLGifPlayer: animates the GIFs of chats, ONE at a time. Main thread API.
 *
 * Two kinds: a silent MP4 goes to AVPlayer (hardware decoder; audio tracks, if a sender put any, are left out, and the audio session
 * is never touched), a real image/gif is decoded frame by frame with ImageIO on its own queue, keeping a small window of downsampled
 * frames. The policy (who starts it, how many loops) is here; the views only draw what the player says.
 *   - A5 and later: the most visible GIF starts by itself once scrolling stops (setting, on by default) and loops.
 *   - 3GS and A4: a tap starts it, it plays three times and stops on the thumbnail; a tap stops it.
 * A voice message, a video or a call always wins: the GIF stops and does not start. Everything stops and is freed when the app
 * leaves the foreground, the chat is left, at logout and on a memory warning. */
#import <Foundation/Foundation.h>
#import <AVFoundation/AVFoundation.h>
#import <UIKit/UIKit.h>
#import "TGLChats.h"

typedef NS_ENUM(NSInteger, TGLGifState) { TGLGifStateIdle = 0, TGLGifStateLoading /* downloading or being prepared */, TGLGifStatePlaying };

extern NSString *const TGLGifDidChangeNotification;     /* state, current message or download progress */
extern NSString *const TGLGifFrameNotification;         /* a new frame of an image/gif */
extern NSString *const TGLGifFailedNotification;        /* userInfo @"text": a localized message for the user */

@interface TGLGifPlayer : NSObject
+ (TGLGifPlayer *)sharedPlayer;
+ (BOOL)autoplay;                                       /* the setting; its default depends on the device */
+ (void)setAutoplay:(BOOL)on;
@property (nonatomic, readonly, copy) NSString *currentKey;
@property (nonatomic, readonly, strong) AVPlayer *player;       /* a playing MP4, else nil */
@property (nonatomic, readonly, strong) UIImage *frame;         /* the current frame of a playing image/gif, else nil */
- (TGLGifState)stateForKey:(NSString *)key;
- (float)fractionForKey:(NSString *)key;                        /* download 0..1, -1 when not downloading */
- (BOOL)isUnplayableKey:(NSString *)key;
/* A tap on the bubble: start; while it loads, cancel; while it plays, open full screen (autoplaying devices) or stop. */
- (void)tapMessage:(TGLMessage *)message peer:(TGLPeer *)peer presenter:(UIViewController *)presenter;
/* Full screen (TGLGifViewController). */
- (void)openMessage:(TGLMessage *)message peer:(TGLPeer *)peer presenter:(UIViewController *)presenter;
/* Used by the full screen view: plays without a loop limit. */
- (void)playFullScreenMessage:(TGLMessage *)message peer:(TGLPeer *)peer;
/* The most visible GIF of a chat once scrolling stopped (nil: none). Does nothing unless autoplay is on. */
- (void)autoplayMessage:(TGLMessage *)message peer:(TGLPeer *)peer;
/* The messages now on screen: one that was stopped or finished may start by itself again after it has left the screen. */
- (void)noteVisibleKeys:(NSSet *)keys;
- (BOOL)holdsTemporaryFile;                              /* a file of its own in tmp may be in use (TGLStorage) */
- (void)stop;
- (void)stopForPeer:(TGLPeer *)peer;
@end
