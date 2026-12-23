/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCalls: the main-thread side of one-to-one calls. It owns what the user sees and hears around a call (the call screen, the ring
 * tone, the local notification while the app is in the background) and sends the user's decisions to the client thread, where the
 * C call manager (core/tgl_callmgr.h) lives. The client thread publishes an immutable TGLCallSnapshot whenever the call changes;
 * this class reacts to it. Main thread only.
 *
 * The voice itself lives in the C core (tgl_callaudio) and in TGLCallAudio (the audio session and the voice-processing unit). This class
 * also looks after what the device does around a call: the proximity sensor (screen off at the ear), the idle timer (no auto-lock while the
 * call screen is up), the battery state sent to the peer, interruptions and route changes, and the green banner over the status bar that
 * brings the call screen back. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

typedef NS_ENUM(NSInteger, TGLCallPhase) {            /* same numbers as tgl_cm_phase */
    TGLCallPhaseIdle = 0, TGLCallPhaseCalling, TGLCallPhaseRingingOut, TGLCallPhaseRingingIn, TGLCallPhaseConnecting, TGLCallPhaseActive,
    TGLCallPhaseEnded
};
typedef NS_ENUM(NSInteger, TGLCallEnd) {              /* same numbers as tgl_cm_end */
    TGLCallEndNone = 0, TGLCallEndLocalHangup, TGLCallEndDeclined, TGLCallEndRemoteHangup, TGLCallEndMissed, TGLCallEndBusy,
    TGLCallEndFailed, TGLCallEndUnsupported, TGLCallEndPrivacy, TGLCallEndNetwork, TGLCallEndNoMedia
};

typedef NS_ENUM(NSInteger, TGLCallNet) { TGLCallNetConnecting, TGLCallNetConnected, TGLCallNetReconnecting, TGLCallNetFailed, TGLCallNetWeak };

/* One row of the Calls tab. */
@interface TGLCallLogEntry : NSObject
@property (nonatomic, readonly) int32_t messageID;
@property (nonatomic, readonly, strong) NSDate *date;
@property (nonatomic, readonly) NSInteger duration;                  /* seconds talked, 0 when it did not connect */
@property (nonatomic, readonly) int64_t userID, photoID;
@property (nonatomic, readonly, copy) NSString *name, *initials;
@property (nonatomic, readonly) BOOL outgoing, missed;               /* missed: incoming and not answered */
@end

@interface TGLCallSnapshot : NSObject
@property (nonatomic, readonly) TGLCallPhase phase;
@property (nonatomic, readonly) BOOL outgoing, muted, peerMuted, lowBattery, peerLowBattery;
@property (nonatomic, readonly) int64_t peerID, photoID, callID;
@property (nonatomic, readonly, copy) NSString *name, *initials;     /* "" when the user is not known (the screen shows "Unknown") */
@property (nonatomic, readonly, copy) NSArray *emoji;                /* four NSStrings once the key is known, else nil */
@property (nonatomic, readonly) TGLCallEnd cause;                    /* Ended */
@property (nonatomic, readonly) NSInteger duration;                  /* seconds of conversation at `published` (Active, Ended) */
@property (nonatomic, readonly, strong) NSDate *published;
@property (nonatomic, readonly) TGLCallNet net;                      /* real state of the voice path (Connecting, Active) */
@property (nonatomic, readonly) BOOL video;                          /* the call was placed as a video call */
@property (nonatomic, readonly) BOOL camera, peerCamera;             /* our camera is on; the other side said its camera is on */
@property (nonatomic, readonly) NSUInteger revision;
@end

extern NSString *const TGLCallDidChangeNotification;
extern NSString *const TGLCallLogDidChangeNotification;              /* the call log or the missed-calls count changed */                 /* object: the TGLCalls; read -current */

@interface TGLCalls : NSObject
+ (TGLCalls *)shared;
/* The call being shown (including a few seconds of "ended"), nil when there is none. */
@property (nonatomic, readonly, strong) TGLCallSnapshot *current;
/* YES while a call exists that is not over: the microphone and the audio session belong to it (the voice recorder refuses to start). */
@property (nonatomic, readonly) BOOL inCall;
/* A private chat with a person who can be called (not ourselves, not a bot, not a deleted account) while logged in. */
- (BOOL)canCallPeer:(TGLPeer *)peer;
/* Starts an outgoing call and shows the call screen at once. Ignored while another call exists (its screen is brought back). */
- (void)startCallToPeer:(TGLPeer *)peer;
- (void)startVideoCallToPeer:(TGLPeer *)peer;            /* the same with our camera on from the start */
- (void)acceptWithVideo;
@property (nonatomic, assign) BOOL cameraOn;             /* during a call: turn our picture on or off */
@property (nonatomic, readonly) BOOL canSwitchCamera;    /* two cameras */
- (void)switchCamera;
@property (nonatomic, readonly, strong) UIView *localPreview;   /* what our camera sees, nil while it is off */
/* The picture of the other side is there, and the governor's "video off". Both false without video. */
@property (nonatomic, readonly) BOOL remoteVideo, videoOff, videoOffCameraOnly;
@property (nonatomic, readonly) BOOL videoPaused;        /* bad network: video waits and comes back by itself */
- (void)accept;
- (void)hangup;                              /* decline while ringing, cancel while calling, hang up otherwise */
- (void)setMuted:(BOOL)muted;
/* Loudspeaker instead of the earpiece (the earpiece is the default at the start of every call). Headphones and Bluetooth win by themselves. */
@property (nonatomic, assign) BOOL speakerOn;
/* YES while the call is held by an interruption (a GSM call, an alarm): the microphone is off and the peer was told. */
@property (nonatomic, readonly) BOOL onHold;
/* The banner over the status bar ("Touch to return to call") is for the app delegate's rotation callbacks. */
- (void)interfaceOrientationChanged;
/* Leaves the call screen without ending the call: the green banner over the status bar brings it back. */
- (void)minimize;
/* The app delegate: a tapped local notification of a call (YES = it was one) and the lifecycle. */
- (BOOL)handleLocalNotification:(UILocalNotification *)notification;
/* TGLNotifier cancels every local notification when the chats are read: the ring of a call that still rings is put back. */
- (void)localNotificationsWereCancelled;
- (void)applicationDidBecomeActive;
- (void)applicationDidEnterBackground;
/* ---- the call log (Calls tab) ----
 * Loaded with messages.search over all chats. Newest first. Main thread. */
@property (nonatomic, readonly, copy) NSArray *log;                  /* TGLCallLogEntry */
@property (nonatomic, readonly) BOOL logLoaded, logComplete;
/* Incoming calls missed since the Calls tab was last open (the badge). */
@property (nonatomic, readonly) NSInteger missedUnseen;
- (void)reloadLog;                                                   /* the newest page replaces the list */
- (void)loadMoreLog;
- (void)deleteLogEntry:(TGLCallLogEntry *)entry;                     /* for us only */
- (void)markLogSeen;                                                 /* the tab was opened: the badge goes */
/* A small telephone receiver, engraved as in iOS 6 bars, for bars and buttons (alpha mask drawn in code, no asset). */
+ (UIImage *)receiverGlyphWithSize:(CGFloat)points color:(UIColor *)color;
+ (UIImage *)cameraGlyphWithSize:(CGFloat)points color:(UIColor *)color;       /* the video call button */
@end
