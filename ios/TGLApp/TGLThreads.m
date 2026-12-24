/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLThreads.h"
#import "TGLClient.h"
#import "TGLImages.h"
#import "TGLPlural.h"
#import "TGLTheme.h"

@implementation TGLThreadFace
@synthesize peerType, peerID, photoID, initial;
@end

@implementation TGLThreadInfo
@synthesize comments, unread, count, faces, signature;
- (NSString *)title
{
    if (self.comments && self.count <= 0) return NSLocalizedString(@"thread.leave", nil);
    return self.comments ? [TGLPlural stringForKey:@"thread.comments.count" count:self.count]
                         : [TGLPlural stringForKey:@"thread.replies.count" count:self.count];
}
@end

@implementation TGLThreadState {
    tgl_thread _thread;
}
- (id)initWithThread:(const tgl_thread *)t
{
    self = [super init];
    if (self) _thread = *t;
    return self;
}
- (tgl_thread)thread { return _thread; }
/* A reply thread of a supergroup is "opened from" its own root. */
- (BOOL)comments
{
    return !(_thread.post_peer.type == _thread.group.type && _thread.post_peer.id == _thread.group.id && _thread.post_id == _thread.root);
}
- (BOOL)canWrite { return _thread.can_write != 0; }
- (BOOL)mustJoin { return _thread.must_join != 0; }
- (NSInteger)count { return _thread.count; }
- (int32_t)root { return _thread.root; }
- (TGLPeer *)newGroupPeer { return [TGLPeer peerWithType:(TGLPeerType)_thread.group.type peerID:_thread.group.id]; }
@end

static uint64_t TGLThreadHash(uint64_t h, int64_t v)
{
    int i;
    for (i = 0; i < 8; i++) { h ^= (uint8_t)(v >> (i * 8)); h *= 1099511628211ULL; }
    return h;
}

TGLThreadInfo *TGLThreadInfoFrom(tgl_chats *s, tgl_peer p, int msgID)
{
    tgl_thread_info in;
    tgl_thread open;
    tgl_dialog_view d;
    TGLThreadInfo *out;
    NSMutableArray *faces;
    uint64_t h = 1469598103934665603ULL;
    int i;
    if (tgl_chats_thread_opened(s, &open)) return nil;            /* inside a thread there is no bar */
    memset(&in, 0, sizeof in);
    if (!tgl_chats_thread_info(s, p, msgID, &in)) return nil;
    out = [[TGLThreadInfo alloc] init];
    out.comments = in.comments != 0;
    out.unread = in.unread != 0;
    out.count = MAX(in.count, 0);
    faces = [NSMutableArray array];
    h = TGLThreadHash(h, ((int64_t)out.count << 2) | (out.comments ? 2 : 0) | (out.unread ? 1 : 0));
    for (i = 0; i < in.n_faces && i < TGL_THREAD_FACES; i++) {
        TGLThreadFace *f = [[TGLThreadFace alloc] init];
        NSString *name = nil;
        f.peerType = (TGLPeerType)in.face[i].type;
        f.peerID = in.face[i].id;
        if (tgl_chats_peer_info(s, in.face[i], &d)) {
            f.photoID = d.photo_id;
            name = d.title ? [NSString stringWithUTF8String:d.title] : nil;
        }
        f.initial = [name length] ? [[name substringWithRange:[name rangeOfComposedCharacterSequenceAtIndex:0]] uppercaseString] : @"?";
        [faces addObject:f];
        h = TGLThreadHash(TGLThreadHash(TGLThreadHash(h, f.peerID), f.photoID), (int64_t)[f.initial hash]);
    }
    out.faces = faces;
    out.signature = h;
    return out;
}

TGLThreadState *TGLThreadStateFrom(const tgl_chats *s)
{
    tgl_thread t;
    return tgl_chats_thread_opened(s, &t) ? [[TGLThreadState alloc] initWithThread:&t] : nil;
}

BOOL TGLThreadStateChanged(const tgl_chats *s)
{
    static uint64_t last;
    tgl_thread t;
    uint64_t h = 0;
    if (tgl_chats_thread_opened(s, &t)) {
        h = TGLThreadHash(1469598103934665603ULL, t.root);
        h = TGLThreadHash(h, ((int64_t)t.count << 3) | (t.joined ? 4 : 0) | (t.can_write ? 2 : 0) | (t.must_join ? 1 : 0));
        h = TGLThreadHash(TGLThreadHash(h, t.read_max), t.max);
    }
    if (h == last) return NO;
    last = h;
    return YES;
}

static volatile int sThreadVisible;

void TGLThreadSetVisible(BOOL visible) { sThreadVisible = visible; }

/* Rate limited by the core (10 s): called from the client thread's ordinary turn, so there is no timer of its own. */
BOOL TGLThreadPoll(tgl_chats *s) { return sThreadVisible && tgl_chats_thread_poll(s) > 0; }

void TGLThreadFind(TGLPeer *peer, int32_t messageID, void (^completion)(TGLThreadState *state, NSError *error))
{
    __block TGLThreadState *found = nil;
    tgl_peer p;
    p.type = (tgl_peer_type)peer.type;
    p.id = peer.peerID;
    [[TGLClient sharedClient] storeLocal:NO work:^int(struct tgl_chats *s) {
        tgl_thread t;
        int rc;
        memset(&t, 0, sizeof t);
        rc = tgl_chats_thread_find(s, p, messageID, &t);
        if (rc == TGL_OK) found = [[TGLThreadState alloc] initWithThread:&t];
        return rc;
    } completion:^(NSError *error) { completion(found, error); }];
}

/* ---- the bar ---- */

static const CGFloat kFace = 22, kFaceStep = 16, kBarPad = 9, kArrowW = 16, kDot = 8;
static UIFont *TGLThreadFont(void) { return [UIFont boldSystemFontOfSize:14]; }

@implementation TGLThreadBarView {
    TGLThreadInfo *_info;
    BOOL _boxed;
    TGLAvatarSource *_sources[TGL_THREAD_FACES];
}

+ (CGFloat)widthForInfo:(TGLThreadInfo *)info
{
    NSUInteger n = [info.faces count];
    CGFloat w = kBarPad + ceil([[info title] sizeWithFont:TGLThreadFont()].width) + kArrowW + kBarPad;
    if (n) w += kFace + (n - 1) * kFaceStep + 8;
    if (info.unread) w += kDot + 6;
    return w;
}

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.contentMode = UIViewContentModeRedraw;
        self.isAccessibilityElement = YES;
        self.accessibilityTraits = UIAccessibilityTraitButton;
        self.accessibilityHint = NSLocalizedString(@"a11y.thread.open", nil);
    }
    return self;
}

- (void)setHighlighted:(BOOL)h
{
    [super setHighlighted:h];
    [self setNeedsDisplay];
}

- (void)configureWithInfo:(TGLThreadInfo *)info boxed:(BOOL)boxed
{
    NSUInteger i;
    __weak TGLThreadBarView *weak = self;
    _info = info;
    _boxed = boxed;
    for (i = 0; i < TGL_THREAD_FACES; i++) {
        TGLThreadFace *f = i < [info.faces count] ? [info.faces objectAtIndex:i] : nil;
        if (f && !_sources[i]) {
            _sources[i] = [[TGLAvatarSource alloc] init];
            _sources[i].round = YES;
            _sources[i].changed = ^{ [weak setNeedsDisplay]; };
        }
        if (f) [_sources[i] setPeerType:f.peerType peerID:f.peerID photoID:f.photoID points:kFace];
        else [_sources[i] reset];
    }
    self.accessibilityLabel = info.unread ? [NSString stringWithFormat:@"%@, %@", [info title], NSLocalizedString(@"a11y.thread.unread", nil)]
                                          : [info title];
    [self setNeedsDisplay];
}

- (void)drawRect:(CGRect)rect
{
    CGRect b = self.bounds;
    CGContextRef c = UIGraphicsGetCurrentContext();
    CGFloat x = kBarPad, mid = floor(b.size.height / 2), textW;
    NSString *title = [_info title];
    NSInteger i, n = (NSInteger)MIN([_info.faces count], (NSUInteger)TGL_THREAD_FACES);
    if (_boxed) {
        [[UIColor colorWithWhite:1 alpha:0.94] setFill];
        [[UIBezierPath bezierPathWithRoundedRect:b cornerRadius:12] fill];
    }
    if (self.highlighted) {
        [[UIColor colorWithRed:0.20 green:0.45 blue:0.85 alpha:0.16] setFill];
        [[UIBezierPath bezierPathWithRoundedRect:CGRectInset(b, 2, 2) cornerRadius:9] fill];
    }
    if (!_boxed) {
        [[UIColor colorWithWhite:0 alpha:0.10] setFill];
        UIRectFillUsingBlendMode(CGRectMake(kBarPad, 0, b.size.width - 2 * kBarPad, 1), kCGBlendModeNormal);
    }
    /* right to left, so that the first face is on top */
    for (i = n - 1; i >= 0; i--) {
        TGLThreadFace *f = [_info.faces objectAtIndex:(NSUInteger)i];
        CGRect r = CGRectMake(x + i * kFaceStep, mid - kFace / 2, kFace, kFace);
        [[UIColor whiteColor] setFill];
        CGContextFillEllipseInRect(c, CGRectInset(r, -1.5, -1.5));
        if (_sources[i].image) {
            [_sources[i].image drawInRect:r];
        } else {
            CGSize sz = [f.initial sizeWithFont:[UIFont boldSystemFontOfSize:11]];
            [[TGLTheme senderColorForID:f.peerID] setFill];
            CGContextFillEllipseInRect(c, r);
            [[UIColor whiteColor] set];
            [f.initial drawAtPoint:CGPointMake(floor(CGRectGetMidX(r) - sz.width / 2), floor(CGRectGetMidY(r) - sz.height / 2))
                          withFont:[UIFont boldSystemFontOfSize:11]];
        }
    }
    if (n) x += kFace + (n - 1) * kFaceStep + 8;
    textW = b.size.width - x - kArrowW - kBarPad - (_info.unread ? kDot + 6 : 0);
    [[TGLTheme accentColor] set];
    textW = MIN(textW, ceil([title sizeWithFont:TGLThreadFont()].width));
    [title drawInRect:CGRectMake(x, mid - 9, textW, 18) withFont:TGLThreadFont() lineBreakMode:NSLineBreakByTruncatingTail];
    if (_info.unread) CGContextFillEllipseInRect(c, CGRectMake(x + textW + 6, mid - kDot / 2, kDot, kDot));
    /* the disclosure arrow */
    CGContextSetStrokeColorWithColor(c, [TGLTheme accentColor].CGColor);
    CGContextSetLineWidth(c, 2);
    CGContextMoveToPoint(c, b.size.width - kBarPad - 6, mid - 5);
    CGContextAddLineToPoint(c, b.size.width - kBarPad - 1, mid);
    CGContextAddLineToPoint(c, b.size.width - kBarPad - 6, mid + 5);
    CGContextStrokePath(c);
}
@end
