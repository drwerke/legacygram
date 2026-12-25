/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLClient: Objective-C facade over the blocking C client (core/tgl_client.h).
 *
 * One dedicated NSThread owns the C client; every core call happens there. The public API is meant for the
 * MAIN THREAD only: commands are queued, executed in order, and their completion blocks are always called on the
 * main thread, exactly once (with an error when the connection is lost or interrupted before an answer).
 * Between commands the thread polls the connection so updates and keep-alive work. Connection state is
 * published through notifications. Nothing here logs phone numbers, codes or passwords. */
#import <Foundation/Foundation.h>
@class TGLOutVideo, TGLOutFile;

extern NSString *const TGLClientErrorDomain;
extern NSString *const TGLClientRPCMessageKey;                 /* userInfo: raw rpc_error text, e.g. PHONE_CODE_INVALID */

/* Error codes: the core's negative codes (TGL_ERR_*) plus these. */
enum {
    TGLClientErrorNotConfigured = -100,   /* no api_id / api_hash yet (see TGLApiKeys.h) */
    TGLClientErrorOffline = -101,         /* app in background / client stopped */
    TGLClientErrorInternal = -102,        /* client could not be created (schema missing, ...) */
    TGLClientErrorBookNotReady = -103,    /* address book: not logged in, or the saved state is not restored yet */
    TGLClientErrorKeysNotSaved = -105,    /* the api_id / api_hash could not be written to the Keychain: nothing changed */
    TGLClientErrorBookNoKey = -104,       /* address book: the cache key is not available, so nothing is uploaded (undo info) */
    TGLClientErrorRPC = -8,
    TGLClientErrorInterrupted = -20,
    TGLClientErrorKeyRejected = -21,
    TGLClientErrorLoggedOut = -22,
    TGLClientErrorUnsupported = -23
};

/* Posted on the main thread. */
extern NSString *const TGLClientConnectionDidChangeNotification;   /* connectionState or dc changed */
extern NSString *const TGLClientLoginDidChangeNotification;        /* loginInfo changed */
extern NSString *const TGLClientLoggedOutNotification;             /* server invalidated the session (TGL_ERR_LOGGED_OUT) */
extern NSString *const TGLClientKeyRejectedNotification;           /* transport said "unknown key"; unauthenticated, ask the user */
/* The user switched server (see -switchToTestServer:). Posted AFTER everything of the old server was dropped (snapshots, images,
 * address book info, loginInfo = nil, connection Idle): screens of the old server must go away, and the root screen starts again
 * with -connectWithCompletion:. */
extern NSString *const TGLClientEnvironmentDidChangeNotification;
/* The api_id / api_hash pair is missing, or became usable (keysState changed). Posted on the main thread. */
extern NSString *const TGLClientKeysStateDidChangeNotification;
/* Telegram does not accept the pair in use (API_ID_INVALID, CONNECTION_API_ID_INVALID, API_ID_PUBLISHED_FLOOD). The login is
 * kept; the root screen opens the keys screen. userInfo: TGLClientKeysFloodKey = NSNumber BOOL (the pair is banned for flooding). */
extern NSString *const TGLClientKeysRejectedNotification;
extern NSString *const TGLClientKeysFloodKey;

/* Whether the client has a pair to work with. */
typedef NS_ENUM(NSInteger, TGLKeysState) {
    TGLKeysStateUnknown = 0,      /* the client thread has not looked yet (the first milliseconds of a launch) */
    TGLKeysStateWaiting,          /* the Keychain cannot be read now (locked after a reboot): retried by itself, never ask the user */
    TGLKeysStateNeeded,           /* no pair anywhere: the first screen must ask for it before anything connects */
    TGLKeysStateReady
};

typedef NS_ENUM(NSInteger, TGLConnectionState) {
    TGLConnectionStateIdle = 0,       /* connect not requested yet */
    TGLConnectionStateConnecting,
    TGLConnectionStateConnected,
    TGLConnectionStateWaiting,        /* network error: retrying with backoff */
    TGLConnectionStateSuspended,      /* application in background */
    TGLConnectionStateBlocked         /* key rejected: waiting for the user's decision */
};

typedef NS_ENUM(NSInteger, TGLLoginState) {
    TGLLoginStatePhone = 0,
    TGLLoginStateCode,
    TGLLoginStatePassword,
    TGLLoginStateSignUp,
    TGLLoginStateReady
};

typedef NS_ENUM(NSInteger, TGLCodeType) {
    TGLCodeTypeApp = 0, TGLCodeTypeSMS, TGLCodeTypeCall, TGLCodeTypeFlashCall, TGLCodeTypeMissedCall,
    TGLCodeTypeEmail, TGLCodeTypeFragment, TGLCodeTypeWord
};

/* Immutable snapshot of the login state. Never contains the code or the password. */
struct tgl_chats;

@interface TGLLoginInfo : NSObject
@property (nonatomic, readonly) TGLLoginState state;
@property (nonatomic, readonly, copy) NSString *phone;            /* digits only */
@property (nonatomic, readonly) TGLCodeType codeType;
@property (nonatomic, readonly) NSInteger codeLength;             /* 0 = unknown */
@property (nonatomic, readonly, copy) NSString *codeHint;
@property (nonatomic, readonly) NSInteger nextTypeAvailable;
@property (nonatomic, readonly) NSInteger resendTimeout;          /* seconds, 0 = none */
@property (nonatomic, readonly, copy) NSString *passwordHint;
@property (nonatomic, readonly) int64_t userID;
@property (nonatomic, readonly, copy) NSString *firstName, *lastName, *username, *userPhone;
@end

typedef void (^TGLClientCompletion)(TGLLoginInfo *info, NSError *error);

/* Chat commands, used by TGLChats only. Local ones (Open, Close, Send, Discard) never wait for the network and run before
 * queued network ones, in their own order; they also run while the app is in background. The others fail at once with a
 * network error when there is no connection (the client reconnects by itself) and with TGLClientErrorOffline in background.
 * Open/LoadOlder/MarkRead/Send carry the peer and the generation of the open chat; a command for a chat that is no longer
 * open completes with TGLClientErrorInterrupted. */
typedef NS_ENUM(NSInteger, TGLChatOp) {
    TGLChatOpLoadDialogs, TGLChatOpOpen, TGLChatOpClose, TGLChatOpLoadOlder, TGLChatOpMarkRead,
    TGLChatOpSend, TGLChatOpRetry, TGLChatOpDiscard,
    TGLChatOpVoiceListened,        /* network: localID = server id of the voice message of the given chat */
    TGLChatOpLoadArchive           /* network: next page of the archive (folder 1) */
};
typedef void (^TGLChatOpCompletion)(NSError *error);

/* Contact commands (network): load the list, add by phone number, delete, resolve @username. Add and resolve report the
 * peer (type 0 = not found) through TGLChatPeerCompletion; the others use TGLChatOpCompletion. Same offline rules as chat
 * commands. Used by TGLChats only. */
typedef NS_ENUM(NSInteger, TGLContactOp) { TGLContactOpLoad, TGLContactOpAdd, TGLContactOpDelete, TGLContactOpResolve };
typedef void (^TGLChatPeerCompletion)(NSInteger peerType, int64_t peerID, NSError *error);

/* Message actions and profile commands, used by TGLChats only. They are never queued while offline: without a connection they
 * fail at once with a network error (the client reconnects by itself), and the action is never repeated by the client: a lost
 * answer to a forward is reported as an error and the user decides. The peer and the message ids identify the targets (never a
 * table index), so a list that changed meanwhile cannot redirect the action. TGLActionProfileLocal needs no network: it
 * reports what the store knows. The result of the profile commands is a TGLProfile (TGLChats.h), else nil. */
typedef NS_ENUM(NSInteger, TGLActionOp) {
    TGLActionEdit, TGLActionDelete, TGLActionForward, TGLActionProfileLocal, TGLActionProfileLoad, TGLActionProfilePhotos,
    TGLActionMute,
    TGLActionArchive,              /* flag = YES: move the peer to the archive, NO: back to the list */
    TGLActionSharedLocal,          /* TGLShared.h: seconds = TGLSharedOp, targetType = list; no network */
    TGLActionShared,               /* the same, counters and pages from the server; flag = an older page */
    TGLActionSeen,                 /* TGLSeen.h: targetID = message id (0 = only the limits) */
    TGLActionGroups,               /* TGLGroups.h: messageIDs = one request dictionary */
    TGLActionGroupsLocal,          /* the same, no network */
    TGLActionReactLocal,           /* TGLRich.h: seconds = TGLReactOp, targetID = message id, text = emoji; no network */
    TGLActionReact,                /* the same, from the server */
    TGLActionBot                   /* TGLBots.h: seconds = TGLBotOp, targetID = message id, targetType = argument */
};
typedef void (^TGLActionCompletion)(id result, NSError *error);

/* Call commands (TGLCalls only). Fire and forget: the answer is the call snapshot that TGLCalls receives. Without a connection the
 * start fails at once and the snapshot says so (cause Network); nothing is queued for later. */
typedef NS_ENUM(NSInteger, TGLCallCommand) { TGLCallCmdStart, TGLCallCmdAccept, TGLCallCmdHangup, TGLCallCmdMute, TGLCallCmdBattery,
                                       TGLCallCmdLogLoad,     /* the call log (Calls tab): flag = YES the next older page, NO the newest page */
                                       TGLCallCmdLogDelete,   /* userID = the id of the log entry's message */
                                       TGLCallCmdVideo };     /* flag = camera on, userID = the turn in degrees the other side must apply */

@interface TGLClient : NSObject
+ (TGLClient *)sharedClient;
/* The video engine of the calls (a tgl_video *, core/tgl_video.h) while the block runs; not called when there is none. Any thread: it
 * cannot be freed while the block runs. */
- (void)withCallVideo:(void (^)(void *video))block;
/* Main thread. userID is used by Start (flag: a video call) and Accept (flag: answer with video), flag by Mute (muted) and Battery (our battery is low: told to the peer in MediaState). */
- (void)callCommand:(TGLCallCommand)command userID:(int64_t)userID flag:(BOOL)flag;

@property (nonatomic, readonly) BOOL configured;                  /* YES once keysState is Ready */
@property (nonatomic, readonly) TGLKeysState keysState;           /* main thread */

/* Saves a new api_id / api_hash pair (Keychain, through TGLApiKeys) and starts using it in place: the authorization keys and the
 * login stay valid, the connection is closed and made again with initConnection carrying the new pair, for both servers, for
 * the picture connections and for DC migrations. Works also when no client existed yet (first launch). The text is validated
 * by TGLApiKeys first (completion with an error otherwise, before anything changes). Main thread; completion on the main thread
 * exactly once; the hash is wiped from the queue after use. */
- (void)setAPIID:(NSInteger)apiID hash:(NSString *)hash completion:(void (^)(NSError *error))completion;
/* "Reset": forgets the saved pair and goes back to the built-in one. Only when TGLApiKeys says hasEmbedded. */
- (void)useBuiltInKeysWithCompletion:(void (^)(NSError *error))completion;

/* The server in use: YES = Telegram's test servers, NO = the public ones. Main thread. It changes only inside
 * -switchToTestServer:. The stored choice (NSUserDefaults) decides at launch; without one, a logged-in test session of an older
 * install keeps the test server, everything else starts on the public one. */
@property (nonatomic, readonly) BOOL testServer;
/* Main thread. Bumps with every switch: work that started in an earlier generation must not touch the screens. */
@property (nonatomic, readonly) NSUInteger environmentGeneration;
/* The server chosen for this launch. Any thread. */
+ (BOOL)launchTestServer;
@property (nonatomic, readonly) TGLConnectionState connectionState;
@property (nonatomic, readonly) NSInteger dc;                     /* 0 until connected; test DCs are reported as 1..3 */
@property (nonatomic, readonly, strong) TGLLoginInfo *loginInfo;  /* latest published snapshot, nil before the first connect */

/* Switches server in place, without quitting and without logging out: each server keeps its own login, keys, cache, pictures
 * and address book state. Main thread. Everything of the old server is dropped at once on the main thread (and commands that
 * were waiting complete with TGLClientErrorInterrupted); the client thread then closes the old connections, frees the old
 * state and starts again for the other server, not connected. The caller (the root screen) reacts to
 * TGLClientEnvironmentDidChangeNotification and calls -connectWithCompletion:. */
- (void)switchToTestServer:(BOOL)test;

/* Starts (or confirms) the connection. Completes after the first attempt; on network errors the client keeps
 * retrying by itself (1, 2, 4 .. 30 s) and reports through the notifications. Also the way to answer
 * "key rejected" with "try again". */
- (void)connectWithCompletion:(TGLClientCompletion)completion;
- (void)sendCode:(NSString *)phoneDigits completion:(TGLClientCompletion)completion;
- (void)resendCodeWithCompletion:(TGLClientCompletion)completion;
- (void)signInWithCode:(NSString *)code completion:(TGLClientCompletion)completion;
- (void)checkPassword:(NSString *)password completion:(TGLClientCompletion)completion;
- (void)signUpWithFirstName:(NSString *)first lastName:(NSString *)last completion:(TGLClientCompletion)completion;
- (void)cancelWithCompletion:(TGLClientCompletion)completion;
- (void)logOutWithCompletion:(TGLClientCompletion)completion;
/* Forgets local keys and state without telling the server. Only after explicit user confirmation. */
- (void)resetWithCompletion:(TGLClientCompletion)completion;

- (void)chatOp:(TGLChatOp)op peerType:(NSInteger)peerType peerID:(int64_t)peerID generation:(NSUInteger)generation
         text:(NSString *)text localID:(int64_t)localID completion:(TGLChatOpCompletion)completion;

/* A recorded voice message for the open chat (a local command like Send: it runs at once, also in background, and queues the upload).
 * `ogg` is wiped after the core copied it. The upload then proceeds on the client thread, ONE step per loop turn, so that messages,
 * notifications and other commands are never starved; it carries on while the app is in the active phase of the background and
 * otherwise waits for the foreground; a lost connection resumes it; the random id never changes (no duplicates). */
- (void)sendVoice:(NSMutableData *)ogg durationMs:(NSInteger)durationMs waveform:(NSData *)wave replyTo:(int32_t)replyTo ttl:(NSInteger)ttl
        peerType:(NSInteger)peerType peerID:(int64_t)peerID generation:(NSUInteger)generation;

/* A text message for the open chat that answers message replyTo of that chat (0: no reply): a local command like Send; the reply is kept
 * by the pending message (also across a restart) and goes out as inputReplyToMessage on every try. */
- (void)sendText:(NSString *)text replyTo:(int32_t)replyTo peerType:(NSInteger)peerType peerID:(int64_t)peerID generation:(NSUInteger)generation;

/* A prepared photo (JPEG without metadata from TGLPhotoPrep) for the open chat, same pipeline as sendVoice: pending at once, uploaded
 * one step per loop turn (continues in the active phase of the background, otherwise resumes in the foreground), the same random id
 * on every retry. `jpeg` is wiped after the core copied it. caption: may be empty, at most 1024 characters. */
- (void)sendPhoto:(NSMutableData *)jpeg caption:(NSString *)caption replyTo:(int32_t)replyTo ttl:(NSInteger)ttl peerType:(NSInteger)peerType
          peerID:(int64_t)peerID generation:(NSUInteger)generation;
/* Prepared TGLAlbumItems for the open chat, sent as one album (a lone item as an ordinary photo or video). All become pending or
 * none does; the items are the client's from here. */
- (void)sendAlbum:(NSArray *)items caption:(NSString *)caption replyTo:(int32_t)replyTo peerType:(NSInteger)peerType
           peerID:(int64_t)peerID generation:(NSUInteger)generation completion:(TGLChatOpCompletion)completion;
/* A file sent as it is, to any chat (it need not be open). A local command; the file is the client's from here, whatever happens.
 * completion: an error when it could not even become a pending message. */
- (void)sendFile:(TGLOutFile *)file caption:(NSString *)caption replyTo:(int32_t)replyTo peerType:(NSInteger)peerType
          peerID:(int64_t)peerID completion:(TGLChatOpCompletion)completion;
- (void)sendVideo:(TGLOutVideo *)video caption:(NSString *)caption replyTo:(int32_t)replyTo ttl:(NSInteger)ttl peerType:(NSInteger)peerType
          peerID:(int64_t)peerID generation:(NSUInteger)generation;

/* ---- stickers ---- */
typedef NS_ENUM(NSInteger, TGLStickerOp) {
    TGLStickerOpCached,                  /* what is already known (memory and the sealed file), no network */
    TGLStickerOpSets, TGLStickerOpRecent, TGLStickerOpFaved,         /* one request each, so messages go in between */
    TGLStickerOpSet,                     /* the contents of set setID */
    TGLStickerOpResolve,                 /* the set of the sticker message messageID of the open chat */
    TGLStickerOpInstall                  /* setID + accessHash, as TGLStickerOpResolve returned them */
};
/* completion (main thread): a TGLStickerLibrary (TGLStickers.h), nil on error. */
- (void)stickerOp:(TGLStickerOp)op setID:(int64_t)setID accessHash:(int64_t)accessHash messageID:(int32_t)messageID
         peerType:(NSInteger)peerType peerID:(int64_t)peerID completion:(TGLActionCompletion)completion;
/* A sticker of the library for the open chat: a local command like Send (pending at once, same random id on every retry).
 * completion: only says whether it could be queued. */
- (void)sendSticker:(int64_t)docID replyTo:(int32_t)replyTo peerType:(NSInteger)peerType peerID:(int64_t)peerID
         generation:(NSUInteger)generation completion:(TGLActionCompletion)completion;

/* peer: the chat of the messages (Edit, Delete, Forward) or the profile owner. messageIDs: NSNumbers. text: the new text (Edit).
 * target: the chat to forward into. flag: Delete for everyone / Photos: the next page. seconds: Mute (0 unmute, -1 forever). */
- (void)actionOp:(TGLActionOp)op peerType:(NSInteger)peerType peerID:(int64_t)peerID messageIDs:(NSArray *)ids text:(NSString *)text
      targetType:(NSInteger)targetType targetID:(int64_t)targetID flag:(BOOL)flag seconds:(NSInteger)seconds
      completion:(TGLActionCompletion)completion;

/* arg1: phone digits (Add) or username (Resolve); arg2/arg3: first and last name (Add); userID: Delete. */
- (void)contactOp:(TGLContactOp)op arg1:(NSString *)arg1 arg2:(NSString *)arg2 arg3:(NSString *)arg3 userID:(int64_t)userID
       completion:(TGLChatPeerCompletion)completion;

/* Address book commands, used by TGLBook only; local (they never wait for the network, the steps run on the client thread
 * between other work, see TGLClient.m). entries: NSArray of @[phone, first, last] NSStrings. Completion on the main thread:
 * the number of numbers that will be uploaded (0 = everything was already up to date). Nothing is sent before the user's
 * tap: these are only called after it, or for the silent daily re-sync once the user turned the sync on. */
typedef void (^TGLBookPrepareCompletion)(NSError *error, NSInteger toSend);
- (void)bookPrepareEntries:(NSArray *)entries forgetUnmatched:(BOOL)forget completion:(TGLBookPrepareCompletion)completion;
/* Stops a prepared sync (a pending delete keeps going). */
- (void)bookCancel;
/* Starts or continues deleting what was uploaded; reset = also erase saved numbers of non-users (all devices and apps). */
- (void)bookDeleteResetSaved:(BOOL)reset completion:(TGLChatOpCompletion)completion;

/* NO while the network is known to be unavailable (waiting between attempts, or key rejected): screens then show an
 * explanation instead of a spinner for content that cannot arrive. */
@property (nonatomic, readonly) BOOL networkPossible;

/* Background: interrupts and disconnects; completion (main thread) runs when the socket is closed. */
- (void)suspendWithCompletion:(void (^)(void))completion;
/* Background with a live connection (notifications). keep = YES: instead of disconnecting, the client finishes its suspend work
 * (saves the cache), tells the server the connection must survive ~15 minutes of silence, marks the socket for iOS (VoIP, see
 * TGLKeepAlive.h) and stays connected; the completion (main thread, exactly once) runs when that is done. If staying connected is
 * not possible (not logged in, streams could not be created, no connection) it does exactly what suspendWithCompletion: does.
 * keep = NO is the same as suspendWithCompletion:. -resume undoes both. */
- (void)enterBackgroundKeepingConnection:(BOOL)keep completion:(void (^)(void))completion;
/* Same, plus the ACTIVE PHASE: until `deadline` (NSDate timeIntervalSinceReferenceDate; <= 0 or too near = none) the client thread
 * keeps serving the connection (blocking polls of 1 s, events posted at once, ping delay 900 s) with the VoIP watcher NOT armed;
 * only then it sends a last ping, arms the watcher and the completion runs (the app delegate ends its UIBackgroundTask there).
 * Works without the watcher: then only the 10-minute keep-alive timer follows the active phase. */
- (void)enterBackgroundKeepingConnection:(BOOL)keep activeUntil:(NSTimeInterval)deadline completion:(void (^)(void))completion;
/* Main thread, from the expiration handler of the background task: end the active phase now (the thread arms and finishes). */
- (void)endActivePhaseExpired;
/* YES between a successful enterBackgroundKeepingConnection: and -resume. Main thread. */
@property (nonatomic, readonly) BOOL keepsConnectionInBackground;

typedef NS_ENUM(NSInteger, TGLWakeReason) { TGLWakeData = 1, TGLWakeTimer = 2, TGLWakeNetwork = 4 };
/* Main thread. The app was woken in background: reason says why. The client checks the connection (reconnecting with its
 * normal backoff if it died), pumps what arrived for a bounded time (about 2 s, 20 s at most), posts events, saves, re-arms the
 * wake-up, and then calls the completion (main thread, exactly once, at once when nothing has to be done). The caller holds a
 * UIBackgroundTask for exactly that long and ends it in the completion. Never loops: one call, one bounded piece of work. */
- (void)wakeInBackground:(TGLWakeReason)reason completion:(void (^)(void))completion;
/* Same, for a wake with a wake budget (see core/tgl_wakebudget.h). newWake: this call is a fresh resume by iOS (counted in the
 * budget); other calls join a wake that is already running. taskEnd: absolute time (reference date) by which the wake's
 * background task must be over, 15 s before iOS takes it away. When the budget is spent the client may keep serving the
 * connection (awake, no extra wakes) until then; it tells the main thread through wakeExtendHandler. */
- (void)wakeInBackground:(TGLWakeReason)reason newWake:(BOOL)isNew taskEnd:(NSTimeInterval)taskEnd completion:(void (^)(void))completion;
/* Main thread: the client wants the wake's watchdog moved to (at most) `until`; the delegate clamps it to the task's own end. */
@property (nonatomic, copy) void (^wakeExtendHandler)(NSTimeInterval until);
/* Main thread. YES: a call lives while the app is in background (it needs a background task until the audio runs). NO: that call is
 * over and the app is still in background: enter the background again, with a new task. */
@property (nonatomic, copy) void (^callBackgroundHandler)(BOOL begins);
/* Any thread: the background task of the running wake is over. */
- (void)wakeTaskEnded;
/* Wake budget, for the diagnostics. Any thread. wakesInWindow: wake-ups in the last 300 s. */
- (NSUInteger)wakesInWindow;
/* Set by the app delegate (main thread): the system woke us (data on the watched socket, or the network changed while in
 * background). The handler starts a background task and calls -wakeInBackground:completion:. */
@property (nonatomic, copy) void (^wakeHandler)(TGLWakeReason reason);
/* Foreground: reconnects automatically if connect was requested. */
- (void)resume;

/* Runs `work` on the client thread against the chat store (for TGLMore). local: needs no network, also runs offline and in the
 * background; else the rules of the other network commands. The result of `work` is a TGL_ERR_* code. completion may be nil. */
/* TGLChats: opens the chat of generation `generation` with `work` (a thread) instead of tgl_chats_open. */
- (void)openThreadWork:(int (^)(struct tgl_chats *chats))work generation:(NSUInteger)generation completion:(TGLChatOpCompletion)completion;
- (void)storeLocal:(BOOL)local work:(int (^)(struct tgl_chats *chats))work completion:(TGLChatOpCompletion)completion;
@end
