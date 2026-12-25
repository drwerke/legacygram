/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLNotifier.m */
#import "TGLPlural.h"
#import "TGLNotifier.h"
#import "TGLSecretChats.h"
#import "TGLReactnText.h"
#import "TGLShared.h"
#import "TGLSecretMedia.h"
#import "TGLCalls.h"
#import "TGLClient.h"
#import "TGLDiagnostics.h"
#import "TGLImages.h"
#import "TGLNotifySettings.h"
#import "TGLRootViewController.h"
#import "TGLSplitViewController.h"
#import "TGLTheme.h"
#import <AudioToolbox/AudioToolbox.h>
#include "tgl_chats.h"

#define TGL_BANNER_SECONDS 4.0
#define TGL_SOUND_GAP 4.0          /* at most one sound this often, banner or notification */
#define TGL_POSTED_MAX 30
#define TGL_SOUND_ID 1007          /* the short "new message" system sound of iOS 6 */

@implementation TGLNotifyEvent
@synthesize peerType, peerID, messageID, count, kind, summary, silent, group, sender, title, text, reaction, known, noPreview, emoji, secretChat;
@end

/* ---- the banner (iOS 6 / 2013 style: dark translucent bar, avatar, bold name, two lines) -------------------------- */

@interface TGLBannerView : UIView
@property (nonatomic, copy) void (^tapped)(void);
- (id)initWithWidth:(CGFloat)width title:(NSString *)title text:(NSString *)text avatar:(UIImage *)avatar;
- (void)setAvatar:(UIImage *)avatar;
@end

@implementation TGLBannerView {
    UIImageView *_avatar;
}
@synthesize tapped = _tapped;

- (id)initWithWidth:(CGFloat)width title:(NSString *)title text:(NSString *)text avatar:(UIImage *)avatar
{
    self = [super initWithFrame:CGRectMake(0, 0, width, 62)];
    if (self) {
        UILabel *t, *b;
        UIView *line;
        UITapGestureRecognizer *tap;
        UISwipeGestureRecognizer *swipe;
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth;
        self.backgroundColor = [UIColor colorWithWhite:0 alpha:0.88];
        _avatar = [[UIImageView alloc] initWithFrame:CGRectMake(8, 9, 44, 44)];
        _avatar.image = avatar;
        _avatar.layer.cornerRadius = 5;
        _avatar.layer.masksToBounds = YES;
        [self addSubview:_avatar];
        t = [[UILabel alloc] initWithFrame:CGRectMake(60, 6, width - 68, 18)];
        t.autoresizingMask = UIViewAutoresizingFlexibleWidth;
        t.backgroundColor = [UIColor clearColor];
        t.textColor = [UIColor whiteColor];
        t.font = [UIFont boldSystemFontOfSize:15];
        t.text = title;
        [self addSubview:t];
        b = [[UILabel alloc] initWithFrame:CGRectMake(60, 24, width - 68, 34)];
        b.autoresizingMask = UIViewAutoresizingFlexibleWidth;
        b.backgroundColor = [UIColor clearColor];
        b.textColor = [UIColor colorWithWhite:0.85 alpha:1];
        b.font = [UIFont systemFontOfSize:13];
        b.numberOfLines = 2;
        b.lineBreakMode = NSLineBreakByTruncatingTail;
        b.text = text;
        [self addSubview:b];
        line = [[UIView alloc] initWithFrame:CGRectMake(0, 61, width, 1)];
        line.autoresizingMask = UIViewAutoresizingFlexibleWidth;
        line.backgroundColor = [UIColor colorWithWhite:1 alpha:0.25];
        [self addSubview:line];
        tap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(tap)];
        [self addGestureRecognizer:tap];
        swipe = [[UISwipeGestureRecognizer alloc] initWithTarget:self action:@selector(swipe)];
        swipe.direction = UISwipeGestureRecognizerDirectionUp;
        [self addGestureRecognizer:swipe];
        self.isAccessibilityElement = YES;
        self.accessibilityLabel = [NSString stringWithFormat:@"%@. %@", title, text];
    }
    return self;
}

- (void)setAvatar:(UIImage *)avatar { if (avatar) _avatar.image = avatar; }
- (void)tap { if (_tapped) _tapped(); }
- (void)swipe { [[TGLNotifier sharedNotifier] hideBanner]; }
@end

/* ---- the notifier ----------------------------------------------------------------------------------------------- */

@implementation TGLNotifier {
    TGLBannerView *_banner;
    NSTimer *_bannerTimer;
    TGLAvatarSource *_bannerAvatar;
    NSMutableArray *_posted;              /* @{ @"type", @"id", @"mid", @"note" }: kept only to cancel; bounded */
    TGLPeer *_bannerPeer;                 /* what the banner on screen is about, to drop it when that message is deleted */
    NSInteger _bannerMessageID;
    NSTimeInterval _lastSound;
    BOOL _started;
    /* a tapped notification waiting for the main screen to exist */
    TGLPeer *_pendingPeer;
    BOOL _pendingSummary;
    NSInteger _pendingMessage;            /* a reaction: scroll to our message */
    int64_t _pendingUID;
    NSTimeInterval _pendingUntil;
}

+ (TGLNotifier *)sharedNotifier
{
    static TGLNotifier *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ shared = [[TGLNotifier alloc] init]; });
    return shared;
}

- (id)init
{
    self = [super init];
    if (self) _posted = [NSMutableArray array];
    return self;
}

- (void)start
{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    if (_started) return;
    _started = YES;
    [nc addObserver:self selector:@selector(dialogsChanged) name:TGLChatsDialogsDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(loginChanged) name:TGLClientLoginDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(environmentChanged) name:TGLClientEnvironmentDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(settingsChanged) name:TGLNotifySettingsDidChangeNotification object:nil];
    [self registerWithSystem];
    [self updateBadge];
}

/* iOS 8 and later refuse local notifications and badges until the app registered the types. The class does not exist on
 * iOS 6, so everything goes through the runtime (and NSInvocation: the factory takes a bitmask). Alert | Badge | Sound. */
/* iOS 6/7: ASSUMPTION (not documented anywhere I know): Settings > Notifications lists an app that registered for remote
 * notification types, and may not list one that only posts local notifications; a local notification of an app that is not
 * listed may also be dropped. So ask for the types once; it fails with a fake signature, which the app delegate swallows
 * (no token is kept). Through the runtime: the method is deprecated in newer SDKs, and absent from nothing we run on. */
- (void)registerForListing
{
    UIApplication *app = [UIApplication sharedApplication];
    SEL sel = NSSelectorFromString(@"registerForRemoteNotificationTypes:");
    if (![app respondsToSelector:sel]) return;
    void (*f)(id, SEL, NSUInteger) = (void (*)(id, SEL, NSUInteger))[app methodForSelector:sel];
    f(app, sel, (1 << 0) | (1 << 1) | (1 << 2));                       /* badge | sound | alert */
}

/* Settings > Notifications > "Test notification": a local notification 10 s from now. Separates "iOS never shows ours" from
 * "our chain never posts one". The text says nothing about any chat. */
- (void)scheduleTestNotification
{
    UILocalNotification *n = [[UILocalNotification alloc] init];
    n.fireDate = [NSDate dateWithTimeIntervalSinceNow:10];
    n.alertBody = NSLocalizedString(@"diag.test.body", nil);
    n.soundName = UILocalNotificationDefaultSoundName;
    [[UIApplication sharedApplication] scheduleLocalNotification:n];
    [[TGLDiagnostics shared] count:@"test"];
    [[TGLDiagnostics shared] flush];
}

- (void)registerWithSystem
{
    Class cls = NSClassFromString(@"UIUserNotificationSettings");
    UIApplication *app = [UIApplication sharedApplication];
    SEL make = NSSelectorFromString(@"settingsForTypes:categories:");
    SEL reg = NSSelectorFromString(@"registerUserNotificationSettings:");
    NSMethodSignature *sig;
    NSInvocation *inv;
    NSUInteger types = (1 << 0) | (1 << 1) | (1 << 2);
    id categories = nil;
    void *raw = NULL;
    id settings;
    if (!cls && [TGLNotifySettings enabled]) [self registerForListing];
    if (!cls || ![TGLNotifySettings enabled] || ![app respondsToSelector:reg] || ![cls respondsToSelector:make]) return;
    sig = [cls methodSignatureForSelector:make];
    if (!sig) return;
    inv = [NSInvocation invocationWithMethodSignature:sig];
    [inv setTarget:cls];
    [inv setSelector:make];
    [inv setArgument:&types atIndex:2];
    [inv setArgument:&categories atIndex:3];
    [inv invoke];
    [inv getReturnValue:&raw];
    settings = (__bridge id)raw;
    if (!settings) return;
    sig = [app methodSignatureForSelector:reg];
    if (!sig) return;
    inv = [NSInvocation invocationWithMethodSignature:sig];
    [inv setTarget:app];
    [inv setSelector:reg];
    [inv setArgument:&settings atIndex:2];
    [inv invoke];
}

/* ---- state changes ---- */

- (void)clearEverything
{
    [self hideBanner];
    [_posted removeAllObjects];
    [[UIApplication sharedApplication] cancelAllLocalNotifications];
    [[TGLCalls shared] localNotificationsWereCancelled];
    _pendingPeer = nil;
    _pendingSummary = NO;
}

- (void)loginChanged
{
    if ([[TGLClient sharedClient] loginInfo].state != TGLLoginStateReady) [self clearEverything];
    [self updateBadge];
    [self openPendingIfPossible];
}

- (void)environmentChanged
{
    [self clearEverything];
    [self updateBadge];
}

- (void)settingsChanged
{
    if (![TGLNotifySettings enabled]) [self clearEverything];
    else [self registerWithSystem];
    [self updateBadge];
}

/* The badge: unread of chats that are not muted. Not touched before the first list is there (a launch must not erase the number
 * of the last run), zero when logged out or switched off. */
- (void)updateBadge
{
    UIApplication *app = [UIApplication sharedApplication];
    TGLChats *chats = [TGLChats sharedChats];
    BOOL ready = [[TGLClient sharedClient] loginInfo].state == TGLLoginStateReady;
    NSInteger n;
    if (!ready || ![TGLNotifySettings enabled]) n = 0;
    else if (![chats dialogsLoaded]) return;
    else n = [chats totalUnread];
    if (n < 0) n = 0;
    if (n > 99999) n = 99999;
    if ([app applicationIconBadgeNumber] != n) [app setApplicationIconBadgeNumber:n];
    if (n == 0 && [_posted count]) {                 /* nothing unread anywhere: clear the notification centre as well */
        NSIndexSet *rx = [_posted indexesOfObjectsPassingTest:^BOOL(id p, NSUInteger i, BOOL *stop) { return [p objectForKey:@"rx"] != nil; }];
        if ([rx count]) {                            /* reactions stay: one by one instead of all at once */
            for (NSUInteger i = [_posted count]; i-- > 0;)
                if (![rx containsIndex:i]) {
                    [app cancelLocalNotification:[[_posted objectAtIndex:i] objectForKey:@"note"]];
                    [_posted removeObjectAtIndex:i];
                }
        } else {
            [_posted removeAllObjects];
            [app cancelAllLocalNotifications];
            [[TGLCalls shared] localNotificationsWereCancelled];
        }
    }
}

/* A chat was read here or on another device: its notifications go away. */
- (void)dialogsChanged
{
    NSUInteger i;
    UIApplication *app = [UIApplication sharedApplication];
    TGLChats *chats = [TGLChats sharedChats];
    for (i = [_posted count]; i-- > 0;) {
        NSDictionary *p = [_posted objectAtIndex:i];
        if ([p objectForKey:@"secret"]) {                /* it does not say which chat: gone when all of them are read */
            if ([[TGLSecretChats shared] totalUnread] == 0) {
                [app cancelLocalNotification:[p objectForKey:@"note"]];
                [_posted removeObjectAtIndex:i];
            }
            continue;
        }
        TGLPeer *peer = [TGLPeer peerWithType:(TGLPeerType)[[p objectForKey:@"type"] integerValue]
                                       peerID:[[p objectForKey:@"id"] longLongValue]];
        TGLDialog *d = [chats dialogForPeer:peer];
        /* a reaction sits on a read chat: it goes when the reactions are read */
        if (d && ([p objectForKey:@"rx"] ? d.reactions == 0 : d.unread == 0 && !d.unreadMark)) {
            [app cancelLocalNotification:[p objectForKey:@"note"]];
            [_posted removeObjectAtIndex:i];
        }
    }
    [self updateBadge];
    [self openPendingIfPossible];
}

/* Messages were deleted (here or elsewhere): a banner or notification that shows one of them goes away, so a deleted text is
 * not left on the lock screen or in the notification centre. Each entry is (channel id or 0, message id); the common id space
 * (users and basic groups) has channel 0, a channel's own space is its peer id. Notifications of other accounts never get here. */
- (void)messagesDeleted:(NSArray *)events userID:(int64_t)userID
{
    NSUInteger i;
    UIApplication *app = [UIApplication sharedApplication];
    TGLLoginInfo *info = [[TGLClient sharedClient] loginInfo];
    if (!info || info.userID != userID) return;
    for (NSArray *ev in events) {
        int64_t ch = [[ev objectAtIndex:0] longLongValue];
        NSInteger mid = [[ev objectAtIndex:1] integerValue];
        BOOL isChannel;
        if (mid <= 0) continue;
        if (_bannerPeer && _bannerMessageID == mid) {
            isChannel = _bannerPeer.type == TGLPeerTypeChannel;
            if (isChannel ? _bannerPeer.peerID == ch : ch == 0) [self hideBanner];
        }
        for (i = [_posted count]; i-- > 0;) {
            NSDictionary *p = [_posted objectAtIndex:i];
            TGLPeerType t = (TGLPeerType)[[p objectForKey:@"type"] integerValue];
            if ([[p objectForKey:@"mid"] integerValue] != mid) continue;
            if (t == TGLPeerTypeChannel ? [[p objectForKey:@"id"] longLongValue] != ch : ch != 0) continue;
            [app cancelLocalNotification:[p objectForKey:@"note"]];
            [_posted removeObjectAtIndex:i];
        }
    }
}

- (void)applicationDidEnterBackground { [self hideBanner]; }
- (void)applicationDidBecomeActive { [self updateBadge]; [self openPendingIfPossible]; }

/* ---- text ---- */

static NSString *TGLEventBody(TGLNotifyEvent *e)
{
    NSString *label = nil, *t = e.text ? e.text : @"";
    if (e.secret) return TGLSecretLabel(e.kind, NO, e.expired);
    switch ((tgl_msg_kind)e.kind) {
    case TGL_MSG_TEXT:        return [t length] ? t : NSLocalizedString(@"msg.unsupported", nil);
    case TGL_MSG_PHOTO:       label = NSLocalizedString(@"msg.photo", nil); break;
    case TGL_MSG_VIDEO:       label = NSLocalizedString(@"msg.video", nil); break;
    case TGL_MSG_VOICE:       label = NSLocalizedString(@"msg.voice", nil); break;
    case TGL_MSG_AUDIO:       label = NSLocalizedString(@"msg.audio", nil); break;
    case TGL_MSG_STICKER:     /* the event text is the alt emoji: the emoji first, then the word */
        label = NSLocalizedString(@"msg.sticker", nil);
        return [t length] ? [NSString stringWithFormat:@"%@ %@", t, label] : label;
    case TGL_MSG_GIF:         label = NSLocalizedString(@"msg.gif", nil); break;
    case TGL_MSG_ROUND_VIDEO: label = NSLocalizedString(@"msg.round", nil); break;
    case TGL_MSG_FILE:        label = NSLocalizedString(@"msg.file", nil); break;
    case TGL_MSG_CONTACT:     label = NSLocalizedString(@"msg.contact", nil); break;
    case TGL_MSG_LOCATION:    label = NSLocalizedString(@"msg.location", nil); break;
    case TGL_MSG_POLL:        label = NSLocalizedString(@"msg.poll", nil); break;
    default:                  label = NSLocalizedString(@"msg.unsupported", nil); break;
    }
    return [t length] ? [NSString stringWithFormat:@"%@ %@", label, t] : label;
}

/* Title and text of the banner / body of the notification, honouring "Message preview". */
static void TGLEventStrings(TGLNotifyEvent *e, BOOL preview, NSString **title, NSString **text, NSString **body)
{
    NSString *tt = [e.title length] ? e.title : NSLocalizedString(@"app.name", nil), *bb;
    if (e.secretChat) {                                 /* whatever the preview setting: no name, no text */
        *title = NSLocalizedString(@"app.name", nil);
        *text = e.secretChat == 2 ? NSLocalizedString(@"notify.secret.request", nil) : NSLocalizedString(@"notify.secret.message", nil);
        *body = *text;
        return;
    }
    if (e.reaction) {
        bb = e.known && (e.secret || e.kind != TGL_MSG_TEXT || [e.text length]) ? TGLEventBody(e) : nil;
        TGLReactionStrings(e, preview && !e.noPreview, bb, title, text, body);
        return;
    }
    if (e.summary) {
        *title = NSLocalizedString(@"app.name", nil);
        *text = [TGLPlural stringForKey:@"notify.summary.count" count:(NSInteger)e.count];
        *body = *text;
        return;
    }
    if (!preview) {
        *title = NSLocalizedString(@"app.name", nil);
        *text = NSLocalizedString(@"notify.generic", nil);
        *body = *text;
        return;
    }
    bb = TGLEventBody(e);
    *title = tt;
    if (e.group && [e.sender length]) {
        *text = [NSString stringWithFormat:NSLocalizedString(@"notify.chat", nil), e.sender, bb];
        *body = [NSString stringWithFormat:NSLocalizedString(@"notify.group", nil), e.sender, tt, bb];
    } else {
        *text = bb;
        *body = [NSString stringWithFormat:NSLocalizedString(@"notify.chat", nil), tt, bb];
    }
}

/* ---- events ---- */

- (BOOL)soundAllowedFor:(TGLNotifyEvent *)e
{
    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    if (e.silent || ![TGLNotifySettings sound]) return NO;
    if (now - _lastSound < TGL_SOUND_GAP) return NO;
    _lastSound = now;
    return YES;
}

- (TGLRootViewController *)root
{
    UIViewController *r = [[[UIApplication sharedApplication] keyWindow] rootViewController];
    return [r isKindOfClass:[TGLRootViewController class]] ? (TGLRootViewController *)r : nil;
}

- (void)handleEvents:(NSArray *)events userID:(int64_t)userID
{
    /* Inactive (notification centre open, a call) counts as foreground: iOS would deliver a local notification straight to
     * the app then, which looks like a tap and would open the chat by itself. */
    BOOL active = [[UIApplication sharedApplication] applicationState] != UIApplicationStateBackground, first = YES;
    TGLLoginInfo *info = [[TGLClient sharedClient] loginInfo];
    TGLDiagnostics *dg = [TGLDiagnostics shared];
    if (![TGLNotifySettings enabled]) { [dg count:@"ev.disabled" by:(NSInteger)[events count]]; return; }
    if (!info || info.state != TGLLoginStateReady || info.userID != userID) { [dg count:@"ev.login" by:(NSInteger)[events count]]; return; }
    for (TGLNotifyEvent *e in events) {
        if (!e.summary && e.peerType == TGLPeerTypeUser && e.peerID == userID)     /* only a reminder gets this far */
            e.title = NSLocalizedString(@"sched.reminder", nil);
        if (active) {
            [self showBannerForEvent:e sound:[self soundAllowedFor:e]];
        } else {
            [self postLocalNotificationForEvent:e sound:first && [self soundAllowedFor:e] userID:userID];
            first = NO;                                                /* one sound for a whole batch */
        }
    }
}

- (void)showBannerForEvent:(TGLNotifyEvent *)e sound:(BOOL)sound
{
    TGLChats *chats = [TGLChats sharedChats];
    TGLRootViewController *root = [self root];
    UIWindow *window = [[UIApplication sharedApplication] keyWindow];
    NSString *title, *text, *body;
    TGLDialog *d = nil;
    UIImage *img = nil;
    CGFloat top;
    __weak TGLNotifier *weakSelf = self;
    TGLPeer *peer = e.peerType == TGLPeerTypeNone ? nil : [TGLPeer peerWithType:e.peerType peerID:e.peerID];
    if (!root || !window || ![root canShowBanner]) { [[TGLDiagnostics shared] count:@"ev.other"]; return; }
    /* A discussion shows only part of its group: a message that is not in it gets its banner. */
    if (peer && [peer isEqual:[chats openPeer]] && (!chats.openThread || [chats messageWithID:(int32_t)e.messageID])) { [[TGLDiagnostics shared] count:@"ev.chatopen"]; return; }   /* on screen: it shows it, and marks it read */
    TGLEventStrings(e, [TGLNotifySettings preview], &title, &text, &body);
    if ([TGLNotifySettings preview] && !e.noPreview && peer) {
        d = [chats dialogForPeer:peer];
        _bannerAvatar = [[TGLAvatarSource alloc] init];
        img = [TGLTheme avatarWithInitials:d.initials ? d.initials : @"" userID:e.peerID size:44];
    } else {
        _bannerAvatar = nil;
        img = [TGLTheme emblem];
    }
    [self hideBanner];                                                 /* a new one replaces the old one */
    _bannerPeer = peer;
    _bannerMessageID = e.summary ? 0 : e.messageID;
    /* iPad rotates and iOS 6 does not rotate the window's own coordinates: there the banner goes into the root view, which
     * already starts below the status bar. */
    UIView *host = TGLIsPad() ? root.view : window;
    _banner = [[TGLBannerView alloc] initWithWidth:host.bounds.size.width title:title text:text avatar:img];
    if (_bannerAvatar && d) {
        TGLBannerView *b = _banner;
        _bannerAvatar.changed = ^{ TGLNotifier *s = weakSelf; if (s && s->_banner == b) [b setAvatar:s->_bannerAvatar.image]; };
        [_bannerAvatar setPeerType:e.peerType peerID:e.peerID photoID:d.photoID points:44];
        if (_bannerAvatar.image) [_banner setAvatar:_bannerAvatar.image];
    }
    NSInteger mid = e.reaction ? e.messageID : 0;
    _banner.tapped = ^{
        TGLNotifier *s = weakSelf;
        if (!s) return;
        [s hideBanner];
        [[s root] openChat:peer];
        [s showMessage:mid peer:peer];
    };
    top = [[UIApplication sharedApplication] statusBarFrame].size.height;
    if (top > 20) top = 20;                                            /* a taller status bar (call) overlaps: still readable */
    if (TGLIsPad()) top = 0;
    _banner.frame = CGRectMake(0, top - 62, host.bounds.size.width, 62);
    [host addSubview:_banner];
    {
        TGLBannerView *b = _banner;
        [UIView animateWithDuration:0.25 animations:^{ b.frame = CGRectMake(0, top, b.frame.size.width, 62); }];
    }
    _bannerTimer = [NSTimer scheduledTimerWithTimeInterval:TGL_BANNER_SECONDS target:self selector:@selector(hideBanner)
                                                  userInfo:nil repeats:NO];
    [[TGLDiagnostics shared] count:@"banner"];
    if (sound) AudioServicesPlaySystemSound(TGL_SOUND_ID);
}

- (void)hideBanner
{
    [_bannerTimer invalidate];
    _bannerTimer = nil;
    [_banner removeFromSuperview];
    _banner = nil;
    _bannerAvatar.changed = nil;
    _bannerAvatar = nil;
    _bannerPeer = nil;
    _bannerMessageID = 0;
}

- (void)postLocalNotificationForEvent:(TGLNotifyEvent *)e sound:(BOOL)sound userID:(int64_t)userID
{
    UILocalNotification *n = [[UILocalNotification alloc] init];
    NSString *title, *text, *body;
    NSMutableDictionary *ui = [NSMutableDictionary dictionary];
    TGLEventStrings(e, [TGLNotifySettings preview], &title, &text, &body);
    /* iOS treats alertBody as a printf format: a bare % would be eaten together with what follows it. */
    n.alertBody = [body stringByReplacingOccurrencesOfString:@"%" withString:@"%%"];
    n.soundName = sound ? UILocalNotificationDefaultSoundName : nil;
    [ui setObject:[NSNumber numberWithInt:1] forKey:@"v"];
    [ui setObject:[TGLClient sharedClient].testServer ? @"test" : @"public" forKey:@"env"];
    [ui setObject:[NSNumber numberWithLongLong:userID] forKey:@"uid"];
    if (e.peerType != TGLPeerTypeNone) {
        [ui setObject:[NSNumber numberWithInteger:e.peerType] forKey:@"pt"];
        [ui setObject:[NSNumber numberWithLongLong:e.peerID] forKey:@"pid"];
    }
    if (e.reaction) [ui setObject:[NSNumber numberWithInteger:e.messageID] forKey:@"mid"];
    n.userInfo = ui;
    [[UIApplication sharedApplication] presentLocalNotificationNow:n];
    [[TGLDiagnostics shared] count:@"presented"];
    [[TGLDiagnostics shared] flush];
    if (e.secretChat) {
        [_posted addObject:[NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithInt:0], @"type", [NSNumber numberWithInt:0], @"id",
                            [NSNumber numberWithInt:0], @"mid", n, @"note", [NSNumber numberWithBool:YES], @"secret", nil]];
        while ([_posted count] > TGL_POSTED_MAX) [_posted removeObjectAtIndex:0];
    } else if (e.peerType != TGLPeerTypeNone) {
        [_posted addObject:[NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithInteger:e.peerType], @"type",
                            [NSNumber numberWithLongLong:e.peerID], @"id",
                            [NSNumber numberWithInteger:(e.summary || e.count > 1) ? 0 : e.messageID], @"mid", n, @"note",
                            e.reaction ? [NSNumber numberWithBool:YES] : nil, @"rx", nil]];
        while ([_posted count] > TGL_POSTED_MAX) [_posted removeObjectAtIndex:0];
    }
}

/* ---- a tap ---- */

- (void)handleLocalNotification:(UILocalNotification *)notification
{
    NSDictionary *ui = [notification userInfo];
    id env, uid, pt, pid;
    int64_t pidv;
    if (![ui isKindOfClass:[NSDictionary class]]) return;
    env = [ui objectForKey:@"env"]; uid = [ui objectForKey:@"uid"]; pt = [ui objectForKey:@"pt"]; pid = [ui objectForKey:@"pid"];
    if (![env isKindOfClass:[NSString class]] || ![uid isKindOfClass:[NSNumber class]]) return;
    if (![env isEqualToString:[TGLClient sharedClient].testServer ? @"test" : @"public"]) return;     /* another server */
    _pendingPeer = nil;
    _pendingSummary = NO;
    _pendingMessage = [[ui objectForKey:@"mid"] isKindOfClass:[NSNumber class]] ? [[ui objectForKey:@"mid"] integerValue] : 0;
    if (pt == nil && pid == nil) {
        _pendingSummary = YES;                                      /* a summary: just the chat list */
    } else {
        if (![pt isKindOfClass:[NSNumber class]] || ![pid isKindOfClass:[NSNumber class]]) return;
        pidv = [pid longLongValue];
        if ([pt integerValue] < TGLPeerTypeUser || [pt integerValue] > TGLPeerTypeChannel || pidv <= 0) return;
        _pendingPeer = [TGLPeer peerWithType:(TGLPeerType)[pt integerValue] peerID:pidv];
    }
    _pendingUID = [uid longLongValue];
    _pendingUntil = [NSDate timeIntervalSinceReferenceDate] + 30;
    [self openPendingIfPossible];
}

/* Opens the tapped chat once the account is known and the tabs exist; an account that is not the logged-in one is ignored. */
- (void)openPendingIfPossible
{
    TGLLoginInfo *info = [[TGLClient sharedClient] loginInfo];
    TGLRootViewController *root;
    TGLPeer *peer = _pendingPeer;
    if (!peer && !_pendingSummary) return;
    if ([NSDate timeIntervalSinceReferenceDate] > _pendingUntil) { _pendingPeer = nil; _pendingSummary = NO; return; }
    if (!info) return;                                              /* not known yet: wait */
    if (info.state == TGLLoginStateReady && info.userID != _pendingUID) { _pendingPeer = nil; _pendingSummary = NO; return; }
    if (info.state != TGLLoginStateReady) return;
    root = [self root];
    if (!root || ![root isMainScreenShown]) return;                 /* tabs not there yet: try again later */
    _pendingPeer = nil;
    _pendingSummary = NO;
    [root openChat:peer];
    [self showMessage:_pendingMessage peer:peer];
}

/* The open chat screen scrolls to it (the history around it is fetched when it is not loaded). */
- (void)showMessage:(NSInteger)mid peer:(TGLPeer *)peer
{
    if (mid <= 0 || mid > INT32_MAX || !peer) return;
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLShowMessageNotification object:self
        userInfo:[NSDictionary dictionaryWithObjectsAndKeys:peer, @"peer", [NSNumber numberWithInteger:mid], @"message", nil]];
}

@end
