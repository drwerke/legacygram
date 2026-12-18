/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLKeepAlive: what lets iOS 6 wake the app when Telegram sends something while the app is in background.
 *
 * HOW iOS 6 DOES IT. With UIBackgroundModes "voip" in Info.plist, a TCP socket whose CFStreams carry
 * kCFStreamNetworkServiceTypeVoIP is watched by the system while the app is suspended: incoming data on it resumes the app for
 * about ten seconds. -[UIApplication setKeepAliveTimeout:handler:] (at least 600 s) wakes it periodically as well.
 *
 * OUR SOCKET IS A PLAIN BSD SOCKET (core/tgl_transport.c). The core hands its fd to us through tgl_client_config.on_socket;
 * we wrap it in a CFStream pair (CFStreamCreatePairWithSocket), tag both streams as VoIP and open them. That is all the
 * system needs.
 *
 * WHO READS. Only the client thread, with recv() on the fd, exactly as before. These streams NEVER read: we never call
 * CFReadStreamRead / CFWriteStreamWrite, there is no TLS on them (a TLS stream would read ahead), and
 * kCFStreamPropertyShouldCloseNativeSocket is false, so they never close the fd either: the core closes it, exactly once, right
 * after on_socket(up = 0) returned, and we have torn the streams down by then (socketDown is synchronous). If a future iOS did
 * consume bytes, MTProto's own checks (msg_key, length, ids) would fail and the client would reconnect: a safe failure.
 *
 * WHY A RUN LOOP AT ALL, AND WHY THE MAIN ONE. A CFStream only does its work (including what the system watches) while it is
 * scheduled on a run loop. The pair is scheduled on the MAIN run loop (common modes). The first version used a private thread;
 * it was dropped because the main run loop is the one iOS certainly resumes first when it wakes a VoIP app, Apple's VoIP
 * material schedules the streams there, and a second run loop is one more thing that could stay asleep. The price: socketUp,
 * socketDown, setWatching and rearm are called by the client thread and run on the main thread synchronously (dispatch_sync).
 * That cannot deadlock as long as the main thread never waits for the client thread, which it does not (it only takes the
 * client's short locks, and the client does not hold them while it calls us). The read stream gets an event client only while
 * "watching" (the app is in background); the callback is used purely as a SIGNAL: it does not read, it removes itself at once
 * (no busy loop) and calls onData. The client thread then drains the socket with its own reads and calls -rearm.
 * REARM RECREATES THE PAIR on the same fd: since nobody ever reads these streams, CFNetwork could consider "bytes available"
 * already delivered and never signal again; a fresh pair has no such memory. The fd stays open (ShouldCloseNativeSocket NO).
 * BYTES ALREADY WAITING when we arm are not necessarily signalled either: -bytesWaiting peeks at the kernel buffer (MSG_PEEK,
 * consumes nothing) so that the client never goes to sleep with data in the socket.
 *
 * WHAT CANNOT WORK. After the user kills the app from the task switcher iOS does not wake it any more; after a restart nothing
 * runs before the first unlock and the first launch by the user. There are no notifications in those states, no matter what.
 * (APNs would be needed, which a fake-signed app does not have.) */
#import <Foundation/Foundation.h>

@interface TGLKeepAlive : NSObject
+ (TGLKeepAlive *)shared;

/* Called on the main thread: bytes, end of stream or an error on the watched socket. Must be quick and must not block. */
@property (nonatomic, copy) void (^onData)(void);
/* Called on the main thread when the network became reachable again or the interface changed (Wi-Fi <-> cellular). */
@property (nonatomic, copy) void (^onNetwork)(void);

/* YES while a VoIP-tagged, open stream pair exists for the current socket. Any thread. */
@property (atomic, readonly) BOOL active;

/* Client thread, from on_socket. Both are synchronous: when socketDown returns the streams are closed and released, so the
 * caller may close the fd. A failure leaves `active` NO (the caller then falls back to disconnecting in background). */
- (void)socketUp:(int)fd;
- (void)socketDown:(int)fd;

/* YES: arm the signal (background). NO: no events at all (foreground). Synchronous, any thread. */
- (void)setWatching:(BOOL)watching;
/* Closes the stream pair but keeps the socket and `active` YES (the wake budget is spent: no more wakes by data for now). The
 * next -rearm opens a fresh pair. Any thread, synchronous. */
- (void)park;
/* After the signal fired and the socket was drained: new stream pair on the same fd, armed again (only if watching). */
- (void)rearm;

/* Peeks at the socket: YES when bytes (or the end of the stream) are waiting in the kernel. Consumes nothing. Any thread. */
- (BOOL)bytesWaiting;
/* YES: streams are scheduled on the main run loop (always, since this version). For the diagnostics. */
@property (nonatomic, readonly) BOOL usesMainRunLoop;

/* Starts the network watcher (idempotent), main thread. */
- (void)startReachability;
@end
