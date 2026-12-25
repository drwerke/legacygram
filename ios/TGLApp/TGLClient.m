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
#import "TGLSecretChats.h"
#import "TGLClient.h"
#import "TGLSendFiles.h"
#import "TGLFileSend.h"
#import "TGLAlbumViewControllers.h"
#import "TGLVideoPrep.h"
#import "TGLShared.h"
#import "TGLVideoHW.h"
#import "TGLCallsInternal.h"
#import "TGLAudio.h"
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
#import "TGLSeen.h"
#import "TGLGroups.h"
#import "TGLRich.h"
#include "tgl_chats_react.h"
#import "TGLBots.h"
#include "tgl_chats_poll.h"
#import "TGLImagesInternal.h"
#import "TGLVideoPlayer.h"
#import "TGLImages.h"
#import "TGLWallpaper.h"
#include "tgl_model.h"
#include <sys/sysctl.h>
#import "TGLDiagnostics.h"
#import "TGLKeepAlive.h"
#import "TGLNotifier.h"
#import "TGLNotifySettings.h"
#import <UIKit/UIKit.h>
#include "tgl_client.h"
#include "tgl_common.h"
#include "tgl_chats.h"
#import "TGLMore.h"
#import "TGLStickers.h"
#import "TGLClientGifs.h"
#import "TGLThreads.h"
#include "tgl_media.h"
#import "TGLFileOpener.h"
#include "tgl_voice.h"
#include "tgl_book.h"
#include "tgl_wakebudget.h"
#include <mach/mach.h>
#include <pthread.h>
#include <sys/resource.h>
#include "tgl_cache.h"
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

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

#define TGL_POLL_SLICE_MS 1000     /* idle wake-ups only: commands and messages end the poll at once (see signalThread) */
#define TGL_CACHE_QUIET_S 60       /* a busy account is saved this often; going to background always saves */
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
    TGLCmdChatSend, TGLCmdChatRetry, TGLCmdChatDiscard, TGLCmdChatSendVoice, TGLCmdChatSendPhoto, TGLCmdChatSendVideo, TGLCmdChatSendFile, TGLCmdChatSendAlbum, TGLCmdChatVoiceListened,
    TGLCmdContactsLoad, TGLCmdContactAdd, TGLCmdContactDelete, TGLCmdContactResolve,
    TGLCmdActEdit, TGLCmdActDelete, TGLCmdActForward, TGLCmdProfileLocal, TGLCmdProfileLoad, TGLCmdProfilePhotos, TGLCmdActMute,
    TGLCmdChatLoadArchive, TGLCmdActArchive,
    TGLCmdSharedLocal, TGLCmdShared, TGLCmdActSeen, TGLCmdActGroups, TGLCmdGroupsLocal, TGLCmdReactLocal, TGLCmdReact, TGLCmdBot,
    TGLCmdStkLocal, TGLCmdStkNet, TGLCmdStkSend,
    TGLCmdSecretShown,
    TGLCmdStore, TGLCmdStoreLocal,                       /* a block of TGLMore on the chat store */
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
@property (nonatomic, strong) TGLOutFile *file;                  /* the same for a file sent as it is */
@property (nonatomic, strong) TGLOutVideo *video;                /* a video to send: its file is ours until the core takes it */
@property (nonatomic, copy) NSData *blob2;                       /* voice message: the packed waveform */
@property (nonatomic) NSInteger targetType, seconds;
@property (nonatomic) NSInteger ttl;                             /* view once / timer of the media to send, 0 = ordinary */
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
@property (nonatomic, copy) int (^work)(struct tgl_chats *chats);
@property (nonatomic, copy) TGLBookPrepareCompletion bookCompletion;
- (BOOL)isBook;
- (BOOL)isChat;
- (BOOL)isLocal;               /* chat command that never needs the network */
@end
@implementation TGLClientCommand
@synthesize blob, blob2, actionCompletion, actionResult, targetType, seconds, targetID;
@synthesize kind, arg1, arg2, arg3, completion, chatCompletion, peerCompletion, resultType, resultID, peerType, peerID, localID, generation, env;
@synthesize entries, flag, bookCompletion, work;
- (BOOL)isBook { return kind >= TGLCmdBookPrepare; }
- (BOOL)isChat { return kind >= TGLCmdChatLoadDialogs && kind < TGLCmdBookPrepare; }
/* Book commands only touch the in-memory book (no network), so they also run in background, in order. */
- (BOOL)isLocal { return kind == TGLCmdReactLocal || kind == TGLCmdGroupsLocal || kind == TGLCmdStoreLocal || kind == TGLCmdSetKeys || kind == TGLCmdProfileLocal || kind == TGLCmdSharedLocal || kind == TGLCmdChatOpen || kind == TGLCmdChatClose || kind == TGLCmdChatSend || kind == TGLCmdChatSendVoice || kind == TGLCmdChatSendPhoto || kind == TGLCmdChatSendVideo || kind == TGLCmdChatSendFile || kind == TGLCmdChatSendAlbum || kind == TGLCmdChatDiscard || kind == TGLCmdStkLocal || kind == TGLCmdStkSend || kind == TGLCmdSecretShown || [self isBook]; }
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
    TGLActBgEnter, TGLActBgLeave, TGLActBgWake, TGLActBgServe, TGLActNetwork, TGLActHook, TGLActCallBg, TGLActCallBgEnd
};

/* ------------------------------------------------------------------------------------------------------ */
@implementation TGLClient {
    /* shared, guarded by _cond */
    NSCondition *_cond;
    int _wakeRead, _wakeWrite;               /* pipe that ends the socket poll of the client thread; -1 when not available */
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
    tgl_stickers *_stickers;                 /* sticker library over _chats; same lifetime */
    tgl_gifs *_gifs;                         /* saved GIFs and search, likewise (TGLGifs) */
    BOOL _stickersLoaded;                    /* the sealed file was read (or there is none): only then may it be rewritten */
    unsigned _stickersSavedRev;
    int64_t _callDiagAt;
    BOOL _callOwnThread;                   /* the voice does not need this thread every 10 ms */
    BOOL _callDiagLive;                    /* the voice engine was running at the last look: its final numbers are still to be saved */
    size_t _callLogSent;                     /* how many rows of the store's call log the UI already has */                     /* last time the call counters went to TGLDiagnostics */
    tgl_callaudio *_callaudio;               /* the voice of a call: network layer (ICE, DTLS, SRTP), Opus, jitter buffer; plugged into _callmgr, freed AFTER it */
    BOOL _callAudioOn;                       /* the audio unit was started for the current call */
    NSObject *_videoLock;                    /* guards _callaudio against the camera and render threads (withCallVideo:) */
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
    NSMutableDictionary *_sentVideos;        /* local id -> path of our second name of its file, until it is delivered (keepVideo:) */
    NSMutableArray *_unsent;                 /* local ids of PENDING messages not yet performed (text, and voice uploaded in steps) */
    NSTimeInterval _unsentRetryAt;           /* after a network error or an interruption: not before this time */
    BOOL _unsentTurn;                        /* the previous loop turn did a send step: the pictures get this one */
    BOOL _forceDialogs, _forceMessages;
    unsigned _pubDialogsRev, _pubMessagesRev, _pubContactsRev;
    unsigned _pubSharedRev;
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
    BOOL _cacheDirty, _cacheUrgent;          /* urgent: an unsent message is involved, save soon */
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
    void (^_callBackgroundHandler)(BOOL);
    BOOL _callBg;                            /* guarded by _cond: a call is (or was, until the background is entered again) alive in background */
    /* Wake budget (guarded by _cond): wake times for the sliding 300 s window, and the end of the running wake's task. */
    tgl_wb _wb;
    NSTimeInterval _wakeTaskEnd;
}

@synthesize connectionState = _connectionState, dc = _dc, loginInfo = _loginInfo, environmentGeneration = _envGen;
@synthesize keepsConnectionInBackground = _keepsBackground, wakeHandler = _wakeHandler, wakeExtendHandler = _wakeExtendHandler, callBackgroundHandler = _callBackgroundHandler, keysState = _keysState;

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
        _videoLock = [[NSObject alloc] init];
        int fds[2];
        _wakeRead = _wakeWrite = -1;
        if (pipe(fds) == 0) {
            if (fcntl(fds[0], F_SETFL, O_NONBLOCK) == 0 && fcntl(fds[1], F_SETFL, O_NONBLOCK) == 0) {
                _wakeRead = fds[0];
                _wakeWrite = fds[1];
            } else {
                close(fds[0]);
                close(fds[1]);
            }
        }
        _queue = [NSMutableArray array];
        _suspendWaiters = [NSMutableArray array];
        _wakeWaiters = [NSMutableArray array];
        tgl_wb_init(&_wb);
        _unsent = [NSMutableArray array];
        _sentVideos = [NSMutableDictionary dictionary];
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

/* Called with _cond held. The thread sleeps either on the condition or in the socket poll: reach it in both places. A full
 * pipe already means "wake up". */
- (void)signalThread
{
    uint8_t b = 0;
    [_cond broadcast];
    if (_wakeWrite >= 0) (void)write(_wakeWrite, &b, 1);
}

/* Main thread. The command belongs to the server in use now: a later switch fails it, a switch that was asked for earlier
 * leaves it alone. */
- (void)push:(TGLClientCommand *)cmd
{
    cmd.env = _envGen;
    [_cond lock];
    [_queue addObject:cmd];
    [self signalThread];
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

- (void)sendVoice:(NSMutableData *)ogg durationMs:(NSInteger)durationMs waveform:(NSData *)wave replyTo:(int32_t)replyTo ttl:(NSInteger)ttl
        peerType:(NSInteger)peerType peerID:(int64_t)peerID generation:(NSUInteger)generation
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdChatSendVoice;
    cmd.targetID = replyTo;
    cmd.blob = ogg;                            /* the user's speech: wiped after use, never logged */
    cmd.blob2 = wave;
    cmd.seconds = durationMs;
    cmd.ttl = ttl;
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.generation = generation;
    [self push:cmd];
}

- (void)sendPhoto:(NSMutableData *)jpeg caption:(NSString *)caption replyTo:(int32_t)replyTo ttl:(NSInteger)ttl peerType:(NSInteger)peerType
          peerID:(int64_t)peerID generation:(NSUInteger)generation
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdChatSendPhoto;
    cmd.targetID = replyTo;
    cmd.blob = jpeg;                           /* the user's picture: wiped after use, never logged */
    cmd.ttl = ttl;
    cmd.arg1 = caption;                        /* cleared after use, never logged */
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.generation = generation;
    [self push:cmd];
}

- (void)sendVideo:(TGLOutVideo *)video caption:(NSString *)caption replyTo:(int32_t)replyTo ttl:(NSInteger)ttl peerType:(NSInteger)peerType
          peerID:(int64_t)peerID generation:(NSUInteger)generation
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdChatSendVideo;
    cmd.targetID = replyTo;
    cmd.video = video;
    cmd.ttl = ttl;
    cmd.arg1 = caption;
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.generation = generation;
    [self push:cmd];
}

- (void)sendAlbum:(NSArray *)items caption:(NSString *)caption replyTo:(int32_t)replyTo peerType:(NSInteger)peerType
           peerID:(int64_t)peerID generation:(NSUInteger)generation completion:(TGLChatOpCompletion)completion
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdChatSendAlbum;
    cmd.targetID = replyTo;
    cmd.entries = items;
    cmd.arg1 = caption;
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.generation = generation;
    cmd.chatCompletion = completion;
    [self push:cmd];
}

/* Every item becomes a pending message, or none: a refused one (rights, size) takes the others with it, so that nothing goes out
 * that is less than what the user confirmed. Returns 0 or the error. */
- (NSInteger)beginAlbum:(NSArray *)items caption:(NSString *)caption replyTo:(int)replyTo
{
    NSMutableArray *made = [NSMutableArray array];
    const char *u = [(caption ? caption : @"") UTF8String];
    int64_t album = (int64_t)(((uint64_t)arc4random() << 30) ^ arc4random()) + 1;
    int64_t lid = 0;
    NSUInteger i;
    for (i = 0; i < [items count]; i++) {
        TGLAlbumItem *item = [items objectAtIndex:i];
        TGLOutVideo *ov = item.video;
        const char *words = i == 0 && u ? u : "";
        if (lid < 0) { [item discard]; continue; }
        if (item.ttl && [items count] != 1) { [item discard]; lid = TGL_ERR_ARG; continue; }
        if (ov) {
            tgl_video_out o;
            NSString *kept = item.ttl ? nil : [self keepVideo:ov];
            memset(&o, 0, sizeof o);
            o.path = [ov.path fileSystemRepresentation];
            o.thumb = (const uint8_t *)[ov.thumb bytes]; o.thumb_len = [ov.thumb length];
            o.caption = words;
            o.w = (int)ov.width; o.h = (int)ov.height; o.duration_ms = (int)ov.durationMs;
            o.has_audio = ov.hasAudio;
            lid = tgl_chats_send_video_begin(_chats, &o);
            [self video:kept isMessage:lid];
            item.video = nil;                                    /* the file is the core's now, whatever happens */
        } else {
            lid = tgl_chats_send_photo_begin(_chats, (const uint8_t *)[item.jpeg bytes], [item.jpeg length], words);
        }
        lid = [self pending:lid ttl:item.ttl];
        [item discard];
        if (lid < 0) continue;
        [made addObject:[NSNumber numberWithLongLong:lid]];
        if ([items count] > 1) (void)tgl_chats_send_set_album(_chats, lid, album);
        if (i == 0 && replyTo > 0) (void)tgl_chats_send_set_reply(_chats, lid, replyTo);
    }
    for (NSNumber *n in made) {
        if (lid < 0) (void)tgl_chats_send_discard(_chats, [n longLongValue]);
        else [self queueUnsent:[n longLongValue]];
    }
    return lid < 0 ? (NSInteger)lid : 0;
}

/* View once / timer chosen by the user: given to the message before its first try. When the core refuses, the message is dropped
 * and an error returned: it is never sent as an ordinary one. */
- (int64_t)pending:(int64_t)lid ttl:(NSInteger)ttl
{
    if (lid <= 0 || ttl == 0 || tgl_chats_send_set_ttl(_chats, lid, (int)ttl) == TGL_OK) return lid;
    (void)tgl_chats_send_discard(_chats, lid);
    return TGL_ERR_ARG;
}

- (void)noteNotSent:(TGLClientCommand *)cmd
{
    if (!cmd.ttl) return;
    [self postMain:^{
        [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:NSLocalizedString(@"once.failed", nil) delegate:nil
                          cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
    }];
}

- (void)sendFile:(TGLOutFile *)file caption:(NSString *)caption replyTo:(int32_t)replyTo peerType:(NSInteger)peerType
          peerID:(int64_t)peerID completion:(TGLChatOpCompletion)completion
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdChatSendFile;
    cmd.targetID = replyTo;
    cmd.file = file;
    cmd.arg1 = caption;
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.chatCompletion = completion;
    [self push:cmd];
}

/* A video we send must not be downloaded to be seen. The core deletes its file once it is sent, so the file gets a second name (a hard
 * link: no copy, same protection), and when the message has its id it goes into the sealed cache. nil when it is too big to be kept. */
- (NSString *)keepVideo:(TGLOutVideo *)video
{
    NSDictionary *a = [[NSFileManager defaultManager] attributesOfItemAtPath:video.path error:NULL];
    NSString *path;
    if (![TGLImages keepsVideoOfSize:[a fileSize]]) return nil;
    path = [TGLSendFiles newPathWithExtension:@"mp4"];
    return link([video.path fileSystemRepresentation], [path fileSystemRepresentation]) == 0 ? path : nil;
}

- (void)video:(NSString *)kept isMessage:(int64_t)lid
{
    if (!kept) return;
    if (lid > 0) [_sentVideos setObject:kept forKey:[NSNumber numberWithLongLong:lid]];
    else [TGLSendFiles remove:kept];
}

- (void)seedSentVideos
{
    for (NSNumber *n in [_sentVideos allKeys]) {
        NSString *path = [_sentVideos objectForKey:n];
        tgl_peer p;
        int mid = 0, st = tgl_chats_sent_id(_chats, [n longLongValue], &p, &mid);
        if (st == 0) continue;
        [_sentVideos removeObjectForKey:n];
        if (st > 0) {
            NSInteger type = (NSInteger)p.type;
            int64_t pid = p.id;
            [self postMain:^{ [[TGLImages sharedImages] seedVideoPeerType:type peerID:pid messageID:mid path:path]; }];
        } else {
            [TGLSendFiles remove:path];
        }
    }
}

- (void)forgetSentVideos
{
    for (NSString *path in [_sentVideos allValues]) [TGLSendFiles remove:path];
    [_sentVideos removeAllObjects];
}

- (tgl_gifs *)gifStore { return _gifs; }

/* Videos are uploaded for minutes: everything else goes in front of them. */
- (void)queueUnsent:(int64_t)lid
{
    NSUInteger at = 0;
    if (!tgl_chats_send_is_file(_chats, lid))
        while (at < [_unsent count] && !tgl_chats_send_is_file(_chats, [[_unsent objectAtIndex:at] longLongValue])) at++;
    else
        at = [_unsent count];
    [_unsent insertObject:[NSNumber numberWithLongLong:lid] atIndex:at];
}

- (void)actionOp:(TGLActionOp)op peerType:(NSInteger)peerType peerID:(int64_t)peerID messageIDs:(NSArray *)ids text:(NSString *)text
      targetType:(NSInteger)targetType targetID:(int64_t)targetID flag:(BOOL)flag seconds:(NSInteger)seconds
      completion:(TGLActionCompletion)completion
{
    static const TGLCommandKind kinds[] = {
        TGLCmdActEdit, TGLCmdActDelete, TGLCmdActForward, TGLCmdProfileLocal, TGLCmdProfileLoad, TGLCmdProfilePhotos, TGLCmdActMute,
        TGLCmdActArchive, TGLCmdSharedLocal, TGLCmdShared, TGLCmdActSeen, TGLCmdActGroups, TGLCmdGroupsLocal, TGLCmdReactLocal, TGLCmdReact, TGLCmdBot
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

- (void)stickerOp:(TGLStickerOp)op setID:(int64_t)setID accessHash:(int64_t)accessHash messageID:(int32_t)messageID
         peerType:(NSInteger)peerType peerID:(int64_t)peerID completion:(TGLActionCompletion)completion
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = op == TGLStickerOpCached ? TGLCmdStkLocal : TGLCmdStkNet;
    cmd.seconds = op;
    cmd.localID = setID;
    cmd.targetID = op == TGLStickerOpResolve ? messageID : accessHash;
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.actionCompletion = completion;
    [self push:cmd];
}

- (void)sendSticker:(int64_t)docID replyTo:(int32_t)replyTo peerType:(NSInteger)peerType peerID:(int64_t)peerID
         generation:(NSUInteger)generation completion:(TGLActionCompletion)completion
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdStkSend;
    cmd.localID = docID;
    cmd.targetID = replyTo;
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.generation = generation;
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
    [self signalThread];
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
    _callBg = NO;
    [self signalThread];
    [_cond unlock];
    _keepsBackground = NO;
}

- (void)endActivePhaseExpired
{
    [_cond lock];
    _serveStop = YES;
    _serveExpired = YES;
    [self signalThread];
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
        [self signalThread];
    }
    [_cond unlock];
    if (!run && completion) completion();                    /* nothing to do: the caller ends its background task */
}

/* Without a task the process can be suspended at any moment: a hold must not go on (see settleBeforeSleep). */
- (void)wakeTaskEnded
{
    [_cond lock];
    _wakeTaskEnd = 0;
    [_cond unlock];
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
    [self signalThread];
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
    [self signalThread];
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
    [self signalThread];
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
    {
        char machine[64];
        size_t n = sizeof machine - 1;
        memset(machine, 0, sizeof machine);
        model = sysctlbyname("hw.machine", machine, &n, NULL, 0) == 0 ? tgl_model_name(machine) : NULL;     /* "iPhone 3GS" */
        if (!model) model = [[[UIDevice currentDevice] model] UTF8String];                                   /* "iPhone" */
    }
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
    cfg.reject_strikes = TGL_REJECT_STRIKES;    /* a passing -404 is retried silently with the usual backoff */
    cfg.reject_window_ms = TGL_REJECT_WINDOW_MS;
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
    tgl_client_set_wake_fd(c, _wakeRead);
    _chats = tgl_chats_new(c);                 /* NULL: chat commands fail with an internal error */
    tgl_chats_set_video_device(_chats, TGLVideoDevice());   /* which version of a video is downloaded */
    _stickers = tgl_stickers_new(_chats);      /* NULL: sticker commands fail */
    _gifs = tgl_gifs_new(_chats);              /* NULL: GIF commands fail */
    _media = tgl_media_new(c, _chats);         /* NULL: pictures fail, nothing else is affected */
    _callmgr = tgl_callmgr_new(tgl_client_schema(c), TGLCallRpc, (__bridge void *)self);   /* NULL: calls are refused, nothing else is affected */
    if (_callmgr) {
        tgl_callaudio_opts aopt;
        tgl_callmedia media;
        memset(&aopt, 0, sizeof aopt);
        aopt.net.enable_ipv6 = 1;
        aopt.media_thread = 1;                       /* the voice must not wait for a request, the cache or the screen; the engine goes back to this thread by itself if its own brings nothing in (docs/CALLS.md) */
        aopt.video = 1;
        aopt.video_opts.device_class = TGLVideoDevice() == TGL_VDEV_3GS ? 0 : TGLVideoDevice() == TGL_VDEV_A4 ? 1 : 2;      /* 3GS, A4, A5 and later */
        aopt.video_opts.cores = (int)[[NSProcessInfo processInfo] processorCount];
        aopt.video_opts.threads = 1;                 /* the codec never runs on this thread */
        aopt.video_opts.hw = TGLVideoHWOps();        /* H.264 where the device can, decided when a call starts */
        aopt.video_opts.soft_h264 = 1;               /* decoding it by CPU costs a twentieth of VP8 */
        @synchronized (_videoLock) { _callaudio = tgl_callaudio_new(&aopt); }       /* NULL: the call is ended with "no voice" as before */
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
        [TGLFileOpener removeAllFiles];
        if (!_testEnv) [TGLWallpaper removePersonal];      /* the test server has its own login: it does not own the picture */
        TGLSecretWipe(_chats, _testEnv);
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
    if ([_unsent count]) _cacheUrgent = YES;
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
    NSTimeInterval due, most;
    if (!_cacheDirty) return 0;
    /* Every save rewrites the whole snapshot. In an account with busy groups it is never quiet, so the upper bound is what
     * sets the rate; only the user's own unsent messages need it short. */
    most = _cacheUrgent ? 15 : TGL_CACHE_QUIET_S;
    due = _cacheLastChange + 5;
    if (_cacheDirtySince + most < due) due = _cacheDirtySince + most;
    if (_cacheLastSave + most > due) due = _cacheLastSave + most;
    return due;
}

/* Small (ids and titles): written whenever it changed, which is rarely. */
- (void)saveStickersIfDirty
{
    const tgl_login_info *li;
    if (!_stickers || !_cache || !_stickersLoaded || ![self isReady] || tgl_stickers_rev(_stickers) == _stickersSavedRev) return;
    li = tgl_login_get(_c);
    if (li && [_cache saveStickers:_stickers userID:li->user_id]) _stickersSavedRev = tgl_stickers_rev(_stickers);
}

- (void)saveCacheIfDirty
{
    const tgl_login_info *li;
    [self saveStickersIfDirty];
    [self noteCache];
    if (!_cacheDirty || !_chats || !_cache || ![self isReady]) return;
    li = tgl_login_get(_c);
    _cacheLastSave = [NSDate timeIntervalSinceReferenceDate];
    if (li && [_cache saveFrom:_chats userID:li->user_id]) _cacheDirty = _cacheUrgent = NO;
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
    _stickers = NULL; _stickersLoaded = NO;
    TGLSecretForget();
    _gifs = NULL;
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
    [self forgetSentVideos];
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
    if (_stickers) tgl_stickers_free(_stickers);
    if (_gifs) tgl_gifs_free(_gifs);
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
                    /* A call in background, ringing included: first a background task of its own (the main queue is FIFO, so it begins
                     * before the tasks that end below), then this loop as in foreground. */
                    if (!_foreground && !_callBg) { _callBg = YES; action = TGLActCallBg; break; }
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
                    /* A call has just ended in background. The connected background was left for it, and its task and serving time
                     * are gone: sleeping here would leave the VoIP streams open with nobody listening. Every packet would then
                     * resume the app without being read or counted, until iOS kills it (15 wakes in 300 s). Enter it again. */
                    if (_callBg) { _callBg = NO; _bgEnterRequested = NO; action = TGLActCallBgEnd; break; }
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
            case TGLActCallBg:     [self callInBackground:YES]; break;
            case TGLActCallBgEnd:  [self callInBackground:NO]; break;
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
            {                                      /* a call came in during this work: its task begins before the ones below end */
                BOOL callBegins;
                [_cond lock];
                callBegins = _callPubAny && !_foreground && !_callBg;
                if (callBegins) _callBg = YES;
                [_cond unlock];
                if (callBegins) [self callInBackground:YES];
            }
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
                /* The link died just now. Unless the login or the key did too, stay in this mode like without a network: the serving
                 * loop reconnects at once, or else the 10-minute timer. Giving up would mean no notifications until the app is opened. */
                [self noteFailure:rc];
                res = TGLBgResultPingFailed;
                ok = !_blocked && [self isReady];
                if (ok && !_connected) { _backoff = 0; _nextAttempt = 0; [dg count:@"bgpingretry"]; }
                else if (!ok) tgl_client_set_background(_c, 0);
            }
        } else if (!_blocked) {
            /* No network right now: stay in this mode without a socket. The serving loop and the 10-minute timer reconnect;
             * giving up here would mean no notifications until the app is opened again. */
            tgl_client_set_background(_c, 1);                 /* for the connection the loop will make */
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
    rc = tgl_client_poll(_c, voiceDue ? 0 : (_callmgr && _callPubAny ? (_callOwnThread ? 40 : 10) : 1000));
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

/* Client thread -> the app delegate, which owns the background tasks. */
- (void)callInBackground:(BOOL)begins
{
    [[TGLDiagnostics shared] count:begins ? @"callbg.begin" : @"callbg.end"];
    [self postMain:^{ void (^h)(BOOL) = _callBackgroundHandler; if (h) h(begins); }];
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
        BOOL stop, taskOver;
        unsigned dr;
        size_t pend;
        int rc;
        [_cond lock];
        stop = _foreground || _pendingSwitch || _callPubAny;                   /* a call that rings has its own way (threadMain) */
        taskOver = _wakeTaskEnd == 0;
        [_cond unlock];
        if (taskOver) return YES;                                              /* decide again: without a task that is SLEEP or DISARMED */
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
    if (_c) {
        unsigned rj[TGL_REJECT_COUNT];
        TGLDiagnostics *dg = [TGLDiagnostics shared];
        tgl_client_reject_stats_take(_c, rj);
        [dg count:@"key404.connect" by:(NSInteger)rj[TGL_REJECT_CONNECT]];
        [dg count:@"key404.session" by:(NSInteger)rj[TGL_REJECT_SESSION]];
        [dg count:@"key404.media" by:(NSInteger)rj[TGL_REJECT_MEDIA]];
        [dg count:@"key404.shown" by:(NSInteger)rj[TGL_REJECT_SHOWN]];
    }
    if (!_chats) return;
    tgl_chats_reactn_enable(_chats, [TGLNotifySettings enabled] && [TGLNotifySettings reactions]);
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
        [dg count:@"ev.reaction" by:(NSInteger)st[TGL_NSTAT_RX_QUEUED]];
        [dg count:@"ev.reaction.skip" by:(NSInteger)st[TGL_NSTAT_RX_SKIPPED]];
        [dg count:@"ev.reaction.update" by:(NSInteger)st[TGL_NSTAT_RX_UPDATES]];
        [dg count:@"ev.reaction.muted" by:(NSInteger)st[TGL_NSTAT_RX_MUTED]];
        [dg count:@"ev.reaction.nolist" by:(NSInteger)st[TGL_NSTAT_RX_NOLIST]];
        [dg count:@"ev.reaction.mine" by:(NSInteger)st[TGL_NSTAT_RX_MINE]];
        [dg count:@"ev.reaction.seen" by:(NSInteger)st[TGL_NSTAT_RX_SEEN]];
        [dg count:@"ev.reaction.old" by:(NSInteger)st[TGL_NSTAT_RX_OLD]];
        [dg count:@"ev.reaction.edit" by:(NSInteger)st[TGL_NSTAT_RX_EDITS]];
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
        e.secret = ev[i].ttl || ev[i].expired;
        e.secretChat = ev[i].secret;
        e.expired = ev[i].expired != 0;
        e.summary = ev[i].summary != 0;
        e.silent = ev[i].silent != 0;
        e.group = ev[i].is_group != 0;
        e.sender = TGLStr(ev[i].sender);
        e.title = TGLStr(ev[i].title);
        e.text = TGLStr(ev[i].text);
        e.reaction = ev[i].reaction;
        e.known = ev[i].known != 0;
        e.noPreview = ev[i].no_preview != 0;
        e.emoji = TGLStr(ev[i].emoji);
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
    rc = tgl_client_poll(_c, ([self mediaDue] || [self bookDue] || [self sendDue]) ? 0 : (_callmgr && _callPubAny ? (_callOwnThread ? 40 : 10) : TGL_POLL_SLICE_MS));      /* a call: the voice ticks every 10 ms */      /* a chunk, batch or upload step is due: do not wait */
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
    [self signalThread];
    [_cond unlock];
}

- (void)secretShownPeerType:(NSInteger)peerType peerID:(int64_t)peerID messageID:(int32_t)messageID
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdSecretShown;
    cmd.peerType = peerType;
    cmd.peerID = peerID;
    cmd.localID = messageID;
    [self push:cmd];
}

- (void)cancelMediaJobKey:(NSString *)key
{
    [_cond lock];
    [_mediaInbox addObject:[key copy]];
    [self signalThread];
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
    case TGL_MEDIA_ERR_DISK: return TGLMediaStatusDisk;
    default: return TGLMediaStatusFailed;
    }
}

- (int)resolveSharedJob:(TGLMediaJob *)job index:(size_t)i ref:(tgl_media_ref *)ref
{
    tgl_message_view v;
    int rc;
    if (!tgl_chats_message_at(_chats, i, &v)) return TGL_ERR_ARG;
    if (job.path) rc = tgl_chats_message_file(_chats, i, ref);
    else if (job.voice) rc = tgl_chats_message_voice(_chats, i, ref);
    else if (job.imageFile) rc = tgl_chats_message_image(_chats, i, ref);
    else if (job.videoThumb && v.has_image) rc = tgl_chats_message_image_thumb(_chats, i, ref);
    else if (job.videoThumb) rc = tgl_chats_message_video_thumb(_chats, i, ref);
    else if (job.video) rc = tgl_chats_message_video(_chats, i, ref);
    else rc = v.photo_id == job.photoID ? tgl_chats_message_photo(_chats, i, job.boxW, job.boxH, ref, NULL, NULL) : TGL_ERR_ARG;
    return rc == TGL_OK ? TGL_OK : TGL_ERR_ARG;
}

/* The file reference for a job, from the store (so it is as fresh as the store). TGL_OK or an error. */
- (int)resolveJob:(TGLMediaJob *)job ref:(tgl_media_ref *)ref
{
    memset(ref, 0, sizeof *ref);
    if (!_chats) return TGL_ERR_ARG;
    if (job.secret) {
        /* The store holds no reference: the message is read from the server now (one network call). */
        tgl_secret_info info;
        tgl_peer p;
        p.type = (tgl_peer_type)job.peerType;
        p.id = job.peerID;
        if (![self isReady] || !_connected) return TGL_ERR_NET;
        return tgl_chats_secret_fetch(_chats, p, job.messageID, ref, &info);
    }
    if (job.messageID > 0 && !job.avatar && !job.profile && !job.sticker && !job.stickerThumb && !job.setThumb) {
        /* A message of the shared lists (the profile): its chat need not be open. */
        tgl_peer p;
        size_t at;
        p.type = (tgl_peer_type)job.peerType;
        p.id = job.peerID;
        if (tgl_chats_shared_index(_chats, p, job.messageID, &at)) return [self resolveSharedJob:job index:at ref:ref];
    }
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
    if (job.stickerThumb && job.messageID == 0 && _gifs && tgl_gifs_thumb_ref(_gifs, job.photoID, ref) == TGL_OK) return TGL_OK;
    if (job.setThumb || ((job.sticker || job.stickerThumb) && job.messageID == 0)) {
        /* Stickers of the library (the picker, a pending sticker), not of a message. */
        if (!_stickers) return TGL_ERR_ARG;
        if (job.setThumb) return tgl_stickers_set_thumb_ref(_stickers, job.photoID, ref) == TGL_OK ? TGL_OK : TGL_ERR_ARG;
        return tgl_stickers_ref(_stickers, job.photoID, job.stickerThumb ? 1 : 0, ref) == TGL_OK ? TGL_OK : TGL_ERR_ARG;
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
    if (job.video || job.videoThumb || job.imageFile || job.path) {
        /* A video message (the file or its real thumbnail) of the open chat, looked up by its server id. */
        tgl_peer o = tgl_chats_opened(_chats);
        size_t i = tgl_chats_message_count(_chats);
        tgl_message_view v;
        if ((NSInteger)o.type != job.peerType || o.id != job.peerID || job.messageID <= 0) return TGL_ERR_ARG;
        while (i-- > 0) {
            if (!tgl_chats_message_at(_chats, i, &v) || v.id != job.messageID) continue;
            if (job.path) return tgl_chats_message_file(_chats, i, ref) == TGL_OK ? TGL_OK : TGL_ERR_ARG;
            if (job.imageFile) return tgl_chats_message_image(_chats, i, ref) == TGL_OK ? TGL_OK : TGL_ERR_ARG;
            if (job.videoThumb && v.has_image) return tgl_chats_message_image_thumb(_chats, i, ref) == TGL_OK ? TGL_OK : TGL_ERR_ARG;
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
        int rrc = [self resolveJob:j ref:&ref];
        if (rrc != TGL_OK) {
            [_mediaWaiting removeObject:j];
            [_mediaTasks removeObjectForKey:j.key];
            [self finishJob:j data:nil status:j.secret ? TGLMediaStatusForCode(rrc) : TGLMediaStatusFailed];
            if (j.secret) [self publishChats];            /* it may have turned out expired */
            continue;
        }
        id_ = j.path ? tgl_media_request_file(_media, &ref, j.priority, [j.path fileSystemRepresentation])
                     : tgl_media_request(_media, &ref, j.priority);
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
            [self finishJob:j data:nil status:TGLMediaStatusForCode((int)id_)];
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
        if (res.result == TGL_OK && job.path && !res.data) {
            st = TGLMediaStatusOK;                   /* the file is where the job asked for it */
        } else if (res.result == TGL_OK && res.data) {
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

- (void)withCallVideo:(void (^)(void *video))block
{
    @synchronized (_videoLock) {
        if (_callaudio && tgl_callaudio_video(_callaudio)) block(tgl_callaudio_video(_callaudio));
    }
}

- (void)callCommand:(TGLCallCommand)command userID:(int64_t)userID flag:(BOOL)flag
{
    NSDictionary *d = [NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithInteger:command], @"k",
                       [NSNumber numberWithLongLong:userID], @"u", [NSNumber numberWithBool:flag], @"f", nil];
    [_cond lock];
    [_callInbox addObject:d];
    [self signalThread];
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
    s.video = info->video != 0; s.camera = info->camera != 0; s.peerCamera = info->peer_camera != 0;
    s.published = [NSDate date];
    s.revision = info->rev;
    if (_chats && tgl_chats_user_find(_chats, info->peer_id, &u)) {
        /* never %s: NSString reads it as Mac Roman, which turns emoji and accents into other letters */
        name = [[NSString stringWithFormat:@"%@ %@", TGLStr(u.first_name), TGLStr(u.last_name)]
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
            /* The family joined from three people would show as three pictures: iOS 6 has the same family as one character. */
            if (u8 && !tgl_call_emoji_ios6_ok(info->emoji[i])) u8 = "\xf0\x9f\x91\xaa";
            [e addObject:u8 ? [NSString stringWithUTF8String:u8] : @"?"];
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
            if (tgl_callmgr_start(_callmgr, uid, hash, flag, tgl_client_now_ms()) == TGL_OK && flag)
                (void)tgl_callmgr_set_video(_callmgr, 1, 90, tgl_client_now_ms());      /* the camera controller corrects the turn */
            break;
        }
        case TGLCallCmdLogLoad: [self callLogLoadMore:flag]; break;
        case TGLCallCmdLogDelete: [self callLogDelete:(int)uid]; break;
        case TGLCallCmdAccept:
            if (tgl_callmgr_accept(_callmgr, tgl_client_now_ms()) == TGL_OK && flag) (void)tgl_callmgr_set_video(_callmgr, 1, 90, tgl_client_now_ms());
            break;
        case TGLCallCmdVideo:  (void)tgl_callmgr_set_video(_callmgr, flag, (int)uid, tgl_client_now_ms()); break;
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
        if (_callAudioOn) [[TGLCallAudio shared] setRingback:info.phase == TGL_CM_RINGING_OUT];
    }
    /* While the voice engine runs, and once more when it has stopped. Never otherwise: the engine keeps the counters of the last call,
     * and saving them again later, while ringing or after a call without voice, would give old numbers a new time. */
    if (_callaudio) {
        tgl_callaudio_stats st;
        tgl_callaudio_stats_get(_callaudio, &st);
        now = tgl_client_now_ms();
        if (st.active ? now - _callDiagAt >= 10000 : _callDiagLive) { _callDiagAt = now; [self callPublishDiagnostics]; }
        _callDiagLive = st.active != 0;
        _callOwnThread = st.active && st.own_thread;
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
            e.name = [[NSString stringWithFormat:@"%@ %@", TGLStr(u.first_name), TGLStr(u.last_name)]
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
    tgl_callaudio_diag now;
    static dispatch_queue_t q;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        q = dispatch_queue_create("org.legacygram.calldiag", DISPATCH_QUEUE_SERIAL);
        dispatch_set_target_queue(q, dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_LOW, 0));
    });
    tgl_callaudio_diag_get(_callaudio, &now);
    if (now.seconds == 0 && now.pump_stall_max_ms == 0 && now.main_stall_max_ms == 0) return;
    /* A hundred values and a file: never on the thread that serves the call. */
    int route = _callAudioOn ? TGLAudioRouteCode() : -1;
    dispatch_async(q, ^{ [TGLClient storeCallDiagnostics:now route:route]; });
}

/* How busy the processor was since the last sample: the whole device (the camera and the video chip are served by another process), this app, and
 * its main thread, in percent. */
+ (void)sampleProcessor:(TGLDiagnostics *)g
{
    static double wall0, app0, main0; static unsigned busy0, idle0;
    static mach_port_t mainThread;                   /* asked of the main thread itself: pthread_main_thread_np is not in iOS 6 */
    static dispatch_once_t once;
    host_cpu_load_info_data_t h;
    struct rusage ru;
    thread_basic_info_data_t t;
    mach_msg_type_number_t n = HOST_CPU_LOAD_INFO_COUNT;
    double wall = CFAbsoluteTimeGetCurrent(), app, mt = 0, dt = wall - wall0;
    mach_port_t mth;
    mach_port_t host = mach_host_self();
    BOOL ok = host_statistics(host, HOST_CPU_LOAD_INFO, (host_info_t)&h, &n) == KERN_SUCCESS;
    unsigned busy = ok ? h.cpu_ticks[CPU_STATE_USER] + h.cpu_ticks[CPU_STATE_SYSTEM] + h.cpu_ticks[CPU_STATE_NICE] : 0, idle = ok ? h.cpu_ticks[CPU_STATE_IDLE] : 0;
    mach_port_deallocate(mach_task_self(), host);
    dispatch_once(&once, ^{ dispatch_async(dispatch_get_main_queue(), ^{ __atomic_store_n(&mainThread, pthread_mach_thread_np(pthread_self()), __ATOMIC_RELEASE); }); });
    mth = __atomic_load_n(&mainThread, __ATOMIC_ACQUIRE);
    if (getrusage(RUSAGE_SELF, &ru) != 0) return;
    app = ru.ru_utime.tv_sec + ru.ru_stime.tv_sec + (ru.ru_utime.tv_usec + ru.ru_stime.tv_usec) / 1e6;
    n = THREAD_BASIC_INFO_COUNT;
    if (mth && thread_info(mth, THREAD_BASIC_INFO, (thread_info_t)&t, &n) == KERN_SUCCESS)
        mt = t.user_time.seconds + t.system_time.seconds + (t.user_time.microseconds + t.system_time.microseconds) / 1e6;
    if (dt > 1 && dt < 30) {
        unsigned b = busy - busy0, all = b + (idle - idle0);
        if (ok && all) [g setNumber:100.0 * b / all forKey:@"call.cpu_device_pct"];
        [g setNumber:100 * (app - app0) / dt forKey:@"call.cpu_app_pct"];
        if (mt > 0 && main0 > 0) [g setNumber:100 * (mt - main0) / dt forKey:@"call.cpu_main_thread_pct"];
    }
    wall0 = wall; app0 = app; main0 = mt; busy0 = busy; idle0 = idle;
}

+ (void)storeCallDiagnostics:(tgl_callaudio_diag)d route:(int)route
{
    TGLDiagnostics *g = [TGLDiagnostics shared];
    static const char *const what[] = { "?", "path", "gap", "vlevel", "mic", "video", "state" };
    NSMutableString *diary = [NSMutableString string];
    unsigned i = d.nev > TGL_CALL_EVENTS ? d.nev - TGL_CALL_EVENTS : 0;
    for (; i < d.nev; i++) {
        unsigned k = i % TGL_CALL_EVENTS;
        [diary appendFormat:@"%.1f %@ %d/%d; ", d.ev[k].ms / 1000.0, [NSString stringWithUTF8String:what[d.ev[k].what <= TGL_CE_STATE ? d.ev[k].what : 0]], d.ev[k].a, d.ev[k].b];
    }
    [g setText:diary forKey:@"call.diary"];
    [TGLClient sampleProcessor:g];
    {   /* every 10 s: second, processor of the device and of the app in percent; pictures since the last line: from the camera, taken, sent, received */
        static NSMutableString *load;
        static tgl_callaudio_diag was;
        if (!load || d.seconds < was.seconds || d.v_camera < was.v_camera || d.v_in < was.v_in) { load = [NSMutableString string]; memset(&was, 0, sizeof was); }
        if ([load length] < 1500 && d.seconds >= was.seconds + 5) {
            [load appendFormat:@"%u: %.0f/%.0f cam %u/%u/%u in %u; ", d.seconds, [g numberForKey:@"call.cpu_device_pct"], [g numberForKey:@"call.cpu_app_pct"],
                d.v_camera - was.v_camera, d.v_taken - was.v_taken, d.v_out - was.v_out, d.v_in - was.v_in];
            was = d;
            [g setText:load forKey:@"call.load"];
        }
    }
    [g setNumber:d.outgoing forKey:@"call.outgoing"];
    [g setNumber:d.media_thread forKey:@"call.media_thread"];
    [g setNumber:d.path_shunned forKey:@"call.path_shunned"];
    [g setNumber:d.sig_in forKey:@"call.sig_in"];
    [g setNumber:d.sig_rejected forKey:@"call.sig_rejected"];
    [g setNumber:d.sig_dropped forKey:@"call.sig_dropped"];
    [g setNumber:d.sig_send_failed forKey:@"call.sig_send_failed"];
    [g setNumber:d.sig_sent forKey:@"call.sig_sent"];
    [g setNumber:d.sig_resent forKey:@"call.sig_resent"];
    [g setNumber:d.sig_acked forKey:@"call.sig_acked"];
    [g setNumber:d.sig_duplicate forKey:@"call.sig_duplicate"];
    [g setNumber:d.sig_unparsed forKey:@"call.sig_unparsed"];
    [g setNumber:d.sig_gave_up forKey:@"call.sig_gave_up"];
    [g setNumber:d.neg_offers_out forKey:@"call.neg_offers_out"];
    [g setNumber:d.neg_offers_in forKey:@"call.neg_offers_in"];
    [g setNumber:d.neg_offers_held forKey:@"call.neg_offers_held"];
    [g setNumber:d.neg_answers_in forKey:@"call.neg_answers_in"];
    [g setNumber:d.neg_answers_out forKey:@"call.neg_answers_out"];
    [g setNumber:d.neg_resends forKey:@"call.neg_resends"];
    [g setNumber:d.neg_offer_sent_ms forKey:@"call.neg_offer_sent_ms"];
    [g setNumber:d.neg_answer_in_ms forKey:@"call.neg_answer_in_ms"];
    [g setNumber:d.neg_offer_in_ms forKey:@"call.neg_offer_in_ms"];
    [g setNumber:d.neg_answered_ms forKey:@"call.neg_answered_ms"];
    [g setNumber:d.dtls_ms forKey:@"call.dtls_ms"];
    [g setNumber:d.rtp_first_ms forKey:@"call.rtp_first_ms"];
    [g setNumber:d.first_voice_ms forKey:@"call.first_voice_ms"];
    [g setNumber:d.rtcp_in forKey:@"call.rtcp_in"];
    [g setNumber:d.peer_reports forKey:@"call.peer_reports"];
    [g setNumber:d.peer_lost forKey:@"call.peer_lost_packets"];
    [g setNumber:d.peer_loss_max_pct forKey:@"call.peer_loss_max_pct"];
    [g setNumber:d.mic_voice_s forKey:@"call.mic_voice_seconds"];
    [g setNumber:d.drop_early forKey:@"call.drop_early"];
    [g setNumber:d.drop_other forKey:@"call.drop_other"];
    [g setNumber:d.path_local forKey:@"call.path_local"];
    [g setNumber:d.path_remote forKey:@"call.path_remote"];
    [g setNumber:d.path_reflector forKey:@"call.path_reflector"];
    [g setNumber:d.p2p_allowed forKey:@"call.p2p_allowed"];
    [g setNumber:d.path_pairs forKey:@"call.path_pairs"];
    [g setNumber:d.path_switch_ms forKey:@"call.path_switch_ms"];
    [g setNumber:d.path_unknown forKey:@"call.path_unknown"];
    [g setNumber:d.path_quality_switches forKey:@"call.path_quality_switches"];
    [g setNumber:d.path_quality_reason forKey:@"call.path_quality_reason"];     /* 1 checks unanswered, 2 peer lost our voice, 3 we lost its voice, 4 silent, 5 silent while another path answered */
    [g setNumber:d.path_quality_loss_pct forKey:@"call.path_quality_loss_pct"];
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
    [g setNumber:d.v_in forKey:@"call.video_frames_in"];
    [g setNumber:d.v_out forKey:@"call.video_frames_out"];
    [g setNumber:d.v_dropped forKey:@"call.video_frames_dropped"];
    [g setNumber:d.v_lost forKey:@"call.video_frames_lost"];
    [g setNumber:d.v_dec_us forKey:@"call.video_decode_us"];
    [g setNumber:d.v_enc_us forKey:@"call.video_encode_us"];
    [g setNumber:d.v_level forKey:@"call.video_governor_level"];      /* 4 = video turned off */
    [g setNumber:d.v_cause forKey:@"call.video_governor_cause"];      /* 1 CPU, 2 decoder behind, 3 the voice */
    [g setNumber:d.v_tx_off forKey:@"call.video_camera_stopped"];
    [g setNumber:d.v_paused forKey:@"call.video_paused"];
    [g setNumber:d.v_tx_paused forKey:@"call.video_camera_paused"];
    [g setNumber:d.v_pauses forKey:@"call.video_pauses"];
    [g setNumber:d.v_codec_tx forKey:@"call.video_codec_sent"];          /* 0 none, 1 VP8, 2 H.264 */
    [g setNumber:d.v_codec_rx forKey:@"call.video_codec_received"];
    [g setNumber:d.v_hw forKey:@"call.video_hardware"];
    [g setNumber:d.v_hw_errors forKey:@"call.video_hardware_errors"];
    [g setNumber:d.v_hw_backend forKey:@"call.video_backend"];
    [g setNumber:d.v_hw_delay_ms forKey:@"call.video_writer_delay_ms"];
    [g setNumber:d.v_hw_restarts forKey:@"call.video_writer_restarts"];
    [g setNumber:d.v_hw_stalls forKey:@"call.video_writer_stalls"];
    [g setNumber:d.v_fallbacks forKey:@"call.video_hardware_fallbacks"];
    [g setNumber:d.v_keys_tx forKey:@"call.video_keyframes_sent"];
    [g setNumber:d.v_keys_rx forKey:@"call.video_keyframes_received"];
    [g setNumber:d.v_enc_wall_us forKey:@"call.video_encode_wall_us"];
    [g setNumber:d.v_dec_wall_us forKey:@"call.video_decode_wall_us"];
    [g setNumber:d.a_in forKey:@"call.voice_packets_in"];
    [g setNumber:d.a_ignored forKey:@"call.packets_ignored"];
    [g setNumber:d.connected_s forKey:@"call.connected_at_s"];
    [g setNumber:d.first_voice_s forKey:@"call.first_voice_at_s"];
    [g setNumber:d.mic_peak forKey:@"call.mic_peak"];                 /* 0..32768: silence on one side shows here */
    [g setNumber:d.out_peak forKey:@"call.speaker_peak"];
    if (route >= 0) [g setNumber:route forKey:@"call.route"];        /* 1 earpiece, 2 loudspeaker, 3 external */
    [g setNumber:d.v_nack_in forKey:@"call.video_nack_in"];
    [g setNumber:d.v_nack_out forKey:@"call.video_nack_out"];
    [g setNumber:d.v_pli_in forKey:@"call.video_pli_in"];
    [g setNumber:d.v_pli_out forKey:@"call.video_pli_out"];
    [g setNumber:d.v_tx_kbps forKey:@"call.video_send_kbps"];
    [g setNumber:d.v_remb_kbps forKey:@"call.video_remb_kbps"];
    [g setNumber:d.v_rx_w forKey:@"call.video_in_width"];
    [g setNumber:d.v_rx_h forKey:@"call.video_in_height"];
    [g setNumber:d.gov_level forKey:@"call.governor_level"];
    [g setNumber:d.voice_enc_us forKey:@"call.voice_encode_us"];            /* CPU time per 20 ms of voice */
    [g setNumber:d.voice_dec_us forKey:@"call.voice_decode_us"];
    [g setNumber:d.mic_overruns forKey:@"call.mic_overruns"];
    [g setNumber:d.dtls_first_ms forKey:@"call.dtls_first_ms"];             /* the first handshake packet of the peer: before it the path, after it the keys */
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
    @synchronized (_videoLock) {
        if (_callaudio) tgl_callaudio_free(_callaudio);
        _callaudio = NULL;
    }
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
    if (tgl_chats_shared_rev(_chats) != _pubSharedRev) {
        _pubSharedRev = tgl_chats_shared_rev(_chats);
        [self postMain:^{ [[NSNotificationCenter defaultCenter] postNotificationName:TGLSharedDidChangeNotification object:nil]; }];
    }
    dr = tgl_chats_dialogs_rev(_chats);
    mr = tgl_chats_messages_rev(_chats);
    cr = tgl_chats_contacts_rev(_chats);
    df = tgl_chats_dialogs_loaded(_chats) | (tgl_chats_dialogs_complete(_chats) << 1) | (tgl_chats_archive_loaded(_chats) << 2) |
         (tgl_chats_archive_complete(_chats) << 3);
    cf = tgl_chats_contacts_loaded(_chats);
    TGLMorePublish(_chats, _threadEnv);
    TGLSecretPublish(_chats, _testEnv);                 /* also enables the engine */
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
    if (TGLThreadStateChanged(_chats) || _forceMessages || mr != _pubMessagesRev || mf != _pubMessagesFlags) {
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
    [TGLFileOpener removeAllFiles];         /* a file downloaded to be opened elsewhere */
    [TGLWallpaper removePersonal];          /* the user's own picture */
    tgl_chats_secret_forget(_chats);
    TGLSecretWipe(_chats, _testEnv);                    /* secret chats: file and key, whether or not they were loaded */
    [self clearBook];                       /* before the store: the book merges into it; the file goes with deleteAll below */
    if (_chats) tgl_chats_clear(_chats);
    [_cache deleteAll];
    _stickersSavedRev = _stickers ? tgl_stickers_rev(_stickers) : 0;
    _stickersLoaded = YES;
    _cacheDirty = NO;
    _cacheSeenRev = _chats ? tgl_chats_cache_rev(_chats) : 0;
    _cacheDone = YES;
    [_unsent removeAllObjects];
    [self forgetSentVideos];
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
    BOOL once = tgl_chats_send_ttl(_chats, lid) != 0;
    int rc;
    if (media) {
        rc = tgl_chats_send_step(_chats, lid);
        if (rc == 0) {
            [self publishVoiceProgress:lid];
            return;
        }
        [_unsent removeObjectAtIndex:0];
        if (rc == TGL_CHATS_ALBUM_WAIT) [self publishVoiceProgress:lid];             /* uploaded: full until the album goes */
        else [TGLChats submitVoiceProgress:lid fraction:-1 environment:_threadEnv];  /* sent, or failed: no bar any more */
        if (rc > 0) {
            if (once) [self saveCacheIfDirty];          /* the sealed cache must not keep what is to be seen once */
            return;
        }
    } else {
        [_unsent removeObjectAtIndex:0];
        rc = tgl_chats_send_perform(_chats, lid);       /* on error the message becomes FAILED */
    }
    /* Left the app or lost the network: try again after the reconnect. The random_id does not change, so the server drops a
     * duplicate; a voice message resumes after the parts already uploaded. Any other error waits for the user. */
    if (rc == TGL_ERR_INTERRUPTED || rc == TGL_ERR_NET) {
        /* a big file goes back to the end of the line: texts written while offline must not wait for it */
        if (tgl_chats_send_is_file(_chats, lid)) [self queueUnsent:lid];
        else [_unsent insertObject:[NSNumber numberWithLongLong:lid] atIndex:0];
        _unsentRetryAt = [NSDate timeIntervalSinceReferenceDate] + 1;
    }
    if (rc == TGL_ERR_RPC) {                             /* the reason of a refusal of media (dimensions, forbidden, ...) is shown with the failed message */
        const tgl_rpc_error *e = tgl_client_last_rpc_error(_c);
        NSString *why = e && (media || strstr(e->message, "STICKER")) ? [TGLErrorText messageForRPC:[NSString stringWithUTF8String:e->message]] : nil;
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
    if ([_sentVideos count]) [self seedSentVideos];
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
                   (tgl_chats_reply_fetch(_chats) > 0 || tgl_chats_react_poll(_chats) > 0 ||
                    tgl_chats_poll_refresh(_chats) > 0 || TGLThreadPoll(_chats))) {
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

/* The sealed lists, read once, on the first sticker command. */
- (void)loadStickersIfNeeded
{
    const tgl_login_info *li;
    if (_stickersLoaded || !_stickers || !_cache || ![self isReady]) return;
    li = tgl_login_get(_c);
    if (!li || [_cache loadStickers:_stickers userID:li->user_id] < 0) return;     /* the Keychain is locked: next time */
    _stickersLoaded = YES;
    _stickersSavedRev = tgl_stickers_rev(_stickers);
}

/* One sticker library operation; the result is what is known after it. */
- (int)runStickerCommand:(TGLClientCommand *)cmd
{
    int rc = TGL_OK;
    int64_t setID = cmd.localID;
    tgl_sticker_set_view v;
    TGLStickerLibrary *lib;
    BOOL resolved = NO;
    if (!_stickers) return TGL_ERR_MEM;
    switch ((TGLStickerOp)cmd.seconds) {
    case TGLStickerOpCached: break;
    case TGLStickerOpSets:   rc = tgl_stickers_load_sets(_stickers); break;
    case TGLStickerOpRecent: rc = tgl_stickers_load_recent(_stickers); break;
    case TGLStickerOpFaved:  rc = tgl_stickers_load_faved(_stickers); break;
    case TGLStickerOpSet:    rc = tgl_stickers_load_set(_stickers, setID); break;
    case TGLStickerOpInstall: rc = tgl_stickers_install(_stickers, setID, cmd.targetID); break;
    case TGLStickerOpResolve: {
        tgl_peer o = tgl_chats_opened(_chats);
        size_t i = tgl_chats_message_count(_chats);
        tgl_message_view m;
        tgl_sticker_doc doc;
        rc = TGL_ERR_ARG;
        if ((NSInteger)o.type != cmd.peerType || o.id != cmd.peerID) break;
        while (i-- > 0) {
            if (!tgl_chats_message_at(_chats, i, &m) || m.id != (int)cmd.targetID) continue;
            rc = tgl_chats_message_sticker_doc(_chats, i, &doc);
            if (rc == TGL_OK) rc = tgl_stickers_resolve(_stickers, &doc, &v);
            resolved = rc == TGL_OK;
            break;
        }
        break;
    }
    }
    if (rc == TGL_OK) {
        lib = TGLStickerLibraryFromStore(_stickers, setID);
        if (resolved) lib.resolved = TGLStickerSetFromView(&v);
        cmd.actionResult = lib;
    }
    return rc;
}

- (void)openThreadWork:(int (^)(struct tgl_chats *chats))work generation:(NSUInteger)generation completion:(TGLChatOpCompletion)completion
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = TGLCmdChatOpen;
    cmd.generation = generation;
    cmd.work = work;
    cmd.chatCompletion = completion;
    [self push:cmd];
}

- (void)storeLocal:(BOOL)local work:(int (^)(struct tgl_chats *chats))work completion:(TGLChatOpCompletion)completion
{
    TGLClientCommand *cmd = [[TGLClientCommand alloc] init];
    cmd.kind = local ? TGLCmdStoreLocal : TGLCmdStore;
    cmd.work = work;
    cmd.chatCompletion = completion;
    [self push:cmd];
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
        [cmd.file discard];
        if (cmd.kind == TGLCmdChatSendAlbum) for (TGLAlbumItem *item in cmd.entries) [item discard];
        [self completeChat:cmd error:[self simpleError:TGLClientErrorInternal]];
        return;
    }
    switch (cmd.kind) {
    case TGLCmdChatOpen:
        _threadGen = cmd.generation;
        _forceMessages = YES;
        _forceInfo = YES;
        rc = cmd.work ? cmd.work(_chats) : tgl_chats_open(_chats, peer);      /* work: a thread */
        cmd.work = nil;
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
    case TGLCmdSecretShown:                               /* also offline: the core keeps the ids until the server has them */
        (void)tgl_chats_secret_shown(_chats, peer, (int)cmd.localID);
        break;
    case TGLCmdChatSend:
        if (![self isOpenChatForCommand:cmd]) {
            err = [self simpleError:TGLClientErrorInterrupted];
        } else {
            const char *u = [(cmd.arg1 ? cmd.arg1 : @"") UTF8String];
            int64_t lid = tgl_chats_send_begin(_chats, u ? u : "");
            if (lid > 0 && cmd.targetID > 0) (void)tgl_chats_send_set_reply(_chats, lid, (int)cmd.targetID);   /* before the first try */
            if (lid > 0) [self queueUnsent:lid];     /* performed when connected */
            else err = [self simpleError:(NSInteger)lid];
        }
        break;
    case TGLCmdChatSendVoice:
        if (![self isOpenChatForCommand:cmd]) {
            err = [self simpleError:TGLClientErrorInterrupted];
        } else {
            int64_t lid = tgl_chats_send_voice_begin(_chats, (const uint8_t *)[cmd.blob bytes], [cmd.blob length], (int)cmd.seconds,
                                                     [cmd.blob2 length] == TGL_VOICE_WAVE_BYTES ? (const uint8_t *)[cmd.blob2 bytes] : NULL);
            lid = [self pending:lid ttl:cmd.ttl];
            if (lid < 0) [self noteNotSent:cmd];
            if (lid > 0 && cmd.targetID > 0) (void)tgl_chats_send_set_reply(_chats, lid, (int)cmd.targetID);
            if (lid > 0) [self queueUnsent:lid];     /* uploaded step by step when connected */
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
            lid = [self pending:lid ttl:cmd.ttl];
            if (lid < 0) [self noteNotSent:cmd];
            if (lid > 0 && cmd.targetID > 0) (void)tgl_chats_send_set_reply(_chats, lid, (int)cmd.targetID);
            if (lid > 0) [self queueUnsent:lid];
            else err = [self simpleError:(NSInteger)lid];
        }
        TGLWipeBlob(cmd);
        break;
    case TGLCmdChatSendVideo: {
        TGLOutVideo *ov = cmd.video;
        if (![self isOpenChatForCommand:cmd]) {
            [TGLSendFiles remove:ov.path];
            err = [self simpleError:TGLClientErrorInterrupted];
        } else {
            const char *u = [(cmd.arg1 ? cmd.arg1 : @"") UTF8String];
            tgl_video_out o;
            int64_t lid;
            NSString *kept = cmd.ttl ? nil : [self keepVideo:ov];      /* a disappearing one is never cached once sent */
            memset(&o, 0, sizeof o);
            o.path = [ov.path fileSystemRepresentation];
            o.thumb = (const uint8_t *)[ov.thumb bytes]; o.thumb_len = [ov.thumb length];
            o.caption = u ? u : "";
            o.w = (int)ov.width; o.h = (int)ov.height; o.duration_ms = (int)ov.durationMs;
            o.round = ov.round; o.has_audio = ov.hasAudio;
            lid = tgl_chats_send_video_begin(_chats, &o);                        /* the file is the core's now, whatever happens */
            lid = [self pending:lid ttl:cmd.ttl];
            if (lid < 0) [self noteNotSent:cmd];
            [self video:kept isMessage:lid];
            if (lid > 0 && cmd.targetID > 0) (void)tgl_chats_send_set_reply(_chats, lid, (int)cmd.targetID);
            if (lid > 0) [self queueUnsent:lid];
            else err = [self simpleError:(NSInteger)lid];
        }
        break;
    }
    case TGLCmdChatSendAlbum:
        if (![self isOpenChatForCommand:cmd]) {
            for (TGLAlbumItem *item in cmd.entries) [item discard];
            err = [self simpleError:TGLClientErrorInterrupted];
        } else {
            NSInteger code = [self beginAlbum:cmd.entries caption:cmd.arg1 replyTo:(int)cmd.targetID];
            if (code) err = [self simpleError:code];
        }
        break;
    case TGLCmdChatSendFile: {
        TGLOutFile *of = cmd.file;
        const char *u = [(cmd.arg1 ? cmd.arg1 : @"") UTF8String], *mime = [of.mime UTF8String], *name = [of.name UTF8String];
        tgl_file_out o;
        int64_t lid;
        memset(&o, 0, sizeof o);
        o.peer = peer;
        o.path = [of.path fileSystemRepresentation];
        o.name = name ? name : "file"; o.mime = mime; o.caption = u ? u : "";
        o.thumb = (const uint8_t *)[of.thumb bytes]; o.thumb_len = [of.thumb length];
        o.w = (int)of.width; o.h = (int)of.height;
        lid = tgl_chats_send_file_begin(_chats, &o);                          /* the file is the core's now, whatever happens */
        if (lid > 0 && cmd.targetID > 0) (void)tgl_chats_send_set_reply(_chats, lid, (int)cmd.targetID);
        if (lid > 0) [self queueUnsent:lid];
        else err = [self simpleError:(NSInteger)lid];
        break;
    }
    case TGLCmdChatDiscard:
        [self removeUnsent:cmd.localID];
        [TGLChats submitVoiceProgress:cmd.localID fraction:-1 environment:_threadEnv];
        if (tgl_chats_send_album_of(_chats, cmd.localID)) {
            int64_t next = tgl_chats_send_album_discard(_chats, cmd.localID);     /* the item that now carries the rest */
            if (next < 0) err = [self simpleError:(NSInteger)next];
            if (next > 0) {
                [self removeUnsent:next];
                [self queueUnsent:next];
                _unsentRetryAt = 0;
            }
        } else {
            rc = tgl_chats_send_discard(_chats, cmd.localID);
            if (rc != TGL_OK) err = [self simpleError:rc];
        }
        break;
    case TGLCmdStkLocal:
        [self loadStickersIfNeeded];
        rc = [self runStickerCommand:cmd];
        if (rc != TGL_OK) err = [self errorForRC:rc];
        break;
    case TGLCmdStkSend:
        if (![self isOpenChatForCommand:cmd]) {
            err = [self simpleError:TGLClientErrorInterrupted];
        } else {
            tgl_sticker_doc doc;
            int64_t lid = TGL_ERR_ARG;
            if (_stickers && tgl_stickers_find(_stickers, cmd.localID, &doc)) lid = tgl_chats_send_sticker_begin(_chats, &doc);
            if (lid > 0 && cmd.targetID > 0) (void)tgl_chats_send_set_reply(_chats, lid, (int)cmd.targetID);
            if (lid > 0) [self queueUnsent:lid];
            else err = [self simpleError:(NSInteger)lid];
        }
        break;
    case TGLCmdProfileLocal:                              /* what is known, no network: the screen shows it at once */
        cmd.actionResult = [_builder profileFromStore:_chats peer:peer];
        break;
    case TGLCmdStoreLocal:
        rc = cmd.work ? cmd.work(_chats) : TGL_ERR_ARG;
        cmd.work = nil;
        if (rc != TGL_OK) err = [self errorForRC:rc];
        break;
    case TGLCmdGroupsLocal:
        cmd.actionResult = TGLGroupsPerform(_chats, peer, [cmd.entries lastObject], &rc);
        break;
    case TGLCmdReactLocal: {
        int lrc;
        cmd.actionResult = TGLReactPerform(_chats, peer, cmd.seconds, (int)cmd.targetID, cmd.arg1, _builder, &lrc);
        if (lrc != TGL_OK) err = [self errorForRC:lrc];
        break;
    }
    case TGLCmdSharedLocal:
        if (cmd.seconds == TGLSharedOpClose) tgl_chats_shared_close(_chats, peer);
        else cmd.actionResult = [_builder sharedFromStore:_chats peer:peer category:cmd.targetType];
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
        case TGLCmdStore:           rc = cmd.work ? cmd.work(_chats) : TGL_ERR_ARG; cmd.work = nil; break;
        case TGLCmdChatRetry:
            [self removeUnsent:cmd.localID];
            if (tgl_chats_send_progress(_chats, cmd.localID, NULL, NULL)) {
                /* A voice message: back into the queue, uploaded one step per loop turn (resumes where it stopped). */
                (void)tgl_chats_send_album_retry(_chats, cmd.localID);      /* an album item: the uploaded ones wait again */
                [self queueUnsent:cmd.localID];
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
        case TGLCmdShared:
            rc = cmd.seconds == TGLSharedOpCounters ? tgl_chats_shared_counters(_chats, peer)
                                                    : tgl_chats_shared_load(_chats, peer, (int)cmd.targetType, cmd.flag ? 1 : 0);
            break;
        case TGLCmdActGroups:       cmd.actionResult = TGLGroupsPerform(_chats, peer, [cmd.entries lastObject], &rc); break;
        case TGLCmdActSeen:         cmd.actionResult = TGLSeenPerform(_chats, peer, (int)cmd.targetID, _builder, &rc); break;
        case TGLCmdBot:             cmd.actionResult = TGLBotsPerform(_chats, peer, cmd.seconds, (int)cmd.targetID, (int)cmd.targetType, &rc); break;
        case TGLCmdReact:           cmd.actionResult = TGLReactPerform(_chats, peer, cmd.seconds, (int)cmd.targetID, nil, _builder, &rc); break;
        case TGLCmdStkNet:          [self loadStickersIfNeeded]; rc = [self runStickerCommand:cmd]; break;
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
        if (cmd.kind == TGLCmdShared) {
            cmd.actionResult = [_builder sharedFromStore:_chats peer:peer category:cmd.targetType];
            _pubSharedRev = tgl_chats_shared_rev(_chats);              /* the answer carries it: no notification */
        }
        break;
    }
    cmd.entries = nil;
    cmd.arg1 = nil;                                       /* message text, phone number: do not keep it */
    cmd.arg2 = nil;
    cmd.arg3 = nil;
    [self saveStickersIfDirty];
    [self publishChats];                                  /* before the completion, so the UI never sees it first */
    [self completeChat:cmd error:err];
}

@end
