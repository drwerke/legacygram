/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLThreadFlow.h"
#import "TGLClient.h"
#import "TGLGroups.h"
#import "TGLPlural.h"
#import "TGLTheme.h"
#ifndef TGL_CHATS_ERR_JOIN_REQUEST
#define TGL_CHATS_ERR_JOIN_REQUEST (-80)      /* core/tgl_chats_thread.h */
#endif

@implementation TGLThreadFlow {
    TGLPeer *_postPeer;
    int32_t _postID;
    UIButton *_join;
    BOOL _joining;
}
@synthesize postPeer = _postPeer, postID = _postID, state = _state;

/* Drafts of comments stay in memory: the server keeps them per thread, which the store does not do yet. */
static NSMutableDictionary *sDrafts;

- (id)initWithPeer:(TGLPeer *)peer messageID:(int32_t)messageID
{
    self = [super init];
    if (self) {
        _postPeer = peer;
        _postID = messageID;
    }
    return self;
}

- (NSString *)title
{
    BOOL comments = _state ? _state.comments : YES;
    return comments ? NSLocalizedString(@"thread.title.comments", nil) : NSLocalizedString(@"thread.title.replies", nil);
}

- (NSString *)subtitle
{
    if (!_state || _state.count <= 0) return nil;
    return _state.comments ? [TGLPlural stringForKey:@"thread.comments.count" count:_state.count]
                           : [TGLPlural stringForKey:@"thread.replies.count" count:_state.count];
}

- (NSString *)blockedText
{
    if (!_state || _state.mustJoin) return @"";                /* an empty bar; the join button lies on it */
    return _state.canWrite ? nil : NSLocalizedString(@"thread.readonly", nil);
}

- (void)layoutInView:(UIView *)view overBar:(UIView *)bar
{
    if (!_state.mustJoin || !bar) {
        _join.hidden = YES;
        return;
    }
    if (!_join) {
        _join = [UIButton buttonWithType:UIButtonTypeCustom];
        _join.backgroundColor = [TGLTheme backgroundColor];
        _join.titleLabel.font = [UIFont boldSystemFontOfSize:17];
        [_join setTitle:NSLocalizedString(@"thread.join", nil) forState:UIControlStateNormal];
        [_join setTitleColor:[TGLTheme accentColor] forState:UIControlStateNormal];
        [_join setTitleColor:[TGLTheme secondaryTextColor] forState:UIControlStateHighlighted];
        _join.accessibilityHint = NSLocalizedString(@"a11y.thread.join", nil);
        [_join addTarget:self action:@selector(joinTapped) forControlEvents:UIControlEventTouchUpInside];
    }
    if (_join.superview != view) [view addSubview:_join];
    _join.hidden = NO;
    _join.frame = bar.frame;
    [view bringSubviewToFront:_join];
}

- (void)joinTapped
{
    __weak TGLThreadFlow *weak = self;
    if (_joining) return;
    _joining = YES;
    [[TGLClient sharedClient] storeLocal:NO work:^int(struct tgl_chats *s) { return tgl_chats_thread_join(s); }
                              completion:^(NSError *error) {
        TGLThreadFlow *s = weak;
        if (s) s->_joining = NO;                               /* the new state arrives with the messages */
        if ([error code] == TGL_CHATS_ERR_JOIN_REQUEST)        /* an admin has to approve */
            [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:NSLocalizedString(@"thread.join.request", nil)
                                       delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
        else
            [TGLGroups alertError:error];
    }];
}

- (NSString *)draftKey
{
    tgl_thread t = _state.thread;
    return _state ? [NSString stringWithFormat:@"%d:%lld:%d", (int)t.group.type, (long long)t.group.id, t.root] : nil;
}

- (NSString *)draft
{
    NSString *k = [self draftKey], *d = k ? [sDrafts objectForKey:k] : nil;
    return d ? d : @"";
}

- (void)saveDraft:(NSString *)text
{
    NSString *k = [self draftKey];
    if (!k) return;
    if (!sDrafts) {
        sDrafts = [[NSMutableDictionary alloc] init];
        /* another account or server must not see them */
        for (NSString *n in [NSArray arrayWithObjects:TGLClientLoggedOutNotification, TGLClientEnvironmentDidChangeNotification, nil])
            [[NSNotificationCenter defaultCenter] addObserverForName:n object:nil queue:nil usingBlock:^(NSNotification *x) {
                [sDrafts removeAllObjects];
            }];
    }
    if ([text length]) [sDrafts setObject:[text copy] forKey:k];
    else [sDrafts removeObjectForKey:k];
}
@end
