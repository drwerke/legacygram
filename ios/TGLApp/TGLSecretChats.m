/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLSecretChats.h. Nothing here is logged: texts, names and ids only live in the objects shown. */
#import "TGLSecretChats.h"
#import <UIKit/UIKit.h>
#import "TGLChatsInternal.h"
#import "TGLClient.h"
#import "TGLDiagnostics.h"
#import "TGLRich.h"
#include "tgl_chats.h"
#include "tgl_e2e_ui.h"
#include <stdlib.h>
#include <string.h>

NSString *const TGLSecretChatsDidChangeNotification = @"TGLSecretChatsDidChangeNotification";

NSString *TGLSecretDuration(int64_t seconds)
{
    char u = 's';
    int v = tgl_secret_time(seconds, &u);
    NSString *f = u == 's' ? NSLocalizedString(@"secret.time.s", nil) : u == 'm' ? NSLocalizedString(@"secret.time.m", nil)
                : u == 'h' ? NSLocalizedString(@"secret.time.h", nil) : u == 'd' ? NSLocalizedString(@"secret.time.d", nil)
                : NSLocalizedString(@"secret.time.w", nil);
    return [NSString stringWithFormat:f, v];
}

@interface TGLSecretChat ()
@property (nonatomic, readwrite) int32_t chatID, typingStamp;
@property (nonatomic, readwrite) NSInteger lastStatus;
@property (nonatomic, readwrite) int64_t peerID, photoID, date;
@property (nonatomic, readwrite) NSInteger state, endReason, unread, ttl, newerLayer;
@property (nonatomic, readwrite) BOOL originator;
@property (nonatomic, readwrite, copy) NSString *name, *initials, *lastText;
@end

@implementation TGLSecretChat
- (NSString *)stateText
{
    NSString *f;
    switch (self.state) {
    case TGL_E2E_WAITING: f = NSLocalizedString(@"secret.state.waiting", nil); break;
    case TGL_E2E_REQUESTED: f = NSLocalizedString(@"secret.state.requested", nil); break;
    case TGL_E2E_ACCEPTING: f = NSLocalizedString(@"secret.state.accepting", nil); break;
    case TGL_E2E_READY: return NSLocalizedString(@"secret.state.ready", nil);
    default: return NSLocalizedString(@"secret.state.ended", nil);
    }
    return [NSString stringWithFormat:f, self.name];
}
@end

/* ------------------------------------------------------------------ client thread */

/* Only touched on the client thread. */
static int32_t g_open;                       /* the chat whose messages are published */
static BOOL g_dirty, g_published;
static unsigned g_rev, g_contactsRev, g_dialogsRev;
static int g_status;
static NSMutableDictionary *g_ids;           /* random id -> the number the views know a message by */
static int32_t g_nextID;

static NSString *TGLSecretPath(BOOL test, BOOL create)
{
    NSArray *dirs = NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES);
    NSString *dir, *path;
    if (![dirs count]) return nil;
    dir = [[dirs objectAtIndex:0] stringByAppendingPathComponent:@"org.legacygram"];
    path = [dir stringByAppendingPathComponent:test ? @"secret-test.box" : @"secret-prod.box"];
    if (create) {
        NSFileManager *fm = [NSFileManager defaultManager];
        /* New files (each save is a rename of a new one) take the class of the folder. */
        NSDictionary *attr = [NSDictionary dictionaryWithObject:NSFileProtectionCompleteUntilFirstUserAuthentication
                                                         forKey:NSFileProtectionKey];
        [fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:attr error:NULL];
        [fm setAttributes:attr ofItemAtPath:dir error:NULL];
    }
    return path;
}

/* After a save: the file is a new one. */
static void TGLSecretProtect(NSString *path)
{
    NSFileManager *fm = [NSFileManager defaultManager];
    if (!path || ![fm fileExistsAtPath:path]) return;
    [fm setAttributes:[NSDictionary dictionaryWithObject:NSFileProtectionCompleteUntilFirstUserAuthentication forKey:NSFileProtectionKey]
         ofItemAtPath:path error:NULL];
    (void)[[NSURL fileURLWithPath:path] setResourceValue:[NSNumber numberWithBool:YES] forKey:NSURLIsExcludedFromBackupKey error:NULL];
}

static int32_t TGLSecretNumber(int64_t rid)
{
    NSNumber *key = [NSNumber numberWithLongLong:rid], *n;
    if (!g_ids) g_ids = [[NSMutableDictionary alloc] init];
    n = [g_ids objectForKey:key];
    if (!n) {
        n = [NSNumber numberWithInt:++g_nextID];
        [g_ids setObject:n forKey:key];
    }
    return [n intValue];
}

static NSString *TGLSecretUTF8(const char *s)
{
    NSString *r = s ? [NSString stringWithUTF8String:s] : nil;
    return r ? r : @"";
}

/* The text of a message as one line of a list or quote, spoilers covered. */
static NSString *TGLSecretPreview(const tgl_e2e_msg *m)
{
    char *hidden;
    NSString *s;
    if (m->kind == TGL_E2E_MSG_UNSUPPORTED) return NSLocalizedString(@"secret.unsupported", nil);
    if (m->kind == TGL_E2E_MSG_SCREENSHOT) return NSLocalizedString(@"secret.list.screenshot", nil);
    if (m->kind == TGL_E2E_MSG_TIMER) return NSLocalizedString(@"secret.list.timer", nil);
    hidden = m->fmt ? tgl_fmt_mask(m->text, m->fmt) : NULL;
    s = TGLSecretUTF8(hidden ? hidden : m->text);
    free(hidden);
    if ([s length] > 200) s = [s substringToIndex:[s rangeOfComposedCharacterSequenceAtIndex:200].location];
    return s;
}

static NSString *TGLSecretName(tgl_chats *s, int64_t uid, int64_t *photo)
{
    tgl_user_view u;
    NSString *name;
    *photo = 0;
    if (!tgl_chats_user_find(s, uid, &u)) return NSLocalizedString(@"chat.unknown", nil);
    *photo = u.photo_id;
    if (u.is_deleted) return NSLocalizedString(@"chat.deleted", nil);
    name = [[NSString stringWithFormat:@"%@ %@", TGLSecretUTF8(u.first_name), TGLSecretUTF8(u.last_name)]
            stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    return [name length] ? name : NSLocalizedString(@"chat.unknown", nil);
}

static NSString *TGLSecretInitials(NSString *name)
{
    NSMutableString *out = [NSMutableString string];
    for (NSString *w in [name componentsSeparatedByString:@" "]) {
        if (![w length]) continue;
        [out appendString:[w substringWithRange:[w rangeOfComposedCharacterSequenceAtIndex:0]]];
        if ([out length] >= 2) break;
    }
    return [out length] ? [out uppercaseString] : @"?";
}

static TGLSecretChat *TGLSecretCopy(tgl_chats *s, const tgl_e2e_chat *c)
{
    TGLSecretChat *x = [[TGLSecretChat alloc] init];
    int64_t photo;
    size_t i;
    NSInteger unread = 0;
    x.chatID = c->id;
    x.peerID = c->peer_id;
    x.state = c->state;
    x.endReason = c->end;
    x.originator = c->originator != 0;
    x.ttl = c->ttl;
    x.newerLayer = c->newer_layer;
    x.typingStamp = (int32_t)c->typing_until;
    x.name = TGLSecretName(s, c->peer_id, &photo);
    x.photoID = photo;
    x.initials = TGLSecretInitials(x.name);
    x.date = c->date;
    for (i = 0; i < c->nmsg; i++) {
        const tgl_e2e_msg *m = &c->msg[i];
        unread += !m->out && !m->read && (m->kind == TGL_E2E_MSG_TEXT || m->kind == TGL_E2E_MSG_UNSUPPORTED);
    }
    x.unread = unread;
    if (c->nmsg) {
        x.lastText = TGLSecretPreview(&c->msg[c->nmsg - 1]);
        x.date = c->msg[c->nmsg - 1].date;
        {
            const tgl_e2e_msg *m = &c->msg[c->nmsg - 1];
            if (m->out && m->kind == TGL_E2E_MSG_TEXT)
                x.lastStatus = m->sent ? (m->read ? TGLSecretStatusRead : TGLSecretStatusSent)
                             : c->state == TGL_E2E_ENDED ? TGLSecretStatusFailed : TGLSecretStatusPending;
        }
    }
    if (c->state == TGL_E2E_REQUESTED && !unread) x.unread = 1;       /* a request waits for an answer */
    return x;
}

static NSArray *TGLSecretMessages(const tgl_e2e_chat *c, NSString *name)
{
    NSMutableArray *a = [NSMutableArray arrayWithCapacity:c->nmsg];
    size_t i, k;
    for (i = 0; i < c->nmsg; i++) {
        const tgl_e2e_msg *m = &c->msg[i];
        TGLSecretMessageSpec *p = [[TGLSecretMessageSpec alloc] init];
        p.randomID = m->random_id;
        p.number = TGLSecretNumber(m->random_id);
        p.date = m->date;
        p.outgoing = m->out != 0;
        p.read = m->read != 0;
        p.pending = m->out && !m->sent && c->state != TGL_E2E_ENDED;
        p.failed = m->out && !m->sent && c->state == TGL_E2E_ENDED;
        p.expireAt = m->expire_at;
        p.ttl = m->ttl;
        switch (m->kind) {
        case TGL_E2E_MSG_TIMER:
            p.service = YES;
            if (m->ttl <= 0)
                p.text = m->out ? NSLocalizedString(@"secret.timer.youoff", nil)
                                : [NSString stringWithFormat:NSLocalizedString(@"secret.timer.off", nil), name];
            else
                p.text = m->out ? [NSString stringWithFormat:NSLocalizedString(@"secret.timer.youset", nil), TGLSecretDuration(m->ttl)]
                                : [NSString stringWithFormat:NSLocalizedString(@"secret.timer.set", nil), name, TGLSecretDuration(m->ttl)];
            p.expireAt = 0;
            p.ttl = 0;
            break;
        case TGL_E2E_MSG_SCREENSHOT:
            p.service = YES;
            p.text = m->out ? NSLocalizedString(@"secret.screenshot.you", nil)
                            : [NSString stringWithFormat:NSLocalizedString(@"secret.screenshot", nil), name];
            p.ttl = 0;
            break;
        case TGL_E2E_MSG_UNSUPPORTED:
            p.text = NSLocalizedString(@"secret.unsupported", nil);
            break;
        default:
            p.text = TGLSecretUTF8(m->text);
            p.entities = TGLEntitiesFromFmt(m->fmt);
            p.canCopy = YES;
        }
        p.preview = TGLSecretPreview(m);
        if (m->reply_to) {
            p.replyNumber = 0;
            p.replyState = 2;
            for (k = 0; k < c->nmsg; k++) {
                const tgl_e2e_msg *o = &c->msg[k];
                if (o->random_id != m->reply_to) continue;
                p.replyState = 1;
                p.replyNumber = TGLSecretNumber(o->random_id);
                p.replyName = o->out ? NSLocalizedString(@"chat.you", nil) : name;
                p.replyText = TGLSecretPreview(o);
                break;
            }
            p.reply = YES;
        }
        [a addObject:[TGLMessage secretMessage:p]];
    }
    return a;
}

@interface TGLSecretChats () <UIAlertViewDelegate>
- (void)take:(NSArray *)chats status:(NSInteger)status messages:(NSArray *)messages chat:(int32_t)chat expiry:(int64_t)expiry offset:(int64_t)offset;
- (void)forget;
@end

void TGLSecretPublish(tgl_chats *s, BOOL test)
{
    tgl_e2e_store_state st;
    unsigned rev, cr, dr, stats[TGL_E2E_STAT_COUNT];
    NSMutableArray *a;
    NSArray *msgs = nil;
    NSInteger ended[TGL_E2E_END_OVERFLOW + 1];
    const tgl_e2e_chat *c;
    size_t i, n;
    int64_t expiry, offset = 0;
    static unsigned seen[TGL_E2E_STAT_COUNT];
    if (!s) return;
    st = tgl_chats_e2e_status(s);
    if (st == TGL_E2E_STORE_OFF || st == TGL_E2E_STORE_WAITING) {
        static int prepared;                      /* the folder is set up once: this runs on every turn until signed in */
        NSString *path = TGLSecretPath(test, !(prepared & (test ? 1 : 2)));
        prepared |= test ? 1 : 2;
        if (path) (void)tgl_chats_e2e_enable(s, [path fileSystemRepresentation]);
        st = tgl_chats_e2e_status(s);
    }
    /* what arrived and was refused: numbers only, for the diagnostics */
    tgl_chats_e2e_stats(s, stats);
    for (i = 0; i < TGL_E2E_STAT_COUNT; i++) {
        if (stats[i] > seen[i])
            [[TGLDiagnostics shared] count:[NSString stringWithFormat:@"e2e.%u", (unsigned)i] by:(NSInteger)(stats[i] - seen[i])];
        seen[i] = stats[i];
    }
    rev = tgl_chats_e2e_rev(s);
    cr = tgl_chats_contacts_rev(s);
    dr = tgl_chats_dialogs_rev(s);
    n = tgl_chats_e2e_count(s);
    if (g_published && !g_dirty && rev == g_rev && (int)st == g_status && (!n || (cr == g_contactsRev && dr == g_dialogsRev))) return;
    if (rev != g_rev || !g_published) TGLSecretProtect(TGLSecretPath(test, NO));
    g_published = YES;
    g_dirty = NO;
    g_rev = rev;
    g_status = (int)st;
    g_contactsRev = cr;
    g_dialogsRev = dr;
    a = [NSMutableArray arrayWithCapacity:n];
    memset(ended, 0, sizeof ended);
    for (i = 0; (c = tgl_chats_e2e_at(s, i)) != NULL; i++) {
        TGLSecretChat *x = TGLSecretCopy(s, c);
        if (c->state == TGL_E2E_ENDED && c->end >= 0 && c->end <= TGL_E2E_END_OVERFLOW) ended[c->end]++;
        if (c->id == g_open) msgs = TGLSecretMessages(c, x.name);       /* before the next store call: views */
        [a addObject:x];
    }
    if (st == TGL_E2E_STORE_OK)
        for (i = 1; i <= TGL_E2E_END_OVERFLOW; i++)
            [[TGLDiagnostics shared] setNumber:ended[i] forKey:[NSString stringWithFormat:@"e2e.end%u", (unsigned)i]];
    [a sortUsingComparator:^NSComparisonResult(TGLSecretChat *x, TGLSecretChat *y) {
        return x.date > y.date ? NSOrderedAscending : x.date < y.date ? NSOrderedDescending : NSOrderedSame;
    }];
    expiry = tgl_chats_e2e_next_expiry(s);
    if (tgl_chats_e2e_now(s)) offset = tgl_chats_e2e_now(s) - (int64_t)[[NSDate date] timeIntervalSince1970];
    {
        int32_t open = g_open;
        NSInteger status = st;
        dispatch_async(dispatch_get_main_queue(), ^{
            [[TGLSecretChats shared] take:a status:status messages:msgs chat:open expiry:expiry offset:offset];
        });
    }
}

void TGLSecretForget(void)
{
    g_published = NO;
    g_open = 0;
    g_rev = 0;
    g_status = 0;
    g_ids = nil;
    dispatch_async(dispatch_get_main_queue(), ^{ [[TGLSecretChats shared] forget]; });
}

void TGLSecretWipe(tgl_chats *s, BOOL test)
{
    NSString *path = TGLSecretPath(test, NO);
    if (s && path) {
        (void)tgl_chats_e2e_enable(s, [path fileSystemRepresentation]);
        tgl_chats_e2e_wipe(s);
    }
    if (path) {
        [[NSFileManager defaultManager] removeItemAtPath:path error:NULL];
        [[NSFileManager defaultManager] removeItemAtPath:[path stringByAppendingString:@".tmp"] error:NULL];
    }
    TGLSecretForget();
}

/* ------------------------------------------------------------------ main thread */

@implementation TGLSecretChats {
    NSArray *_chats, *_messages;
    NSInteger _status, _totalUnread;
    int32_t _messagesChatID, _shownID, _openID;
    int64_t _serverOffset;
    BOOL _alerted;
}

@synthesize chats = _chats, status = _status, totalUnread = _totalUnread, messages = _messages, messagesChatID = _messagesChatID;
@synthesize serverOffset = _serverOffset;

+ (TGLSecretChats *)shared
{
    static TGLSecretChats *x;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ x = [[TGLSecretChats alloc] init]; });
    return x;
}

- (id)init
{
    self = [super init];
    if (self) _chats = [NSArray array];
    return self;
}

- (TGLSecretChat *)chatWithID:(int32_t)chatID
{
    for (TGLSecretChat *c in _chats)
        if (c.chatID == chatID) return c;
    return nil;
}

- (void)changed
{
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLSecretChatsDidChangeNotification object:self];
    /* the list, the badges and the split view already listen to this one */
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsDialogsDidChangeNotification object:[TGLChats sharedChats]];
}

- (void)take:(NSArray *)chats status:(NSInteger)status messages:(NSArray *)messages chat:(int32_t)chat expiry:(int64_t)expiry offset:(int64_t)offset
{
    _serverOffset = offset;
    NSInteger unread = 0;
    _chats = [chats copy];
    _status = status;
    for (TGLSecretChat *c in _chats) unread += c.unread;
    _totalUnread = unread;
    if (chat == _openID) {
        _messages = [messages copy];
        _messagesChatID = chat;
    }
    /* a timer only while a text is due to disappear */
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(expire) object:nil];
    if (expiry >= 0) [self performSelector:@selector(expire) withObject:nil afterDelay:expiry < 1 ? 1 : (NSTimeInterval)expiry];
    [self changed];
    if (status != TGL_E2E_STORE_UNREADABLE) _alerted = NO;
    else if (!_alerted) {                                          /* never reset without being asked */
        _alerted = YES;
        [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"secret.unreadable.title", nil)
                                    message:NSLocalizedString(@"secret.unreadable.text", nil) delegate:self
                          cancelButtonTitle:NSLocalizedString(@"secret.unreadable.later", nil)
                          otherButtonTitles:NSLocalizedString(@"secret.unreadable.reset", nil), nil] show];
    }
}

- (void)alertView:(UIAlertView *)alert clickedButtonAtIndex:(NSInteger)index
{
    if (index != [alert cancelButtonIndex]) [self reset];
}

- (void)forget
{
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(expire) object:nil];
    _chats = [NSArray array];
    _messages = nil;
    _messagesChatID = _openID = _shownID = 0;
    _status = 0;
    _totalUnread = 0;
    [self changed];
}

/* One operation on the client thread; local ones also run offline. */
- (void)work:(BOOL)local block:(int (^)(tgl_chats *s))block completion:(void (^)(NSError *))completion
{
    [[TGLClient sharedClient] storeLocal:local work:block completion:^(NSError *error) {
        if (completion) completion(error);
    }];
}

- (void)expire
{
    [self work:YES block:^int(tgl_chats *s) { tgl_chats_e2e_tick(s); return 0; } completion:nil];
}

- (void)openChat:(int32_t)chatID
{
    if (_openID == chatID) return;                                /* back from a screen on top: keep what is there */
    _openID = chatID;
    _messages = nil;
    _messagesChatID = 0;
    [self work:YES block:^int(tgl_chats *s) { g_open = chatID; g_dirty = YES; return 0; } completion:nil];
}

- (void)closeChat:(int32_t)chatID
{
    if (_shownID == chatID) [self setShown:NO chat:chatID];
    if (_openID != chatID) return;
    _openID = 0;
    _messages = nil;
    _messagesChatID = 0;
    [self work:YES block:^int(tgl_chats *s) { if (g_open == chatID) g_open = 0; return 0; } completion:nil];
}

- (void)setShown:(BOOL)shown chat:(int32_t)chatID
{
    int32_t now = shown ? chatID : 0;
    if (!shown && _shownID != chatID) return;
    _shownID = now;
    [self work:YES block:^int(tgl_chats *s) {
        tgl_chats_e2e_set_shown(s, now);
        if (now) (void)tgl_chats_e2e_read(s, now);
        return 0;
    } completion:nil];
}

- (void)requestWithUser:(int64_t)userID completion:(void (^)(int32_t, NSError *))completion
{
    __block int32_t chat = 0;
    [self work:NO block:^int(tgl_chats *s) { return tgl_chats_e2e_request(s, userID, &chat); }
    completion:^(NSError *e) { if (completion) completion(e ? 0 : chat, e); }];
}

- (void)accept:(int32_t)chatID completion:(void (^)(NSError *))completion
{
    [self work:NO block:^int(tgl_chats *s) { return tgl_chats_e2e_accept(s, chatID); } completion:completion];
}

- (void)discard:(int32_t)chatID history:(BOOL)deleteHistory completion:(void (^)(NSError *))completion
{
    /* Local: the server is told by the next sync, so this also works offline. */
    [self work:YES block:^int(tgl_chats *s) { return tgl_chats_e2e_discard(s, chatID, deleteHistory ? 1 : 0); }
    completion:completion];
}

- (void)send:(NSString *)text chat:(int32_t)chatID replyTo:(int64_t)randomID completion:(void (^)(NSError *))completion
{
    NSString *copy = [text copy];
    [self work:YES block:^int(tgl_chats *s) { return tgl_chats_e2e_send(s, chatID, [copy UTF8String], randomID, NULL); }
    completion:completion];
}

- (void)deleteMessage:(int64_t)randomID chat:(int32_t)chatID
{
    [self work:YES block:^int(tgl_chats *s) { return tgl_chats_e2e_delete(s, chatID, &randomID, 1); } completion:nil];
}

- (void)reset
{
    [self work:YES block:^int(tgl_chats *s) { tgl_chats_e2e_reset(s); g_dirty = YES; return 0; } completion:nil];
}

- (void)keyOfChat:(int32_t)chatID completion:(void (^)(NSData *))completion
{
    __block NSData *vis = nil;
    [self work:YES block:^int(tgl_chats *s) {
        const tgl_e2e_chat *c = tgl_chats_e2e_find(s, chatID);
        if (c && (c->state == TGL_E2E_READY || c->state == TGL_E2E_ENDED)) vis = [NSData dataWithBytes:c->vis length:sizeof c->vis];
        return 0;
    } completion:^(NSError *e) { if (completion) completion(vis); }];
}

@end
