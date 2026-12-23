/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLShared.m */
#import "TGLShared.h"
#import "TGLClient.h"

NSString *const TGLSharedDidChangeNotification = @"TGLSharedDidChange";
NSString *const TGLSharedSessionDidChangeNotification = @"TGLSharedSessionDidChange";
NSString *const TGLShowMessageNotification = @"TGLShowMessage";
NSString *const TGLSearchInChatNotification = @"TGLSearchInChat";

static NSCountedSet *sShown;                    /* peers of the live sessions */

@implementation TGLSharedItem
@synthesize message, size, duration, name, info;
@end

@implementation TGLSharedResult
@synthesize open, loaded, complete, category, items, totals;
@end

BOOL TGLSharedCanShowInChat(TGLPeer *peer, int32_t messageID)
{
    TGLChats *c = [TGLChats sharedChats];
    return [c.openPeer isEqual:peer] && [c messageWithID:messageID] != nil;
}

void TGLSharedShowInChat(TGLPeer *peer, int32_t messageID)
{
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLShowMessageNotification object:nil userInfo:
        [NSDictionary dictionaryWithObjectsAndKeys:peer, @"peer", [NSNumber numberWithInt:messageID], @"message", nil]];
}

static void TGLSharedRequest(TGLPeer *peer, TGLSharedOp op, NSInteger cat, BOOL more, void (^done)(TGLSharedResult *, NSError *))
{
    BOOL local = op == TGLSharedOpRead || op == TGLSharedOpClose;
    [[TGLClient sharedClient] actionOp:local ? TGLActionSharedLocal : TGLActionShared peerType:peer.type peerID:peer.peerID messageIDs:nil
                                  text:nil targetType:cat targetID:0 flag:more seconds:op completion:^(id r, NSError *e) {
        if (done) done([r isKindOfClass:[TGLSharedResult class]] ? r : nil, e);
    }];
}

@implementation TGLSharedSession {
    TGLPeer *_peer;
    NSCache *_thumbs;
    NSError *_error;
    NSArray *_items[TGLSharedCategoryCount];
    NSInteger _totals[TGLSharedCategoryCount];
    BOOL _loaded[TGLSharedCategoryCount], _complete[TGLSharedCategoryCount], _loading[TGLSharedCategoryCount];
    BOOL _counting;
}

@synthesize peer = _peer, thumbnails = _thumbs, error = _error;

+ (BOOL)isShowingPeer:(TGLPeer *)peer { return peer && [sShown countForObject:peer] > 0; }

- (id)initWithPeer:(TGLPeer *)peer
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        NSInteger i;
        _peer = peer;
        for (i = 0; i < TGLSharedCategoryCount; i++) { _totals[i] = -1; _items[i] = [NSArray array]; }
        _thumbs = [[NSCache alloc] init];
        _thumbs.totalCostLimit = 6 << 20;
        if (!sShown) sShown = [[NSCountedSet alloc] init];
        [sShown addObject:peer];
        [nc addObserver:self selector:@selector(storeChanged) name:TGLSharedDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(memoryWarning) name:UIApplicationDidReceiveMemoryWarningNotification object:nil];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [sShown removeObject:_peer];
    if ([sShown countForObject:_peer] == 0) TGLSharedRequest(_peer, TGLSharedOpClose, 0, NO, nil);
}

- (void)memoryWarning { [_thumbs removeAllObjects]; }

- (NSInteger)totalForCategory:(TGLSharedCategory)c
{
    NSInteger n = (NSInteger)[_items[c] count];
    if (_complete[c]) return n;
    return _totals[c] < 0 ? (_loaded[c] ? n : -1) : MAX(_totals[c], n);
}
- (NSArray *)itemsForCategory:(TGLSharedCategory)c { return _items[c]; }
- (BOOL)loadedCategory:(TGLSharedCategory)c { return _loaded[c]; }
- (BOOL)completeCategory:(TGLSharedCategory)c { return _complete[c]; }
- (BOOL)loadingCategory:(TGLSharedCategory)c { return _loading[c]; }

- (void)changed { [[NSNotificationCenter defaultCenter] postNotificationName:TGLSharedSessionDidChangeNotification object:self]; }

- (void)take:(TGLSharedResult *)r
{
    NSInteger i, c = r.category;
    if (!r.open || c < 0 || c >= TGLSharedCategoryCount) return;
    for (i = 0; i < TGLSharedCategoryCount && i < (NSInteger)[r.totals count]; i++) {
        NSInteger t = [[r.totals objectAtIndex:i] integerValue];
        if (t >= 0) _totals[i] = t;
    }
    /* A list the store does not have (never asked there, or dropped for another chat) does not erase ours. */
    if (r.loaded) {
        _items[c] = r.items;
        _loaded[c] = YES;
        _complete[c] = r.complete;
    }
}

- (void)loadCounts
{
    __weak TGLSharedSession *weak = self;
    if (_counting) return;
    _counting = YES;
    TGLSharedRequest(_peer, TGLSharedOpCounters, 0, NO, ^(TGLSharedResult *r, NSError *e) {
        TGLSharedSession *s = weak;
        if (!s) return;
        s->_counting = NO;
        s->_error = e;
        [s take:r];
        [s changed];
    });
}

- (void)loadCategory:(TGLSharedCategory)c more:(BOOL)more done:(void (^)(void))done
{
    __weak TGLSharedSession *weak = self;
    if (_loading[c] || (more && _complete[c])) { if (done) done(); return; }
    _loading[c] = YES;
    TGLSharedRequest(_peer, TGLSharedOpLoad, c, more, ^(TGLSharedResult *r, NSError *e) {
        TGLSharedSession *s = weak;
        if (!s) return;
        s->_loading[c] = NO;
        s->_error = e;
        [s take:r];
        [s changed];
        if (done) done();
    });
}

- (void)reread:(BOOL)reload
{
    __weak TGLSharedSession *weak = self;
    NSInteger c;
    for (c = 0; c < TGLSharedCategoryCount; c++) {
        if (!_loaded[c] && c != 0) continue;                    /* the first also tells the totals */
        TGLSharedRequest(_peer, TGLSharedOpRead, c, NO, ^(TGLSharedResult *r, NSError *e) {
            TGLSharedSession *s = weak;
            if (!s || !r) return;
            if (!r.open) {
                if (reload && s->_loaded[c]) [s loadCategory:(TGLSharedCategory)c more:NO done:nil];
                return;
            }
            [s take:r];
            [s changed];
        });
    }
}

- (void)storeChanged { [self reread:NO]; }

- (void)refresh
{
    [self reread:YES];
    [self loadCounts];
}

@end
