/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLClient.m: the dedicated client thread and its state machine.
 *
 * Design (this avoids the "start requested while stopping" class of bugs): the thread is created once and never
 * stopped. All start/stop intent is plain state: `_foreground` and the command queue (guarded by `_cond`), and
 * `_wantConnected`/`_connected`/`_blocked`/backoff (thread-only). The loop looks at that state every time it wakes,
 * so a request can never be lost, only acted upon late.
 *
 *   - foreground, command queued   -> run it (connecting first if needed)
 *   - foreground, want connection  -> connect (with backoff) or poll in short slices
 *   - background                   -> fail queued commands, disconnect, report to suspend waiters
 *
 * Every command completes exactly once on the main thread: with the result, or with an error when the call was
 * interrupted, the network failed, or the app is in background.
 *
 * Chats: the C chat store (core/tgl_chats.h) is created after the client and lives on this thread too. After every
 * command and poll slice the loop (1) performs unsent messages, (2) syncs what is stale, (3) publishes new immutable
 * snapshots to the main thread. Local chat commands (open, close, send_begin, discard) run before queued network ones,
 * also in background, so a typed message appears at once and is never lost; it is sent when the connection is back.
 *
 * Launch: the stored login is read at once (tgl_client_restore) and the encrypted cache (TGLCache) is imported, so a
 * logged-in user sees the last chats before any connection exists. The cache is saved when the store changed (5 s after
 * the last change, at most every 15 s) and always on suspend, before the suspend waiters are released.
 *
 * Servers: the public servers or Telegram's test servers, chosen at runtime (-switchToTestServer:). A switch is a request
 * (`_pendingTest`, guarded by _cond) that the thread honours before anything else: it fails the commands of the old server,
 * saves, closes, frees media, book, chats and client in that order, and builds everything again for the other server.
 * Generations keep the two worlds apart: the main thread bumps `_envGen` at the call and drops every state publication of the
 * thread that still carries the old `_threadEnv` (completions are never dropped: each command completes exactly once). */
#import "TGLClient.h"
#import "TGLCallsInternal.h"
#import "TGLCallAudio.h"
#include "tgl_callmgr.h"
#include "tgl_callaudio.h"
#include "tgl_call_emoji.h"
#import "TGLErrorText.h"
#import "TGLApiKeys.h"
#import "TGLKeychain.h"
#import "TGLCache.h"
#import "TGLBook.h"
#import "TGLChatsInternal.h"
#import "TGLImagesInternal.h"
#import "TGLImages.h"
#import "TGLDiagnostics.h"
#import "TGLKeepAlive.h"
#import "TGLNotifier.h"
#import "TGLNotifySettings.h"
#import <UIKit/UIKit.h>
#include "tgl_client.h"
#include "tgl_common.h"
#include "tgl_chats.h"
#include "tgl_media.h"
#include "tgl_voice.h"
#include "tgl_book.h"
#include "tgl_wakebudget.h"
#include "tgl_cache.h"
#include <stdlib.h>
#include <string.h>

/* The api_id / api_hash pair is resolved by TGLApiKeys (Keychain, then the optional TGLSecrets.h of a personal build). This file
 * never keeps a copy of the hash: every use reads it into a local buffer that is wiped right after tgl_client_new. */
/* The server is chosen at runtime. An old TGLSecrets.h may still define TGL_USE_TEST_DC: it is ignored on purpose. */

NSString *const TGLClientErrorDomain = @"org.legacygram.client";
NSString *const TGLClientRPCMessageKey = @"TGLRPCMessage";
NSString *const TGLClientConnectionDidChangeNotification = @"TGLClientConnectionDidChange";
NSString *const TGLClientLoginDidChangeNotification = @"TGLClientLoginDidChange";
NSString *const TGLClientLoggedOutNotification = @"TGLClientLoggedOut";
NSString *const TGLClientKeyRejectedNotification = @"TGLClientKeyRejected";
NSString *const TGLClientEnvironmentDidChangeNotification = @"TGLClientEnvironmentDidChange";
NSString *const TGLClientKeysStateDidChangeNotification = @"TGLClientKeysStateDidChange";
NSString *const TGLClientKeysRejectedNotification = @"TGLClientKeysRejected";
NSString *const TGLClientKeysFloodKey = @"TGLKeysFlood";

static NSString *const kTGLServerDefaultsKey = @"org.legacygram.server";     /* "public" or "test" */

/* The server for this launch (see TGLClient.h). Runs once. */
static BOOL TGLResolveLaunchTest(void)
{
    NSUserDefaults *d = [NSUserDefaults standardUserDefaults];
    NSString *v = [d stringForKey:kTGLServerDefaultsKey];
    tgl_storage st;
    int t, p;
    if ([v isEqualToString:@"test"]) return YES;
    if ([v isEqualToString:@"public"]) return NO;
    st = [TGLKeychain storage];
    t = tgl_client_stored_login(&st, 1);
    p = tgl_client_stored_login(&st, 0);
    /* An install made before the choice existed ran on the test server only: it must not look logged out after the update. An
     * unreadable Keychain (-1) counts as "maybe there": nothing is stored then, the next launch decides again. */
    if (t != 0 && p != 1) {
        if (t == 1) {
            NSString *old = [TGLImages directoryForTest:NO], *neu = [TGLImages directoryForTest:YES];
            NSFileManager *fm = [NSFileManager defaultManager];
            [d setObject:@"test" forKey:kTGLServerDefaultsKey];
            [d synchronize];
            /* Its picture folder was the shared one: it becomes the test folder (a cache, so nothing is lost if this fails). */
            if (old && neu && [fm fileExistsAtPath:old] && ![fm fileExistsAtPath:neu]) (void)[fm moveItemAtPath:old toPath:neu error:NULL];
        }
        return YES;
    }
    /* Decided with a readable Keychain: remember it. After a reboot iOS starts us in background before the first unlock, when the
     * Keychain cannot be read, and that must not look like an old test install. */
    if (t >= 0 && p >= 0) {
        [d setObject:@"public" forKey:kTGLServerDefaultsKey];
        [d synchronize];
    }
    return NO;
}

#define TGL_POLL_SLICE_MS 200      /* a queued command waits at most this long */
#define TGL_BACKOFF_MAX_S 30

static void TGLOnUpdate(void *ctx, const tgl_value *update);
static void TGLOnSocket(void *ctx, int fd, int up);

/* Copies a C string into an NSString inside the client thread; never nil. */
static NSString *TGLStr(const char *s)
{
    NSString *r = s ? [NSString stringWithUTF8String:s] : nil;
    return r ? r : @"";
}

/* NUL-terminated UTF-8 copy of a secret, so that it can be wiped after use. */
static NSMutableData *TGLSecretCString(NSString *s)
{
    const char *u = [(s ? s : @"") UTF8String];
    size_t n = u ? strlen(u) : 0;
    NSMutableData *d = [NSMutableData dataWithLength:n + 1];
    if (n) memcpy([d mutableBytes], u, n);
    return d;
}
static void TGLWipeData(NSMutableData *d)
{
    if ([d length]) tgl_wipe([d mutableBytes], [d length]);
}

/* ------------------------------------------------------------------------------------------------------ */
@interface TGLLoginInfo ()
+ (TGLLoginInfo *)infoFromCore:(const tgl_login_info *)i;
@end

@implementation TGLLoginInfo
@synthesize state = _state, phone = _phone, codeType = _codeType, codeLength = _codeLength, codeHint = _codeHint,
    nextTypeAvailable = _nextTypeAvailable, resendTimeout = _resendTimeout, passwordHint = _passwordHint,
    userID = _userID, firstName = _firstName, lastName = _lastName, username = _username, userPhone = _userPhone;

+ (TGLLoginInfo *)infoFromCore:(const tgl_login_info *)i
{
    TGLLoginInfo *r = [[TGLLoginInfo alloc] init];
    switch (i->state) {
    case TGL_LOGIN_CODE:     r->_state = TGLLoginStateCode; break;
    case TGL_LOGIN_PASSWORD: r->_state = TGLLoginStatePassword; break;
    case TGL_LOGIN_SIGNUP:   r->_state = TGLLoginStateSignUp; break;
    case TGL_LOGIN_READY:    r->_state = TGLLoginStateReady; break;
    default:                 r->_state = TGLLoginStatePhone; break;
    }
    r->_phone = TGLStr(i->phone);
    r->_codeType = (TGLCodeType)i->code_type;
    r->_codeLength = i->code_length;
    r->_codeHint = TGLStr(i->code_hint);
    r->_nextTypeAvailable = i->next_type_available;
    r->_resendTimeout = i->resend_timeout;
    r->_passwordHint = TGLStr(i->password_hint);
    r->_userID = i->user_id;
    r->_firstName = TGLStr(i->first_name);
    r->_lastName = TGLStr(i->last_name);
    r->_username = TGLStr(i->username);
    r->_userPhone = TGLStr(i->user_phone);
    return r;
}
@end

/* ------------------------------------------------------------------------------------------------------ */
typedef NS_ENUM(NSInteger, TGLCommandKind) {
    TGLCmdConnect, TGLCmdSendCode, TGLCmdResend, TGLCmdSignIn, TGLCmdPassword, TGLCmdSignUp,
    TGLCmdCancel, TGLCmdLogOut, TGLCmdReset, TGLCmdSetKeys,
    TGLCmdChatLoadDialogs, TGLCmdChatOpen, TGLCmdChatClose, TGLCmdChatLoadOlder, TGLCmdChatMarkRead,
    TGLCmdChatSend, TGLCmdChatRetry, TGLCmdChatDiscard, TGLCmdChatSendVoice, TGLCmdChatSendPhoto, TGLCmdChatVoiceListened,
    TGLCmdContactsLoad, TGLCmdContactAdd, TGLCmdContactDelete, TGLCmdContactResolve,
    TGLCmdActEdit, TGLCmdActDelete, TGLCmdActForward, TGLCmdProfileLocal, TGLCmdProfileLoad, TGLCmdProfilePhotos, TGLCmdActMute,
    TGLCmdChatLoadArchive, TGLCmdActArchive,
    TGLCmdBookPrepare, TGLCmdBookCancel, TGLCmdBookDelete
};

@interface TGLClientCommand : NSObject
@property (nonatomic) TGLCommandKind kind;
@property (nonatomic, copy) NSString *arg1, *arg2, *arg3;        /* may be secrets: cleared after use */
@property (nonatomic, copy) TGLClientCompletion completion;
/* chat commands */
@property (nonatomic, copy) TGLChatOpCompletion chatCompletion;
@property (nonatomic, copy) TGLChatPeerCompletion peerCompletion;
@property (nonatomic, copy) TGLActionCompletion actionCompletion;
@property (nonatomic, strong) id actionResult;
@property (nonatomic, strong) NSMutableData *blob;              /* voice message: the OGG file; photo: the JPEG; wiped after use */
@property (nonatomic, copy) NSData *blob2;                       /* voice message: the packed waveform */
@property (nonatomic) NSInteger targetType, seconds;
@property (nonatomic) int64_t targetID;
@property (nonatomic) NSInteger resultType;
@property (nonatomic) int64_t resultID;
@property (nonatomic) NSInteger peerType;
@property (nonatomic) int64_t peerID, localID;
@property (nonatomic) NSUInteger generation;
@property (nonatomic) NSUInteger env;                           /* environment generation when it was queued (main thread) */
/* address book commands */
@property (nonatomic, copy) NSArray *entries;                    /* names and numbers: cleared after use */
@property (nonatomic) BOOL flag;
@property (nonatomic, copy) TGLBookPrepareCompletion bookCompletion;
- (BOOL)isBook;
- (BOOL)isChat;
- (BOOL)isLocal;               /* chat command that never needs the network */
@end
@implementation TGLClientCommand
@synthesize blob, blob2, actionCompletion, actionResult, targetType, seconds, targetID;
@synthesize kind, arg1, arg2, arg3, completion, chatCompletion, peerCompletion, resultType, resultID, peerType, peerID, localID, generation, env;
@synthesize entries, flag, bookCompletion;
- (BOOL)isBook { return kind >= TGLCmdBookPrepare; }
- (BOOL)isChat { return kind >= TGLCmdChatLoadDialogs && kind < TGLCmdBookPrepare; }
/* Book commands only touch the in-memory book (no network), so they also run in background, in order. */
- (BOOL)isLocal { return kind == TGLCmdSetKeys || kind == TGLCmdProfileLocal || kind == TGLCmdChatOpen || kind == TGLCmdChatClose || kind == TGLCmdChatSend || kind == TGLCmdChatSendVoice || kind == TGLCmdChatSendPhoto || kind == TGLCmdChatDiscard || [self isBook]; }
@end

/* The recorded speech (or the picture) of a media command: zeroed as soon as nobody needs it any more (the core keeps its own copy once begun). */
static void TGLWipeBlob(TGLClientCommand *c)
{
    if ([c.blob length]) memset([c.blob mutableBytes], 0, [c.blob length]);
    c.blob = nil;
    c.blob2 = nil;
}

typedef NS_ENUM(NSInteger, TGLLoopAction) {
    TGLActNone = 0, TGLActRun, TGLActConnect, TGLActPoll, TGLActDisconnect, TGLActFail, TGLActMarkSuspended, TGLActMarkIdle,
    TGLActBoot, TGLActSaveCache, TGLActMedia, TGLActSwitch,
    TGLActBgEnter, TGLActBgLeave, TGLActBgWake, TGLActBgServe, TGLActNetwork, TGLActHook
};

/* ------------------------------------------------------------------------------------------------------ */
@implementation TGLClient {
    /* shared, guarded by _cond */
    NSCondition *_cond;
    NSMutableArray *_queue;
    NSMutableArray *_suspendWaiters;
    BOOL _foreground;
    /* Background with a live connection (guarded by _cond). _keepBackground: the app asked to stay connected; _bgEnterRequested:
     * the thread must still prepare it; _wakeRequested/_wakeReasons/_wakeWaiters: a bounded piece of work after a wake-up;
     * _networkHint: the network changed; _hookRefresh: settings changed, the socket may need (or no longer need) its watcher. */
    BOOL _keepBackground, _bgEnterRequested, _wakeRequested, _networkHint, _hookRefresh;
    NSInteger _wakeReasons;
    NSMutableArray *_wakeWaiters;
    /* Active phase (guarded by _cond): the app asked to keep serving the connection until _serveUntil (reference date), and
     * _serveStop ends it early (expiration handler, foreground). */
    NSTimeInterval _serveUntil;
    BOOL _serveStop, _serveExpired;
    tgl_client *_c;
    int _pendingSwitch;                      /* 0 none, 1 public, 2 test; guarded by _cond */
    NSUInteger _pendingGen;
    /* client thread only */
    BOOL _keysWaiting;                       /* the Keychain could not be read to find the api pair: setUpClient is retried by the boot timer */
    BOOL _pubKeysValid;
    TGLKeysState _pubKeys;
    BOOL _bgActive;                          /* background connection prepared: serving, or sleeping on the watched socket */
    BOOL _serving;                           /* the active phase is running: this thread polls, the watcher is NOT armed */
    NSTimeInterval _serveBegan;
    BOOL _pingNow;                           /* foreground: verify the link at the next slice (network change) */
    BOOL _wantConnected, _connected, _blocked;
    NSTimeInterval _nextAttempt;
    int _backoff;
    TGLConnectionState _pubState;
    NSInteger _pubDC;
    BOOL _testEnv;                           /* the server the thread's client talks to */
    NSUInteger _threadEnv;                   /* generation of that world; stamps every state publication */
    int64_t _pubSelfPhoto;
    BOOL _forceSelf;
    NSError *_initError;
    tgl_chats *_chats;
    int64_t _callDiagAt;
    size_t _callLogSent;                     /* how many rows of the store's call log the UI already has */                     /* last time the call counters went to TGLDiagnostics */
    tgl_callaudio *_callaudio;               /* the voice of a call: network layer (ICE, DTLS, SRTP), Opus, jitter buffer; plugged into _callmgr, freed AFTER it */
    BOOL _callAudioOn;                       /* the audio unit was started for the current call */
    tgl_callmgr *_callmgr;                   /* one call at a time; borrows c through the rpc adapter, so it is freed before the client */
    NSMutableArray *_callInbox;              /* guarded by _cond: NSDictionary {k: TGLCallCommand, u: user id, f: flag} from the main thread */
    unsigned _callPubRev;
    BOOL _callPubAny;
    tgl_book *_book;                         /* address book sync; same lifetime as _chats (freed and rebuilt on a server switch) */
    BOOL _bookRestored, _bookActive, _bookRunIsDelete;
    unsigned _bookSavedRev;
    NSTimeInterval _bookRetryAt;
    int _bookBackoff;
    tgl_book_progress _bookPubProgress;
    BOOL _bookPubActive, _bookPubReady, _bookPubValid;
    tgl_media *_media;                       /* photo downloads; borrows c and _chats, so it is freed first on a server switch */
    NSMutableArray *_mediaInbox;             /* guarded by _cond: TGLMediaJob (submit) or NSString (cancel) */
    NSMutableArray *_mediaWaiting;           /* client thread: jobs not yet handed to tgl_media, best priority first */
    NSMutableDictionary *_mediaTasks, *_mediaByID;
    NSTimeInterval _mediaRetryAt;
    int _mediaBackoff;
    TGLChatsBuilder *_builder;
    NSMutableArray *_unsent;                 /* local ids of PENDING messages not yet performed (text, and voice uploaded in steps) */
    NSTimeInterval _unsentRetryAt;           /* after a network error or an interruption: not before this time */
    BOOL _unsentTurn;                        /* the previous loop turn did a send step: the pictures get this one */
    BOOL _forceDialogs, _forceMessages;
    unsigned _pubDialogsRev, _pubMessagesRev, _pubContactsRev;
    int _pubDialogsFlags, _pubMessagesFlags, _pubContactsFlags;
    BOOL _forceContacts, _forceInfo, _contactsStale;
    NSTimeInterval _contactsRetryAt;
    int _contactsBackoff;
    unsigned _pubInfoDialogsRev, _pubInfoContactsRev;
    int _pubInfoFlags;
    /* launch and cache (client thread only) */
    TGLCache *_cache;
    BOOL _restored, _cacheDone, _bootPending;
    int _bootTries;
    NSTimeInterval _bootRetryAt;
    BOOL _cacheDirty;
    unsigned _cacheSeenRev;
    NSTimeInterval _cacheLastChange, _cacheDirtySince, _cacheLastSave;
    NSUInteger _threadGen;                   /* generation of the open chat, set by the open/close commands */
    NSTimeInterval _syncRetryAt;
    int _syncBackoff;
    /* main thread only */
    TGLConnectionState _connectionState;
    NSInteger _dc;
    TGLLoginInfo *_loginInfo;
    NSThread *_thread;
    BOOL _mainTest;
    NSUInteger _envGen;
    TGLKeysState _keysState;                 /* published by the thread; Waiting until it says otherwise */
    BOOL _keepsBackground;
    void (^_wakeHandler)(TGLWakeReason);
    void (^_wakeExtendHandler)(NSTimeInterval);
    /* Wake budget (guarded by _cond): wake times for the sliding 300 s window, and the end of the running wake's task. */
    tgl_wb _wb;
    NSTimeInterval _wakeTaskEnd;
}

@synthesize connectionState = _connectionState, dc = _dc, loginInfo = _loginInfo, environmentGeneration = _envGen;
@synthesize keepsConnectionInBackground = _keepsBackground, wakeHandler = _wakeHandler, wakeExtendHandler = _wakeExtendHandler, keysState = _keysState;

+ (TGLClient *)sharedClient
{
    static TGLClient *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ shared = [[TGLClient alloc] init]; });
    return shared;
}

- (id)init
{
    self = [super init];
    if (self) {
        _cond = [[NSCondition alloc] init];
        _queue = [NSMutableArray array];
        _suspendWaiters = [NSMutableArray array];
        _wakeWaiters = [NSMutableArray array];
        tgl_wb_init(&_wb);
        _unsent = [NSMutableArray array];
        _mediaInbox = [NSMutableArray array];
        _callInbox = [NSMutableArray array];
        _mediaWaiting = [NSMutableArray array];
        _mediaTasks = [NSMutableDictionary dictionary];
        _mediaByID = [NSMutableDictionary dictionary];
        _builder = [[TGLChatsBuilder alloc] init];
        _forceDialogs = YES;
        _forceMessages = YES;
        _forceContacts = YES;
        _forceInfo = YES;
        _foreground = YES;
        _pubState = TGLConnectionStateIdle;
        _mainTest = [TGLClient launchTestServer];
        _testEnv = _mainTest;
        _forceSelf = YES;
        _thread = [[NSThread alloc] initWithTarget:self selector:@selector(threadMain) object:nil];
        [_thread setName:@"org.legacygram.client"];
        [_thread setStackSize:1024 * 1024];     /* big-number crypto in the handshake */
        [_thread start];
        [self connectWakeSignals];
    }
    return self;
}

- (BOOL)networkPossible
{
    return _connectionState != TGLConnectionStateWaiting && _connectionState != TGLConnectionStateBlocked;
}

- (BOOL)configured { return _keysState == TGLKeysStateReady; }
- (BOOL)testServer { return _mainTest; }

+ (BOOL)launchTestServer
{
    static BOOL test;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ test = TGLResolveLaunchTest(); });
    return test;
}

/* ---- public API (main thread) --------------------------------------------------------------------------- */

/* Main thread. The command belongs to the server in use now: a later switch fails it, a switch that was asked for earlier
 * leaves it alone. */
- (void)push:(TGLClientCommand *)cmd
{
    cmd.env = _envGen;
    [_cond lock];
    [_queue addObject:cmd];
    [_cond broadcast];
    [_cond unlock];
}

- (void)enqueue:(TGLCommandKind)kind arg1:(NSString *)a1 arg2:(NSString *)a2 completion:(TGLClientCompletion)completion
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = kind;
    cmd.arg1 = a1;
    cmd.arg2 = a2;
    cmd.completion = completion;
    [self push:cmd];
}

- (void)chatOp:(TGLChatOp)op peerType:(NSInteger)peerType peerID:(int64_t)peerID generation:(NSUInteger)generation
         text:(NSString *)text localID:(int64_t)localID completion:(TGLChatOpCompletion)completion
{
    static const TGLCommandKind kinds[] = {
        TGLCmdChatLoadDialogs, TGLCmdChatOpen, TGLCmdChatClose, TGLCmdChatLoadOlder, TGLCmdChatMarkRead,
        TGLCmdChatSend, TGLCmdChatRetry, TGLCmdChatDiscard, TGLCmdChatVoiceListened, TGLCmdChatLoadArchive
    };
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = kinds[op];
    cmd.arg1 = text;                           /* message text: cleared after use, never logged */
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.generation = generation;
    cmd.localID = localID;
    cmd.chatCompletion = completion;
    [self push:cmd];
}

- (void)sendText:(NSString *)text replyTo:(int32_t)replyTo peerType:(NSInteger)peerType peerID:(int64_t)peerID generation:(NSUInteger)generation
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdChatSend;
    cmd.arg1 = text;                           /* message text: cleared after use, never logged */
    cmd.targetID = replyTo;                    /* the message answered (0 = none) */
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.generation = generation;
    [self push:cmd];
}

- (void)sendVoice:(NSMutableData *)ogg durationMs:(NSInteger)durationMs waveform:(NSData *)wave replyTo:(int32_t)replyTo
        peerType:(NSInteger)peerType peerID:(int64_t)peerID generation:(NSUInteger)generation
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdChatSendVoice;
    cmd.targetID = replyTo;
    cmd.blob = ogg;                            /* the user's speech: wiped after use, never logged */
    cmd.blob2 = wave;
    cmd.seconds = durationMs;
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.generation = generation;
    [self push:cmd];
}

- (void)sendPhoto:(NSMutableData *)jpeg caption:(NSString *)caption replyTo:(int32_t)replyTo peerType:(NSInteger)peerType
          peerID:(int64_t)peerID generation:(NSUInteger)generation
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdChatSendPhoto;
    cmd.targetID = replyTo;
    cmd.blob = jpeg;                           /* the user's picture: wiped after use, never logged */
    cmd.arg1 = caption;                        /* cleared after use, never logged */
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.generation = generation;
    [self push:cmd];
}

- (void)actionOp:(TGLActionOp)op peerType:(NSInteger)peerType peerID:(int64_t)peerID messageIDs:(NSArray *)ids text:(NSString *)text
      targetType:(NSInteger)targetType targetID:(int64_t)targetID flag:(BOOL)flag seconds:(NSInteger)seconds
      completion:(TGLActionCompletion)completion
{
    static const TGLCommandKind kinds[] = {
        TGLCmdActEdit, TGLCmdActDelete, TGLCmdActForward, TGLCmdProfileLocal, TGLCmdProfileLoad, TGLCmdProfilePhotos, TGLCmdActMute,
        TGLCmdActArchive
    };
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = kinds[op];
    cmd.arg1 = text;                           /* message text: cleared after use, never logged */
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.entries = ids;
    cmd.targetType = targetType;
    cmd.targetID = targetID;
    cmd.flag = flag;
    cmd.seconds = seconds;
    cmd.actionCompletion = completion;
    [self push:cmd];
}

- (void)contactOp:(TGLContactOp)op arg1:(NSString *)arg1 arg2:(NSString *)arg2 arg3:(NSString *)arg3 userID:(int64_t)userID
       completion:(TGLChatPeerCompletion)completion
{
    static const TGLCommandKind kinds[] = { TGLCmdContactsLoad, TGLCmdContactAdd, TGLCmdContactDelete, TGLCmdContactResolve };
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = kinds[op];
    cmd.arg1 = arg1;
    cmd.arg2 = arg2;
    cmd.arg3 = arg3;
    cmd.localID = userID;
    cmd.peerCompletion = completion;
    [self push:cmd];
}

- (void)connectWithCompletion:(TGLClientCompletion)c { [self enqueue:TGLCmdConnect arg1:nil arg2:nil completion:c]; }
- (void)sendCode:(NSString *)p completion:(TGLClientCompletion)c { [self enqueue:TGLCmdSendCode arg1:p arg2:nil completion:c]; }
- (void)resendCodeWithCompletion:(TGLClientCompletion)c { [self enqueue:TGLCmdResend arg1:nil arg2:nil completion:c]; }
- (void)signInWithCode:(NSString *)code completion:(TGLClientCompletion)c { [self enqueue:TGLCmdSignIn arg1:code arg2:nil completion:c]; }
- (void)checkPassword:(NSString *)pw completion:(TGLClientCompletion)c { [self enqueue:TGLCmdPassword arg1:pw arg2:nil completion:c]; }
- (void)signUpWithFirstName:(NSString *)f lastName:(NSString *)l completion:(TGLClientCompletion)c { [self enqueue:TGLCmdSignUp arg1:f arg2:l completion:c]; }
- (void)cancelWithCompletion:(TGLClientCompletion)c { [self enqueue:TGLCmdCancel arg1:nil arg2:nil completion:c]; }
- (void)logOutWithCompletion:(TGLClientCompletion)c { [self enqueue:TGLCmdLogOut arg1:nil arg2:nil completion:c]; }
- (void)resetWithCompletion:(TGLClientCompletion)c { [self enqueue:TGLCmdReset arg1:nil arg2:nil completion:c]; }

/* ---- the api_id / api_hash pair (main thread) ---- */

- (void)queueKeys:(int)apiID hash:(NSString *)hash completion:(void (^)(NSError *))completion
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdSetKeys;
    cmd.arg1 = hash;                           /* cleared by the thread after use */
    cmd.localID = apiID;
    cmd.completion = ^(TGLLoginInfo *info, NSError *error) { if (completion) completion(error); };
    [self push:cmd];
}

/* The Keychain is written first: whatever happens to the command (a server switch fails it), the next client creation and the
 * next launch read the same pair. */
- (void)setAPIID:(NSInteger)apiID hash:(NSString *)hash completion:(void (^)(NSError *))completion
{
    NSString *clean = [TGLApiKeys cleanedText:hash];
    NSMutableData *h = TGLSecretCString(clean);
    BOOL valid = apiID > 0 && apiID <= 2147483647 && tgl_api_pair_valid((int)apiID, (const char *)[h bytes]);
    BOOL saved = valid && [TGLApiKeys saveAPIID:(int)apiID hash:(const char *)[h bytes]];
    TGLWipeData(h);
    if (!valid || !saved) {
        NSError *e = [self simpleError:valid ? TGLClientErrorKeysNotSaved : TGLClientErrorNotConfigured];
        if (completion) dispatch_async(dispatch_get_main_queue(), ^{ completion(e); });
        return;
    }
    [self queueKeys:(int)apiID hash:clean completion:completion];
}

- (void)useBuiltInKeysWithCompletion:(void (^)(NSError *))completion
{
    char h[TGL_API_HASH_LEN + 1];
    int apiID = 0;
    NSString *hs = nil;
    NSError *e = nil;
    if (![TGLApiKeys hasEmbedded]) e = [self simpleError:TGLClientErrorNotConfigured];
    else if (![TGLApiKeys removeStored]) e = [self simpleError:TGLClientErrorKeysNotSaved];
    else if ([TGLApiKeys resolveAPIID:&apiID hash:h] != TGLApiKeySourceEmbedded) e = [self simpleError:TGLClientErrorKeysNotSaved];
    else hs = [NSString stringWithUTF8String:h];
    tgl_wipe(h, sizeof h);
    if (e) {
        if (completion) dispatch_async(dispatch_get_main_queue(), ^{ completion(e); });
        return;
    }
    [self queueKeys:apiID hash:hs completion:completion];
}

- (void)bookCommand:(TGLCommandKind)kind entries:(NSArray *)entries flag:(BOOL)flag
        bookCompletion:(TGLBookPrepareCompletion)bc chatCompletion:(TGLChatOpCompletion)cc
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = kind;
    cmd.entries = entries;
    cmd.flag = flag;
    cmd.bookCompletion = bc;
    cmd.chatCompletion = cc;
    [self push:cmd];
}

- (void)bookPrepareEntries:(NSArray *)entries forgetUnmatched:(BOOL)forget completion:(TGLBookPrepareCompletion)completion
{
    [self bookCommand:TGLCmdBookPrepare entries:entries flag:forget bookCompletion:completion chatCompletion:nil];
}

- (void)bookCancel { [self bookCommand:TGLCmdBookCancel entries:nil flag:NO bookCompletion:nil chatCompletion:nil]; }

- (void)bookDeleteResetSaved:(BOOL)reset completion:(TGLChatOpCompletion)completion
{
    [self bookCommand:TGLCmdBookDelete entries:nil flag:reset bookCompletion:nil chatCompletion:completion];
}

- (void)suspendWithCompletion:(void (^)(void))completion
{
    [self enterBackgroundKeepingConnection:NO completion:completion];
}

- (void)enterBackgroundKeepingConnection:(BOOL)keep completion:(void (^)(void))completion
{
    [self enterBackgroundKeepingConnection:keep activeUntil:0 completion:completion];
}

- (void)enterBackgroundKeepingConnection:(BOOL)keep activeUntil:(NSTimeInterval)deadline completion:(void (^)(void))completion
{
    [_cond lock];
    _foreground = NO;
    _keepBackground = keep;
    _bgEnterRequested = keep;
    _serveUntil = keep ? deadline : 0;
    _serveStop = NO;
    _serveExpired = NO;
    /* Without keep the connection is closed: interrupt inside the lock (the thread clears it only while _foreground is YES).
     * With keep NEVER interrupt: that would shut the very socket we want to keep. */
    if (_c && !keep) tgl_client_interrupt(_c);
    if (completion) [_suspendWaiters addObject:[completion copy]];
    [_cond broadcast];
    [_cond unlock];
}

- (void)resume
{
    [_cond lock];
    _foreground = YES;
    _keepBackground = NO;
    _bgEnterRequested = NO;
    _serveUntil = 0;
    _serveStop = YES;
    [_cond broadcast];
    [_cond unlock];
    _keepsBackground = NO;
}

- (void)endActivePhaseExpired
{
    [_cond lock];
    _serveStop = YES;
    _serveExpired = YES;
    [_cond broadcast];
    [_cond unlock];
}

- (void)wakeInBackground:(TGLWakeReason)reason completion:(void (^)(void))completion
{
    [self wakeInBackground:reason newWake:NO taskEnd:0 completion:completion];
}

- (void)wakeInBackground:(TGLWakeReason)reason newWake:(BOOL)isNew taskEnd:(NSTimeInterval)taskEnd completion:(void (^)(void))completion
{
    BOOL run;
    [_cond lock];
    run = _keepBackground && !_foreground;
    if (isNew) {
        /* Counted whatever the reason: iOS counts resumes, not causes. Counted even when there is nothing to do. */
        tgl_wb_record(&_wb, [NSDate timeIntervalSinceReferenceDate]);
        _wakeTaskEnd = taskEnd;
        [[TGLDiagnostics shared] setNumber:tgl_wb_count(&_wb, [NSDate timeIntervalSinceReferenceDate]) forKey:@"wb.window"];
    }
    if (run) {
        _wakeRequested = YES;
        _wakeReasons |= reason;
        if (completion) [_wakeWaiters addObject:[completion copy]];
        [_cond broadcast];
    }
    [_cond unlock];
    if (!run && completion) completion();                    /* nothing to do: the caller ends its background task */
}

- (NSUInteger)wakesInWindow
{
    NSUInteger n;
    [_cond lock];
    n = tgl_wb_count(&_wb, [NSDate timeIntervalSinceReferenceDate]);
    [_cond unlock];
    return n;
}

/* ---- wake signals (wake thread -> here) ---- */

- (void)connectWakeSignals
{
    __weak TGLClient *weak = self;
    [TGLKeepAlive shared].onData = ^{ [weak signalWake:TGLWakeData]; };
    [TGLKeepAlive shared].onNetwork = ^{ [weak signalWake:TGLWakeNetwork]; };
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(notifySettingsChanged)
                                                 name:TGLNotifySettingsDidChangeNotification object:nil];
}

/* Any thread. In background the app delegate decides about a background task; in foreground a network change only resets the
 * retry timer and checks the link. */
- (void)signalWake:(TGLWakeReason)reason
{
    BOOL bg;
    [_cond lock];
    bg = _keepBackground && !_foreground;
    if (reason == TGLWakeNetwork && !bg) _networkHint = YES;
    [_cond broadcast];
    [_cond unlock];
    if (!bg) return;
    dispatch_async(dispatch_get_main_queue(), ^{
        void (^h)(TGLWakeReason) = _wakeHandler;
        if (h) h(reason);
    });
}

- (void)notifySettingsChanged
{
    [_cond lock];
    _hookRefresh = YES;
    [_cond broadcast];
    [_cond unlock];
}

/* Main thread. Order matters: the world the screens see is reset first (so nothing of the old server can be shown or applied),
 * then the thread is asked to do the same with the C state. */
- (void)switchToTestServer:(BOOL)test
{
    if (test == _mainTest) return;
    _mainTest = test;
    _envGen++;
    [[NSUserDefaults standardUserDefaults] setObject:test ? @"test" : @"public" forKey:kTGLServerDefaultsKey];
    [[NSUserDefaults standardUserDefaults] synchronize];
    _connectionState = TGLConnectionStateIdle;
    _dc = 0;
    _loginInfo = nil;
    [TGLChats beginEnvironment:_envGen];            /* snapshots, open chat, own photo; later snapshots need the new generation */
    [TGLImages switchToTest:test];                  /* memory cache, requests, failures; the other disk folder */
    [TGLBook resetForEnvironment];
    [_cond lock];
    _pendingSwitch = test ? 2 : 1;
    _pendingGen = _envGen;
    if (_c) tgl_client_interrupt(_c);               /* a blocking call of the old server ends within a second */
    [_cond broadcast];
    [_cond unlock];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLClientEnvironmentDidChangeNotification object:self];
}

/* ---- publishing to the main thread ---------------------------------------------------------------------- */

/* Completions: always delivered, exactly once, whatever happened meanwhile. */
- (void)postMain:(void (^)(void))block { dispatch_async(dispatch_get_main_queue(), block); }

/* State publications (connection, login, notifications): dropped when the user switched server after they were made. */
- (void)postMainState:(void (^)(void))block
{
    NSUInteger gen = _threadEnv;
    dispatch_async(dispatch_get_main_queue(), ^{ if (gen == _envGen) block(); });
}

- (void)postNotification:(NSString *)name
{
    [self postMainState:^{ [[NSNotificationCenter defaultCenter] postNotificationName:name object:self]; }];
}

- (void)publishState:(TGLConnectionState)s
{
    NSInteger dc = 0;
    if (_c && s == TGLConnectionStateConnected) {
        dc = tgl_client_dc(_c);
        if (dc > 10000) dc -= 10000;           /* test DCs are 10000 + n */
    }
    if (s == _pubState && dc == _pubDC) return;
    _pubState = s;
    _pubDC = dc;
    [self postMainState:^{
        _connectionState = s;
        _dc = dc;
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLClientConnectionDidChangeNotification object:self];
    }];
}

- (TGLLoginInfo *)publishInfo
{
    TGLLoginInfo *info = nil;
    const tgl_login_info *li = _c ? tgl_login_get(_c) : NULL;
    if (li) info = [TGLLoginInfo infoFromCore:li];
    if (info) {
        [self postMainState:^{
            _loginInfo = info;
            [[NSNotificationCenter defaultCenter] postNotificationName:TGLClientLoginDidChangeNotification object:self];
        }];
    }
    return info;
}

- (void)complete:(TGLClientCompletion)block info:(TGLLoginInfo *)info error:(NSError *)err
{
    if (block) [self postMain:^{ block(info, err); }];
}

/* ---- thread --------------------------------------------------------------------------------------------- */

- (NSError *)simpleError:(NSInteger)code
{
    return [NSError errorWithDomain:TGLClientErrorDomain code:code userInfo:nil];
}

- (void)setUpClient
{
    char err[160] = "";
    NSString *path;
    NSData *schema;
    tgl_client_config cfg;
    tgl_client *c;
    NSString *lang;
    NSArray *langs;
    const char *model, *sys, *ver, *lc;

    char hash[TGL_API_HASH_LEN + 1];
    int apiID = 0;
    if (![self readKeys:&apiID hash:hash]) return;
    path = [[NSBundle mainBundle] pathForResource:@"api" ofType:@"tl"];
    schema = path ? [NSData dataWithContentsOfFile:path] : nil;
    if (![schema length]) {
        tgl_wipe(hash, sizeof hash);
        _initError = [self simpleError:TGLClientErrorInternal];
        return;
    }
    langs = [NSLocale preferredLanguages];
    lang = [langs count] ? [langs objectAtIndex:0] : @"en";
    if ([lang length] > 2 && [lang characterAtIndex:2] == '-') lang = [lang substringToIndex:2];
    model = [[[UIDevice currentDevice] model] UTF8String];
    sys = [[[UIDevice currentDevice] systemVersion] UTF8String];
    ver = [[[[NSBundle mainBundle] infoDictionary] objectForKey:@"CFBundleShortVersionString"] UTF8String];     /* "0.1.0" */
    lc = [lang UTF8String];

    memset(&cfg, 0, sizeof cfg);
    cfg.api_id = apiID;
    cfg.api_hash = hash;                       /* the core copies it */
    cfg.device_model = model ? model : "iOS";
    cfg.system_version = sys ? sys : "6.0";
    cfg.app_version = ver ? ver : "0.1.0";
    cfg.lang_code = lc ? lc : "en";
    cfg.test_env = _testEnv ? 1 : 0;
    cfg.storage = [TGLKeychain storage];
    cfg.on_update = TGLOnUpdate;
    cfg.on_socket = TGLOnSocket;               /* only the main connection: see -socketEvent:up: */
    cfg.cb_ctx = (__bridge void *)self;        /* the client is a singleton that is never released */
    c = tgl_client_new(&cfg, (const char *)[schema bytes], [schema length], err, sizeof err);
    tgl_wipe(hash, sizeof hash);
    cfg.api_hash = NULL;
    if (!c) {
        _initError = [self simpleError:TGLClientErrorInternal];
        return;
    }
    [_cond lock];
    _c = c;
    [_cond unlock];
    _chats = tgl_chats_new(c);                 /* NULL: chat commands fail with an internal error */
    _media = tgl_media_new(c, _chats);         /* NULL: pictures fail, nothing else is affected */
    _callmgr = tgl_callmgr_new(tgl_client_schema(c), TGLCallRpc, (__bridge void *)self);   /* NULL: calls are refused, nothing else is affected */
    if (_callmgr) {
        tgl_callaudio_opts aopt;
        tgl_callmedia media;
        memset(&aopt, 0, sizeof aopt);
        aopt.net.enable_ipv6 = 1;
        aopt.media_thread = 0;                       /* 0.2.0 ran the voice on its own thread and no call ever left "connecting" on the 3GS; back to the client thread, which ticks it every 10 ms (see docs/CALLS.md) */
        _callaudio = tgl_callaudio_new(&aopt);       /* NULL: the call is ended with "no voice" as before */
        if (_callaudio) { tgl_callaudio_media(_callaudio, &media); tgl_callmgr_set_media(_callmgr, &media); }
    }
    _book = _chats ? tgl_book_new(_chats) : NULL;   /* NULL: address book sync reports "not ready", nothing else is affected */
    _cache = [[TGLCache alloc] initWithStorage:cfg.storage testEnvironment:_testEnv];
    _bootTries = 0;
    [self publishKeys:TGLKeysStateReady];
    [self bootStep];
}

/* Reads the pair for a new client into the caller's buffer (wiped by the caller). NO: there is none to use; the state is
 * published, and an unreadable Keychain (locked after a reboot) is retried by the boot timer, never taken for "no keys". */
- (BOOL)readKeys:(int *)apiID hash:(char *)hash
{
    TGLApiKeySource src = [TGLApiKeys resolveAPIID:apiID hash:hash];
    _keysWaiting = NO;
    if (src == TGLApiKeySourceStored || src == TGLApiKeySourceEmbedded) return YES;
    tgl_wipe(hash, TGL_API_HASH_LEN + 1);
    if (src == TGLApiKeySourceUnavailable) {
        _keysWaiting = YES;
        [self publishKeys:TGLKeysStateWaiting];
        [self scheduleBoot];
    } else {
        [self publishKeys:TGLKeysStateNeeded];
    }
    return NO;
}

/* Thread: tells the main thread when the state changes (not for every client creation). */
- (void)publishKeys:(TGLKeysState)s
{
    if (_pubKeysValid && s == _pubKeys) return;
    _pubKeysValid = YES;
    _pubKeys = s;
    [self postMain:^{
        _keysState = s;
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLClientKeysStateDidChangeNotification object:self];
    }];
}

/* ---- launch: stored login and cache (client thread) ---------------------------------------------------- */

/* A persisted READY state is trustworthy even before the first connect: read it at once, show the main UI without
 * waiting, and import the cache so that the last chats are there. A failure (Keychain not readable yet) is never a
 * logout: it is retried. */
- (void)bootStep
{
    const tgl_login_info *li;
    _bootPending = NO;
    if (!_c) {
        if (_keysWaiting) [self setUpClient];         /* the Keychain may be readable now; setUpClient comes back here */
        return;
    }
    if (!_restored) {
        int rc = tgl_client_restore(_c);
        if (rc == TGL_ERR_NET) {                      /* secure storage not readable yet: never "logged out", ask again */
            [self scheduleBoot];
            return;
        }
        if (rc != TGL_OK) {                           /* corrupt state: the connect reports it; no cache without a login */
            _cacheDone = YES;
            return;
        }
        _restored = YES;
    }
    li = tgl_login_get(_c);
    if (li && li->state == TGL_LOGIN_READY) {
        [self publishInfo];
        if (!_cacheDone && _chats && _cache) {
            int r = [_cache loadInto:_chats userID:li->user_id];
            if (r < 0) {
                [self scheduleBoot];                  /* key not readable yet */
                return;
            }
            _cacheDone = YES;
            if (r > 0) {
                _cacheSeenRev = tgl_chats_cache_rev(_chats);
                _cacheDirty = NO;
                [self publishChats];                  /* the cached chats appear without any network */
            }
        }
        if (!_bookRestored && _cacheDone) {
            if ([self restoreBook] < 0) {             /* key not readable yet: the file stays, try again */
                [self scheduleBoot];
                return;
            }
            _bookRestored = YES;
            [self resumeBookDelete];
            [self publishBook];
        }
    } else {
        _cacheDone = YES;                             /* not logged in: nothing to load, and nothing may be left behind */
        [_cache deleteAll];
        [self clearBook];
        [TGLImages wipeAllForTest:_testEnv];
    }
}

- (void)scheduleBoot
{
    _bootTries++;
    if (_restored && _bootTries > 6) {                /* the cache is only a convenience: stop asking the Keychain */
        _cacheDone = YES;
        if (_bookRestored || !_book) return;          /* ...but the address book state is not: it must be read before any sync */
    }
    _bootPending = YES;
    _bootRetryAt = [NSDate timeIntervalSinceReferenceDate] + (_bootTries < 4 ? 1.5 : 5);
}

/* ---- cache saving (client thread) ---------------------------------------------------------------------- */

/* Notices that the store changed in a way worth saving (presence changes do not count: the core excludes them). */
- (void)noteCache
{
    unsigned rev;
    NSTimeInterval now;
    if (!_chats || !_cache || !_cacheDone || ![self isReady]) return;
    rev = tgl_chats_cache_rev(_chats);
    if (rev == _cacheSeenRev) return;
    _cacheSeenRev = rev;
    now = [NSDate timeIntervalSinceReferenceDate];
    _cacheLastChange = now;
    if (!_cacheDirty) {
        _cacheDirty = YES;
        _cacheDirtySince = now;
    }
}

/* When the next save is due, 0 if none. */
- (NSTimeInterval)cacheDue
{
    NSTimeInterval due;
    if (!_cacheDirty) return 0;
    due = _cacheLastChange + 5;
    if (_cacheDirtySince + 15 < due) due = _cacheDirtySince + 15;
    if (_cacheLastSave + 15 > due) due = _cacheLastSave + 15;
    return due;
}

- (void)saveCacheIfDirty
{
    const tgl_login_info *li;
    [self noteCache];
    if (!_cacheDirty || !_chats || !_cache || ![self isReady]) return;
    li = tgl_login_get(_c);
    _cacheLastSave = [NSDate timeIntervalSinceReferenceDate];
    if (li && [_cache saveFrom:_chats userID:li->user_id]) _cacheDirty = NO;
    /* else: stays dirty and is tried again after the minimum interval */
}

/* Fails a command that will never run (server switch). The completion is called once, with `err`. */
- (void)failCommand:(TGLClientCommand *)f error:(NSError *)e
{
    f.arg1 = nil; f.arg2 = nil; f.arg3 = nil; f.entries = nil;
    TGLWipeBlob(f);
    if ([f isBook]) {
        TGLBookPrepareCompletion bc = f.bookCompletion;
        TGLChatOpCompletion cc = f.chatCompletion;
        f.bookCompletion = nil;
        f.chatCompletion = nil;
        if (bc) [self postMain:^{ bc(e, 0); }];
        if (cc) [self postMain:^{ cc(e); }];
    } else if ([f isChat]) {
        [self completeChat:f error:e];
    } else {
        [self complete:f.completion info:nil error:e];
    }
}

/* Client thread state of one server: everything that must not survive into the other one. */
- (void)resetThreadState
{
    _wantConnected = _connected = _blocked = NO;
    _bgActive = NO;
    _serving = NO;
    _pingNow = NO;
    _nextAttempt = 0;
    _backoff = 0;
    _pubState = TGLConnectionStateIdle;
    _pubDC = 0;
    _initError = nil;
    _chats = NULL; _book = NULL; _media = NULL; _cache = nil; _callmgr = NULL; _callaudio = NULL; _callAudioOn = NO;
    _bookRestored = _bookActive = _bookRunIsDelete = NO;
    _bookSavedRev = 0;
    _bookRetryAt = 0;
    _bookBackoff = 0;
    memset(&_bookPubProgress, 0, sizeof _bookPubProgress);
    _bookPubActive = _bookPubReady = _bookPubValid = NO;
    [_mediaWaiting removeAllObjects];
    [_mediaTasks removeAllObjects];
    [_mediaByID removeAllObjects];
    _mediaRetryAt = 0;
    _mediaBackoff = 0;
    [_builder reset];
    [_unsent removeAllObjects];
    _forceDialogs = _forceMessages = _forceContacts = _forceInfo = _forceSelf = YES;
    _pubDialogsRev = _pubMessagesRev = _pubContactsRev = 0;
    _pubDialogsFlags = _pubMessagesFlags = _pubContactsFlags = 0;
    _pubInfoDialogsRev = _pubInfoContactsRev = 0;
    _pubInfoFlags = 0;
    _pubSelfPhoto = 0;
    _contactsStale = NO;
    _contactsRetryAt = 0;
    _contactsBackoff = 0;
    _restored = _cacheDone = _bootPending = NO;
    _bootTries = 0;
    _bootRetryAt = 0;
    _cacheDirty = NO;
    _cacheSeenRev = 0;
    _cacheLastChange = _cacheDirtySince = _cacheLastSave = 0;
    _syncRetryAt = 0;
    _syncBackoff = 0;
}

/* Leaves the old server and starts the other one, not connected. Client thread. Order (each step needs the previous ones
 * alive): fail the old commands and pictures; save the cache and the book state while their owners still exist; close the
 * sockets; free media (borrows client and store), book and store (borrow the client), then the client; set everything up again
 * and run the boot step. `_c` is cleared under the lock BEFORE the free, because -suspendWithCompletion: and the switch request
 * call tgl_client_interrupt on it under the same lock. */
- (void)performSwitchTest:(BOOL)test generation:(NSUInteger)gen
{
    NSMutableArray *old = [NSMutableArray array];
    tgl_client *dead;
    NSUInteger i;

    [_cond lock];
    for (i = [_queue count]; i-- > 0;) {                    /* commands queued after the request belong to the new server */
        TGLClientCommand *cmd = [_queue objectAtIndex:i];
        if (cmd.env != gen) {
            [old insertObject:cmd atIndex:0];
            [_queue removeObjectAtIndex:i];
        }
    }
    [_cond unlock];
    for (TGLClientCommand *f in old) [self failCommand:f error:[self simpleError:TGLClientErrorInterrupted]];
    [self mediaReset];                                      /* pictures wait for nothing now: Aborted, once */
    [self releaseWakeWaiters];

    [self saveCacheIfDirty];
    if (_book && tgl_book_rev(_book) != _bookSavedRev) (void)[self saveBook];
    [self closeConnection];

    [self callReset];
    if (_media) tgl_media_free(_media);
    if (_book) tgl_book_free(_book);
    if (_chats) tgl_chats_free(_chats);
    [_cond lock];
    dead = _c;
    _c = NULL;
    [_cond unlock];
    if (dead) tgl_client_free(dead);

    [self resetThreadState];
    _testEnv = test;
    _threadEnv = gen;
    [self setUpClient];
}

- (void)threadMain
{
    @autoreleasepool { [self setUpClient]; }
    for (;;) {
        @autoreleasepool {
            TGLClientCommand *cmd = nil;
            NSArray *failed = nil, *waiters = nil, *wakeWaiters = nil;
            NSInteger wakeReasons = 0;
            TGLLoopAction action = TGLActNone;
            NSTimeInterval now, due;
            BOOL inBackground = NO, switchTest = NO;
            NSUInteger switchGen = 0;

            [_cond lock];
            for (;;) {
                if (_pendingSwitch) {                       /* before anything else, foreground or not */
                    switchTest = _pendingSwitch == 2;
                    switchGen = _pendingGen;
                    _pendingSwitch = 0;
                    action = TGLActSwitch;
                    break;
                }
                if (_foreground || _callPubAny) {           /* a live call keeps the loop (and the connection) running with the app in the background: the audio mode keeps the process alive */
                    if (_bgActive) { action = TGLActBgLeave; break; }           /* back from a connected background */
                    if (_c) tgl_client_clear_interrupt(_c);
                    if (_networkHint) { _networkHint = NO; action = TGLActNetwork; break; }
                    if (_hookRefresh) { _hookRefresh = NO; action = TGLActHook; break; }
                    if ([_suspendWaiters count]) {          /* resumed before we got to close: nothing to wait for */
                        waiters = [_suspendWaiters copy];
                        [_suspendWaiters removeAllObjects];
                    }
                    if ([_queue count]) {
                        NSUInteger idx = [self nextCommandIndexLocked];
                        cmd = [_queue objectAtIndex:idx];
                        [_queue removeObjectAtIndex:idx];
                        action = TGLActRun;
                        break;
                    }
                    now = [NSDate timeIntervalSinceReferenceDate];
                    due = _bootPending ? _bootRetryAt : 0;
                    if (_bootPending && now >= _bootRetryAt) { action = TGLActBoot; break; }
                    if ([self cacheDue] > 0 && (due == 0 || [self cacheDue] < due)) due = [self cacheDue];
                    if ([self cacheDue] > 0 && now >= [self cacheDue]) { action = TGLActSaveCache; break; }
                    if ([_callInbox count]) { action = TGLActMedia; break; }     /* a call command: run it now (callStep is in the delivery) */
                    if (_wantConnected && _c && !_blocked) {
                        if (_connected) { action = TGLActPoll; break; }
                        if (now >= _nextAttempt) { action = TGLActConnect; break; }
                        if (waiters) break;
                        [_cond waitUntilDate:[NSDate dateWithTimeIntervalSinceReferenceDate:(due > 0 && due < _nextAttempt) ? due : _nextAttempt]];
                        continue;
                    }
                    if ([_mediaInbox count]) { action = TGLActMedia; break; }
                    if (_pubState == TGLConnectionStateSuspended && !_wantConnected) { action = TGLActMarkIdle; break; }
                    if (waiters) break;
                    if (due > 0) [_cond waitUntilDate:[NSDate dateWithTimeIntervalSinceReferenceDate:due]];
                    else [_cond wait];
                } else {
                    inBackground = YES;
                    if ([_queue count]) {
                        NSUInteger idx = [self nextCommandIndexLocked];
                        if ([(TGLClientCommand *)[_queue objectAtIndex:idx] isLocal]) {   /* needs no network: run it */
                            cmd = [_queue objectAtIndex:idx];
                            [_queue removeObjectAtIndex:idx];
                            action = TGLActRun;
                            break;
                        }
                        failed = [_queue copy];
                        [_queue removeAllObjects];
                        action = TGLActFail;
                        break;
                    }
                    if (_keepBackground) {
                        /* Connected background: nothing polls and nothing times out here. The thread sleeps on the condition
                         * until the main thread hands it a bounded piece of work (a wake-up), so an idle app costs no CPU. */
                        if (_bgEnterRequested) { _bgEnterRequested = NO; action = TGLActBgEnter; break; }
                        if (_bgActive && _serving) {
                            /* Active phase: one slice of work per turn. A wake request (network change, timer) is folded in. */
                            if (_wakeRequested) {
                                wakeWaiters = [_wakeWaiters copy];
                                [_wakeWaiters removeAllObjects];
                                wakeReasons = _wakeReasons;
                                _wakeRequested = NO;
                                _wakeReasons = 0;
                            }
                            action = TGLActBgServe;
                            break;
                        }
                        if (!_bgActive && [_suspendWaiters count]) {     /* the world changed under us (server switch): nothing to wait for */
                            waiters = [_suspendWaiters copy];
                            [_suspendWaiters removeAllObjects];
                            break;
                        }
                        if (_bgActive && _wakeRequested) {
                            wakeWaiters = [_wakeWaiters copy];
                            [_wakeWaiters removeAllObjects];
                            wakeReasons = _wakeReasons;
                            _wakeRequested = NO;
                            _wakeReasons = 0;
                            action = TGLActBgWake;
                            break;
                        }
                        if (_bgActive && [_suspendWaiters count]) {                  /* preparation done: tell the suspend waiters */
                            waiters = [_suspendWaiters copy];
                            [_suspendWaiters removeAllObjects];
                            break;
                        }
                        [_cond wait];
                        continue;
                    }
                    if (_connected) { action = TGLActDisconnect; break; }
                    if (_pubState != TGLConnectionStateSuspended) { action = TGLActMarkSuspended; break; }
                    if ([_suspendWaiters count]) {
                        waiters = [_suspendWaiters copy];
                        [_suspendWaiters removeAllObjects];
                        break;
                    }
                    [_cond wait];
                }
            }
            [_cond unlock];

            switch (action) {
            case TGLActRun:        [self runCommand:cmd]; break;
            case TGLActConnect:    { NSError *e = nil; (void)[self connectNow:&e]; } break;
            case TGLActPoll:       [self pollOnce]; break;
            case TGLActDisconnect: [self closeConnection]; break;
            case TGLActFail:
                for (TGLClientCommand *f in failed) {
                    NSError *e = [self simpleError:TGLClientErrorOffline];
                    if ([f isChat]) { f.arg1 = nil; TGLWipeBlob(f); [self completeChat:f error:e]; }
                    else [self complete:f.completion info:nil error:e];
                }
                break;
            case TGLActMarkSuspended:
                if (_media) tgl_media_close_connection(_media);      /* before the suspend waiters are released */
                _nextAttempt = 0;
                _backoff = 0;
                [self saveCacheIfDirty];
                [self publishState:TGLConnectionStateSuspended];
                break;
            case TGLActBgEnter:    [self backgroundEnter]; break;
            case TGLActBgLeave:    [self backgroundLeave]; break;
            case TGLActBgWake:     [self backgroundWork:wakeReasons]; break;
            case TGLActBgServe:    [self backgroundServe:wakeReasons]; break;
            case TGLActNetwork:    _nextAttempt = 0; _backoff = 0; _pingNow = _connected; break;
            case TGLActHook:       [self refreshWatcher]; break;
            case TGLActBoot:       [self bootStep]; break;
            case TGLActSwitch:     [self performSwitchTest:switchTest generation:switchGen]; break;
            case TGLActMedia:      break;                         /* drained below */
            case TGLActSaveCache:  [self saveCacheIfDirty]; break;
            case TGLActMarkIdle:   [self publishState:TGLConnectionStateIdle]; break;
            case TGLActNone:       break;
            }
            [self drainMediaInbox];
            [self deliverNotifyEvents];
            if (action == TGLActRun || action == TGLActConnect || action == TGLActPoll) {
                BOOL busy = [self chatStep];
                if ([self mediaStep:busy]) busy = YES;
                [self bookStep:busy];             /* last: sync and pictures come first, so the UI stays responsive */
            }
            /* Before anybody is told that the app may be suspended: the cache is on disk, with or without a connection.
             * (A local command that ran in background may have changed the store: it is saved too.) */
            if ([waiters count] || (inBackground && action == TGLActRun)) [self saveCacheIfDirty];
            [self noteCache];
            for (void (^w)(void) in waiters) [self postMain:w];
            for (void (^w)(void) in wakeWaiters) [self postMain:w];       /* after the events: FIFO on the main queue */
        }
    }
}

- (void)closeConnection
{
    if (_media) tgl_media_close_connection(_media);
    if (_c) tgl_client_disconnect(_c);
    _connected = NO;
}

/* ---- connected background (client thread) ---------------------------------------------------------------------
 *
 * Life cycle (see also the ACTIVE PHASE: step 2 now serves the connection first, then arms), in the order it happens:
 *   1. The app delegate calls -enterBackgroundKeepingConnection:YES under a UIBackgroundTask.
 *   2. backgroundEnter: the connection is checked (reconnected once if needed), the core is told it is a background connection
 *      (ping_delay_disconnect 15 min, pings every 10 min) and pings now, so the server learns it; the cache is saved (the
 *      suspend waiters are released after this); the socket watcher is armed. The app delegate then ends its task and iOS
 *      suspends the process. NOTHING polls from here on: this thread sleeps.
 *   3. Data arrives on the socket, or the 10-minute keep-alive timer fires, or the network changes: iOS resumes the process for
 *      ~10 s and the app delegate calls -wakeInBackground:completion: under a new UIBackgroundTask (ended in the completion,
 *      and by a watchdog).
 *   4. backgroundWork: checks the link (keep-alive ping on timer or network wake), reconnects with the normal backoff if it is
 *      dead, reads what arrived with OUR reads, lets the core queue notification events, hands them to the main thread (which
 *      presents local notifications), saves the cache, re-arms the watcher. Bounded: ~2 s after the last activity, 20 s at most.
 *   5. Back to 3 until the app returns to the foreground: backgroundLeave restores the foreground policy (ping every 60 s).
 * If anything in 2 fails the old behaviour applies: disconnect and suspend, like before this feature existed. */

- (BOOL)watcherWanted { return [TGLNotifySettings enabled] && [TGLNotifySettings stayConnected] && [self isReady]; }

/* on_socket from the core (client thread). The watcher is created only when the user wants notifications and is logged in. */
- (void)socketEvent:(int)fd up:(BOOL)up
{
    if (!up) { [[TGLKeepAlive shared] socketDown:fd]; return; }
    if ([self watcherWanted]) [[TGLKeepAlive shared] socketUp:fd];
}

/* Settings changed or the login became ready while connected: make the socket match. A reconnect (no handshake, a key exists)
 * is the only way to attach or release a watcher, because the core owns the fd. Foreground only. */
- (void)refreshWatcher
{
    BOOL has = [[TGLKeepAlive shared] active], want = [self watcherWanted];
    if (!_connected || has == want) return;
    [self closeConnection];
    _nextAttempt = 0;
}

- (void)backgroundEnter
{
    BOOL ok = NO, serve = NO;
    TGLBgResult res = TGLBgResultNone;
    NSError *e = nil;
    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate], until;
    TGLDiagnostics *dg = [TGLDiagnostics shared];
    [dg count:@"bgenter"];
    if (![TGLNotifySettings enabled] || ![TGLNotifySettings stayConnected]) res = TGLBgResultSettingsOff;
    else if (![self isReady]) res = TGLBgResultNotLoggedIn;
    else if (!_c || !_wantConnected || _blocked) res = TGLBgResultNoConnection;
    else {
        if (!_connected && now >= _nextAttempt) { [dg count:@"bgreconnect"]; (void)[self connectNow:&e]; }
        if (_connected) {
            int rc;
            tgl_client_set_background(_c, 1);                 /* ping_delay_disconnect 900 s from now on, pings every 10 min */
            rc = tgl_client_keepalive(_c, 8000);              /* the ping carries the long disconnect delay */
            if (rc == TGL_OK) {
                ok = YES;
                /* A missing watcher no longer makes us give up: the active phase and the 10-minute timer work without it. */
                res = [[TGLKeepAlive shared] active] ? TGLBgResultOK : TGLBgResultNoWatcher;
                if (![[TGLKeepAlive shared] active] && [dg numberForKey:@"watcher"] == TGLWatcherActive)
                    [dg setWatcherState:TGLWatcherNoSocket];
            } else {
                tgl_client_set_background(_c, 0);
                [self noteFailure:rc];
                res = TGLBgResultPingFailed;
            }
        } else if (!_blocked) {
            /* No network right now: stay in this mode without a socket. The serving loop and the 10-minute timer reconnect;
             * giving up here would mean no notifications until the app is opened again. */
            ok = YES;
            res = TGLBgResultNoConnection;
        }
    }
    [self saveCacheIfDirty];                                  /* the suspend work, before anybody may suspend us */
    [dg setNumber:res forKey:@"bgresult"];
    if (ok) {
        BOOL stop;
        _bgActive = YES;
        [_cond lock];
        until = _serveUntil;
        stop = _serveStop;
        [_cond unlock];
        serve = !stop && until - now > 3;
        if (serve) {
            /* Active phase: keep serving the connection while iOS lets us run. The streams exist but are NOT armed: this thread
             * reads, and a signal now would only start a second wake for data we are already handling. */
            _serving = YES;
            _serveBegan = now;
            [[TGLKeepAlive shared] setWatching:NO];
            [dg count:@"activephase"];
        } else {
            [self sleepArmed];
        }
        [self postMain:^{ _keepsBackground = YES; }];
        [dg flush];
        return;
    }
    /* Fall back to today's behaviour: the loop disconnects and reports "suspended". */
    [dg flush];
    [_cond lock];
    _keepBackground = NO;
    if (_c) tgl_client_interrupt(_c);
    [_cond unlock];
}

/* Arms the watcher and makes sure no byte is waiting that nobody will signal: CFNetwork is not required to report data that was
 * already there when the client was set. A few rounds at most; whatever is left is picked up by the next wake. */
- (void)sleepArmed
{
    int i;
    for (i = 0; i < 4; i++) {
        [[TGLKeepAlive shared] setWatching:YES];
        [[TGLKeepAlive shared] rearm];                        /* a fresh stream pair: the old one may think it already told us */
        if (!_connected || ![[TGLKeepAlive shared] bytesWaiting]) return;
        [[TGLKeepAlive shared] setWatching:NO];
        if (tgl_client_poll(_c, 300) != TGL_OK) { /* the link died: the next wake reconnects */
            [self noteFailure:TGL_ERR_NET];
            break;
        }
        [self deliverNotifyEvents];
    }
    [[TGLKeepAlive shared] setWatching:YES];
}

/* The active phase is over (time, expiration, the link or the settings changed). Last ping with the 900 s delay so the server
 * keeps us for the whole sleep, then arm the watcher and let the app suspend (the suspend waiters are released by the loop). */
- (void)finishServing:(TGLActiveEnd)why
{
    TGLDiagnostics *dg = [TGLDiagnostics shared];
    _serving = NO;
    [dg setNumber:[NSDate timeIntervalSinceReferenceDate] - _serveBegan forKey:@"activesecs"];
    [dg setNumber:why forKey:@"activeend"];
    if (![self watcherWanted] || !_c || _blocked) {           /* nothing to keep: the old behaviour (disconnect, suspended) */
        [_cond lock];
        _keepBackground = NO;
        [_cond unlock];
        _bgActive = NO;
        [[TGLKeepAlive shared] setWatching:NO];
        [self postMain:^{ _keepsBackground = NO; }];
        [dg flush];
        return;
    }
    if (_connected) {
        int rc = tgl_client_keepalive(_c, 5000);
        if (rc != TGL_OK) { [self noteFailure:rc]; _backoff = 0; _nextAttempt = 0; }
    }
    [self deliverNotifyEvents];
    [self publishChats];
    [self saveCacheIfDirty];
    [self sleepArmed];
    [dg flush];
}

/* One turn of the active phase. A blocking poll of 1 s: it returns at once when nothing is there only after the second, and it
 * handles every message that arrives meanwhile, so the CPU sleeps in the kernel (no busy loop) and events are posted at most a
 * second after they came. */
/* Active phase only: the FIRST unsent message is a voice message that is ready for a step. Text messages keep waiting for the
 * foreground as before (nothing else about the background changes). */
- (BOOL)voiceBackgroundDue:(NSTimeInterval)now
{
    if (!_connected || ![self isReady] || ![self unsentDueAt:now]) return NO;
    return tgl_chats_send_progress(_chats, [[_unsent objectAtIndex:0] longLongValue], NULL, NULL) != 0;
}

- (void)backgroundServe:(NSInteger)reasons
{
    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate], until;
    BOOL stop, expired, voiceDue;
    unsigned dr;
    size_t pend;
    int rc;
    NSError *e = nil;
    [_cond lock];
    until = _serveUntil;
    stop = _serveStop;
    expired = _serveExpired;
    [_cond unlock];
    if (stop) { [self finishServing:expired ? TGLActiveEndExpired : TGLActiveEndForeground]; return; }
    if (now >= until) { [self finishServing:TGLActiveEndTime]; return; }
    if (!_c || !_chats || !_wantConnected || _blocked || ![self watcherWanted]) { [self finishServing:TGLActiveEndSettings]; return; }
    if (!_connected) {
        if (reasons & TGLWakeNetwork) { _nextAttempt = 0; _backoff = 0; }
        if (now >= _nextAttempt) {
            [[TGLDiagnostics shared] count:@"bgreconnect"];
            (void)[self connectNow:&e];                       /* a failure sets the next attempt (normal backoff) */
        }
        if (!_connected) {                                    /* wait for the retry time, a network change, a stop or the end */
            NSTimeInterval w = _nextAttempt < until ? _nextAttempt : until;
            if (w < now + 0.2) w = now + 0.2;
            if (w > now + 5) w = now + 5;
            [_cond lock];
            if (!_serveStop && !_foreground && !_pendingSwitch && [_queue count] == 0 && !_wakeRequested)
                [_cond waitUntilDate:[NSDate dateWithTimeIntervalSinceReferenceDate:w]];
            [_cond unlock];
            return;
        }
    }
    if (reasons & (TGLWakeNetwork | TGLWakeTimer)) {          /* prove the link after a change of network */
        rc = tgl_client_keepalive(_c, 6000);
        if (rc != TGL_OK) { [self noteFailure:rc]; _backoff = 0; _nextAttempt = 0; return; }
    }
    dr = tgl_chats_dialogs_rev(_chats);
    pend = tgl_chats_notify_pending(_chats);
    voiceDue = [self voiceBackgroundDue:now];
    rc = tgl_client_poll(_c, voiceDue ? 0 : (_callmgr && _callPubAny ? 10 : 1000));
    if (rc != TGL_OK) {
        [self noteFailure:rc];
        _backoff = 0; _nextAttempt = 0;                       /* an established link died: reconnect at once, then the backoff applies */
        return;
    }
    if (now >= _syncRetryAt && tgl_chats_needs_sync(_chats)) {        /* after a reconnect: missed messages -> catch-up events */
        rc = tgl_chats_sync(_chats);
        if (rc == TGL_OK) {
            _syncBackoff = 0;
        } else {
            [self noteChatFailure:rc];
            _syncBackoff = _syncBackoff ? (_syncBackoff * 2 > TGL_BACKOFF_MAX_S ? TGL_BACKOFF_MAX_S : _syncBackoff * 2) : 2;
            _syncRetryAt = now + _syncBackoff;
        }
    }
    if (voiceDue) {                                           /* a voice upload carries on during the active phase: one step per turn */
        [self unsentStep];
        [self publishChats];
    }
    [self deliverNotifyEvents];
    if (tgl_chats_dialogs_rev(_chats) != dr || tgl_chats_notify_pending(_chats) != pend) [self publishChats];     /* the badge follows */
    if ([self cacheDue] > 0 && now >= [self cacheDue]) [self saveCacheIfDirty];
}

- (void)releaseWakeWaiters
{
    NSArray *w;
    [_cond lock];
    w = [_wakeWaiters copy];
    [_wakeWaiters removeAllObjects];
    _wakeRequested = NO;
    _wakeReasons = 0;
    [_cond unlock];
    for (void (^b)(void) in w) [self postMain:b];
}

- (void)backgroundLeave
{
    if (_serving) {                                           /* back to the foreground during the active phase */
        TGLDiagnostics *dg = [TGLDiagnostics shared];
        [dg setNumber:[NSDate timeIntervalSinceReferenceDate] - _serveBegan forKey:@"activesecs"];
        [dg setNumber:TGLActiveEndForeground forKey:@"activeend"];
        _serving = NO;
    }
    [[TGLKeepAlive shared] setWatching:NO];                   /* no events at all in foreground */
    if (_c) tgl_client_set_background(_c, 0);                 /* pings every 60 s again, the next one at once */
    _bgActive = NO;
    [self postMain:^{ _keepsBackground = NO; }];
    [self releaseWakeWaiters];
}

- (void)backgroundWork:(NSInteger)reasons
{
    NSTimeInterval start = [NSDate timeIntervalSinceReferenceDate], now = start, quiet = start + 1.5, hard = start + 20;
    BOOL triedConnect = NO;
    int rc;
    NSError *e = nil;
    if (!_c || !_chats || !_wantConnected || _blocked || ![self isReady]) {
        [self sleepArmed];                                    /* nothing to do, but never stay deaf after a signal */
        return;
    }
    if (_connected && ![[TGLKeepAlive shared] active]) {      /* the watcher is gone: we would sleep deaf. A new socket gets one */
        [self closeConnection];
        _nextAttempt = 0;
    }
    if (_connected && (reasons & (TGLWakeTimer | TGLWakeNetwork))) {
        rc = tgl_client_keepalive(_c, 6000);                  /* proves the link; the ping also renews the server timer */
        if (rc != TGL_OK) {
            [self noteFailure:rc];
            _backoff = 0; _nextAttempt = 0;                   /* it was fine when we fell asleep: try again at once, not later */
        }
    }
    for (;;) {
        if (!_connected) {
            if (triedConnect) break;                          /* at most one reconnect per wake: the next wake is minutes away */
            if (reasons & TGLWakeNetwork) { _nextAttempt = 0; _backoff = 0; }
            if ([NSDate timeIntervalSinceReferenceDate] < _nextAttempt) break;       /* normal backoff */
            triedConnect = YES;
            [[TGLDiagnostics shared] count:@"bgreconnect"];
            if ([self connectNow:&e] != TGL_OK) break;        /* a failure has set the next attempt */
            now = [NSDate timeIntervalSinceReferenceDate];
            quiet = now + 1.5;
        }
        while (_connected && (now = [NSDate timeIntervalSinceReferenceDate]) < hard) {
            unsigned dr = tgl_chats_dialogs_rev(_chats);
            size_t pend = tgl_chats_notify_pending(_chats);
            rc = tgl_client_poll(_c, 300);                    /* our own reads: the streams never read */
            if (rc != TGL_OK) {
                [self noteFailure:rc];
                if (!triedConnect) { _backoff = 0; _nextAttempt = 0; }     /* an established link died: reconnect at once */
                break;
            }
            if (now >= _syncRetryAt && tgl_chats_needs_sync(_chats)) {     /* after a reconnect: missed messages -> catch-up events */
                rc = tgl_chats_sync(_chats);
                if (rc == TGL_OK) {
                    _syncBackoff = 0;
                } else {
                    [self noteChatFailure:rc];
                    _syncBackoff = _syncBackoff ? (_syncBackoff * 2 > TGL_BACKOFF_MAX_S ? TGL_BACKOFF_MAX_S : _syncBackoff * 2) : 2;
                    _syncRetryAt = now + _syncBackoff;
                }
                quiet = [NSDate timeIntervalSinceReferenceDate] + 1.0;
            }
            if (tgl_chats_dialogs_rev(_chats) != dr || tgl_chats_notify_pending(_chats) != pend) quiet = now + 1.2;
            [self deliverNotifyEvents];
            if ([NSDate timeIntervalSinceReferenceDate] >= quiet) break;
        }
        if (_connected || triedConnect || [NSDate timeIntervalSinceReferenceDate] >= hard) break;
    }
    [self deliverNotifyEvents];
    [self publishChats];                                      /* the badge follows the snapshots */
    [self saveCacheIfDirty];
    [self settleBeforeSleep];                                 /* sockets drained: sleep armed if the wake budget allows it */
    [[TGLDiagnostics shared] flush];
}

/* WAKE BUDGET. iOS kills a VoIP app that is resumed about 15 times in 300 s, and every burst of data on the armed socket is one
 * resume. The decision is tgl_wb_decide (core/tgl_wakebudget.c, host-tested): sleep armed only while one more wake still fits
 * under the limit; otherwise stay awake in this wake's background task and serve the connection (blocking polls, no busy loop;
 * data that arrives costs no wake while we run) until the oldest wakes leave the window; if the task ends first, park the
 * watcher (streams closed, socket kept) so no data can wake us, and rely on the 600 s timer, which re-decides. Late
 * notifications are better than a killed app (a killed app gets no notification at all). Client thread. */
- (void)settleBeforeSleep
{
    TGLDiagnostics *dg = [TGLDiagnostics shared];
    BOOL held = NO;
    for (;;) {
        NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate], until = now, taskEnd;
        unsigned n;
        tgl_wb_action act;
        if (![self watcherWanted] || !_c || _blocked) return;                 /* settings changed meanwhile: nothing to arm */
        [_cond lock];
        taskEnd = _wakeTaskEnd;
        n = tgl_wb_count(&_wb, now);
        act = tgl_wb_decide(&_wb, now, taskEnd - 2, &until);                  /* 2 s of ours before the delegate's own limit */
        [_cond unlock];
        if ((double)n > [dg numberForKey:@"wb.peak"]) [dg setNumber:n forKey:@"wb.peak"];
        if (act == TGL_WB_SLEEP) { [self sleepArmed]; return; }
        if (act == TGL_WB_DISARMED) {
            [dg count:@"wb.disarmed"];
            [[TGLKeepAlive shared] park];                                      /* no watcher: only the timer or the network wake us */
            return;
        }
        if (!held) { held = YES; [dg count:@"wb.hold"]; }
        [[TGLKeepAlive shared] setWatching:NO];
        until += 1;                                                            /* strictly outside the window when we look again */
        [self postMain:^{ void (^h)(NSTimeInterval) = _wakeExtendHandler; if (h) h(until); }];
        if (![self holdServingUntil:until]) return;
    }
}

/* Serve the connection awake until `until` (blocking polls of 1 s, like the active phase). NO: stop at once, do not arm (back
 * in the foreground, a server switch, or the link died: nothing left to watch, the next wake reconnects). */
- (BOOL)holdServingUntil:(NSTimeInterval)until
{
    NSTimeInterval now;
    while ((now = [NSDate timeIntervalSinceReferenceDate]) < until) {
        BOOL stop;
        unsigned dr;
        size_t pend;
        int rc;
        [_cond lock];
        stop = _foreground || _pendingSwitch;
        [_cond unlock];
        if (stop || !_connected || !_c || !_chats || ![self watcherWanted]) return NO;
        dr = tgl_chats_dialogs_rev(_chats);
        pend = tgl_chats_notify_pending(_chats);
        rc = tgl_client_poll(_c, 1000);
        if (rc != TGL_OK) {
            [self noteFailure:rc];
            _backoff = 0; _nextAttempt = 0;
            return NO;
        }
        if (now >= _syncRetryAt && tgl_chats_needs_sync(_chats)) {
            rc = tgl_chats_sync(_chats);
            if (rc == TGL_OK) _syncBackoff = 0;
            else {
                [self noteChatFailure:rc];
                _syncBackoff = _syncBackoff ? (_syncBackoff * 2 > TGL_BACKOFF_MAX_S ? TGL_BACKOFF_MAX_S : _syncBackoff * 2) : 2;
                _syncRetryAt = now + _syncBackoff;
            }
        }
        [self deliverNotifyEvents];
        if (tgl_chats_dialogs_rev(_chats) != dr || tgl_chats_notify_pending(_chats) != pend) [self publishChats];
    }
    [self saveCacheIfDirty];
    return YES;
}

/* Messages that were deleted (by us or on another device): the notifier cancels what it already showed or scheduled for them. Only
 * ids leave here, never texts. The core's own queue of unshown events is purged by the core. */
- (void)deliverDeletedEvents
{
    tgl_deleted_event ev[32];
    size_t n, i;
    const tgl_login_info *li;
    int64_t uid;
    NSMutableArray *list;
    if (!_chats) return;
    n = tgl_chats_deleted_take(_chats, ev, 32);
    if (!n) return;
    li = _c ? tgl_login_get(_c) : NULL;
    uid = li ? li->user_id : 0;
    if (uid <= 0) return;
    list = [NSMutableArray arrayWithCapacity:n];
    for (i = 0; i < n; i++)
        [list addObject:[NSArray arrayWithObjects:[NSNumber numberWithLongLong:ev[i].channel_id], [NSNumber numberWithInt:ev[i].msg_id], nil]];
    [self postMainState:^{ [[TGLNotifier sharedNotifier] messagesDeleted:list userID:uid]; }];
}

/* Moves the core's notification events to the main thread. Texts leave the C queue here (it wipes them); the objects live
 * only as long as the notifier needs them. Nothing is logged. Called after every loop action and wake. */
- (void)deliverNotifyEvents
{
    [self callStep];
    [self deliverDeletedEvents];
    tgl_notify_event ev[TGL_NOTIFY_SUMMARY_AFTER];
    NSMutableArray *list;
    const tgl_login_info *li;
    size_t i, n;
    int64_t uid;
    if (!_chats) return;
    {
        /* what the core's rules decided since the last call: counters for the diagnostics, nothing else leaves */
        unsigned st[TGL_NSTAT_COUNT];
        TGLDiagnostics *dg = [TGLDiagnostics shared];
        tgl_chats_notify_stats_take(_chats, st);
        [dg count:@"ev.received" by:(NSInteger)(st[TGL_NSTAT_QUEUED] + st[TGL_NSTAT_QUEUED_SILENT])];
        [dg count:@"ev.silent" by:(NSInteger)st[TGL_NSTAT_QUEUED_SILENT]];
        [dg count:@"ev.muted" by:(NSInteger)st[TGL_NSTAT_MUTED]];
        [dg count:@"ev.read" by:(NSInteger)st[TGL_NSTAT_READ]];
        [dg count:@"ev.own" by:(NSInteger)st[TGL_NSTAT_OWN]];
        [dg count:@"ev.early" by:(NSInteger)st[TGL_NSTAT_EARLY]];
        [dg count:@"ev.other" by:(NSInteger)(st[TGL_NSTAT_SERVICE] + st[TGL_NSTAT_HIDDEN])];
        [dg count:@"ev.dup" by:(NSInteger)st[TGL_NSTAT_DUPLICATE]];
    }
    if (tgl_chats_notify_pending(_chats) == 0) return;
    if (![TGLNotifySettings enabled]) {
        [[TGLDiagnostics shared] count:@"ev.disabled" by:(NSInteger)tgl_chats_notify_pending(_chats)];
        tgl_chats_notify_discard(_chats);
        return;
    }
    n = tgl_chats_notify_take(_chats, ev, TGL_NOTIFY_SUMMARY_AFTER);
    li = _c ? tgl_login_get(_c) : NULL;
    uid = li ? li->user_id : 0;
    list = [NSMutableArray arrayWithCapacity:n];
    for (i = 0; i < n; i++) {
        TGLNotifyEvent *e = [[TGLNotifyEvent alloc] init];
        e.peerType = (TGLPeerType)ev[i].peer.type;
        e.peerID = ev[i].peer.id;
        e.messageID = ev[i].msg_id;
        e.count = ev[i].count;
        e.kind = (NSInteger)ev[i].kind;
        e.summary = ev[i].summary != 0;
        e.silent = ev[i].silent != 0;
        e.group = ev[i].is_group != 0;
        e.sender = TGLStr(ev[i].sender);
        e.title = TGLStr(ev[i].title);
        e.text = TGLStr(ev[i].text);
        [list addObject:e];
    }
    tgl_wipe(ev, sizeof ev);
    if (!n || uid <= 0) return;
    [self postMainState:^{ [[TGLNotifier sharedNotifier] handleEvents:list userID:uid]; }];
}

static void TGLOnSocket(void *ctx, int fd, int up)
{
    [(__bridge TGLClient *)ctx socketEvent:fd up:up != 0];
}

/* Builds the NSError for a failed core call. Must run right after the call (last_rpc_error). */
- (NSError *)errorForRC:(int)rc
{
    NSDictionary *ui = nil;
    if (rc == TGL_ERR_RPC && _c) {
        const tgl_rpc_error *e = tgl_client_last_rpc_error(_c);
        if (e) ui = [NSDictionary dictionaryWithObject:TGLStr(e->message) forKey:TGLClientRPCMessageKey];
    }
    return [NSError errorWithDomain:TGLClientErrorDomain code:rc userInfo:ui];
}

/* Reacts to a failed core call: drops the connection and schedules a retry on network errors. */
- (void)noteFailure:(int)rc
{
    switch (rc) {
    case TGL_ERR_NET: case TGL_ERR_TIMEOUT: case TGL_ERR_PROTO: case TGL_ERR_SECURITY: case TGL_ERR_TRANSPORT:
        [self closeConnection];
        _backoff = _backoff ? (_backoff * 2 > TGL_BACKOFF_MAX_S ? TGL_BACKOFF_MAX_S : _backoff * 2) : 1;
        _nextAttempt = [NSDate timeIntervalSinceReferenceDate] + _backoff;
        [self publishState:_wantConnected ? TGLConnectionStateWaiting : TGLConnectionStateIdle];
        break;
    case TGL_ERR_KEY_REJECTED:
        [self closeConnection];
        _blocked = YES;
        [self publishState:TGLConnectionStateBlocked];
        [self postNotification:TGLClientKeyRejectedNotification];
        break;
    case TGL_ERR_LOGGED_OUT:
        [self clearChats];
        [self publishInfo];
        [self postNotification:TGLClientLoggedOutNotification];
        break;
    case TGL_ERR_INTERRUPTED:
        [self closeConnection];      /* the loop decides: background -> suspended; stale flag -> reconnect */
        break;
    case TGL_ERR_RPC: {
        /* "Telegram does not accept the api_id / api_hash": never a reason to touch the login. The root screen asks for another pair. */
        const tgl_rpc_error *e = _c ? tgl_client_last_rpc_error(_c) : NULL;
        if (e && tgl_rpc_is_api_invalid(e->message)) {
            NSDictionary *ui = [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:strcmp(e->message, "API_ID_PUBLISHED_FLOOD") == 0]
                                                           forKey:TGLClientKeysFloodKey];
            NSUInteger gen = _threadEnv;
            dispatch_async(dispatch_get_main_queue(), ^{
                if (gen == _envGen)
                    [[NSNotificationCenter defaultCenter] postNotificationName:TGLClientKeysRejectedNotification object:self userInfo:ui];
            });
        }
        break;
    }
    default:
        break;                       /* RPC and local errors: the connection is still fine */
    }
}

/* Same for chat calls, except for an answer that could not be understood: the core closes the connection by itself
 * when it is unusable (the next poll notices). Reconnecting here would repeat the same request again and again. */
- (void)noteChatFailure:(int)rc
{
    if (rc != TGL_ERR_PROTO) [self noteFailure:rc];
}

/* Name from the login, and the own profile picture into the chat store (nothing else mentions our own account reliably).
 * Failures are harmless: the next connection asks again. */
- (void)refreshSelf
{
    if (tgl_login_refresh_self(_c) == TGL_OK && _chats) (void)tgl_chats_load_self(_chats);
}

- (int)connectNow:(NSError **)err
{
    int rc;
    if (!_c) {
        if (err) *err = _initError ? _initError : [self simpleError:TGLClientErrorNotConfigured];
        _wantConnected = NO;
        return TGL_ERR_ARG;
    }
    [self publishState:TGLConnectionStateConnecting];
    rc = tgl_client_connect(_c);
    if (rc == TGL_OK) {
        const tgl_login_info *li = tgl_login_get(_c);
        _connected = YES;
        _backoff = 0;
        if (li && li->state == TGL_LOGIN_READY) {
            [self refreshSelf];
            if (_chats) tgl_chats_mark_stale(_chats);       /* updates may have been missed */
            _contactsStale = YES;                           /* the list is refreshed once per connection */
            _syncBackoff = 0;
            _syncRetryAt = 0;
        }
        [self publishState:TGLConnectionStateConnected];
        [self publishInfo];
        return TGL_OK;
    }
    if (err) *err = [self errorForRC:rc];
    [self noteFailure:rc];
    if (rc == TGL_ERR_RPC || rc == TGL_ERR_UNSUPPORTED || rc == TGL_ERR_ARG || rc == TGL_ERR_MEM || rc == TGL_ERR_CRYPTO) {
        _wantConnected = NO;       /* not a network problem: do not hammer the server, wait for the user to retry */
        [self publishState:TGLConnectionStateIdle];
    }
    return rc;
}

- (void)pollOnce
{
    int rc;
    [self drainMediaInbox];
    if (_pingNow) {                          /* the network changed: prove the old socket still works */
        _pingNow = NO;
        rc = tgl_client_keepalive(_c, 5000);
        if (rc != TGL_OK) [self noteFailure:rc];
        return;
    }
    rc = tgl_client_poll(_c, ([self mediaDue] || [self bookDue] || [self sendDue]) ? 0 : (_callmgr && _callPubAny ? 10 : TGL_POLL_SLICE_MS));      /* a call: the voice ticks every 10 ms */      /* a chunk, batch or upload step is due: do not wait */
    if (rc != TGL_OK) [self noteFailure:rc];
}

- (int)performCommand:(TGLClientCommand *)cmd
{
    NSMutableData *a = nil, *b = nil;
    int rc;
    switch (cmd.kind) {
    case TGLCmdSendCode:
        a = TGLSecretCString(cmd.arg1);
        rc = tgl_login_send_code(_c, (const char *)[a bytes]);
        break;
    case TGLCmdResend:   rc = tgl_login_resend_code(_c); break;
    case TGLCmdSignIn:
        a = TGLSecretCString(cmd.arg1);
        rc = tgl_login_sign_in(_c, (const char *)[a bytes]);
        break;
    case TGLCmdPassword:
        a = TGLSecretCString(cmd.arg1);
        rc = tgl_login_check_password(_c, (const char *)[a bytes]);
        break;
    case TGLCmdSignUp:
        a = TGLSecretCString(cmd.arg1);
        b = TGLSecretCString(cmd.arg2);
        rc = tgl_login_sign_up(_c, (const char *)[a bytes], (const char *)[b bytes]);
        break;
    case TGLCmdCancel:   rc = tgl_login_cancel(_c); break;
    case TGLCmdLogOut:   rc = tgl_login_log_out(_c); break;
    default:             rc = TGL_ERR_ARG; break;
    }
    if (a) TGLWipeData(a);
    if (b) TGLWipeData(b);
    cmd.arg1 = nil;
    cmd.arg2 = nil;
    return rc;
}

- (void)runCommand:(TGLClientCommand *)cmd
{
    NSError *err = nil;
    int rc = TGL_OK;
    TGLLoginInfo *info;

    if ([cmd isChat]) {
        [self runChatCommand:cmd];
        return;
    }
    if ([cmd isBook]) {
        [self runBookCommand:cmd];
        return;
    }
    if (cmd.kind == TGLCmdSetKeys) {
        [self runSetKeys:cmd];
        return;
    }
    if (!_c) {
        err = _initError ? _initError : [self simpleError:TGLClientErrorNotConfigured];
        cmd.arg1 = nil; cmd.arg2 = nil;
        [self complete:cmd.completion info:nil error:err];
        return;
    }
    if (cmd.kind == TGLCmdConnect) {
        _wantConnected = YES;
        _blocked = NO;
        if (!_connected) rc = [self connectNow:&err];
    } else if (cmd.kind == TGLCmdReset) {
        [self closeConnection];
        rc = tgl_client_reset(_c);
        if (rc != TGL_OK) err = [self errorForRC:rc];
        [self clearChats];
        _blocked = NO;
        _backoff = 0;
        _nextAttempt = 0;          /* the loop reconnects (new handshake) right away */
    } else {
        if (!_connected) rc = [self connectNow:&err];
        if (rc == TGL_OK) {
            BOOL wasReady = [self isReady];
            rc = [self performCommand:cmd];
            if (rc == TGL_OK) {
                const tgl_login_info *li = tgl_login_get(_c);
                if (cmd.kind == TGLCmdLogOut) [self clearChats];
                if (li && li->state == TGL_LOGIN_READY && cmd.kind != TGLCmdLogOut) {
                    [self refreshSelf];
                    if (!wasReady && _chats) { tgl_chats_mark_stale(_chats); _contactsStale = YES; }     /* just signed in */
                    if (!wasReady && !_bookRestored) { _bookRestored = YES; [self publishBook]; }        /* a new login: nothing to restore */
                    if (!wasReady) [self refreshWatcher];                                              /* the socket gets its watcher */
                }
            } else {
                err = [self errorForRC:rc];
                [self noteFailure:rc];
            }
        }
        cmd.arg1 = nil; cmd.arg2 = nil;
    }
    info = [self publishInfo];
    [self complete:cmd.completion info:info error:rc == TGL_OK ? nil : err];
}

/* New api_id / api_hash pair (client thread), already saved in the Keychain by the main thread. Same care as the server switch:
 * in place, on this thread, between two commands. The authorization keys and the login are not touched; the connection is closed
 * (picture connection first), the core then makes a new one that sends initConnection with the new pair, also after a DC migration.
 * The pair is common to both servers, so nothing else depends on which one is in use. */
- (void)runSetKeys:(TGLClientCommand *)cmd
{
    NSMutableData *h = TGLSecretCString(cmd.arg1);
    int apiID = (int)cmd.localID, rc = TGL_OK;
    NSError *err = nil;
    cmd.arg1 = nil;
    if (!tgl_api_pair_valid(apiID, (const char *)[h bytes])) {
        err = [self simpleError:TGLClientErrorNotConfigured];
    } else if (_c) {
        rc = tgl_client_set_api(_c, apiID, (const char *)[h bytes]);
        if (_media) tgl_media_close_connection(_media);
        [self closeConnection];
        if (rc == TGL_OK) {
            _blocked = NO;                        /* the old pair may have been the reason */
            _backoff = 0;
            _nextAttempt = 0;
            _wantConnected = YES;                 /* the loop reconnects now; a connect that failed with API_ID_INVALID had stopped it */
        } else {
            err = [self simpleError:rc];
        }
    } else {
        _initError = nil;
        [self setUpClient];                       /* reads the pair that was just saved */
        if (_c) _wantConnected = YES;
        else err = _initError ? _initError : [self simpleError:TGLClientErrorNotConfigured];
    }
    TGLWipeData(h);
    [self complete:cmd.completion info:nil error:err];
}

/* ---- pictures (client thread) -------------------------------------------------------------------------- */

- (void)submitMediaJob:(TGLMediaJob *)job
{
    [_cond lock];
    [_mediaInbox addObject:job];
    [_cond broadcast];
    [_cond unlock];
}

- (void)cancelMediaJobKey:(NSString *)key
{
    [_cond lock];
    [_mediaInbox addObject:[key copy]];
    [_cond broadcast];
    [_cond unlock];
}

- (void)finishJob:(TGLMediaJob *)job data:(NSData *)data status:(TGLMediaStatus)status
{
    void (^b)(NSData *, TGLMediaStatus) = job.completion;
    job.completion = nil;
    job.progress = nil;
    if (b) b(data, status);
}

static TGLMediaStatus TGLMediaStatusForCode(int rc)
{
    switch (rc) {
    case TGL_MEDIA_ERR_NET: case TGL_ERR_NET: case TGL_ERR_TIMEOUT: case TGL_MEDIA_ERR_FLOOD: return TGLMediaStatusNet;
    case TGL_ERR_LOGGED_OUT: case TGL_ERR_INTERRUPTED: return TGLMediaStatusAborted;
    default: return TGLMediaStatusFailed;
    }
}

/* The file reference for a job, from the store (so it is as fresh as the store). TGL_OK or an error. */
- (int)resolveJob:(TGLMediaJob *)job ref:(tgl_media_ref *)ref
{
    memset(ref, 0, sizeof *ref);
    if (!_chats) return TGL_ERR_ARG;
    if (job.voice) {
        /* A voice message of the open chat, looked up by its server id. */
        tgl_peer o = tgl_chats_opened(_chats);
        size_t i = tgl_chats_message_count(_chats);
        tgl_message_view v;
        if ((NSInteger)o.type != job.peerType || o.id != job.peerID || job.messageID <= 0) return TGL_ERR_ARG;
        while (i-- > 0) {
            if (!tgl_chats_message_at(_chats, i, &v) || v.id != job.messageID) continue;
            return tgl_chats_message_voice(_chats, i, ref) == TGL_OK ? TGL_OK : TGL_ERR_ARG;
        }
        return TGL_ERR_ARG;
    }
    if (job.sticker || job.stickerThumb) {
        /* A sticker message of the open chat (the WebP file, or its real thumbnail), looked up by its server id. */
        tgl_peer o = tgl_chats_opened(_chats);
        size_t i = tgl_chats_message_count(_chats);
        tgl_message_view v;
        if ((NSInteger)o.type != job.peerType || o.id != job.peerID || job.messageID <= 0) return TGL_ERR_ARG;
        while (i-- > 0) {
            if (!tgl_chats_message_at(_chats, i, &v) || v.id != job.messageID) continue;
            if (v.sticker_id != job.photoID) return TGL_ERR_ARG;
            return (job.stickerThumb ? tgl_chats_message_sticker_thumb(_chats, i, ref) : tgl_chats_message_sticker(_chats, i, ref)) == TGL_OK
                   ? TGL_OK : TGL_ERR_ARG;
        }
        return TGL_ERR_ARG;
    }
    if (job.video || job.videoThumb) {
        /* A video message (the file or its real thumbnail) of the open chat, looked up by its server id. */
        tgl_peer o = tgl_chats_opened(_chats);
        size_t i = tgl_chats_message_count(_chats);
        tgl_message_view v;
        if ((NSInteger)o.type != job.peerType || o.id != job.peerID || job.messageID <= 0) return TGL_ERR_ARG;
        while (i-- > 0) {
            if (!tgl_chats_message_at(_chats, i, &v) || v.id != job.messageID) continue;
            return (job.videoThumb ? tgl_chats_message_video_thumb(_chats, i, ref) : tgl_chats_message_video(_chats, i, ref)) == TGL_OK
                   ? TGL_OK : TGL_ERR_ARG;
        }
        return TGL_ERR_ARG;
    }
    if (job.avatar) {
        tgl_peer p;
        p.type = (tgl_peer_type)job.peerType;
        p.id = job.peerID;
        if (tgl_chats_avatar_ref(_chats, p, 0, ref) != TGL_OK || ref->id != job.photoID) return TGL_ERR_ARG;
        return TGL_OK;
    } else if (job.profile) {
        /* The list belongs to one peer (the last asked): another profile replaced it, the picture is then gone. The reference
         * cannot be renewed here, the screen loads the list again after an expiry. */
        tgl_peer p;
        p.type = (tgl_peer_type)job.peerType;
        p.id = job.peerID;
        if (tgl_chats_profile_photo_ref(_chats, p, job.photoID, job.boxW, job.boxH, ref, NULL, NULL) != TGL_OK || ref->id != job.photoID)
            return TGL_ERR_ARG;
        return TGL_OK;
    } else {
        tgl_peer o = tgl_chats_opened(_chats);
        size_t i = tgl_chats_message_count(_chats);
        tgl_message_view v;
        if ((NSInteger)o.type != job.peerType || o.id != job.peerID || job.messageID <= 0) return TGL_ERR_ARG;
        while (i-- > 0) {
            if (!tgl_chats_message_at(_chats, i, &v) || v.id != job.messageID) continue;
            if (v.kind != TGL_MSG_PHOTO || v.photo_id != job.photoID) return TGL_ERR_ARG;
            if (tgl_chats_message_photo(_chats, i, job.boxW, job.boxH, ref, NULL, NULL) != TGL_OK || ref->id != job.photoID) return TGL_ERR_ARG;
            return TGL_OK;
        }
        return TGL_ERR_ARG;
    }
}

- (void)startWaitingMedia
{
    NSArray *list;
    if (![_mediaWaiting count]) return;
    if (!_media || !_chats || ![self isReady]) {
        list = [_mediaWaiting copy];
        [_mediaWaiting removeAllObjects];
        for (TGLMediaJob *j in list) {
            [_mediaTasks removeObjectForKey:j.key];
            [self finishJob:j data:nil status:[self isReady] ? TGLMediaStatusFailed : TGLMediaStatusAborted];
        }
        return;
    }
    [_mediaWaiting sortWithOptions:NSSortStable usingComparator:^NSComparisonResult(id a, id b) {
        int pa = [(TGLMediaJob *)a priority], pb = [(TGLMediaJob *)b priority];
        return pa > pb ? NSOrderedAscending : (pa < pb ? NSOrderedDescending : NSOrderedSame);
    }];
    list = [_mediaWaiting copy];
    for (TGLMediaJob *j in list) {
        tgl_media_ref ref;
        int64_t id_;
        if ([self resolveJob:j ref:&ref] != TGL_OK) {
            [_mediaWaiting removeObject:j];
            [_mediaTasks removeObjectForKey:j.key];
            [self finishJob:j data:nil status:TGLMediaStatusFailed];
            continue;
        }
        id_ = tgl_media_request(_media, &ref, j.priority);
        memset(&ref, 0, sizeof ref);                   /* holds an access hash */
        if (id_ > 0) {
            j.requestID = id_;
            [_mediaByID setObject:j forKey:[NSNumber numberWithLongLong:id_]];
            [_mediaWaiting removeObject:j];
        } else if (id_ == TGL_MEDIA_ERR_QUEUE_FULL) {
            break;                                     /* the rest waits for a free slot */
        } else {
            [_mediaWaiting removeObject:j];
            [_mediaTasks removeObjectForKey:j.key];
            [self finishJob:j data:nil status:TGLMediaStatusFailed];
        }
    }
}

- (void)drainMediaInbox
{
    NSArray *items;
    [_cond lock];
    items = [_mediaInbox copy];
    [_mediaInbox removeAllObjects];
    [_cond unlock];
    for (id it in items) {
        if ([it isKindOfClass:[NSString class]]) {
            TGLMediaJob *j = [_mediaTasks objectForKey:it];
            if (!j) continue;
            [_mediaTasks removeObjectForKey:it];
            [_mediaWaiting removeObject:j];
            if (j.requestID > 0) {
                if (_media) (void)tgl_media_cancel(_media, j.requestID);
                [_mediaByID removeObjectForKey:[NSNumber numberWithLongLong:j.requestID]];
            }
            j.completion = nil;
        } else {
            TGLMediaJob *job = it, *old = [_mediaTasks objectForKey:job.key];
            if (old) {                                           /* cannot happen (the UI merges), but never leak a spinner */
                [_mediaWaiting removeObject:old];
                if (old.requestID > 0) {
                    if (_media) (void)tgl_media_cancel(_media, old.requestID);
                    [_mediaByID removeObjectForKey:[NSNumber numberWithLongLong:old.requestID]];
                }
                [self finishJob:old data:nil status:TGLMediaStatusAborted];
            }
            [_mediaTasks setObject:job forKey:job.key];
            [_mediaWaiting addObject:job];
        }
    }
    /* Not connected and not going to be: nothing will ever come, say so instead of leaving a spinner. */
    if (!_connected && !_wantConnected && [_mediaTasks count]) {
        NSArray *all = [_mediaTasks allValues];
        if (_media) tgl_media_cancel_all(_media);
        [_mediaTasks removeAllObjects];
        [_mediaByID removeAllObjects];
        [_mediaWaiting removeAllObjects];
        for (TGLMediaJob *j in all) [self finishJob:j data:nil status:TGLMediaStatusNet];
        return;
    }
    if (_connected || [items count]) [self startWaitingMedia];
}

/* Logout, reset, logged out: nothing may keep running against the old login. */
- (void)mediaReset
{
    NSMutableArray *all = [NSMutableArray arrayWithArray:[_mediaTasks allValues]];
    NSArray *items;
    if (_media) tgl_media_cancel_all(_media);
    [_cond lock];
    items = [_mediaInbox copy];
    [_mediaInbox removeAllObjects];
    [_cond unlock];
    for (id it in items) if ([it isKindOfClass:[TGLMediaJob class]] && ![all containsObject:it]) [all addObject:it];
    [_mediaTasks removeAllObjects];
    [_mediaByID removeAllObjects];
    [_mediaWaiting removeAllObjects];
    _mediaBackoff = 0;
    _mediaRetryAt = 0;
    for (TGLMediaJob *j in all) [self finishJob:j data:nil status:TGLMediaStatusAborted];
}

/* YES when one media step would run now: same conditions as -mediaStep:, so that the poll never spins for nothing. */
- (BOOL)mediaDue
{
    if (!_media || !_connected || ![self isReady] || ![self idleInForeground]) return NO;
    if ([NSDate timeIntervalSinceReferenceDate] < _mediaRetryAt) return NO;
    return tgl_media_next_ms(_media) == 0;
}

/* The bar of a video being downloaded: after each step, tells every job that asked for it how far it is (only when the announced size
 * is known and the fraction moved by at least 1%, so the main thread is not flooded). */
- (void)reportMediaProgress
{
    for (NSNumber *k in [_mediaByID allKeys]) {
        TGLMediaJob *j = [_mediaByID objectForKey:k];
        size_t got = 0, total = 0;
        float f;
        if (!j.progress || !tgl_media_progress(_media, j.requestID, &got, &total) || total == 0) continue;
        f = (float)((double)got / (double)total);
        if (f > 1) f = 1;
        if (f - j.lastProgress < 0.01f && f < 1) continue;
        j.lastProgress = f;
        j.progress(f);
    }
}

/* One network action for the pictures, only when nothing else (user command, sending, sync) used this turn. */
- (BOOL)mediaStep:(BOOL)chatBusy
{
    tgl_media_result res;
    int rc;
    if (chatBusy || ![self mediaDue]) return NO;
    memset(&res, 0, sizeof res);
    rc = tgl_media_step(_media, &res);
    [self reportMediaProgress];
    if (rc == 1) {
        TGLMediaJob *job = [_mediaByID objectForKey:[NSNumber numberWithLongLong:res.id]];
        NSData *data = nil;
        TGLMediaStatus st = TGLMediaStatusFailed;
        _mediaBackoff = 0;
        if (res.result == TGL_OK && res.data) {
            data = [NSData dataWithBytesNoCopy:res.data length:res.len freeWhenDone:YES];
            st = TGLMediaStatusOK;
        } else {
            free(res.data);
            st = TGLMediaStatusForCode(res.result);
        }
        if (job) {
            [_mediaByID removeObjectForKey:[NSNumber numberWithLongLong:res.id]];
            [_mediaTasks removeObjectForKey:job.key];
            [self finishJob:job data:data status:st];
        }
        [self startWaitingMedia];                        /* a slot is free */
    } else if (rc < 0) {
        if (rc == TGL_ERR_INTERRUPTED || rc == TGL_ERR_LOGGED_OUT) {
            [self noteFailure:rc];
        } else {
            _mediaBackoff = _mediaBackoff ? (_mediaBackoff * 2 > TGL_BACKOFF_MAX_S ? TGL_BACKOFF_MAX_S : _mediaBackoff * 2) : 2;
            _mediaRetryAt = [NSDate timeIntervalSinceReferenceDate] + _mediaBackoff;
        }
    }
    return YES;
}

/* ---- address book (client thread) ---------------------------------------------------------------------------- */

/* The sealed state of core/tgl_book.h lives in its own file next to the chat cache, with the same key. Restored once per
 * launch, after the cache key is readable. 0: restored or nothing to restore; -1: key not readable now, try again. A file
 * that does not open (other account, damaged, key gone) is deleted: it is useless and must not be trusted. */
- (int)restoreBook
{
    uint8_t key[TGL_CACHE_KEY_LEN];
    NSData *box;
    int r;
    if (!_book || !_cache) return 0;
    box = [_cache readBookFile];
    if (!box) return [_cache bookFileExists] ? -1 : 0;        /* unreadable is not absent: a sync would overwrite it */
    r = [_cache copyKeyInto:key];
    if (r < 0) return -1;
    if (r == 0) {
        [_cache removeBookFile];
        return 0;
    }
    if (tgl_book_import_sealed(_book, key, (const uint8_t *)[box bytes], [box length]) != TGL_OK) {
        tgl_book_clear(_book);
        [_cache removeBookFile];
    }
    tgl_wipe(key, sizeof key);
    _bookSavedRev = tgl_book_rev(_book);
    return 0;
}

/* A delete that was under way when the app ended goes on (the user asked for it; the remaining entries are still recorded). */
- (void)resumeBookDelete
{
    tgl_book_progress p;
    if (!_book) return;
    tgl_book_get_progress(_book, &p);
    if (p.delete_pending && tgl_book_delete_begin(_book, 0) == TGL_OK) {     /* the "also reset" choice is part of the saved state */
        _bookActive = YES;
        _bookRunIsDelete = YES;
        _bookBackoff = 0;
        _bookRetryAt = 0;
    }
}

/* Logout, reset, logged out: the state, the run and the stored flag go. The file goes with -[TGLCache deleteAll]. */
- (void)clearBook
{
    if (_book) tgl_book_clear(_book);
    _bookActive = NO;
    _bookRestored = NO;
    _bookRunIsDelete = NO;
    _bookSavedRev = _book ? tgl_book_rev(_book) : 0;
    [TGLBook wipeStoredForTest:_testEnv];
    [self publishBook];
}

/* The encrypted state is only valid with the cache key: when none exists yet (first minutes after login, before the first
 * chat cache save) make it now by saving the cache once, otherwise refuse: what would be uploaded could not be undone later. */
- (BOOL)ensureBookKey
{
    uint8_t key[TGL_CACHE_KEY_LEN];
    int r;
    const tgl_login_info *li;
    if (!_cache) return NO;
    r = [_cache copyKeyInto:key];
    if (r == 0 && _cacheDone && _chats && [self isReady] && (li = tgl_login_get(_c)) != NULL) {
        if ([_cache saveFrom:_chats userID:li->user_id]) r = [_cache copyKeyInto:key];
    }
    tgl_wipe(key, sizeof key);
    return r == 1;
}

/* Writes the sealed state. NO when it could not be written (then the next step does not start). */
- (BOOL)saveBook
{
    uint8_t key[TGL_CACHE_KEY_LEN];
    uint8_t *out = NULL;
    size_t n = 0;
    BOOL ok = NO;
    if (!_book || !_cache || [_cache copyKeyInto:key] != 1) return NO;
    if (tgl_book_export_sealed(_book, key, &out, &n) == TGL_OK && out) {
        NSData *d = [NSData dataWithBytesNoCopy:out length:n freeWhenDone:NO];
        ok = [_cache writeBookFile:d];
    }
    if (out) free(out);                                       /* sealed: nothing to wipe */
    tgl_wipe(key, sizeof key);
    if (ok) _bookSavedRev = tgl_book_rev(_book);
    return ok;
}

- (int64_t)bookUserID
{
    const tgl_login_info *li = _c ? tgl_login_get(_c) : NULL;
    return li ? li->user_id : 0;
}

/* Publishes the progress to the main thread when it changed. */
- (void)publishBook
{
    tgl_book_progress p;
    BOOL ready = _book && _bookRestored;
    if (_book) tgl_book_get_progress(_book, &p); else memset(&p, 0, sizeof p);
    if (_bookPubValid && ready == _bookPubReady && _bookActive == _bookPubActive && memcmp(&p, &_bookPubProgress, sizeof p) == 0) return;
    _bookPubValid = YES;
    _bookPubReady = ready;
    _bookPubActive = _bookActive;
    _bookPubProgress = p;
    [TGLBook submitInfo:[TGLBookInfo infoWithReady:ready active:_bookActive
                                          retrying:_bookActive && p.status == TGL_BOOK_ERROR
                                           waiting:p.status == TGL_BOOK_WAITING
                                            failed:!_bookActive && p.status == TGL_BOOK_ERROR
                                          deleting:_bookRunIsDelete && _bookActive deletePending:p.delete_pending
                                         errorText:TGLStr(p.error_text)
                                             total:(NSInteger)p.total sent:(NSInteger)p.sent matched:(NSInteger)p.matched
                                    failedNumbers:(NSInteger)p.failed uploaded:(NSInteger)p.uploaded
                                   uploadedMatched:(NSInteger)p.uploaded_matched]
                environment:_threadEnv];
}

/* YES when one book step would run now: same rule as the pictures, so the poll never spins for nothing. */
- (BOOL)bookDue
{
    tgl_book_progress p;
    if (!_book || !_bookRestored || !_bookActive || !_connected || ![self isReady] || ![self idleInForeground]) return NO;
    if ([NSDate timeIntervalSinceReferenceDate] < _bookRetryAt) return NO;
    tgl_book_get_progress(_book, &p);
    return p.status != TGL_BOOK_WAITING;                      /* flood wait: resume_at has not passed yet */
}

/* One batch, only when nothing else used this turn. Saves after every step that changed the state. */
- (void)bookStep:(BOOL)busy
{
    tgl_book_progress p;
    int rc;
    NSTimeInterval now;
    if (busy || ![self bookDue]) return;
    now = [NSDate timeIntervalSinceReferenceDate];
    if (tgl_book_rev(_book) != _bookSavedRev && ![self saveBook]) {      /* never go on without the undo information on disk */
        _bookRetryAt = now + 5;
        return;
    }
    rc = tgl_book_step(_book);
    if (tgl_book_rev(_book) != _bookSavedRev) (void)[self saveBook];     /* if it fails the next step saves first, or waits */
    tgl_book_get_progress(_book, &p);
    if (rc != TGL_OK) {
        [self noteChatFailure:rc];                            /* network errors: reconnect, then the same batch is sent again */
        switch (rc) {
        case TGL_ERR_NET: case TGL_ERR_TIMEOUT: case TGL_ERR_PROTO: case TGL_ERR_SECURITY: case TGL_ERR_TRANSPORT:
        case TGL_ERR_INTERRUPTED:
            _bookBackoff = _bookBackoff ? (_bookBackoff * 2 > TGL_BACKOFF_MAX_S ? TGL_BACKOFF_MAX_S : _bookBackoff * 2) : 2;
            _bookRetryAt = now + _bookBackoff;
            break;
        default:                                              /* server or local error: do not spin, the user decides */
            _bookActive = NO;
            break;
        }
    } else {
        _bookBackoff = 0;
        if (p.status == TGL_BOOK_IDLE) {
            _bookActive = NO;
            if (p.done) {
                if (_bookRunIsDelete) [TGLBook noteDeleteDoneForUser:[self bookUserID] test:_testEnv];
                else [TGLBook noteSyncDoneForUser:[self bookUserID] test:_testEnv];
            }
        }
    }
    [self publishChats];                                      /* the contact list was reloaded by the last batch */
    [self publishBook];
}

- (void)runBookCommand:(TGLClientCommand *)cmd
{
    NSError *err = nil;
    NSInteger toSend = 0;
    tgl_book_progress p;
    if (!_book || !_bookRestored || ![self isReady]) {
        err = [self simpleError:TGLClientErrorBookNotReady];
    } else if (cmd.kind == TGLCmdBookPrepare) {
        tgl_book_get_progress(_book, &p);
        if (p.delete_pending) {
            err = [self simpleError:TGL_ERR_ARG];             /* the core refuses to sync while a delete is pending */
        } else if (![self ensureBookKey]) {
            err = [self simpleError:TGLClientErrorBookNoKey];
        } else {
            NSArray *entries = cmd.entries;
            size_t n = [entries count], i;
            tgl_book_contact *arr = (tgl_book_contact *)calloc(n ? n : 1, sizeof *arr);
            tgl_book_info info;
            int rc = TGL_ERR_MEM;
            if (arr) {
                for (i = 0; i < n; i++) {
                    NSArray *e = [entries objectAtIndex:i];
                    arr[i].phone = [[e objectAtIndex:0] UTF8String];
                    arr[i].first = [[e objectAtIndex:1] UTF8String];
                    arr[i].last = [[e objectAtIndex:2] UTF8String];
                }
                if (cmd.flag) (void)tgl_book_forget_unmatched(_book);
                rc = tgl_book_prepare(_book, arr, n, &info);
                free(arr);
            }
            if (rc == TGL_OK) {
                toSend = (NSInteger)info.to_send;
                if (cmd.flag) [TGLBook noteForgetDoneForUser:[self bookUserID] test:_testEnv];
                _bookBackoff = 0;
                _bookRetryAt = 0;
                _bookRunIsDelete = NO;
                _bookActive = info.to_send > 0;
                if (!_bookActive) [TGLBook noteSyncDoneForUser:[self bookUserID] test:_testEnv];    /* all up to date: that is a complete sync */
            } else {
                err = [self simpleError:rc];
            }
        }
    } else if (cmd.kind == TGLCmdBookCancel) {
        if (!(_bookActive && _bookRunIsDelete)) {             /* a delete is not stopped by switching the sync off */
            tgl_book_cancel(_book);
            _bookActive = NO;
        }
    } else if (cmd.kind == TGLCmdBookDelete) {
        int rc = tgl_book_delete_begin(_book, cmd.flag ? 1 : 0);
        if (rc == TGL_OK) {
            _bookActive = YES;
            _bookRunIsDelete = YES;
            _bookBackoff = 0;
            _bookRetryAt = 0;
        } else {
            err = [self simpleError:rc];
        }
    }
    if (_book && tgl_book_rev(_book) != _bookSavedRev) (void)[self saveBook];     /* a pending delete must survive a restart */
    cmd.entries = nil;                                        /* names and numbers: do not keep them */
    [self publishBook];
    {
        TGLBookPrepareCompletion bc = cmd.bookCompletion;
        TGLChatOpCompletion cc = cmd.chatCompletion;
        cmd.bookCompletion = nil;
        cmd.chatCompletion = nil;
        if (bc) [self postMain:^{ bc(err, err ? 0 : toSend); }];
        if (cc) [self postMain:^{ cc(err); }];
    }
}

/* ---- chats (client thread) ------------------------------------------------------------------------------- */

static void TGLOnUpdate(void *ctx, const tgl_value *update)
{
    [(__bridge TGLClient *)ctx handleUpdate:update];
}

/* ---- calls (client thread) ----
 * The C call manager (core/tgl_callmgr.c) does the protocol; this is only the glue: an adapter that runs its requests through the
 * client, a mailbox for the user's decisions, and the publication of what the screen needs. */

/* The manager's blocking request. The client thread is the only caller (callStep, which runs the manager, is on that thread). */
static int TGLCallRpc(void *ctx, const tgl_wbuf *req, int timeout_ms, tgl_value **out, char *err, size_t errn)
{
    TGLClient *self = (__bridge TGLClient *)ctx;
    tgl_client *c = [self callClient];
    tgl_rbuf r;
    tgl_value *q = NULL;
    int rc;
    *out = NULL;
    if (!c) return TGL_ERR_NET;
    tgl_r_init(&r, req->data, req->len);
    rc = tgl_schema_decode(tgl_client_schema(c), &r, NULL, &q);       /* a method is decodable as "any": it is our own bytes */
    if (rc != TGL_OK || !q) { tgl_value_free(q); return rc != TGL_OK ? rc : TGL_ERR_ARG; }
    rc = tgl_client_call(c, q, timeout_ms, out);
    if (rc == TGL_ERR_RPC && err && errn) {
        const tgl_rpc_error *e = tgl_client_last_rpc_error(c);
        snprintf(err, errn, "%s", e ? e->message : "");
    }
    tgl_value_free(q);
    return rc;
}

- (tgl_client *)callClient { return _connected ? _c : NULL; }

- (void)callCommand:(TGLCallCommand)command userID:(int64_t)userID flag:(BOOL)flag
{
    NSDictionary *d = [NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithInteger:command], @"k",
                       [NSNumber numberWithLongLong:userID], @"u", [NSNumber numberWithBool:flag], @"f", nil];
    [_cond lock];
    [_callInbox addObject:d];
    [_cond broadcast];
    [_cond unlock];
}

static NSString *TGLCallInitials(const char *first, const char *last)
{
    NSMutableString *r = [NSMutableString string];
    NSString *a = [NSString stringWithUTF8String:first ? first : ""], *b = [NSString stringWithUTF8String:last ? last : ""];
    if ([a length]) [r appendString:[[a substringToIndex:[a rangeOfComposedCharacterSequenceAtIndex:0].length] uppercaseString]];
    if ([b length]) [r appendString:[[b substringToIndex:[b rangeOfComposedCharacterSequenceAtIndex:0].length] uppercaseString]];
    return r;
}

/* An immutable picture of the call for the main thread. Names come from the user store, not from the call. */
- (TGLCallSnapshot *)callSnapshotFrom:(const tgl_callmgr_info *)info
{
    TGLCallSnapshot *s = [[TGLCallSnapshot alloc] init];
    tgl_user_view u;
    NSString *name = @"";
    int i;
    s.phase = (TGLCallPhase)info->phase;
    s.outgoing = info->outgoing != 0; s.muted = info->muted != 0; s.peerMuted = info->peer_muted != 0;
    s.lowBattery = info->low_battery != 0; s.peerLowBattery = info->peer_low_battery != 0;
    s.peerID = info->peer_id; s.callID = info->call_id;
    s.cause = (TGLCallEnd)info->cause;
    s.duration = info->duration_s;
    s.net = (TGLCallNet)info->net_state;
    s.published = [NSDate date];
    s.revision = info->rev;
    if (_chats && tgl_chats_user_find(_chats, info->peer_id, &u)) {
        name = [[NSString stringWithFormat:@"%s %s", u.first_name ? u.first_name : "", u.last_name ? u.last_name : ""]
                stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
        s.initials = TGLCallInitials(u.first_name, u.last_name);
        s.photoID = u.photo_id;
    }
    s.name = name;
    if (!s.initials) s.initials = @"";
    if (info->have_emoji) {
        NSMutableArray *e = [NSMutableArray arrayWithCapacity:4];
        for (i = 0; i < 4; i++) {
            const char *u8 = tgl_call_emoji_utf8(info->emoji[i]);
            /* A glyph iOS 6 cannot draw would show as an empty box: the number of the table entry is shown instead (both sides
             * can still compare, the other phone shows the same entry as a picture or as the same number). */
            [e addObject:(u8 && tgl_call_emoji_ios6_ok(info->emoji[i])) ? [NSString stringWithUTF8String:u8]
                                                                         : [NSString stringWithFormat:@"#%u", (unsigned)info->emoji[i] + 1]];
        }
        s.emoji = e;
    }
    return s;
}

- (void)callPublish:(TGLCallSnapshot *)snap
{
    [self postMainState:^{ [[TGLCalls shared] clientPublished:snap]; }];
}

/* Runs the user's commands and the manager's timers. Called at the start of every delivery, so it runs in the foreground loop and
 * in every background path (incoming calls ring from there). */
- (void)callStep
{
    NSArray *cmds;
    tgl_callmgr_info info;
    BOOL changed = NO;
    int64_t now;
    [_cond lock];
    cmds = [_callInbox copy];
    [_callInbox removeAllObjects];
    [_cond unlock];
    if (!_callmgr) {
        if ([cmds count]) {                                    /* no manager (no keys, no client): tell the screen it failed */
            tgl_callmgr_info fake;
            memset(&fake, 0, sizeof fake);
            fake.phase = TGL_CM_ENDED; fake.cause = TGL_CM_END_NETWORK; fake.outgoing = 1;
            [self callPublish:[self callSnapshotFrom:&fake]];
        }
        return;
    }
    now = tgl_client_now_ms();
    for (NSDictionary *d in cmds) {
        TGLCallCommand k = (TGLCallCommand)[[d objectForKey:@"k"] integerValue];
        int64_t uid = [[d objectForKey:@"u"] longLongValue];
        BOOL flag = [[d objectForKey:@"f"] boolValue];
        switch (k) {
        case TGLCallCmdStart: {
            int64_t hash = 0;
            if (!_connected || !_chats || !tgl_chats_user_access_hash(_chats, uid, &hash)) {
                tgl_callmgr_info fake;
                memset(&fake, 0, sizeof fake);
                fake.phase = TGL_CM_ENDED; fake.cause = TGL_CM_END_NETWORK; fake.outgoing = 1; fake.peer_id = uid;
                fake.rev = (unsigned)now | 1u;
                [self callPublish:[self callSnapshotFrom:&fake]];
                break;
            }
            (void)tgl_callmgr_start(_callmgr, uid, hash, 0, tgl_client_now_ms());
            break;
        }
        case TGLCallCmdLogLoad: [self callLogLoadMore:flag]; break;
        case TGLCallCmdLogDelete: [self callLogDelete:(int)uid]; break;
        case TGLCallCmdAccept: (void)tgl_callmgr_accept(_callmgr, tgl_client_now_ms()); break;
        case TGLCallCmdHangup: (void)tgl_callmgr_hangup(_callmgr, tgl_client_now_ms()); break;
        case TGLCallCmdMute:   (void)tgl_callmgr_set_muted(_callmgr, flag, tgl_client_now_ms()); break;
        case TGLCallCmdBattery: (void)tgl_callmgr_set_low_battery(_callmgr, flag, tgl_client_now_ms()); break;
        }
        changed = YES;
    }
    if (tgl_callmgr_step(_callmgr, tgl_client_now_ms())) changed = YES;
    tgl_callmgr_get(_callmgr, tgl_client_now_ms(), &info);
    _callPubAny = info.phase != TGL_CM_IDLE && info.phase != TGL_CM_ENDED;       /* poll fast only while a call lives */
    {   /* the sound card belongs to the call from the moment it is placed or answered (this also keeps the app alive in the background) */
        BOOL wantAudio = _callaudio && (info.phase == TGL_CM_CALLING || info.phase == TGL_CM_RINGING_OUT || info.phase == TGL_CM_CONNECTING || info.phase == TGL_CM_ACTIVE);
        if (wantAudio && !_callAudioOn) { _callAudioOn = YES; [[TGLCallAudio shared] startWithEngine:_callaudio rate:tgl_callaudio_rate(_callaudio)]; }
        else if (!wantAudio && _callAudioOn) { _callAudioOn = NO; [[TGLCallAudio shared] stop]; }
    }
    if (_callaudio && (_callAudioOn || info.phase == TGL_CM_ENDED) && (now = tgl_client_now_ms()) - _callDiagAt >= 2000) {
        _callDiagAt = now;
        [self callPublishDiagnostics];
    }
    if (changed || info.rev != _callPubRev) {
        _callPubRev = info.rev;
        if (info.phase != TGL_CM_IDLE) [self callPublish:[self callSnapshotFrom:&info]];
    }
}

/* The call log for the Calls tab (client thread, one blocking request). The answer goes to the main thread as immutable entries. */
- (void)callLogPublishMore:(BOOL)more
{
    NSMutableArray *rows = [NSMutableArray array];
    size_t i, n = tgl_chats_calls_count(_chats), from = 0;
    BOOL complete = tgl_chats_calls_complete(_chats) != 0;
    tgl_call_view v;
    if (more) from = _callLogSent < n ? _callLogSent : n;
    for (i = from; i < n; i++) {
        tgl_user_view u;
        TGLCallLogEntry *e;
        if (tgl_chats_call_at(_chats, i, &v) != TGL_OK) continue;
        e = [[TGLCallLogEntry alloc] init];
        e.messageID = v.msg_id; e.date = [NSDate dateWithTimeIntervalSince1970:v.date]; e.duration = v.duration;
        e.userID = v.user_id; e.outgoing = v.outgoing != 0; e.missed = v.missed != 0;
        e.name = @""; e.initials = @"";
        if (tgl_chats_user_find(_chats, v.user_id, &u)) {
            e.name = [[NSString stringWithFormat:@"%s %s", u.first_name ? u.first_name : "", u.last_name ? u.last_name : ""]
                      stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
            e.initials = TGLCallInitials(u.first_name, u.last_name);
            e.photoID = u.photo_id;
        }
        [rows addObject:e];
    }
    _callLogSent = n;
    [self postMainState:^{ [[TGLCalls shared] clientPublishedLog:rows complete:complete append:more]; }];
}

- (void)callLogLoadMore:(BOOL)more
{
    int rc;
    if (!_chats || !_connected) { [self postMainState:^{ [[TGLCalls shared] clientPublishedLog:nil complete:NO append:NO]; }]; return; }
    rc = tgl_chats_calls_load(_chats, more ? 1 : 0);
    if (rc != TGL_OK) { [self postMainState:^{ [[TGLCalls shared] clientPublishedLog:nil complete:NO append:NO]; }]; return; }
    [self callLogPublishMore:more];
}

- (void)callLogDelete:(int)messageID
{
    if (_chats && _connected && messageID > 0) (void)tgl_chats_calls_delete(_chats, &messageID, 1);
}

/* The counters of the call that is running (or just ended) for the diagnostics record: numbers only, the last call overwrites the previous one. */
- (void)callPublishDiagnostics
{
    tgl_callaudio_diag d;
    TGLDiagnostics *g = [TGLDiagnostics shared];
    tgl_callaudio_diag_get(_callaudio, &d);
    if (d.seconds == 0 && d.pump_stall_max_ms == 0 && d.main_stall_max_ms == 0) return;
    [g setNumber:d.seconds forKey:@"call.seconds"];
    [g setNumber:d.pkts_in_s forKey:@"call.pkts_in_per_s"];
    [g setNumber:d.pkts_out_s forKey:@"call.pkts_out_per_s"];
    [g setNumber:d.gaps forKey:@"call.gaps_over_1s"];
    [g setNumber:d.gap_max_ms forKey:@"call.gap_max_ms"];
    [g setNumber:d.last_gap_ms forKey:@"call.gap_last_ms"];
    [g setNumber:d.last_gap_cause forKey:@"call.gap_last_cause"];     /* 1 stall, 2 rejected, 3 path switch, 4 path silent, 5 peer or relay silent, 6 cannot send, 7 no mic */
    [g setNumber:d.last_gap_dir forKey:@"call.gap_last_dir"];         /* 0 incoming, 1 outgoing */
    [g setNumber:d.pair_switches forKey:@"call.pair_switches"];
    [g setNumber:d.consent_sent forKey:@"call.consent_sent"];
    [g setNumber:d.consent_fail forKey:@"call.consent_failures"];
    [g setNumber:d.turn_refresh forKey:@"call.turn_refreshes"];
    [g setNumber:d.perm_refresh forKey:@"call.turn_permission_refreshes"];
    [g setNumber:d.srtp_auth forKey:@"call.srtp_auth_failures"];
    [g setNumber:d.srtp_replay forKey:@"call.srtp_replay_drops"];
    [g setNumber:d.jb_underruns forKey:@"call.jitter_underruns"];
    [g setNumber:d.play_underruns forKey:@"call.speaker_underruns"];
    [g setNumber:d.net_state forKey:@"call.net_state"];               /* 0 connecting, 1 connected, 2 reconnecting, 3 failed, 4 weak */
    [g setNumber:d.negotiated forKey:@"call.audio_negotiated"];
    [g setNumber:d.stun_in forKey:@"call.stun_packets_in"];            /* how far the path got: STUN, answered checks, DTLS, SRTP */
    [g setNumber:d.ice_answers forKey:@"call.ice_answers"];
    [g setNumber:d.dtls_in forKey:@"call.dtls_packets_in"];
    [g setNumber:d.rtp_in forKey:@"call.rtp_packets_in"];
    [g setNumber:d.gov_level forKey:@"call.governor_level"];
    [g setNumber:d.gov_level_max forKey:@"call.governor_level_max"];
    [g setNumber:d.pump_stall_max_ms forKey:@"call.media_thread_stall_max_ms"];
    [g setNumber:d.main_stall_max_ms forKey:@"call.client_thread_stall_max_ms"];       /* written to disk by TGLDiagnostics within seconds */
}

/* Server switch, logout, teardown: the manager goes (an active call is dropped), the screen is told there is no call. */
- (void)callReset
{
    if (_callAudioOn || _callaudio) { [[TGLCallAudio shared] stopAndWait]; _callAudioOn = NO; }   /* the device must be gone before the engine it points at */
    if (_callmgr) tgl_callmgr_free(_callmgr);
    _callmgr = NULL;
    if (_callaudio) tgl_callaudio_free(_callaudio);
    _callaudio = NULL;
    _callPubAny = NO;
    _callPubRev = 0;
    [_cond lock];
    [_callInbox removeAllObjects];
    [_cond unlock];
    [self postMain:^{ [[TGLCalls shared] clientPublished:nil]; }];     /* not postMainState: the world it belongs to is already gone */
}

- (void)handleUpdate:(const tgl_value *)update
{
    if (_chats) tgl_chats_on_update(_chats, update);
    if (_callmgr) tgl_callmgr_on_updates(_callmgr, update);       /* only copies into an inbox: safe inside a request */
}

- (BOOL)isReady
{
    const tgl_login_info *li = _c ? tgl_login_get(_c) : NULL;
    return li && li->state == TGL_LOGIN_READY;
}

/* Local commands first (they keep their relative order), otherwise the oldest command. Called with _cond held. */
- (NSUInteger)nextCommandIndexLocked
{
    NSUInteger i, n = [_queue count];
    for (i = 0; i < n; i++)
        if ([(TGLClientCommand *)[_queue objectAtIndex:i] isLocal]) return i;
    return 0;
}

/* YES while in foreground with nothing queued: only then background chores (sync, unsent) may block the thread. */
- (BOOL)idleInForeground
{
    BOOL r;
    [_cond lock];
    r = _foreground && [_queue count] == 0;
    [_cond unlock];
    return r;
}

- (void)completeChat:(TGLClientCommand *)cmd error:(NSError *)err
{
    TGLChatOpCompletion b = cmd.chatCompletion;
    TGLChatPeerCompletion pb = cmd.peerCompletion;
    NSInteger rt = cmd.resultType;
    int64_t rid = cmd.resultID;
    TGLActionCompletion ab = cmd.actionCompletion;
    id ar = cmd.actionResult;
    cmd.chatCompletion = nil;
    cmd.peerCompletion = nil;
    cmd.actionCompletion = nil;
    cmd.actionResult = nil;
    if (b) [self postMain:^{ b(err); }];
    if (pb) [self postMain:^{ pb(err ? 0 : rt, err ? 0 : rid, err); }];
    if (ab) [self postMain:^{ ab(err ? nil : ar, err); }];
}

- (void)publishChats
{
    unsigned dr, mr, cr;
    int df, mf, cf;
    tgl_peer o;
    if (!_chats) return;
    dr = tgl_chats_dialogs_rev(_chats);
    mr = tgl_chats_messages_rev(_chats);
    cr = tgl_chats_contacts_rev(_chats);
    df = tgl_chats_dialogs_loaded(_chats) | (tgl_chats_dialogs_complete(_chats) << 1) | (tgl_chats_archive_loaded(_chats) << 2) |
         (tgl_chats_archive_complete(_chats) << 3);
    cf = tgl_chats_contacts_loaded(_chats);
    o = tgl_chats_opened(_chats);
    mf = tgl_chats_history_loaded(_chats) | (tgl_chats_history_complete(_chats) << 1) | ((int)o.type << 2);
    if (_forceDialogs || dr != _pubDialogsRev || df != _pubDialogsFlags) {
        TGLDialogsSnapshot *snap;
        _forceDialogs = NO;
        _pubDialogsRev = dr;
        _pubDialogsFlags = df;
        snap = [_builder dialogsFromStore:_chats];
        if (snap) [TGLChats submitDialogs:snap environment:_threadEnv];          /* nil: only presence changed, the list is the same objects */
    }
    if (_forceMessages || mr != _pubMessagesRev || mf != _pubMessagesFlags) {
        _forceMessages = NO;
        _pubMessagesRev = mr;
        _pubMessagesFlags = mf;
        [TGLChats submitMessages:[_builder messagesFromStore:_chats generation:_threadGen] environment:_threadEnv];
    }
    if (_forceContacts || cr != _pubContactsRev || cf != _pubContactsFlags) {
        TGLContactsSnapshot *snap;
        _forceContacts = NO;
        _pubContactsRev = cr;
        _pubContactsFlags = cf;
        snap = [_builder contactsFromStore:_chats];
        if (snap) [TGLChats submitContacts:snap environment:_threadEnv];
    }
    /* The open chat's title, status and write permission, also without a dialog row. Cheap: one lookup and a hash. */
    if (o.type != TGL_PEER_NONE && (_forceInfo || dr != _pubInfoDialogsRev || cr != _pubInfoContactsRev || mf != _pubInfoFlags)) {
        TGLInfoSnapshot *snap;
        _forceInfo = NO;
        _pubInfoDialogsRev = dr;
        _pubInfoContactsRev = cr;
        _pubInfoFlags = mf;
        snap = [_builder infoFromStore:_chats generation:_threadGen];
        if (snap) [TGLChats submitInfo:snap environment:_threadEnv];
    }
    /* The own profile picture (Settings): from the store, so it is also there after a launch without network. */
    {
        const tgl_login_info *li = _c ? tgl_login_get(_c) : NULL;
        tgl_user_view me;
        int64_t pid = (li && li->state == TGL_LOGIN_READY && tgl_chats_user_find(_chats, li->user_id, &me)) ? me.photo_id : 0;
        if (_forceSelf || pid != _pubSelfPhoto) {
            _forceSelf = NO;
            _pubSelfPhoto = pid;
            [TGLChats submitSelfPhoto:pid environment:_threadEnv];
        }
    }
}

/* Logout, reset, logged-out: wipe the store (message texts), the snapshots and the cache (file and key). */
- (void)clearChats
{
    [self mediaReset];                      /* before the store: the loader reads it to renew references */
    [TGLImages wipeAllForTest:_testEnv];
    [self clearBook];                       /* before the store: the book merges into it; the file goes with deleteAll below */
    if (_chats) tgl_chats_clear(_chats);
    [_cache deleteAll];
    _cacheDirty = NO;
    _cacheSeenRev = _chats ? tgl_chats_cache_rev(_chats) : 0;
    _cacheDone = YES;
    [_unsent removeAllObjects];
    _unsentRetryAt = 0;
    [_builder reset];
    _forceDialogs = YES;
    _forceMessages = YES;
    _forceContacts = YES;
    _forceInfo = YES;
    _syncBackoff = 0;
    _syncRetryAt = 0;
    _contactsStale = NO;
    _contactsBackoff = 0;
    _contactsRetryAt = 0;
    _forceSelf = YES;
    [TGLChats submitResetForEnvironment:_threadEnv];
}

/* YES when the first unsent message may be worked on now (the caller checks connection, login and foreground). */
- (BOOL)unsentDueAt:(NSTimeInterval)now
{
    return [_unsent count] > 0 && now >= _unsentRetryAt;
}

/* Tells the main thread how far the upload of a voice message is (the bar of its bubble). */
- (void)publishVoiceProgress:(int64_t)lid
{
    size_t sent = 0, total = 0;
    if (tgl_chats_send_progress(_chats, lid, &sent, &total) && total > 0)
        [TGLChats submitVoiceProgress:lid fraction:(float)((double)sent / (double)total) environment:_threadEnv];
}

/* One send action for the first unsent message. A text message goes in one call. A voice message does ONE step (one 32 KB part, or
 * the final sendMedia) and stays first in line until it is sent, so the order of the messages is kept while every loop turn still
 * serves commands, notifications and pictures in between. */
- (void)unsentStep
{
    int64_t lid = [[_unsent objectAtIndex:0] longLongValue];
    BOOL media = tgl_chats_send_progress(_chats, lid, NULL, NULL) != 0;      /* voice or photo: uploaded in steps */
    int rc;
    if (media) {
        rc = tgl_chats_send_step(_chats, lid);
        if (rc == 0) {
            [self publishVoiceProgress:lid];
            return;
        }
        [_unsent removeObjectAtIndex:0];
        [TGLChats submitVoiceProgress:lid fraction:-1 environment:_threadEnv];       /* sent, or failed: no bar any more */
        if (rc == 1) return;
    } else {
        [_unsent removeObjectAtIndex:0];
        rc = tgl_chats_send_perform(_chats, lid);       /* on error the message becomes FAILED */
    }
    /* Left the app or lost the network: try again after the reconnect. The random_id does not change, so the server drops a
     * duplicate; a voice message resumes after the parts already uploaded. Any other error waits for the user. */
    if (rc == TGL_ERR_INTERRUPTED || rc == TGL_ERR_NET) {
        [_unsent insertObject:[NSNumber numberWithLongLong:lid] atIndex:0];
        _unsentRetryAt = [NSDate timeIntervalSinceReferenceDate] + 1;
    }
    if (rc == TGL_ERR_RPC && media) {                    /* the reason of a refusal (dimensions, forbidden, ...) is shown with the failed message */
        const tgl_rpc_error *e = tgl_client_last_rpc_error(_c);
        NSString *why = e ? [TGLErrorText messageForRPC:[NSString stringWithUTF8String:e->message]] : nil;
        if (why) dispatch_async(dispatch_get_main_queue(), ^{ [[TGLChats sharedChats] noteSendFailureReason:why forLocalID:lid]; });
    }
    if (rc != TGL_OK && rc != TGL_ERR_ARG) [self noteChatFailure:rc];
}

/* YES when a send step would run now in foreground: the poll then does not wait. */
- (BOOL)sendDue
{
    if (!_connected || ![self isReady] || ![self idleInForeground]) return NO;
    return [self unsentDueAt:[NSDate timeIntervalSinceReferenceDate]];
}

/* After every command and poll slice: unsent messages, sync, snapshots. */
- (BOOL)chatStep
{
    BOOL busy = NO, sentTurn = NO;
    if (!_chats) return NO;
    if (_connected && [self idleInForeground] && [self isReady]) {
        NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
        if ([self unsentDueAt:now] && !(_unsentTurn && [self mediaDue])) {
            [self unsentStep];                               /* ONE network action; a voice upload continues next turn */
            busy = YES;
            sentTurn = YES;
        } else if (_contactsStale && now >= _contactsRetryAt && (now < _syncRetryAt || !tgl_chats_needs_sync(_chats))) {
            int rc = tgl_chats_load_contacts(_chats);
            busy = YES;
            if (rc == TGL_OK) {
                _contactsStale = NO;
                _contactsBackoff = 0;
            } else {
                [self noteChatFailure:rc];
                if (rc == TGL_ERR_RPC || rc == TGL_ERR_ARG) _contactsStale = NO;       /* will not get better by itself */
                _contactsBackoff = _contactsBackoff ? (_contactsBackoff * 2 > TGL_BACKOFF_MAX_S ? TGL_BACKOFF_MAX_S : _contactsBackoff * 2) : 2;
                _contactsRetryAt = now + _contactsBackoff;
            }
        } else if (now >= _syncRetryAt && !tgl_chats_needs_sync(_chats) && tgl_chats_history_loaded(_chats) &&
                   tgl_chats_reply_fetch(_chats) > 0) {
            busy = YES;                                      /* quoted originals that no cache held: one batched, rate limited request */
        } else if (now >= _syncRetryAt && tgl_chats_needs_sync(_chats)) {
            int rc = tgl_chats_sync(_chats);
            busy = YES;
            if (rc == TGL_OK) {
                _syncBackoff = 0;
            } else {
                [self noteChatFailure:rc];                   /* network errors reconnect (and mark everything stale) */
                if (rc == TGL_ERR_INTERRUPTED) {
                    _syncRetryAt = 0;
                } else {
                    _syncBackoff = _syncBackoff ? (_syncBackoff * 2 > TGL_BACKOFF_MAX_S ? TGL_BACKOFF_MAX_S : _syncBackoff * 2) : 2;
                    _syncRetryAt = now + _syncBackoff;
                }
            }
        }
    }
    _unsentTurn = sentTurn;
    [self publishChats];
    return busy;
}

/* Network preconditions of a chat command: never hammer a server that is in backoff. */
- (int)prepareChatNetwork:(NSError **)err
{
    if (![self isReady]) {
        *err = [self simpleError:TGLClientErrorLoggedOut];
        return TGL_ERR_LOGGED_OUT;
    }
    if (_connected) return TGL_OK;
    if (!_wantConnected || [NSDate timeIntervalSinceReferenceDate] < _nextAttempt) {
        *err = [self simpleError:TGL_ERR_NET];
        return TGL_ERR_NET;
    }
    return [self connectNow:err];
}

- (BOOL)isOpenChatForCommand:(TGLClientCommand *)cmd
{
    tgl_peer o;
    if (cmd.generation != _threadGen) return NO;
    o = tgl_chats_opened(_chats);
    return (NSInteger)o.type == cmd.peerType && o.id == cmd.peerID;
}

- (void)removeUnsent:(int64_t)lid
{
    [_unsent removeObject:[NSNumber numberWithLongLong:lid]];
}

- (void)runChatCommand:(TGLClientCommand *)cmd
{
    NSError *err = nil;
    int rc = TGL_OK;
    tgl_peer peer, none;
    peer.type = (tgl_peer_type)cmd.peerType;
    peer.id = cmd.peerID;
    none.type = TGL_PEER_NONE;
    none.id = 0;

    if (!_chats) {
        cmd.arg1 = nil;
        TGLWipeBlob(cmd);
        [self completeChat:cmd error:[self simpleError:TGLClientErrorInternal]];
        return;
    }
    switch (cmd.kind) {
    case TGLCmdChatOpen:
        _threadGen = cmd.generation;
        _forceMessages = YES;
        _forceInfo = YES;
        rc = tgl_chats_open(_chats, peer);
        if (rc != TGL_OK) {
            (void)tgl_chats_open(_chats, none);
            err = [self simpleError:rc];
        }
        break;
    case TGLCmdChatClose:
        _threadGen = cmd.generation;
        _forceMessages = YES;
        _forceInfo = YES;
        (void)tgl_chats_open(_chats, none);
        break;
    case TGLCmdChatSend:
        if (![self isOpenChatForCommand:cmd]) {
            err = [self simpleError:TGLClientErrorInterrupted];
        } else {
            const char *u = [(cmd.arg1 ? cmd.arg1 : @"") UTF8String];
            int64_t lid = tgl_chats_send_begin(_chats, u ? u : "");
            if (lid > 0 && cmd.targetID > 0) (void)tgl_chats_send_set_reply(_chats, lid, (int)cmd.targetID);   /* before the first try */
            if (lid > 0) [_unsent addObject:[NSNumber numberWithLongLong:lid]];     /* performed when connected */
            else err = [self simpleError:(NSInteger)lid];
        }
        break;
    case TGLCmdChatSendVoice:
        if (![self isOpenChatForCommand:cmd]) {
            err = [self simpleError:TGLClientErrorInterrupted];
        } else {
            int64_t lid = tgl_chats_send_voice_begin(_chats, (const uint8_t *)[cmd.blob bytes], [cmd.blob length], (int)cmd.seconds,
                                                     [cmd.blob2 length] == TGL_VOICE_WAVE_BYTES ? (const uint8_t *)[cmd.blob2 bytes] : NULL);
            if (lid > 0 && cmd.targetID > 0) (void)tgl_chats_send_set_reply(_chats, lid, (int)cmd.targetID);
            if (lid > 0) [_unsent addObject:[NSNumber numberWithLongLong:lid]];     /* uploaded step by step when connected */
            else err = [self simpleError:(NSInteger)lid];
        }
        TGLWipeBlob(cmd);
        break;
    case TGLCmdChatSendPhoto:
        if (![self isOpenChatForCommand:cmd]) {
            err = [self simpleError:TGLClientErrorInterrupted];
        } else {
            /* The same pipeline as a voice message: pending at once, uploaded one step per loop turn, same random_id on every retry. */
            const char *u = [(cmd.arg1 ? cmd.arg1 : @"") UTF8String];
            int64_t lid = tgl_chats_send_photo_begin(_chats, (const uint8_t *)[cmd.blob bytes], [cmd.blob length], u ? u : "");
            if (lid > 0 && cmd.targetID > 0) (void)tgl_chats_send_set_reply(_chats, lid, (int)cmd.targetID);
            if (lid > 0) [_unsent addObject:[NSNumber numberWithLongLong:lid]];
            else err = [self simpleError:(NSInteger)lid];
        }
        TGLWipeBlob(cmd);
        break;
    case TGLCmdChatDiscard:
        [self removeUnsent:cmd.localID];
        [TGLChats submitVoiceProgress:cmd.localID fraction:-1 environment:_threadEnv];
        rc = tgl_chats_send_discard(_chats, cmd.localID);
        if (rc != TGL_OK) err = [self simpleError:rc];
        break;
    case TGLCmdProfileLocal:                              /* what is known, no network: the screen shows it at once */
        cmd.actionResult = [_builder profileFromStore:_chats peer:peer];
        break;
    default:                                              /* network commands */
        if ((cmd.kind == TGLCmdChatLoadOlder || cmd.kind == TGLCmdChatMarkRead) && ![self isOpenChatForCommand:cmd]) {
            err = [self simpleError:TGLClientErrorInterrupted];
            break;
        }
        rc = [self prepareChatNetwork:&err];
        if (rc != TGL_OK) break;
        switch (cmd.kind) {
        case TGLCmdChatLoadDialogs: rc = tgl_chats_load_more_dialogs(_chats); break;
        case TGLCmdChatLoadArchive: rc = tgl_chats_archive_load_more(_chats); break;
        case TGLCmdChatLoadOlder:   rc = tgl_chats_load_older(_chats); break;
        case TGLCmdChatMarkRead:    rc = tgl_chats_mark_read(_chats); break;
        case TGLCmdChatRetry:
            [self removeUnsent:cmd.localID];
            if (tgl_chats_send_progress(_chats, cmd.localID, NULL, NULL)) {
                /* A voice message: back into the queue, uploaded one step per loop turn (resumes where it stopped). */
                [_unsent addObject:[NSNumber numberWithLongLong:cmd.localID]];
                _unsentRetryAt = 0;
                rc = TGL_OK;
            } else {
                rc = tgl_chats_send_perform(_chats, cmd.localID);
            }
            break;
        case TGLCmdChatVoiceListened: rc = tgl_chats_voice_listened(_chats, peer, (int)cmd.localID); break;
        case TGLCmdActEdit: {
            const char *u = [(cmd.arg1 ? cmd.arg1 : @"") UTF8String];
            rc = [cmd.entries count] == 1 ? tgl_chats_edit_message(_chats, peer, [[cmd.entries objectAtIndex:0] intValue], u ? u : "")
                                          : TGL_ERR_ARG;
            break;
        }
        case TGLCmdActDelete:
        case TGLCmdActForward: {
            int ids[101];
            size_t n = [cmd.entries count], i;
            if (n == 0 || n > 100) { rc = TGL_ERR_ARG; break; }
            for (i = 0; i < n; i++) ids[i] = [[cmd.entries objectAtIndex:i] intValue];
            if (cmd.kind == TGLCmdActDelete) {
                rc = tgl_chats_delete_messages(_chats, peer, ids, n, cmd.flag ? 1 : 0);
            } else {
                tgl_peer to;
                to.type = (tgl_peer_type)cmd.targetType;
                to.id = cmd.targetID;
                rc = tgl_chats_forward_messages(_chats, peer, ids, n, to);       /* never repeated here: see TGLActionOp */
            }
            break;
        }
        case TGLCmdProfileLoad:     rc = tgl_chats_load_profile(_chats, peer); break;
        case TGLCmdProfilePhotos:   rc = tgl_chats_load_profile_photos(_chats, peer, cmd.flag ? 1 : 0); break;
        case TGLCmdActMute:         rc = tgl_chats_set_mute(_chats, peer, (int)cmd.seconds); break;
        case TGLCmdActArchive:      rc = tgl_chats_set_archived(_chats, peer, cmd.flag ? 1 : 0); break;
        case TGLCmdContactsLoad:    rc = tgl_chats_load_contacts(_chats); break;
        case TGLCmdContactDelete:   rc = tgl_chats_delete_contact(_chats, cmd.localID); break;
        case TGLCmdContactAdd:
        case TGLCmdContactResolve: {
            tgl_peer out;
            const char *a1 = [(cmd.arg1 ? cmd.arg1 : @"") UTF8String];
            const char *a2 = [(cmd.arg2 ? cmd.arg2 : @"") UTF8String];
            const char *a3 = [(cmd.arg3 ? cmd.arg3 : @"") UTF8String];
            out.type = TGL_PEER_NONE;
            out.id = 0;
            if (cmd.kind == TGLCmdContactAdd) rc = tgl_chats_add_contact(_chats, a1 ? a1 : "", a2 ? a2 : "", a3 ? a3 : "", &out);
            else rc = tgl_chats_resolve_username(_chats, a1 ? a1 : "", &out);
            if (rc == TGL_OK) {
                cmd.resultType = (NSInteger)out.type;
                cmd.resultID = out.id;
            }
            break;
        }
        default:                    rc = TGL_ERR_ARG; break;
        }
        if (rc != TGL_OK) {
            err = [self errorForRC:rc];
            [self noteChatFailure:rc];
        }
        if (cmd.kind == TGLCmdProfileLoad || cmd.kind == TGLCmdProfilePhotos)      /* also after a failure: what is known stays */
            cmd.actionResult = [_builder profileFromStore:_chats peer:peer];
        break;
    }
    cmd.entries = nil;
    cmd.arg1 = nil;                                       /* message text, phone number: do not keep it */
    cmd.arg2 = nil;
    cmd.arg3 = nil;
    [self publishChats];                                  /* before the completion, so the UI never sees it first */
    [self completeChat:cmd error:err];
}

@end
