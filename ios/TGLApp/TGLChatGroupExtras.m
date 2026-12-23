/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLChatGroupExtras.m */
#import "TGLChatGroupExtras.h"
#import <QuartzCore/QuartzCore.h>
#import "TGLConversationViewController.h"
#import "TGLSplitViewController.h"
#import "TGLGroups.h"
#import "TGLTheme.h"

typedef NS_ENUM(NSInteger, TGLBottomKind) { TGLBottomNone, TGLBottomJoin, TGLBottomMute, TGLBottomUnmute };

@implementation TGLChatGroupExtras {
    __weak UIViewController *_controller;
    __weak UIView *_bar;
    TGLPeer *_peer;
    void (^_jump)(int32_t);
    UIButton *_bottom, *_at;
    TGLBottomKind _kind;
    NSInteger _mentions;
    BOOL _querying, _busy, _moved;
}

- (id)initWithController:(UIViewController *)controller peer:(TGLPeer *)peer jump:(void (^)(int32_t))jump
{
    self = [super init];
    if (self) {
        _controller = controller;
        _peer = peer;
        _jump = [jump copy];
    }
    return self;
}

- (void)updateWithDialog:(TGLDialog *)d
{
    __weak TGLChatGroupExtras *weak = self;
    BOOL broadcast = d.broadcast, canWrite = d.canWrite, muted = d.muted, known = d != nil;
    if (_peer.type == TGLPeerTypeUser || _peer.type == TGLPeerTypeNone) return;
    _mentions = d.mentions;
    [self updateMentions];
    if (_querying) return;
    _querying = YES;
    [TGLGroups run:TGLGroupOpRights peer:_peer args:nil completion:^(TGLGroupResult *r, NSError *e) {
        TGLChatGroupExtras *s = weak;
        TGLBottomKind k = TGLBottomNone;
        if (!s) return;
        s->_querying = NO;
        if (!r.known) return;
        if (r.rights.migrated.type != TGL_PEER_NONE) { [s follow:r.rights.migrated.id]; return; }
        if (!r.rights.member && r.rights.is_public) k = TGLBottomJoin;
        else if (r.rights.member && known && broadcast && !canWrite) k = muted ? TGLBottomUnmute : TGLBottomMute;
        [s setKind:k];
    }];
}

/* The group became a supergroup: the open screen moves to it. */
- (void)follow:(int64_t)channelID
{
    UIViewController *c = _controller;
    TGLPeer *to = [TGLPeer peerWithType:TGLPeerTypeChannel peerID:channelID];
    UINavigationController *nav = c.navigationController;
    if (_moved || !c.view.window || nav.topViewController != c) return;      /* later, when the chat is in front */
    _moved = YES;
    if ([TGLSplitViewController showPeer:to]) return;
    NSMutableArray *a = [NSMutableArray arrayWithArray:nav.viewControllers];
    [a replaceObjectAtIndex:[a count] - 1 withObject:[[TGLConversationViewController alloc] initWithPeer:to]];
    [nav setViewControllers:a animated:NO];
}

- (void)setKind:(TGLBottomKind)k
{
    UIViewController *c = _controller;
    _kind = k;
    if (k == TGLBottomNone) { _bottom.hidden = YES; return; }
    if (!_bottom) {
        _bottom = [UIButton buttonWithType:UIButtonTypeCustom];
        _bottom.backgroundColor = [TGLTheme backgroundColor];
        _bottom.titleLabel.font = [UIFont boldSystemFontOfSize:17];
        [_bottom setTitleColor:[TGLTheme accentColor] forState:UIControlStateNormal];
        [_bottom setTitleColor:[TGLTheme secondaryTextColor] forState:UIControlStateHighlighted];
        [_bottom addTarget:self action:@selector(bottomTapped) forControlEvents:UIControlEventTouchUpInside];
        [c.view addSubview:_bottom];
    }
    _bottom.hidden = NO;
    [_bottom setTitle:k == TGLBottomJoin ? NSLocalizedString(@"groups.join", nil) : k == TGLBottomMute ? NSLocalizedString(@"groups.mute", nil)
                                           : NSLocalizedString(@"profile.unmute", nil)
             forState:UIControlStateNormal];
    [self layoutOverBar:_bar];
}

- (void)bottomTapped
{
    __weak TGLChatGroupExtras *weak = self;
    if (_busy) return;
    _busy = YES;
    if (_kind == TGLBottomJoin) {
        [TGLGroups run:TGLGroupOpJoin peer:_peer args:nil completion:^(TGLGroupResult *r, NSError *e) {
            TGLChatGroupExtras *s = weak;
            [TGLGroups alertError:e];
            if (!s) return;
            s->_busy = NO;
            if (!e) [s setKind:TGLBottomNone];
        }];
    } else {
        [[TGLChats sharedChats] setMuteForPeer:_peer seconds:_kind == TGLBottomMute ? -1 : 0 completion:^(NSError *e) {
            TGLChatGroupExtras *s = weak;
            [TGLGroups alertError:e];
            if (!s) return;
            s->_busy = NO;
            if (!e) [s setKind:s->_kind == TGLBottomMute ? TGLBottomUnmute : TGLBottomMute];
        }];
    }
}

- (void)updateMentions
{
    UIViewController *c = _controller;
    if (_mentions <= 0) { _at.hidden = YES; return; }
    if (!_at) {
        UILongPressGestureRecognizer *hold = [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(held:)];
        _at = [UIButton buttonWithType:UIButtonTypeCustom];
        _at.backgroundColor = [TGLTheme accentColor];
        _at.layer.cornerRadius = 20;
        _at.titleLabel.font = [UIFont boldSystemFontOfSize:15];
        [_at addTarget:self action:@selector(atTapped) forControlEvents:UIControlEventTouchUpInside];
        [_at addGestureRecognizer:hold];
        [c.view addSubview:_at];
    }
    _at.hidden = NO;
    _at.accessibilityLabel = NSLocalizedString(@"a11y.mentions", nil);
    [_at setTitle:_mentions > 1 ? [NSString stringWithFormat:@"@%ld", (long)_mentions] : @"@" forState:UIControlStateNormal];
    [self layoutOverBar:_bar];
}

- (void)layoutOverBar:(UIView *)bar
{
    UIViewController *c = _controller;
    CGRect f = bar.frame;
    if (!bar) return;
    _bar = bar;
    if (_bottom && !_bottom.hidden) {
        _bottom.frame = f;
        [c.view bringSubviewToFront:_bottom];
    }
    if (_at && !_at.hidden) {
        _at.frame = CGRectMake(c.view.bounds.size.width - 50, f.origin.y - 50, 40, 40);
        [c.view bringSubviewToFront:_at];
    }
}

- (void)atTapped
{
    __weak TGLChatGroupExtras *weak = self;
    if (_busy) return;
    _busy = YES;
    [TGLGroups run:TGLGroupOpNextMention peer:_peer args:nil completion:^(TGLGroupResult *r, NSError *e) {
        TGLChatGroupExtras *s = weak;
        int32_t mid = (int32_t)r.messageID;
        if (!s) return;
        s->_busy = NO;
        if (e) { [TGLGroups alertError:e]; return; }
        if (!mid) {                                      /* the count was stale: nothing is left */
            [TGLGroups run:TGLGroupOpClearMentions peer:s->_peer args:nil completion:nil];
            return;
        }
        if (s->_jump) s->_jump(mid);
        [TGLGroups run:TGLGroupOpReadMention peer:s->_peer
                  args:[NSDictionary dictionaryWithObject:[NSNumber numberWithInt:mid] forKey:@"message"] completion:nil];
    }];
}

/* Holding the button marks every mention as read. */
- (void)held:(UILongPressGestureRecognizer *)g
{
    if (g.state == UIGestureRecognizerStateBegan)
        [TGLGroups run:TGLGroupOpClearMentions peer:_peer args:nil completion:nil];
}

@end
