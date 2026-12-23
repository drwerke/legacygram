/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLMore.h"
#import "TGLChatsInternal.h"
#import "TGLClient.h"
#import "TGLPlural.h"
#import "TGLErrorText.h"

NSString *const TGLMoreDidChangeNotification = @"TGLMoreDidChange";

#define TGL_TYPING_PEERS 32

@interface TGLDraft ()
@property (nonatomic, copy) NSString *text;
@property (nonatomic) int32_t replyID;
@end
@implementation TGLDraft
@synthesize text = _text, replyID = _replyID;
@end

@interface TGLPin ()
@property (nonatomic) int32_t messageID;
@property (nonatomic, copy) NSString *text;
@end
@implementation TGLPin
@synthesize messageID = _messageID, text = _text;
@end

@interface TGLHit ()
@property (nonatomic, strong) TGLPeer *peer;
@property (nonatomic) int32_t messageID;
@property (nonatomic, copy) NSString *chatTitle, *senderName, *text;
@property (nonatomic) NSTimeInterval date;
@property (nonatomic) BOOL outgoing;
@end
@implementation TGLHit
@synthesize peer = _peer, messageID = _messageID, chatTitle = _chatTitle, senderName = _senderName, text = _text, date = _date,
            outgoing = _outgoing;
@end

/* The results of the current search, and the window state of the open chat. */
@interface TGLSearchState : NSObject
@property (nonatomic, strong) TGLPeer *peer;                      /* nil: all chats */
@property (nonatomic, copy) NSArray *hits;
@property (nonatomic) NSInteger total, wait;
@property (nonatomic) BOOL more, detached;
@end
@implementation TGLSearchState
@synthesize peer = _peer, hits = _hits, total = _total, wait = _wait, more = _more, detached = _detached;
@end

/* The open chat's pins as published by the client thread. */
@interface TGLPinState : NSObject
@property (nonatomic, strong) TGLPeer *peer;
@property (nonatomic, copy) NSArray *pins;
@property (nonatomic) BOOL hidden, canPin;
@end
@implementation TGLPinState
@synthesize peer = _peer, pins = _pins, hidden = _hidden, canPin = _canPin;
@end

@interface TGLTypingState : NSObject {
@public
    int count, action;
    NSString *name;
    NSDate *expires;
}
@end
@implementation TGLTypingState
@end

@interface TGLMore ()
- (void)takeTyping:(NSDictionary *)typing drafts:(NSDictionary *)drafts pins:(TGLPinState *)pins search:(TGLSearchState *)search;
@end

@implementation TGLMore {
    NSDictionary *_typing;                  /* TGLPeer -> TGLTypingState */
    tgl_typing_out _out;
    NSTimer *_expiry;
    NSDictionary *_drafts;                  /* TGLPeer -> TGLDraft */
    TGLPinState *_pins;                     /* of the open chat, or nil */
    TGLSearchState *_search;
    volatile int32_t _searchGeneration;     /* written on the main thread; the client thread skips outdated requests */
}

+ (TGLMore *)shared
{
    static TGLMore *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ shared = [[TGLMore alloc] init]; });
    return shared;
}

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _typing = [NSDictionary dictionary];
        _drafts = [NSDictionary dictionary];
        [nc addObserver:self selector:@selector(forget) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(forget) name:TGLClientEnvironmentDidChangeNotification object:nil];
    }
    return self;
}

- (void)changed { [[NSNotificationCenter defaultCenter] postNotificationName:TGLMoreDidChangeNotification object:self]; }

- (void)forget
{
    tgl_typing_out_reset(&_out);
    [self takeTyping:[NSDictionary dictionary] drafts:[NSDictionary dictionary] pins:nil search:nil];
}

/* ---- incoming ---- */

/* One timer for the entry that ends first. */
- (void)scheduleExpiry
{
    NSDate *first = nil;
    [_expiry invalidate];
    _expiry = nil;
    for (TGLTypingState *s in [_typing allValues])
        if (!first || [s->expires compare:first] == NSOrderedAscending) first = s->expires;
    if (!first) return;
    _expiry = [NSTimer scheduledTimerWithTimeInterval:MAX(0.1, [first timeIntervalSinceNow]) target:self selector:@selector(expire)
                                             userInfo:nil repeats:NO];
}

- (void)expire
{
    NSMutableDictionary *live = [NSMutableDictionary dictionary];
    for (TGLPeer *p in _typing) {
        TGLTypingState *s = [_typing objectForKey:p];
        if ([s->expires timeIntervalSinceNow] > 0.05) [live setObject:s forKey:p];
    }
    _typing = live;
    [self scheduleExpiry];
    [self changed];
}

- (void)takeTyping:(NSDictionary *)typing drafts:(NSDictionary *)drafts pins:(TGLPinState *)pins search:(TGLSearchState *)search
{
    if ([typing count] == 0 && [_typing count] == 0 && [drafts count] == 0 && [_drafts count] == 0 && !pins && !_pins &&
        !search && !_search) return;
    _search = search;
    _typing = typing;
    _drafts = drafts;
    _pins = pins;
    [self scheduleExpiry];
    [self changed];
}

- (NSString *)typingTextForPeer:(TGLPeer *)peer
{
    TGLTypingState *s = peer ? [_typing objectForKey:peer] : nil;
    if (!s || [s->expires timeIntervalSinceNow] <= 0) return nil;
    if (s->count > 1) return [TGLPlural stringForKey:@"typing.people.count" count:s->count];
    BOOL who = [s->name length] > 0;
    NSString *f;
    switch (s->action) {
    case TGL_TYPING_TEXT: f = who ? NSLocalizedString(@"typing.name.text", nil) : NSLocalizedString(@"typing.text", nil); break;
    case TGL_TYPING_REC_VOICE: f = who ? NSLocalizedString(@"typing.name.voice", nil) : NSLocalizedString(@"typing.voice", nil); break;
    case TGL_TYPING_REC_VIDEO: f = who ? NSLocalizedString(@"typing.name.video", nil) : NSLocalizedString(@"typing.video", nil); break;
    case TGL_TYPING_SEND_PHOTO: f = who ? NSLocalizedString(@"typing.name.photo", nil) : NSLocalizedString(@"typing.photo", nil); break;
    case TGL_TYPING_SEND_FILE: f = who ? NSLocalizedString(@"typing.name.file", nil) : NSLocalizedString(@"typing.file", nil); break;
    case TGL_TYPING_SEND_VOICE: f = who ? NSLocalizedString(@"typing.name.sendvoice", nil) : NSLocalizedString(@"typing.sendvoice", nil); break;
    case TGL_TYPING_SEND_VIDEO: f = who ? NSLocalizedString(@"typing.name.sendvideo", nil) : NSLocalizedString(@"typing.sendvideo", nil); break;
    default: return nil;
    }
    return who ? [NSString stringWithFormat:f, s->name] : f;
}

/* ---- drafts ---- */

- (TGLDraft *)draftForPeer:(TGLPeer *)peer { return peer ? [_drafts objectForKey:peer] : nil; }

- (void)setDraft:(NSString *)text replyTo:(int32_t)replyID peer:(TGLPeer *)peer
{
    NSMutableDictionary *d = [_drafts mutableCopy];
    NSString *t = text ? [text copy] : @"";
    tgl_peer p;
    if (!peer) return;
    /* shown at once; the store's copy replaces it with the next publication */
    if ([[t stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] length] || replyID) {
        TGLDraft *v = [[TGLDraft alloc] init];
        v.text = t;
        v.replyID = replyID;
        [d setObject:v forKey:peer];
    } else {
        [d removeObjectForKey:peer];
    }
    _drafts = d;
    [self changed];
    p.type = (tgl_peer_type)peer.type;
    p.id = peer.peerID;
    [[TGLClient sharedClient] storeLocal:YES work:^int(tgl_chats *chats) {
        const char *u = [t UTF8String];
        return tgl_chats_set_draft(chats, p, u ? u : "", replyID);
    } completion:nil];
}

/* ---- pinned chats, unread mark, pinned messages ---- */

- (void)run:(int (^)(tgl_chats *chats))work completion:(TGLMoreCompletion)completion
{
    [[TGLClient sharedClient] storeLocal:NO work:work completion:^(NSError *error) {
        if (completion) completion(error);
    }];
}

- (void)setChatPinned:(BOOL)pinned peer:(TGLPeer *)peer completion:(TGLMoreCompletion)completion
{
    tgl_peer p = { (tgl_peer_type)peer.type, peer.peerID };
    [self run:^int(tgl_chats *chats) { return tgl_chats_set_pinned(chats, p, pinned); } completion:completion];
}

- (void)setChatUnread:(BOOL)unread peer:(TGLPeer *)peer completion:(TGLMoreCompletion)completion
{
    tgl_peer p = { (tgl_peer_type)peer.type, peer.peerID };
    [self run:^int(tgl_chats *chats) { return tgl_chats_set_unread(chats, p, unread); } completion:completion];
}

+ (NSString *)pinErrorText:(NSError *)error
{
    NSString *rpc = [[error userInfo] objectForKey:TGLClientRPCMessageKey];
    if (error.code == TGL_CHATS_ERR_PIN_LIMIT || [rpc isEqualToString:@"PINNED_DIALOGS_TOO_MUCH"])
        return NSLocalizedString(@"chats.pin_limit", nil);
    return [TGLErrorText messageForError:error];
}

- (void)loadPins
{
    [self run:^int(tgl_chats *chats) { return tgl_chats_pins_load(chats); } completion:nil];
}

- (NSArray *)pinsForPeer:(TGLPeer *)peer { return peer && [_pins.peer isEqual:peer] ? _pins.pins : [NSArray array]; }
- (BOOL)pinsHiddenForPeer:(TGLPeer *)peer { return [_pins.peer isEqual:peer] && _pins.hidden; }
- (BOOL)canPinInPeer:(TGLPeer *)peer { return [_pins.peer isEqual:peer] && _pins.canPin; }

- (void)hidePinsForPeer:(TGLPeer *)peer
{
    tgl_peer p = { (tgl_peer_type)peer.type, peer.peerID };
    _pins.hidden = YES;
    [self changed];
    [[TGLClient sharedClient] storeLocal:YES work:^int(tgl_chats *chats) {
        tgl_chats_hide_pins(chats, p);
        return TGL_OK;
    } completion:nil];
}

- (void)setMessagePinned:(BOOL)pinned message:(int32_t)messageID silent:(BOOL)silent peer:(TGLPeer *)peer
              completion:(TGLMoreCompletion)completion
{
    tgl_peer p = { (tgl_peer_type)peer.type, peer.peerID };
    [self run:^int(tgl_chats *chats) { return tgl_chats_pin_message(chats, p, messageID, pinned, silent); } completion:completion];
}

/* ---- search and jump ---- */

- (void)search:(NSString *)text inPeer:(TGLPeer *)peer completion:(TGLMoreCompletion)completion
{
    int32_t generation = ++_searchGeneration;
    NSString *q = [text copy];
    tgl_peer p = { peer ? (tgl_peer_type)peer.type : TGL_PEER_NONE, peer ? peer.peerID : 0 };
    [[TGLClient sharedClient] storeLocal:NO work:^int(tgl_chats *chats) {
        const char *u = [q UTF8String];
        if (generation != _searchGeneration) return TGL_OK;
        return tgl_chats_search(chats, p, u ? u : "");
    } completion:^(NSError *error) {
        if (completion && generation == _searchGeneration) completion(error);
    }];
}

- (void)searchMoreWithCompletion:(TGLMoreCompletion)completion
{
    int32_t generation = _searchGeneration;
    [[TGLClient sharedClient] storeLocal:NO work:^int(tgl_chats *chats) {
        return generation == _searchGeneration ? tgl_chats_search_more(chats) : TGL_OK;
    } completion:^(NSError *error) {
        if (completion && generation == _searchGeneration) completion(error);
    }];
}

- (void)clearSearch
{
    _searchGeneration++;
    _search.hits = [NSArray array];
    _search.total = 0;
    _search.more = NO;
    [[TGLClient sharedClient] storeLocal:YES work:^int(tgl_chats *chats) {
        tgl_chats_search_clear(chats);
        return TGL_OK;
    } completion:nil];
}

- (NSArray *)searchHits { return _search.hits ? _search.hits : [NSArray array]; }
- (TGLPeer *)searchPeer { return _search.peer; }
- (NSInteger)searchTotal { return _search.total; }
- (BOOL)searchHasMore { return _search.more; }
- (NSInteger)searchWait { return _search.wait; }
- (BOOL)historyDetached { return _search.detached; }

+ (NSString *)searchErrorText:(NSError *)error wait:(NSInteger)seconds
{
    if (error.code == TGL_CHATS_ERR_SEARCH_WAIT)
        return [NSString stringWithFormat:NSLocalizedString(@"search.wait", nil), (long)MAX(seconds, 1)];
    return [TGLErrorText messageForError:error];
}

- (void)jumpToMessage:(int32_t)messageID completion:(TGLMoreCompletion)completion
{
    [self run:^int(tgl_chats *chats) { return tgl_chats_jump(chats, messageID); } completion:completion];
}

- (void)loadNewerWithCompletion:(TGLMoreCompletion)completion
{
    [self run:^int(tgl_chats *chats) { return tgl_chats_load_newer(chats); } completion:completion];
}

- (void)showLatest
{
    [self run:^int(tgl_chats *chats) { return tgl_chats_latest(chats); } completion:nil];
}

/* ---- outgoing ---- */

- (void)setTypingAction:(NSInteger)action forPeer:(TGLPeer *)peer
{
    TGLDialog *d;
    tgl_peer p;
    if (!peer || [[TGLClient sharedClient] connectionState] != TGLConnectionStateConnected) return;
    d = [[TGLChats sharedChats].openPeer isEqual:peer] ? [TGLChats sharedChats].openInfo : [[TGLChats sharedChats] dialogForPeer:peer];
    if (!d || !d.canWrite || d.isSelf) return;
    if (!tgl_typing_due(&_out, (int)peer.type, peer.peerID, (int)action, (int64_t)([[NSProcessInfo processInfo] systemUptime] * 1000.0)))
        return;
    p.type = (tgl_peer_type)peer.type;
    p.id = peer.peerID;
    [[TGLClient sharedClient] storeLocal:NO work:^int(tgl_chats *chats) { return tgl_chats_send_typing(chats, p, (int)action); }
                              completion:nil];
}

- (void)messageSent { tgl_typing_out_reset(&_out); }

@end

/* ---- client thread ---- */

static NSDictionary *TGLTypingSnapshot(tgl_chats *s)
{
    tgl_peer peers[TGL_TYPING_PEERS];
    size_t i, n = tgl_chats_typing_peers(s, peers, TGL_TYPING_PEERS);
    NSMutableDictionary *d = [NSMutableDictionary dictionaryWithCapacity:n];
    for (i = 0; i < n; i++) {
        tgl_typing_view v;
        TGLTypingState *t;
        if (!tgl_chats_typing(s, peers[i], &v)) continue;
        t = [[TGLTypingState alloc] init];
        t->count = v.count;
        t->action = v.action;
        t->name = [[NSString alloc] initWithUTF8String:v.name ? v.name : ""];
        t->expires = [NSDate dateWithTimeIntervalSinceNow:v.left_ms / 1000.0];
        [d setObject:t forKey:[TGLPeer peerWithType:(TGLPeerType)peers[i].type peerID:peers[i].id]];
    }
    return d;
}

static NSDictionary *TGLDraftSnapshot(tgl_chats *s)
{
    size_t i, n = tgl_chats_draft_count(s);
    NSMutableDictionary *d = [NSMutableDictionary dictionaryWithCapacity:n];
    for (i = 0; i < n; i++) {
        tgl_draft_view v;
        TGLDraft *t;
        NSString *text;
        if (!tgl_chats_draft_at(s, i, &v)) continue;
        text = [[NSString alloc] initWithUTF8String:v.text];
        t = [[TGLDraft alloc] init];
        t.text = text ? text : @"";
        t.replyID = v.reply_id;
        [d setObject:t forKey:[TGLPeer peerWithType:(TGLPeerType)v.peer.type peerID:v.peer.id]];
    }
    return d;
}

static TGLPinState *TGLPinSnapshot(tgl_chats *s)
{
    tgl_peer open = tgl_chats_opened(s);
    TGLPinState *st;
    NSMutableArray *a;
    size_t i, n;
    if (open.type == TGL_PEER_NONE) return nil;
    n = tgl_chats_pin_count(s, open);
    a = [NSMutableArray arrayWithCapacity:n];
    for (i = 0; i < n; i++) {
        tgl_pin_view v;
        TGLPin *pin;
        if (!tgl_chats_pin_at(s, open, i, &v)) continue;
        pin = [[TGLPin alloc] init];
        pin.messageID = v.id;
        pin.text = TGLPinnedText(v.kind, v.text, v.media_name);
        [a addObject:pin];
    }
    st = [[TGLPinState alloc] init];
    st.peer = [TGLPeer peerWithType:(TGLPeerType)open.type peerID:open.id];
    st.pins = a;
    st.hidden = tgl_chats_pins_hidden(s, open) != 0;
    st.canPin = tgl_chats_can_pin(s, open) != 0;
    return st;
}

/* The hits are converted again only when the results changed: other things publish far more often. */
static TGLSearchState *TGLSearchSnapshot(tgl_chats *s)
{
    static tgl_chats *cachedStore;
    static unsigned cachedRev;
    static NSArray *cachedHits;
    TGLSearchState *st = [[TGLSearchState alloc] init];
    tgl_peer chat = tgl_chats_search_chat(s);
    unsigned resultsRev = tgl_chats_search_rev(s);
    size_t i, n = tgl_chats_search_count(s);
    if (s != cachedStore || resultsRev != cachedRev || !cachedHits) {
        NSMutableArray *a = [NSMutableArray arrayWithCapacity:n];
        for (i = 0; i < n; i++) {
            tgl_hit_view v;
            TGLHit *h;
            NSString *title, *sender;
            if (!tgl_chats_search_at(s, i, &v)) continue;
            title = [[NSString alloc] initWithUTF8String:v.chat_title];
            sender = [[NSString alloc] initWithUTF8String:v.msg.from_name ? v.msg.from_name : ""];
            h = [[TGLHit alloc] init];
            h.peer = [TGLPeer peerWithType:(TGLPeerType)v.peer.type peerID:v.peer.id];
            h.messageID = v.msg.id;
            h.chatTitle = title ? title : @"";
            h.senderName = sender ? sender : @"";
            h.text = TGLPinnedText(v.msg.kind, v.msg.text, v.msg.media_name);
            h.date = v.msg.date;
            h.outgoing = v.msg.out != 0;
            [a addObject:h];
        }
        cachedStore = s;
        cachedRev = resultsRev;
        cachedHits = a;
    }
    st.hits = cachedHits;
    st.peer = chat.type == TGL_PEER_NONE ? nil : [TGLPeer peerWithType:(TGLPeerType)chat.type peerID:chat.id];
    st.total = tgl_chats_search_total(s);
    st.more = tgl_chats_search_has_more(s) != 0;
    st.wait = tgl_chats_search_wait(s);
    st.detached = tgl_chats_history_detached(s) != 0;
    return st;
}

void TGLMorePublish(tgl_chats *chats, NSUInteger environment)
{
    static tgl_chats *lastStore;
    static unsigned lastRev;
    static NSUInteger lastEnv;
    static tgl_peer lastOpen;
    tgl_peer open = tgl_chats_opened(chats);
    unsigned rev = tgl_chats_more_rev(chats);
    NSDictionary *typing, *drafts;
    TGLPinState *pins;
    TGLSearchState *search;
    if (chats == lastStore && rev == lastRev && environment == lastEnv && open.type == lastOpen.type && open.id == lastOpen.id) return;
    lastOpen = open;
    lastStore = chats;
    lastRev = rev;
    lastEnv = environment;
    typing = TGLTypingSnapshot(chats);
    pins = TGLPinSnapshot(chats);
    search = TGLSearchSnapshot(chats);
    drafts = TGLDraftSnapshot(chats);
    dispatch_async(dispatch_get_main_queue(), ^{
        if ([[TGLChats sharedChats] acceptsEnvironment:environment]) [[TGLMore shared] takeTyping:typing drafts:drafts pins:pins search:search];
    });
}
