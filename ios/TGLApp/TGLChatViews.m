/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLChatViews.m */
#import "TGLChatViews.h"
#import "TGLBots.h"
#include "tgl_album.h"
#import "TGLSecretMedia.h"
#import "TGLChatsExtras.h"
#import "TGLImages.h"
#import "TGLFormat.h"
#import "TGLTextLayout.h"
#import "TGLEmojiText.h"
#import "TGLTheme.h"
#import "TGLWallpaper.h"
#import "TGLVoicePlayer.h"
#import "TGLVideoPlayer.h"
#import "TGLVideoSurface.h"
#import "TGLGifView.h"
#import "TGLGifPlayer.h"
#import "TGLImageFile.h"
#import "TGLFileOpener.h"
#import <QuartzCore/QuartzCore.h>
#import "TGLThreads.h"
#include "tgl_voice.h"

static const CGFloat kSide = 4, kTail = 7, kPadX = 10, kPadTop = 8, kPadBottom = 8, kNameH = 17, kTimeH = 13, kMinBubbleH = 35,
                     kGap = 3, kPillPadX = 10, kPillPadY = 4, kPhotoPad = 6, kPhotoCorner = 11;

static UIFont *TGLNameFont(void) { return [UIFont boldSystemFontOfSize:14]; }
static UIFont *TGLTimeFont(void) { return [UIFont systemFontOfSize:11]; }
static UIFont *TGLPillFont(void) { return [UIFont boldSystemFontOfSize:12]; }
static UIFont *TGLFwdTitleFont(void) { return [UIFont systemFontOfSize:12]; }
static UIFont *TGLFwdNameFont(void) { return [UIFont boldSystemFontOfSize:13]; }
static const CGFloat kFwdH = 30;                    /* "Forwarded from" + the origin's name */
static const CGFloat kReactionH = 24;
static UIFont *TGLReactionFont(void) { return [UIFont systemFontOfSize:15]; }

static UIImage *TGLBubbleImage(BOOL outgoing)
{
    return outgoing ? [TGLTheme stretchableImageNamed:@"TGLBubbleOut" caps:UIEdgeInsetsMake(17, 16, 17, 23)]
                    : [TGLTheme stretchableImageNamed:@"TGLBubbleIn" caps:UIEdgeInsetsMake(17, 23, 17, 16)];
}

/* ---- row ------------------------------------------------------------------------------------------------ */

@implementation TGLChatRow {
    TGLRowKind _kind;
    TGLMessage *_message;
    NSString *_key, *_text, *_timeString, *_accessibilityText;
    BOOL _showSender;
    NSInteger _day;
    TGLTextLayout *_layout;
    CGFloat _layoutWidth, _height;
    CGRect _bubbleRect, _pillRect, _nameRect, _failedRect, _fwdRect, _quoteRect, _threadRect;
    CGPoint _textOrigin, _timeOrigin, _statusOrigin;
    UIImage *_statusImage;
    BOOL _hasPhoto, _timeOnPhoto, _hasVoice, _hasVideo, _bubbleless, _hasSticker, _hasImageFile, _hasGif, _hasSecret;
    CGRect _photoRect, _timePillRect, _voiceRect;
    NSArray *_album, *_tiles;
    NSData *_voiceBars;
    NSArray *_reactionRects, *_buttonRects;
    BOOL _spoilersRevealed;
}
@synthesize reactionRects = _reactionRects, spoilersRevealed = _spoilersRevealed, buttonRects = _buttonRects, pollBubble = _pollBubble;
@synthesize hasImageFile = _hasImageFile, hasGif = _hasGif, hasSecret = _hasSecret;
@synthesize hasVideo = _hasVideo, bubbleless = _bubbleless, hasSticker = _hasSticker;
@synthesize quoteRect = _quoteRect, threadRect = _threadRect;
@synthesize fwdRect = _fwdRect, hasVoice = _hasVoice, voiceRect = _voiceRect, voiceBars = _voiceBars;
@synthesize hasPhoto = _hasPhoto, timeOnPhoto = _timeOnPhoto, photoRect = _photoRect, timePillRect = _timePillRect;
@synthesize kind = _kind, message = _message, key = _key, text = _text, timeString = _timeString, showSender = _showSender,
    day = _day, height = _height, bubbleRect = _bubbleRect, pillRect = _pillRect, nameRect = _nameRect, failedRect = _failedRect,
    textOrigin = _textOrigin, timeOrigin = _timeOrigin, statusOrigin = _statusOrigin, statusImage = _statusImage,
    accessibilityText = _accessibilityText;

+ (TGLChatRow *)messageRow:(TGLMessage *)m showSender:(BOOL)showSender day:(NSInteger)day
{
    TGLChatRow *r = [[TGLChatRow alloc] init];
    r->_kind = TGLRowMessage;
    r->_message = m;
    r->_key = [m.stableKey copy];
    r->_showSender = showSender;
    r->_day = day;
    return r;
}

@synthesize album = _album, tiles = _tiles;

+ (TGLChatRow *)albumRowWithMessages:(NSArray *)messages key:(NSString *)key showSender:(BOOL)showSender day:(NSInteger)day
{
    TGLMessage *main = [messages objectAtIndex:0];
    TGLChatRow *r;
    for (TGLMessage *m in messages)
        if ([m.caption length]) { main = m; break; }
    r = [self messageRow:main showSender:showSender day:day];
    r->_key = [key copy];
    r->_album = [messages copy];
    return r;
}

- (BOOL)containsMessageID:(int32_t)messageID
{
    if (!_album) return _message.messageID == messageID;
    for (TGLMessage *m in _album)
        if (m.messageID == messageID) return YES;
    return NO;
}

- (int32_t)newestMessageID
{
    int32_t n = _message.messageID;
    for (TGLMessage *m in _album) n = MAX(n, m.messageID);
    return n;
}

- (TGLChatRow *)tileAtPoint:(CGPoint)point
{
    for (TGLChatRow *t in _tiles)
        if (CGRectContainsPoint(t->_photoRect, point)) return t;
    return nil;
}

/* The bubble shows the least advanced state of its items: one failed or one still going out is not hidden by the others. */
- (TGLSendState)shownSendState
{
    TGLSendState s = _message.sendState;
    for (TGLMessage *m in _album) {
        if (m.sendState == TGLSendStateFailed) return TGLSendStateFailed;
        if (m.sendState == TGLSendStatePending) s = TGLSendStatePending;
    }
    return s;
}

/* The mosaic's height for `width`; fills one row object per item (their places are relative until placeTiles:). */
- (CGFloat)layoutTilesForWidth:(CGFloat)width
{
    int w[TGL_ALBUM_TILES], h[TGL_ALBUM_TILES], n = (int)MIN([_album count], (NSUInteger)TGL_ALBUM_TILES), i, total;
    tgl_tile t[TGL_ALBUM_TILES];
    NSMutableArray *tiles = [NSMutableArray arrayWithCapacity:n];
    for (i = 0; i < n; i++) {
        TGLMessage *m = [_album objectAtIndex:i];
        w[i] = (int)(m.hasVideo ? m.videoWidth : m.photoWidth);
        h[i] = (int)(m.hasVideo ? m.videoHeight : m.photoHeight);
    }
    total = tgl_album_layout(w, h, n, (int)width, 2, t);
    for (i = 0; i < n && total > 0; i++) {
        TGLChatRow *tile = [TGLChatRow messageRow:[_album objectAtIndex:i] showSender:NO day:_day];
        tile->_hasVideo = tile.message.hasVideo;
        tile->_hasPhoto = !tile->_hasVideo;
        tile->_photoRect = CGRectMake(t[i].x, t[i].y, t[i].w, t[i].h);
        [tiles addObject:tile];
    }
    _tiles = tiles;
    return total;
}

+ (TGLChatRow *)pillRowWithText:(NSString *)text key:(NSString *)key message:(TGLMessage *)m day:(NSInteger)day
{
    TGLChatRow *r = [[TGLChatRow alloc] init];
    r->_kind = TGLRowPill;
    r->_text = [text copy];
    r->_key = [key copy];
    r->_message = m;
    r->_day = day;
    return r;
}

- (void)discardLayout { [_layout discardFrame]; }

- (NSString *)timeText
{
    NSString *t = [TGLFormat messageTime:_message.timestamp];
    if (_message.timeMark) t = [NSString stringWithFormat:@"%@ \u00b7 %@", _message.timeMark, t];       /* a secret text with a timer */
    return _message.edited ? [NSString stringWithFormat:@"%@ %@", NSLocalizedString(@"chat.edited", nil), t] : t;
}

/* The quoted block of a reply: a coloured line, the sender's name and one line of the original, as in the 2013 client. It is part of
 * the header (above the text, the picture or the waveform) and adds kQuoteH to the bubble. */
static const CGFloat kQuoteH = 34, kQuoteLineW = 3, kQuoteGap = 7;
static UIFont *TGLQuoteNameFont(void) { return [UIFont boldSystemFontOfSize:13]; }
static UIFont *TGLQuoteTextFont(void) { return [UIFont systemFontOfSize:13]; }

- (CGFloat)quoteHeight { return _kind == TGLRowMessage && _message.replyToID > 0 ? kQuoteH : 0; }

- (NSString *)quoteName
{
    if (_message.replyState != 1) return @"";
    return [_message.replyName length] ? _message.replyName : NSLocalizedString(@"chat.someone", nil);
}

/* One line: line breaks of the original become spaces. A missing original says so ("Deleted message"), one still on its way says "Loading". */
- (NSString *)quoteText
{
    switch (_message.replyState) {
    case 1:  return [_message.replyText stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
    case 2:  return NSLocalizedString(@"chat.reply.deleted", nil);
    default: return NSLocalizedString(@"chat.reply.loading", nil);
    }
}

- (CGFloat)quoteWidthWithin:(CGFloat)maxW
{
    CGFloat w;
    if ([self quoteHeight] == 0) return 0;
    w = MAX([TGLEmojiText widthOfText:[self quoteName] font:TGLQuoteNameFont()], [TGLEmojiText widthOfText:[self quoteText] font:TGLQuoteTextFont()]);
    return MIN(maxW, ceil(w) + kQuoteLineW + kQuoteGap);
}

- (NSString *)quoteAccessibility
{
    if ([self quoteHeight] == 0) return @"";
    return [NSString stringWithFormat:NSLocalizedString(@"a11y.reply.to", nil), [self quoteName], [self quoteText]];
}

- (TGLTextLayout *)textLayout:(NSString *)text entities:(NSArray *)entities
{
    TGLTextLayout *l = [[TGLTextLayout alloc] initWithText:text entities:entities];
    l.revealed = _spoilersRevealed;
    return l;
}

- (void)setSpoilersRevealed:(BOOL)revealed
{
    _spoilersRevealed = revealed;
    _layout.revealed = revealed;
}

/* Chips in a line under the bubble (several when they do not fit), on the side the bubble is on. */
- (void)layoutReactionsForWidth:(CGFloat)W
{
    TGLMessage *m = _message;
    NSMutableArray *rects, *widths;
    CGFloat maxW = MIN(floor(W * 0.82), 460) - kTail, x = 0, y, left, right;
    NSUInteger i, start = 0, n = [m.reactions count];
    BOOL out = m.outgoing;
    _reactionRects = nil;
    if (!n) return;
    rects = [NSMutableArray arrayWithCapacity:n];
    widths = [NSMutableArray arrayWithCapacity:n];
    for (TGLReaction *r in m.reactions) {
        NSString *count = [NSString stringWithFormat:@"%ld", (long)r.count];
        CGFloat w = 8 + ceil([TGLEmojiText widthOfText:r.emoji font:TGLReactionFont()]) + 4 + ceil([count sizeWithFont:TGLPillFont()].width) + 8;
        [widths addObject:[NSNumber numberWithFloat:MAX(w, 36)]];
    }
    y = CGRectGetMaxY(_buttonRects ? [[_buttonRects lastObject] CGRectValue] : [self rectAboveButtons]) + 2;
    left = CGRectGetMinX(_bubbleRect) + (_bubbleless || out ? 0 : kTail);
    right = CGRectGetMaxX(_bubbleRect) - (_bubbleless || !out ? 0 : kTail);
    for (i = 0; i <= n; i++) {
        CGFloat w = i < n ? [[widths objectAtIndex:i] floatValue] : 0;
        if (i == n || (i > start && x + w > maxW)) {                  /* the line is full: place it */
            CGFloat at = out ? right - (x - 4) : MAX(MIN(left, W - kSide - (x - 4)), kSide);
            for (; start < i; start++) {
                CGFloat cw = [[widths objectAtIndex:start] floatValue];
                [rects addObject:[NSValue valueWithCGRect:CGRectMake(at, y, cw, kReactionH)]];
                at += cw + 4;
            }
            y += kReactionH + 4;
            x = 0;
        }
        x += w + 4;
    }
    _reactionRects = rects;
    _height = MAX(_height, y - 2 + kGap);
}

- (TGLReaction *)reactionAtPoint:(CGPoint)p
{
    NSUInteger i;
    for (i = 0; i < [_reactionRects count] && i < [_message.reactions count]; i++)
        if (CGRectContainsPoint(CGRectInset([[_reactionRects objectAtIndex:i] CGRectValue], -2, -4), p))
            return [_message.reactions objectAtIndex:i];
    return nil;
}

- (void)layoutPillForWidth:(CGFloat)W
{
    CGFloat maxW = MAX(W - 60, 40);
    CGSize ts = [TGLEmojiText sizeOfText:_text font:TGLPillFont() constrainedToWidth:maxW];
    CGFloat pw = ceil(ts.width) + 2 * kPillPadX, ph = ceil(ts.height) + 2 * kPillPadY;
    _pillRect = CGRectMake(floor((W - pw) / 2), 6, pw, ph);
    _textOrigin = CGPointMake(_pillRect.origin.x + kPillPadX, _pillRect.origin.y + kPillPadY);
    _height = CGRectGetMaxY(_pillRect) + 6;
    _accessibilityText = _text;
}

/* The picture keeps its real aspect ratio inside a box; the bubble is as wide as the picture. */
- (void)layoutPhotoForWidth:(CGFloat)W
{
    TGLMessage *m = _message;
    BOOL out = m.outgoing, cap = [m.caption length] > 0, inlineTime = NO;
    BOOL video = m.hasVideo && !_album, round = (video || m.photoPending) && m.videoRound;
    TGLSendState state = [self shownSendState];
    CGFloat maxBubble = MIN(floor(W * 0.82), 460);
    CGFloat boxW = MIN(maxBubble - kTail - 2 * kPhotoPad, 250), boxH = 300;
    CGFloat pw = m.photoWidth, ph = m.photoHeight, k, photoW, photoH, tw, statusW = 0, blockW, bubbleW, bubbleH, x, photoX, photoY;
    CGFloat last = 0;
    CGSize tsz = CGSizeZero;
    NSString *time;
    if (video) { pw = m.videoWidth; ph = m.videoHeight; }
    if (m.hasGif) { pw = m.gifWidth; ph = m.gifHeight; }
    if (pw < 1 || ph < 1) pw = ph = 200;
    k = MIN(boxW / pw, boxH / ph);
    photoW = MIN(MAX(floor(pw * k + 0.5), 90), boxW);
    photoH = MIN(MAX(floor(ph * k + 0.5), 70), boxH);
    if (round) { photoW = photoH = MIN(boxW, 150); cap = NO; }     /* a small circle, no caption (as in the 2017 client) */
    _hasGif = m.hasGif && !m.secret;
    if (m.secret) { photoW = MIN(boxW, 190); photoH = m.secretExpired ? 64 : 128; }     /* the cover has its own size */
    if (_album) { photoW = boxW; photoH = [self layoutTilesForWidth:boxW]; }
    _hasPhoto = !video && !_hasGif && !m.secret && !_album;
    _hasSecret = m.secret;
    _hasVideo = video;
    _bubbleless = round && !_showSender && !m.forwarded && m.replyToID == 0;
    _timeString = time = [self timeText];
    tw = ceil([time sizeWithFont:TGLTimeFont()].width);
    _statusImage = nil;
    if (out) {
        if (state == TGLSendStatePending) _statusImage = [UIImage imageNamed:@"TGLClockGreen"];
        else if (state == TGLSendStateNone) _statusImage = [UIImage imageNamed:m.read ? @"TGLCheckReadGreen" : @"TGLCheckSentGreen"];
        statusW = _statusImage ? _statusImage.size.width : 0;
    }
    blockW = tw + (statusW > 0 ? 3 + statusW : 0);
    bubbleW = photoW + 2 * kPhotoPad + kTail;
    x = out ? W - kSide - bubbleW : kSide;
    photoX = x + (out ? 0 : kTail) + kPhotoPad;
    photoY = kGap + kPhotoPad + (_showSender ? kNameH : 0) + (m.forwarded ? kFwdH : 0) + [self quoteHeight];
    if (_bubbleless) {                                  /* the circle alone: no bubble behind it */
        bubbleW = photoW;
        x = out ? W - kSide - 4 - bubbleW : kSide + 4;
        photoX = x;
        photoY = kGap;
    }
    _fwdRect = m.forwarded ? CGRectMake(photoX + 3, kGap + kPhotoPad - 1 + (_showSender ? kNameH : 0), photoW - 3, kFwdH) : CGRectZero;
    _photoRect = CGRectMake(photoX, photoY, photoW, photoH);
    _nameRect = CGRectMake(photoX + 3, kGap + kPhotoPad - 1, photoW - 3, kNameH);
    _quoteRect = [self quoteHeight] > 0 ? CGRectMake(photoX + 3, photoY - kQuoteH, photoW - 3, kQuoteH - 3) : CGRectZero;
    for (TGLChatRow *t in _tiles) t->_photoRect = CGRectOffset(t->_photoRect, photoX, photoY);
    _timeOnPhoto = !cap;
    if (cap) {
        CGFloat capW = photoW - 8, textY = photoY + photoH + 5, timeRight = photoX + 4 + capW;
        if (!_layout) _layout = [self textLayout:m.caption entities:m.entities];
        tsz = [_layout measureWithMaxWidth:capW lastLineWidth:&last];
        inlineTime = (last + 8 + blockW <= capW);
        bubbleH = (textY - kGap) + tsz.height + (inlineTime ? 0 : kTimeH - 2) + kPadBottom;
        _textOrigin = CGPointMake(photoX + 4, textY);
        _timeOrigin = CGPointMake(timeRight - blockW, kGap + bubbleH - kPadBottom - kTimeH + 1);
        if (statusW > 0) _statusOrigin = CGPointMake(timeRight - statusW, _timeOrigin.y + floor((kTimeH - _statusImage.size.height) / 2) + 1);
        _timePillRect = CGRectZero;
    } else {
        CGFloat pillW = blockW + 14;
        bubbleH = (photoY + photoH + (_bubbleless ? 0 : kPhotoPad)) - kGap;
        _timePillRect = CGRectMake(photoX + photoW - 6 - pillW, photoY + photoH - 6 - 18, pillW, 18);
    }
    _bubbleRect = CGRectMake(x, kGap, bubbleW, bubbleH);
    _failedRect = (out && state == TGLSendStateFailed) ? CGRectMake(x - 26, kGap + bubbleH - 22, 20, 20) : CGRectZero;
    _height = bubbleH + 2 * kGap;
    {
        NSMutableString *a = [NSMutableString string];
        if (!out && [m.fromName length] && _showSender) [a appendFormat:@"%@, ", m.fromName];
        if (m.forwarded) [a appendFormat:@"%@ %@, ", NSLocalizedString(@"chat.fwd.from", nil), m.forwardName];
        if (m.replyToID > 0) [a appendFormat:@"%@, ", [self quoteAccessibility]];
        if (_album) [a appendFormat:NSLocalizedString(@"a11y.album", nil), (long)[_album count]];
        if (_album) [a appendString:@" "];
        [a appendString:m.maskedText];
        if (video && m.videoDuration > 0) [a appendFormat:@", %ld:%02ld", (long)(m.videoDuration / 60), (long)(m.videoDuration % 60)];
        [a appendFormat:@", %@", time];
        if (out) {
            if (state == TGLSendStateFailed) [a appendFormat:@", %@", NSLocalizedString(@"a11y.failed", nil)];
            else if (state == TGLSendStatePending) [a appendFormat:@", %@", NSLocalizedString(@"a11y.sending", nil)];
            else [a appendFormat:@", %@", (m.read ? NSLocalizedString(@"a11y.read", nil) : NSLocalizedString(@"a11y.sent", nil))];
        }
        _accessibilityText = a;
    }
}

/* Sticker: no bubble at all, the picture alone (at most 160 pt, its own aspect ratio, never enlarged past that), the time in a pill on its lower
 * right corner like the 2013-2016 iOS clients. A sender name or a "Forwarded from" header sits above it as plain text. */
static const CGFloat kStickerMax = 160, kStickerMin = 48, kStickerHeaderW = 170;

- (void)layoutStickerForWidth:(CGFloat)W
{
    TGLMessage *m = _message;
    BOOL out = m.outgoing;
    CGFloat box = MIN(kStickerMax, floor(W * 0.5)), pw = m.stickerWidth, ph = m.stickerHeight, k, sw, sh, x, hx, hw, header, y0, tw, statusW = 0, blockW, pillW;
    NSString *time;
    if (pw < 1 || ph < 1) pw = ph = 1;                 /* unknown size: a square, like nearly every sticker */
    k = MIN(box / pw, box / ph);
    sw = MIN(MAX(floor(pw * k + 0.5), kStickerMin), box);
    sh = MIN(MAX(floor(ph * k + 0.5), kStickerMin), box);
    _hasSticker = YES;
    _bubbleless = YES;
    _timeString = time = [self timeText];
    tw = ceil([time sizeWithFont:TGLTimeFont()].width);
    _statusImage = nil;
    if (out) {
        if (m.sendState == TGLSendStatePending) _statusImage = [UIImage imageNamed:@"TGLClockGreen"];
        else if (m.sendState == TGLSendStateNone) _statusImage = [UIImage imageNamed:m.read ? @"TGLCheckReadGreen" : @"TGLCheckSentGreen"];
        statusW = _statusImage ? _statusImage.size.width : 0;
    }
    blockW = tw + (statusW > 0 ? 3 + statusW : 0);
    pillW = blockW + 14;
    header = (_showSender ? kNameH : 0) + (m.forwarded ? kFwdH : 0) + [self quoteHeight];
    x = out ? W - kSide - 4 - sw : kSide + 4;
    hw = MIN(MAX(sw, kStickerHeaderW), W - 2 * kSide - 8);
    hx = out ? W - kSide - 4 - hw : kSide + 4;
    y0 = kGap + header;
    _photoRect = CGRectMake(x, y0, sw, sh);
    _nameRect = CGRectMake(hx + 3, kGap - 1, hw - 3, kNameH);
    _fwdRect = m.forwarded ? CGRectMake(hx + 3, kGap - 1 + (_showSender ? kNameH : 0), hw - 3, kFwdH) : CGRectZero;
    _quoteRect = [self quoteHeight] > 0 ? CGRectMake(hx + 3, y0 - kQuoteH, hw - 3, kQuoteH - 3) : CGRectZero;
    _timeOnPhoto = YES;
    _timePillRect = CGRectMake(x + sw - 6 - pillW, y0 + sh - 6 - 18, pillW, 18);
    _bubbleRect = CGRectMake(x, kGap, sw, header + sh);          /* only for hit tests: nothing is drawn there */
    _failedRect = (out && m.sendState == TGLSendStateFailed) ? CGRectMake(x - 26, y0 + sh - 22, 20, 20) : CGRectZero;
    _height = header + sh + 2 * kGap;
    {
        NSMutableString *a = [NSMutableString string];
        if (!out && [m.fromName length] && _showSender) [a appendFormat:@"%@, ", m.fromName];
        if (m.forwarded) [a appendFormat:@"%@ %@, ", NSLocalizedString(@"chat.fwd.from", nil), m.forwardName];
        if (m.replyToID > 0) [a appendFormat:@"%@, ", [self quoteAccessibility]];
        [a appendString:m.maskedText];
        if ([m.stickerSet length]) [a appendFormat:@", %@", [NSString stringWithFormat:NSLocalizedString(@"sticker.set", nil), m.stickerSet]];
        [a appendFormat:@", %@", time];
        if (out) {
            if (m.sendState == TGLSendStateFailed) [a appendFormat:@", %@", NSLocalizedString(@"a11y.failed", nil)];
            else if (m.sendState == TGLSendStatePending) [a appendFormat:@", %@", NSLocalizedString(@"a11y.sending", nil)];
            else [a appendFormat:@", %@", (m.read ? NSLocalizedString(@"a11y.read", nil) : NSLocalizedString(@"a11y.sent", nil))];
        }
        _accessibilityText = a;
    }
}

/* A photo sent as a file: thumbnail, file name and size side by side, the caption under them. */
static const CGFloat kFileThumb = 64, kFileGap = 8;

static NSString *TGLFileDetail(TGLMessage *m)
{
    long long bytes = m.hasImage ? m.imageSize : m.fileSize;
    NSString *size = bytes > 0 ? [NSByteCountFormatter stringFromByteCount:bytes countStyle:NSByteCountFormatterCountStyleFile] : @"";
    if (m.hasImage && m.imageDownload && m.imageWidth > 0 && m.imageHeight > 0)
        return [NSString stringWithFormat:@"%@ \u00b7 %ld\u00d7%ld", size, (long)m.imageWidth, (long)m.imageHeight];
    return size;
}

static NSString *TGLFileTitle(TGLMessage *m)
{
    if ([m.fileName length]) return m.fileName;
    return NSLocalizedString(m.hasImage ? @"msg.photo" : @"msg.file", nil);
}

- (void)layoutImageFileForWidth:(CGFloat)W
{
    TGLMessage *m = _message;
    BOOL out = m.outgoing, cap = [m.caption length] > 0, inlineTime = NO;
    CGFloat maxBubble = MIN(floor(W * 0.82), 460), maxContent = maxBubble - kTail - 2 * kPadX;
    CGFloat tw, statusW = 0, blockW, nameW = 0, fwdW = 0, textW, header, contentW, bubbleW, bubbleH, x, contentX, y0, last = 0;
    CGFloat fwdH = m.forwarded ? kFwdH : 0;
    CGSize tsz = CGSizeZero;
    NSString *time;
    _hasImageFile = YES;
    _timeString = time = [self timeText];
    tw = ceil([time sizeWithFont:TGLTimeFont()].width);
    _statusImage = nil;
    if (out) {
        if (m.sendState == TGLSendStatePending) _statusImage = [UIImage imageNamed:@"TGLClockGreen"];
        else if (m.sendState == TGLSendStateNone) _statusImage = [UIImage imageNamed:m.read ? @"TGLCheckReadGreen" : @"TGLCheckSentGreen"];
        statusW = _statusImage ? _statusImage.size.width : 0;
    }
    blockW = tw + (statusW > 0 ? 3 + statusW : 0);
    if (_showSender) nameW = MIN(maxContent, ceil([TGLEmojiText widthOfText:m.fromName font:TGLNameFont()]));
    if (m.forwarded)
        fwdW = MAX([NSLocalizedString(@"chat.fwd.from", nil) sizeWithFont:TGLFwdTitleFont()].width,
                   MIN(maxContent, [TGLEmojiText widthOfText:m.forwardName font:TGLFwdNameFont()]));
    textW = ceil(MAX([TGLFileTitle(m) sizeWithFont:TGLNameFont()].width, [TGLFileDetail(m) sizeWithFont:TGLTimeFont()].width));
    contentW = MAX(kFileThumb + kFileGap + textW, MAX(nameW, ceil(fwdW)));
    contentW = MAX(contentW, [self quoteWidthWithin:maxContent]);
    if (cap) {
        if (!_layout) _layout = [self textLayout:m.caption entities:m.entities];
        tsz = [_layout measureWithMaxWidth:maxContent lastLineWidth:&last];
        inlineTime = last + 8 + blockW <= maxContent;
        contentW = MAX(contentW, MAX(tsz.width, inlineTime ? last + 8 + blockW : blockW));
    }
    contentW = ceil(MIN(contentW, maxContent));
    header = (_showSender ? kNameH : 0) + fwdH + [self quoteHeight];
    bubbleW = contentW + kTail + 2 * kPadX;
    bubbleH = kPadTop + header + kFileThumb + (cap ? 4 + tsz.height + (inlineTime ? 0 : kTimeH - 2) : kTimeH) + kPadBottom;
    x = out ? W - kSide - bubbleW : kSide;
    contentX = x + (out ? 0 : kTail) + kPadX;
    y0 = kGap + kPadTop + header;
    _bubbleRect = CGRectMake(x, kGap, bubbleW, bubbleH);
    _photoRect = CGRectMake(contentX, y0, kFileThumb, kFileThumb);
    _voiceRect = CGRectMake(contentX, y0, contentW, kFileThumb);           /* the whole row is the tap target */
    _textOrigin = CGPointMake(contentX, y0 + kFileThumb + 4);
    _nameRect = CGRectMake(contentX, kGap + kPadTop - 1, contentW, kNameH);
    _fwdRect = m.forwarded ? CGRectMake(contentX, kGap + kPadTop - 1 + (_showSender ? kNameH : 0), contentW, kFwdH) : CGRectZero;
    _quoteRect = [self quoteHeight] > 0 ? CGRectMake(contentX, y0 - kQuoteH, contentW, kQuoteH - 3) : CGRectZero;
    _timeOrigin = CGPointMake(contentX + contentW - blockW, kGap + bubbleH - kPadBottom - kTimeH + 1);
    if (statusW > 0) _statusOrigin = CGPointMake(contentX + contentW - statusW, _timeOrigin.y + floor((kTimeH - _statusImage.size.height) / 2) + 1);
    _failedRect = (out && m.sendState == TGLSendStateFailed) ? CGRectMake(x - 26, kGap + bubbleH - 22, 20, 20) : CGRectZero;
    _height = bubbleH + 2 * kGap;
    {
        NSMutableString *a = [NSMutableString string];
        if (!out && [m.fromName length] && _showSender) [a appendFormat:@"%@, ", m.fromName];
        if (m.forwarded) [a appendFormat:@"%@ %@, ", NSLocalizedString(@"chat.fwd.from", nil), m.forwardName];
        if (m.replyToID > 0) [a appendFormat:@"%@, ", [self quoteAccessibility]];
        [a appendFormat:@"%@, %@, %@", m.maskedText, TGLFileDetail(m), time];
        _accessibilityText = a;
    }
}

/* Voice bubble: the round button, the waveform (bars 2 pt wide, 1 pt apart, as many as fit) and under it the length; the time and
 * the ticks sit at the bottom right like in any bubble. The width grows a little with the duration, like the original. */
static const CGFloat kVoiceBtn = 38, kVoiceGap = 8, kBarW = 2, kBarGap = 1;

- (void)layoutVoiceForWidth:(CGFloat)W
{
    TGLMessage *m = _message;
    BOOL out = m.outgoing;
    CGFloat maxBubble = MIN(floor(W * 0.82), 460), maxContent = maxBubble - kTail - 2 * kPadX;
    CGFloat waveW = MIN(MAX(70 + (CGFloat)m.voiceDuration * 3, 110), 190), tw, statusW = 0, blockW, nameW = 0, fwdW = 0;
    CGFloat fwdH = m.forwarded ? kFwdH : 0, header, contentW, bubbleW, bubbleH, x, contentX, timeRight, y0;
    NSString *time;
    NSInteger nbars, nv;
    uint8_t vals[TGL_VOICE_WAVE_VALUES];
    uint8_t *bars;
    waveW = MIN(waveW, maxContent - kVoiceBtn - kVoiceGap);
    _hasVoice = YES;
    _timeString = time = [self timeText];
    tw = ceil([time sizeWithFont:TGLTimeFont()].width);
    _statusImage = nil;
    if (out) {
        if (m.sendState == TGLSendStatePending) _statusImage = [UIImage imageNamed:@"TGLClockGreen"];
        else if (m.sendState == TGLSendStateNone) _statusImage = [UIImage imageNamed:m.read ? @"TGLCheckReadGreen" : @"TGLCheckSentGreen"];
        statusW = _statusImage ? _statusImage.size.width : 0;
    }
    blockW = tw + (statusW > 0 ? 3 + statusW : 0);
    if (_showSender) nameW = MIN(maxContent, ceil([TGLEmojiText widthOfText:m.fromName font:TGLNameFont()]));
    if (m.forwarded) {
        fwdW = MAX([NSLocalizedString(@"chat.fwd.from", nil) sizeWithFont:TGLFwdTitleFont()].width,
                   MIN(maxContent, [TGLEmojiText widthOfText:m.forwardName font:TGLFwdNameFont()]));
    }
    contentW = ceil(MIN(MAX(MAX(kVoiceBtn + kVoiceGap + waveW, MAX(nameW, ceil(fwdW))), [self quoteWidthWithin:maxContent]), maxContent));
    header = (_showSender ? kNameH : 0) + fwdH + [self quoteHeight];
    bubbleW = contentW + kTail + 2 * kPadX;
    bubbleH = MAX(kMinBubbleH, kPadTop + header + kVoiceBtn + kPadBottom);
    x = out ? W - kSide - bubbleW : kSide;
    contentX = x + (out ? 0 : kTail) + kPadX;
    y0 = kGap + kPadTop + header;
    _bubbleRect = CGRectMake(x, kGap, bubbleW, bubbleH);
    _voiceRect = CGRectMake(contentX, y0, contentW, kVoiceBtn);
    _nameRect = CGRectMake(contentX, kGap + kPadTop - 1, contentW, kNameH);
    _fwdRect = m.forwarded ? CGRectMake(contentX, kGap + kPadTop - 1 + (_showSender ? kNameH : 0), contentW, kFwdH) : CGRectZero;
    _quoteRect = [self quoteHeight] > 0 ? CGRectMake(contentX, y0 - kQuoteH, contentW, kQuoteH - 3) : CGRectZero;
    _textOrigin = CGPointMake(contentX, y0);
    timeRight = contentX + contentW;
    _timeOrigin = CGPointMake(timeRight - blockW, kGap + bubbleH - kPadBottom - kTimeH + 1);
    if (statusW > 0) _statusOrigin = CGPointMake(timeRight - statusW, _timeOrigin.y + floor((kTimeH - _statusImage.size.height) / 2) + 1);
    _failedRect = (out && m.sendState == TGLSendStateFailed) ? CGRectMake(x - 26, kGap + bubbleH - 22, 20, 20) : CGRectZero;
    _height = bubbleH + 2 * kGap;
    /* the bars: the 63 bytes of the message, as the server sent them, fitted to the width */
    nbars = (NSInteger)floor((waveW + kBarGap) / (kBarW + kBarGap));
    if (nbars < 8) nbars = 8;
    bars = calloc((size_t)nbars, 1);
    nv = [m.voiceWave length] ? tgl_voice_waveform_unpack((const uint8_t *)[m.voiceWave bytes], [m.voiceWave length], vals, TGL_VOICE_WAVE_VALUES) : 0;
    if (bars) {
        if (nv > 0) tgl_voice_waveform_fit(vals, (size_t)nv, bars, (size_t)nbars);
        else memset(bars, 3, (size_t)nbars);                      /* no waveform sent: a flat line */
        _voiceBars = [NSData dataWithBytesNoCopy:bars length:(NSUInteger)nbars freeWhenDone:YES];
    }
    {
        NSMutableString *a = [NSMutableString string];
        if (!out && [m.fromName length] && _showSender) [a appendFormat:@"%@, ", m.fromName];
        if (m.forwarded) [a appendFormat:@"%@ %@, ", NSLocalizedString(@"chat.fwd.from", nil), m.forwardName];
        if (m.replyToID > 0) [a appendFormat:@"%@, ", [self quoteAccessibility]];
        [a appendFormat:@"%@, %ld:%02ld, %@", m.maskedText, (long)(m.voiceDuration / 60), (long)(m.voiceDuration % 60), time];
        if (!out && m.voiceUnread) [a appendFormat:@", %@", NSLocalizedString(@"a11y.voice.unlistened", nil)];
        if (out) {
            if (m.sendState == TGLSendStateFailed) [a appendFormat:@", %@", NSLocalizedString(@"a11y.failed", nil)];
            else if (m.sendState == TGLSendStatePending) [a appendFormat:@", %@", NSLocalizedString(@"a11y.sending", nil)];
            else [a appendFormat:@", %@", (m.read ? NSLocalizedString(@"a11y.read", nil) : NSLocalizedString(@"a11y.sent", nil))];
        }
        _accessibilityText = a;
    }
}

/* A poll takes the full bubble width; the time sits under it. */
- (void)layoutPollForWidth:(CGFloat)W
{
    TGLMessage *m = _message;
    BOOL out = m.outgoing;
    CGFloat maxBubble = MIN(floor(W * 0.82), 330), contentW = maxBubble - kTail - 2 * kPadX;
    CGFloat tw, statusW = 0, blockW, header, bubbleW, bubbleH, x, contentX, fwdH = m.forwarded ? kFwdH : 0;
    NSString *time;
    _pollBubble = [TGLPollBubble bubbleWithPoll:m.poll width:contentW];
    _timeString = time = [self timeText];
    tw = ceil([time sizeWithFont:TGLTimeFont()].width);
    _statusImage = nil;
    if (out) {
        if (m.sendState == TGLSendStatePending) _statusImage = [UIImage imageNamed:@"TGLClockGreen"];
        else if (m.sendState == TGLSendStateNone) _statusImage = [UIImage imageNamed:m.read ? @"TGLCheckReadGreen" : @"TGLCheckSentGreen"];
        statusW = _statusImage ? _statusImage.size.width : 0;
    }
    blockW = tw + (statusW > 0 ? 3 + statusW : 0);
    header = (_showSender ? kNameH : 0) + fwdH + [self quoteHeight];
    bubbleW = contentW + kTail + 2 * kPadX;
    bubbleH = kPadTop + header + _pollBubble.height + kTimeH + kPadBottom;
    x = out ? W - kSide - bubbleW : kSide;
    contentX = x + (out ? 0 : kTail) + kPadX;
    _bubbleRect = CGRectMake(x, kGap, bubbleW, bubbleH);
    _textOrigin = CGPointMake(contentX, kGap + kPadTop + header);
    _nameRect = CGRectMake(contentX, kGap + kPadTop - 1, contentW, kNameH);
    _fwdRect = m.forwarded ? CGRectMake(contentX, kGap + kPadTop - 1 + (_showSender ? kNameH : 0), contentW, kFwdH) : CGRectZero;
    _quoteRect = [self quoteHeight] > 0 ? CGRectMake(contentX, _textOrigin.y - kQuoteH, contentW, kQuoteH - 3) : CGRectZero;
    _timeOrigin = CGPointMake(contentX + contentW - blockW, kGap + bubbleH - kPadBottom - kTimeH + 1);
    if (statusW > 0) _statusOrigin = CGPointMake(contentX + contentW - statusW, _timeOrigin.y + floor((kTimeH - _statusImage.size.height) / 2) + 1);
    _failedRect = (out && m.sendState == TGLSendStateFailed) ? CGRectMake(x - 26, kGap + bubbleH - 22, 20, 20) : CGRectZero;
    _height = bubbleH + 2 * kGap;
    {
        NSMutableString *a = [NSMutableString string];
        if (!out && [m.fromName length] && _showSender) [a appendFormat:@"%@, ", m.fromName];
        if (m.forwarded) [a appendFormat:@"%@ %@, ", NSLocalizedString(@"chat.fwd.from", nil), m.forwardName];
        if (m.replyToID > 0) [a appendFormat:@"%@, ", [self quoteAccessibility]];
        [a appendFormat:@"%@, %@", [_pollBubble accessibilityText], time];
        _accessibilityText = a;
    }
}

- (void)layoutMessageForWidth:(CGFloat)W
{
    TGLMessage *m = _message;
    if (m.poll) {
        [self layoutPollForWidth:W];
        return;
    }
    if (m.hasPhoto || m.hasVideo || m.hasGif || m.secret) {
        [self layoutPhotoForWidth:W];
        return;
    }
    if (m.hasImage || m.hasFile) {
        [self layoutImageFileForWidth:W];
        return;
    }
    if (m.hasSticker) {
        [self layoutStickerForWidth:W];
        return;
    }
    if (m.hasVoice) {
        [self layoutVoiceForWidth:W];
        return;
    }
    BOOL out = m.outgoing;
    CGFloat maxBubble = MIN(floor(W * 0.82), 460), maxContent = maxBubble - kTail - 2 * kPadX;
    CGFloat last = 0, tw, statusW = 0, blockW, nameW = 0, fwdW = 0, fwdH = m.forwarded ? kFwdH : 0, contentW, contentH, bubbleW, bubbleH, x, contentX, timeRight;
    BOOL inlineTime;
    CGSize tsz;
    NSString *time;

    if (!_layout) _layout = [self textLayout:m.displayText entities:m.displayEntities];
    tsz = [_layout measureWithMaxWidth:maxContent lastLineWidth:&last];

    _timeString = time = [self timeText];
    tw = ceil([time sizeWithFont:TGLTimeFont()].width);
    _statusImage = nil;
    if (out) {
        if (m.sendState == TGLSendStatePending) _statusImage = [UIImage imageNamed:@"TGLClockGreen"];
        else if (m.sendState == TGLSendStateNone) _statusImage = [UIImage imageNamed:m.read ? @"TGLCheckReadGreen" : @"TGLCheckSentGreen"];
        statusW = _statusImage ? _statusImage.size.width : 0;
    }
    blockW = tw + (statusW > 0 ? 3 + statusW : 0);
    if (_showSender) {
        nameW = MIN(maxContent, ceil([TGLEmojiText widthOfText:m.fromName font:TGLNameFont()]));
    }
    if (m.forwarded) {
        fwdW = MAX([NSLocalizedString(@"chat.fwd.from", nil) sizeWithFont:TGLFwdTitleFont()].width,
                   MIN(maxContent, [TGLEmojiText widthOfText:m.forwardName font:TGLFwdNameFont()]));
    }
    contentW = MAX(MAX(MAX(tsz.width, nameW), ceil(fwdW)), [self quoteWidthWithin:maxContent]);
    inlineTime = (last + 8 + blockW <= maxContent);
    contentW = MAX(contentW, inlineTime ? last + 8 + blockW : blockW);
    contentW = ceil(MIN(contentW, maxContent));
    contentH = (_showSender ? kNameH : 0) + fwdH + [self quoteHeight] + tsz.height + (inlineTime ? 0 : kTimeH - 2);
    bubbleW = contentW + kTail + 2 * kPadX;
    bubbleH = MAX(kMinBubbleH, kPadTop + contentH + kPadBottom);
    x = out ? W - kSide - bubbleW : kSide;
    _bubbleRect = CGRectMake(x, kGap, bubbleW, bubbleH);
    contentX = x + (out ? 0 : kTail) + kPadX;
    _textOrigin = CGPointMake(contentX, kGap + kPadTop + (_showSender ? kNameH : 0) + fwdH + [self quoteHeight]);
    _nameRect = CGRectMake(contentX, kGap + kPadTop - 1, contentW, kNameH);
    _fwdRect = m.forwarded ? CGRectMake(contentX, kGap + kPadTop - 1 + (_showSender ? kNameH : 0), contentW, kFwdH) : CGRectZero;
    _quoteRect = [self quoteHeight] > 0 ? CGRectMake(contentX, _textOrigin.y - kQuoteH, contentW, kQuoteH - 3) : CGRectZero;
    timeRight = contentX + contentW;
    _timeOrigin = CGPointMake(timeRight - blockW, kGap + bubbleH - kPadBottom - kTimeH + 1);
    if (statusW > 0) {
        _statusOrigin = CGPointMake(timeRight - statusW, _timeOrigin.y + floor((kTimeH - _statusImage.size.height) / 2) + 1);
    }
    _failedRect = (out && m.sendState == TGLSendStateFailed) ? CGRectMake(x - 26, kGap + bubbleH - 22, 20, 20) : CGRectZero;
    _height = bubbleH + 2 * kGap;

    {
        NSMutableString *a = [NSMutableString string];
        if (!out && [m.fromName length] && _showSender) [a appendFormat:@"%@, ", m.fromName];
        if (m.forwarded) [a appendFormat:@"%@ %@, ", NSLocalizedString(@"chat.fwd.from", nil), m.forwardName];
        if (m.replyToID > 0) [a appendFormat:@"%@, ", [self quoteAccessibility]];
        [a appendString:m.maskedText];
        [a appendFormat:@", %@", time];
        if (out) {
            if (m.sendState == TGLSendStateFailed) [a appendFormat:@", %@", NSLocalizedString(@"a11y.failed", nil)];
            else if (m.sendState == TGLSendStatePending) [a appendFormat:@", %@", NSLocalizedString(@"a11y.sending", nil)];
            else [a appendFormat:@", %@", (m.read ? NSLocalizedString(@"a11y.read", nil) : NSLocalizedString(@"a11y.sent", nil))];
        }
        _accessibilityText = a;
    }
}

- (TGLMessage *)threadMessage
{
    if (_kind != TGLRowMessage) return nil;
    if (!_album) return _message.threadInfo ? _message : nil;
    for (TGLMessage *m in _album)
        if (m.threadInfo) return m;
    return nil;
}

/* The bubble and, where there is no bubble, the comment bar hanging under it. */
- (CGRect)rectAboveButtons
{
    CGRect r = _bubbleRect;
    if (!CGRectIsEmpty(_threadRect)) r.size.height = MAX(CGRectGetMaxY(r), CGRectGetMaxY(_threadRect)) - r.origin.y;
    return r;
}

/* The comment bar takes the foot of the bubble. A short text makes a bubble too narrow for it: the bubble grows towards the free
 * side, taking the content with it on our own messages and the time with it on the others. */
- (void)layoutThreadForWidth:(CGFloat)W
{
    TGLThreadInfo *info = [self threadMessage].threadInfo;
    BOOL out = _message.outgoing;
    CGFloat maxW = MIN(floor(W * 0.82), 460), need, w, d;
    _threadRect = CGRectZero;
    if (!info) return;
    need = [TGLThreadBarView widthForInfo:info];
    if (_bubbleless) {
        w = MIN(MAX(_bubbleRect.size.width, need), maxW);
        _threadRect = CGRectMake(out ? CGRectGetMaxX(_bubbleRect) - w : CGRectGetMinX(_bubbleRect), CGRectGetMaxY(_bubbleRect) + 2,
                                 w, TGL_THREAD_BAR_HEIGHT);
        _height += TGL_THREAD_BAR_HEIGHT + 2;
        return;
    }
    d = ceil(MIN(need + kTail, maxW) - _bubbleRect.size.width);
    if (d > 0) {
        _bubbleRect.size.width += d;
        if (!out) {
            _timeOrigin.x += d;
            _statusOrigin.x += d;
        } else {
            _bubbleRect.origin.x -= d;
            _textOrigin.x -= d;
            _nameRect.origin.x -= d;
            if (!CGRectIsEmpty(_fwdRect)) _fwdRect.origin.x -= d;
            if (!CGRectIsEmpty(_quoteRect)) _quoteRect.origin.x -= d;
            if (!CGRectIsEmpty(_photoRect)) _photoRect.origin.x -= d;
            if (!CGRectIsEmpty(_timePillRect)) _timePillRect.origin.x -= d;
            if (!CGRectIsEmpty(_voiceRect)) _voiceRect.origin.x -= d;
            if (!CGRectIsEmpty(_failedRect)) _failedRect.origin.x -= d;
            for (TGLChatRow *t in _tiles) t->_photoRect.origin.x -= d;
        }
    }
    _bubbleRect.size.height += TGL_THREAD_BAR_HEIGHT;
    _threadRect = CGRectMake(CGRectGetMinX(_bubbleRect) + (out ? 0 : kTail), CGRectGetMaxY(_bubbleRect) - TGL_THREAD_BAR_HEIGHT,
                             _bubbleRect.size.width - kTail, TGL_THREAD_BAR_HEIGHT);
    _height += TGL_THREAD_BAR_HEIGHT;
}

- (void)layoutForWidth:(CGFloat)W
{
    if (W == _layoutWidth && _height > 0) return;
    _layoutWidth = W;
    if (_kind == TGLRowPill) {
        [self layoutPillForWidth:W];
    } else {
        [self layoutMessageForWidth:W];
        [self layoutThreadForWidth:W];
        _buttonRects = TGLBotButtonRects(_message.markup, [self rectAboveButtons], _message.outgoing, _bubbleless, W);
        if (_buttonRects) _height = MAX(_height, CGRectGetMaxY([[_buttonRects lastObject] CGRectValue]) + kGap);
        [self layoutReactionsForWidth:W];
    }
}

- (CGFloat)height { return _height; }

- (void)drawText { [_layout drawAtPoint:_textOrigin]; }

- (TGLTextHit *)hitAtPoint:(CGPoint)p
{
    if (_kind != TGLRowMessage || !_layout) return nil;
    if (!CGRectContainsPoint(CGRectInset(_bubbleRect, -4, -4), p)) return nil;
    return [_layout hitAtPoint:CGPointMake(p.x - _textOrigin.x, p.y - _textOrigin.y)];
}
@end

/* ---- photo in a bubble ---------------------------------------------------------------------------------- */

typedef NS_ENUM(NSInteger, TGLPhotoState) { TGLPhotoStateLoading = 0, TGLPhotoStateLoaded, TGLPhotoStateFailed, TGLPhotoStateOffline };

/* Our own drawings (no PNG): a dark disc with a down arrow (not downloaded, offline), a circular arrow (failed, tap to retry),
 * or nothing (the spinner sits on it). */
static UIImage *TGLPhotoBadge(TGLPhotoState state)
{
    static UIImage *images[4];
    UIImage *img = images[state];
    CGContextRef c;
    if (img) return img;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(44, 44), NO, 0);
    c = UIGraphicsGetCurrentContext();
    [[UIColor colorWithWhite:0 alpha:0.5] setFill];
    CGContextFillEllipseInRect(c, CGRectMake(0, 0, 44, 44));
    [[UIColor whiteColor] setStroke];
    [[UIColor whiteColor] setFill];
    CGContextSetLineWidth(c, 2.5);
    CGContextSetLineCap(c, kCGLineCapRound);
    CGContextSetLineJoin(c, kCGLineJoinRound);
    if (state == TGLPhotoStateOffline) {
        CGContextMoveToPoint(c, 22, 12); CGContextAddLineToPoint(c, 22, 29);
        CGContextMoveToPoint(c, 14, 22); CGContextAddLineToPoint(c, 22, 30); CGContextAddLineToPoint(c, 30, 22);
        CGContextMoveToPoint(c, 14, 34); CGContextAddLineToPoint(c, 30, 34);
        CGContextStrokePath(c);
    } else if (state == TGLPhotoStateFailed) {
        CGContextAddArc(c, 22, 22, 9, -0.3, 4.6, 0);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, 31.5, 15); CGContextAddLineToPoint(c, 31.5, 23); CGContextAddLineToPoint(c, 23.5, 23);
        CGContextStrokePath(c);
    }
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    images[state] = img;
    return img;
}

/* The ticks come in green for the green bubble; on the dark pill over a picture they are white. */
static UIImage *TGLWhiteTint(UIImage *img)
{
    static NSMutableDictionary *cache;
    UIImage *t;
    CGContextRef c;
    CGRect r;
    NSValue *key;
    if (!img) return nil;
    if (!cache) cache = [NSMutableDictionary dictionary];
    key = [NSValue valueWithNonretainedObject:img];
    if ((t = [cache objectForKey:key])) return t;
    r = CGRectMake(0, 0, img.size.width, img.size.height);
    UIGraphicsBeginImageContextWithOptions(r.size, NO, img.scale);
    c = UIGraphicsGetCurrentContext();
    [img drawInRect:r];
    CGContextSetBlendMode(c, kCGBlendModeSourceIn);
    [[UIColor whiteColor] setFill];
    CGContextFillRect(c, r);
    t = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    if (t) [cache setObject:t forKey:key];
    return t ? t : img;
}

/* The time and ticks on a picture without caption. */
@implementation TGLPhotoPill
@synthesize time, status;
- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.opaque = NO;
        self.backgroundColor = [UIColor clearColor];
        self.userInteractionEnabled = NO;
        self.isAccessibilityElement = NO;
    }
    return self;
}
- (void)drawRect:(CGRect)rect
{
    CGRect b = self.bounds;
    CGFloat right = b.size.width - 7;
    [[UIColor colorWithWhite:0 alpha:0.45] setFill];
    [[UIBezierPath bezierPathWithRoundedRect:b cornerRadius:b.size.height / 2] fill];
    [[UIColor whiteColor] set];
    if (status) {
        UIImage *w = TGLWhiteTint(status);
        right -= w.size.width;
        [w drawAtPoint:CGPointMake(right, floor((b.size.height - w.size.height) / 2) + 1)];
        right -= 3;
    }
    if (time) {
        CGSize ts = [time sizeWithFont:TGLTimeFont()];
        [time drawAtPoint:CGPointMake(right - ts.width, floor((b.size.height - ts.height) / 2)) withFont:TGLTimeFont()];
    }
}
@end

/* The upload of a photo being sent: a dark disc over the picture with a ring that fills and a cross (tapping the photo cancels). */
@implementation TGLUploadRing
@synthesize fraction;
- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.opaque = NO;
        self.backgroundColor = [UIColor clearColor];
        self.userInteractionEnabled = NO;
        self.isAccessibilityElement = NO;
    }
    return self;
}
- (void)setFraction:(float)f
{
    if (fabsf(f - fraction) < 0.005f) return;
    fraction = f;
    [self setNeedsDisplay];
}
- (void)drawRect:(CGRect)rect
{
    CGContextRef c = UIGraphicsGetCurrentContext();
    CGFloat cx = self.bounds.size.width / 2, cy = self.bounds.size.height / 2, R = cx - 1;
    float f = fraction < 0.03f ? 0.03f : (fraction > 1 ? 1 : fraction);
    [[UIColor colorWithWhite:0 alpha:0.55] setFill];
    CGContextFillEllipseInRect(c, CGRectMake(1, 1, 2 * R, 2 * R));
    CGContextSetLineWidth(c, 2);
    CGContextSetLineCap(c, kCGLineCapRound);
    [[UIColor colorWithWhite:1 alpha:0.3] setStroke];
    CGContextAddArc(c, cx, cy, R - 4, 0, 2 * M_PI, 0);
    CGContextStrokePath(c);
    [[UIColor whiteColor] setStroke];
    CGContextAddArc(c, cx, cy, R - 4, -M_PI_2, -M_PI_2 + 2 * M_PI * f, 0);
    CGContextStrokePath(c);
    CGContextMoveToPoint(c, cx - 6, cy - 6); CGContextAddLineToPoint(c, cx + 6, cy + 6);
    CGContextMoveToPoint(c, cx + 6, cy - 6); CGContextAddLineToPoint(c, cx - 6, cy + 6);
    CGContextStrokePath(c);
}
@end

/* Blurred inline thumbnail at once, the sharp picture on top with a short fade, a spinner while it is on its way and a
 * non-spinning badge when it cannot come (offline) or failed. Everything is decided from state; nothing is decoded here. */
@interface TGLChatPhotoView : UIView
- (void)configureForRow:(TGLChatRow *)row;
- (void)reset;
@property (nonatomic, readonly) TGLPhotoState state;
@end

@implementation TGLChatPhotoView {
    UIImageView *_thumbView, *_sharpView, *_badge;
    UIActivityIndicatorView *_spinner;
    TGLPhotoPill *_pill;
    TGLUploadRing *_ring;
    TGLImageToken *_thumbToken, *_sharpToken;
    TGLImageSpec *_sharpSpec;
    TGLPhotoState _state;
    NSUInteger _generation;
    int64_t _localID;                                   /* the photo being sent that this view shows (0 = none) */
    TGLMessage *_message;
}
@synthesize state = _state;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor colorWithWhite:0.80 alpha:1];
        self.layer.cornerRadius = kPhotoCorner;         /* the grey placeholder has the same corners as the pictures */
        self.userInteractionEnabled = NO;               /* taps are handled by the table's recognizer */
        self.isAccessibilityElement = NO;
        self.clipsToBounds = NO;
        _thumbView = [[UIImageView alloc] initWithFrame:self.bounds];
        _sharpView = [[UIImageView alloc] initWithFrame:self.bounds];
        _sharpView.alpha = 0;
        _badge = [[UIImageView alloc] initWithFrame:CGRectMake(0, 0, 44, 44)];
        _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
        _pill = [[TGLPhotoPill alloc] initWithFrame:CGRectZero];
        [self addSubview:_thumbView];
        [self addSubview:_sharpView];
        [self addSubview:_pill];
        [self addSubview:_badge];
        [self addSubview:_spinner];
        _ring = [[TGLUploadRing alloc] initWithFrame:CGRectMake(0, 0, 44, 44)];
        _ring.hidden = YES;
        [self addSubview:_ring];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(retryNotification) name:TGLImagesRetryNotification object:nil];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(uploadProgress) name:TGLChatsVoiceProgressNotification object:nil];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [[TGLImages sharedImages] cancel:_thumbToken];
    [[TGLImages sharedImages] cancel:_sharpToken];
}

- (void)reset
{
    _generation++;
    [[TGLImages sharedImages] cancel:_thumbToken];
    [[TGLImages sharedImages] cancel:_sharpToken];
    _thumbToken = nil;
    _sharpToken = nil;
    _sharpSpec = nil;
    _thumbView.image = nil;
    _sharpView.image = nil;
    _sharpView.alpha = 0;
    [_sharpView.layer removeAllAnimations];
    [_spinner stopAnimating];
    _badge.hidden = YES;
    _ring.hidden = YES;
    _message = nil;
}

- (void)uploadProgress
{
    if (_message && _message.photoPending && _message.sendState == TGLSendStatePending && !_ring.hidden)
        _ring.fraction = [[TGLChats sharedChats] uploadFractionForMessage:_message];
}

/* A photo of ours that is still being sent: the picture comes from the bytes the core holds (decoded at the size of the bubble on the
 * IO queue of TGLImages, never on the main thread), the ring shows the upload. */
- (void)configureLocalForRow:(TGLChatRow *)row
{
    TGLMessage *m = row.message;
    CGFloat scale = [UIScreen mainScreen].scale;
    TGLImageSpec *spec = [[TGLImageSpec alloc] init];
    __weak TGLChatPhotoView *weak = self;
    NSUInteger gen = _generation;
    spec.kind = TGLImageKindInline;
    spec.mode = TGLImageModeFill;
    spec.photoID = -m.localID;                           /* a key of its own: never collides with a server photo */
    spec.inlineData = m.photoLocalData;
    spec.pixels = CGSizeMake(row.photoRect.size.width * scale, row.photoRect.size.height * scale);
    spec.corner = (m.videoRound ? row.photoRect.size.width / 2 : kPhotoCorner) * scale;
    self.layer.cornerRadius = m.videoRound ? row.photoRect.size.width / 2 : kPhotoCorner;
    _message = m;
    [self applyState:TGLPhotoStateLoaded];
    _ring.center = CGPointMake(self.bounds.size.width / 2, self.bounds.size.height / 2);
    _ring.hidden = m.sendState != TGLSendStatePending;
    _ring.fraction = _ring.hidden ? 0 : [[TGLChats sharedChats] uploadFractionForMessage:m];
    if ([m.photoLocalData length] == 0) return;           /* restored without its picture: the grey placeholder stays */
    _sharpToken = [[TGLImages sharedImages] requestSpec:spec force:NO completion:^(UIImage *img, TGLImageState st) {
        TGLChatPhotoView *s = weak;
        if (!s || s->_generation != gen) return;
        s->_sharpToken = nil;
        if (img) {
            s->_sharpView.image = img;
            s->_sharpView.alpha = 1;
        }
    }];
}

- (void)applyState:(TGLPhotoState)st
{
    _state = st;
    _badge.center = CGPointMake(self.bounds.size.width / 2, self.bounds.size.height / 2);
    _spinner.center = _badge.center;
    switch (st) {
    case TGLPhotoStateLoading:
        _badge.image = TGLPhotoBadge(TGLPhotoStateLoading);
        _badge.hidden = NO;
        [_spinner startAnimating];
        break;
    case TGLPhotoStateLoaded:
        self.backgroundColor = [UIColor clearColor];
        _badge.hidden = YES;
        [_spinner stopAnimating];
        break;
    default:
        _badge.image = TGLPhotoBadge(st);
        _badge.hidden = NO;
        [_spinner stopAnimating];
        break;
    }
}

- (void)requestSharp:(BOOL)force
{
    NSUInteger gen = _generation;
    __weak TGLChatPhotoView *weak = self;
    __block BOOL sync = YES;
    TGLImageToken *t;
    TGLImageSpec *spec = _sharpSpec;
    [[TGLImages sharedImages] cancel:_sharpToken];
    _sharpToken = nil;
    if (!spec) return;
    [self applyState:TGLPhotoStateLoading];
    t = [[TGLImages sharedImages] requestSpec:spec force:force completion:^(UIImage *img, TGLImageState st) {
        TGLChatPhotoView *s = weak;
        if (!s || s->_generation != gen) return;
        s->_sharpToken = nil;
        if (img) {
            s->_sharpView.image = img;
            [s applyState:TGLPhotoStateLoaded];
            if (sync) {
                s->_sharpView.alpha = 1;                      /* from memory: no flash */
            } else {
                [UIView animateWithDuration:0.2 animations:^{ s->_sharpView.alpha = 1; }];
            }
        } else {
            [s applyState:st == TGLImageStateOffline ? TGLPhotoStateOffline : TGLPhotoStateFailed];
        }
    }];
    sync = NO;
    if (_state == TGLPhotoStateLoading) _sharpToken = t;
}

- (void)configureForRow:(TGLChatRow *)row
{
    TGLMessage *m = row.message;
    TGLChats *chats = [TGLChats sharedChats];
    TGLImageSpec *thumb;
    CGFloat scale = [UIScreen mainScreen].scale;
    CGSize px = CGSizeMake(row.photoRect.size.width * scale, row.photoRect.size.height * scale);
    __weak TGLChatPhotoView *weak = self;
    NSUInteger gen;
    /* The photo we just sent has been delivered: the bubble keeps the picture it shows and files it under the server's id, so the
     * swap from "sending" to "sent" does not flash and nothing is downloaded. */
    UIImage *kept = (_localID != 0 && m.localID == _localID && !m.photoPending && m.photoID != 0) ? _sharpView.image : nil;
    [self reset];
    _localID = m.photoPending ? m.localID : 0;
    gen = _generation;
    self.frame = row.photoRect;
    _thumbView.frame = self.bounds;
    _sharpView.frame = self.bounds;
    self.backgroundColor = [UIColor colorWithWhite:0.80 alpha:1];
    if (row.timeOnPhoto) {
        _pill.frame = CGRectMake(row.timePillRect.origin.x - row.photoRect.origin.x, row.timePillRect.origin.y - row.photoRect.origin.y,
                                 row.timePillRect.size.width, row.timePillRect.size.height);
        _pill.time = row.timeString;
        _pill.status = row.statusImage;
        _pill.hidden = NO;
        [_pill setNeedsDisplay];
    } else {
        _pill.hidden = YES;
    }
    if (m.photoPending) {
        [self configureLocalForRow:row];
        return;
    }
    if (!chats.openPeer || m.messageID <= 0) {              /* a picture we cannot fetch (not a server message yet) */
        [self applyState:TGLPhotoStateFailed];
        return;
    }
    _sharpSpec = [[TGLImageSpec alloc] init];
    _sharpSpec.kind = TGLImageKindPhoto;
    _sharpSpec.mode = TGLImageModeFill;
    _sharpSpec.peerType = chats.openPeer.type;
    _sharpSpec.peerID = chats.openPeer.peerID;
    _sharpSpec.messageID = m.messageID;
    _sharpSpec.photoID = m.photoID;
    _sharpSpec.pixels = px;
    _sharpSpec.corner = kPhotoCorner * scale;
    if (kept) [[TGLImages sharedImages] seedMemoryImage:kept forSpec:_sharpSpec];
    /* the blurred thumbnail: tiny bitmap with the same rounded corners, scaled up by the GPU */
    if ([[TGLImages sharedImages] cachedImageForSpec:_sharpSpec]) {
        [self requestSharp:NO];
        return;
    }
    if ([m.photoThumb length]) {
        thumb = [[TGLImageSpec alloc] init];
        thumb.kind = TGLImageKindInline;
        thumb.mode = TGLImageModeFill;
        thumb.photoID = m.photoID;
        thumb.inlineData = m.photoThumb;
        thumb.pixels = CGSizeMake(MAX(floor(px.width / 4), 8), MAX(floor(px.height / 4), 8));
        thumb.corner = kPhotoCorner * scale / 4;
        _thumbToken = [[TGLImages sharedImages] requestSpec:thumb force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLChatPhotoView *s = weak;
            if (!s || s->_generation != gen) return;
            s->_thumbToken = nil;
            if (img && !s->_sharpView.image) s->_thumbView.image = img;
        }];
    }
    [self requestSharp:NO];
}

- (void)retryNotification
{
    if (_sharpSpec && (_state == TGLPhotoStateFailed || _state == TGLPhotoStateOffline)) [self requestSharp:NO];
}
@end

/* ---- sticker ----------------------------------------------------------------------------------------- */

/* A sticker: transparent, no bubble. The alt emoji is shown at once (large, centred) and stays when nothing better exists; the picture
 * replaces it when it arrives. Static WebP stickers load the file itself; Lottie and video stickers only their thumbnail (never animated).
 * The small time pill is a subview so it follows the sticker. Taps are handled by the table's recognizer. */
@interface TGLChatStickerView : UIView
- (void)configureForRow:(TGLChatRow *)row;
- (void)reset;
@end

@implementation TGLChatStickerView {
    UIImageView *_imageView;
    TGLEmojiLabel *_emoji;
    TGLPhotoPill *_pill;
    TGLImageToken *_token;
    NSUInteger _generation;
    TGLChatRow *_row;
}

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.userInteractionEnabled = NO;
        self.isAccessibilityElement = NO;
        _imageView = [[UIImageView alloc] initWithFrame:self.bounds];
        _imageView.contentMode = UIViewContentModeScaleAspectFit;
        _emoji = [[TGLEmojiLabel alloc] initWithFrame:self.bounds];     /* goes through TGLEmojiText: new emoji are pictures */
        _pill = [[TGLPhotoPill alloc] initWithFrame:CGRectZero];
        [self addSubview:_emoji];
        [self addSubview:_imageView];
        [self addSubview:_pill];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(retryNotification) name:TGLImagesRetryNotification object:nil];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [[TGLImages sharedImages] cancel:_token];
}

- (void)reset
{
    _generation++;
    [[TGLImages sharedImages] cancel:_token];
    _token = nil;
    _imageView.image = nil;
    _row = nil;
}

- (void)requestForRow:(TGLChatRow *)row useThumb:(BOOL)thumb
{
    TGLMessage *m = row.message;
    TGLPeer *peer = [TGLChats sharedChats].openPeer;
    CGFloat scale = [UIScreen mainScreen].scale;
    TGLImageSpec *spec;
    __weak TGLChatStickerView *weak = self;
    NSUInteger gen = _generation;
    if (!peer || m.stickerID == 0 || (m.messageID <= 0 && m.sendState == TGLSendStateNone)) return;   /* 0: pending, from the library */
    spec = [[TGLImageSpec alloc] init];
    spec.kind = thumb ? TGLImageKindStickerThumb : TGLImageKindSticker;
    spec.mode = TGLImageModeFit;
    spec.peerType = peer.type;
    spec.peerID = peer.peerID;
    spec.messageID = m.messageID;
    spec.photoID = m.stickerID;
    spec.pixels = CGSizeMake(row.photoRect.size.width * scale, row.photoRect.size.height * scale);
    [[TGLImages sharedImages] cancel:_token];
    _token = [[TGLImages sharedImages] requestSpec:spec force:NO completion:^(UIImage *img, TGLImageState st) {
        TGLChatStickerView *s = weak;
        if (!s || s->_generation != gen) return;
        s->_token = nil;
        if (img) {
            s->_imageView.image = img;
            s->_emoji.hidden = YES;
        } else if (!thumb && m.stickerThumbDownload) {
            [s requestForRow:row useThumb:YES];        /* the file failed or is refused: the thumbnail is better than nothing */
        }
    }];
}

- (void)startForRow:(TGLChatRow *)row
{
    TGLMessage *m = row.message;
    if (m.stickerKind == 1 && m.stickerDownload) [self requestForRow:row useThumb:NO];
    else if (m.stickerThumbDownload) [self requestForRow:row useThumb:YES];
}

- (void)configureForRow:(TGLChatRow *)row
{
    TGLMessage *m = row.message;
    CGFloat h = row.photoRect.size.height;
    NSString *alt = m.stickerAlt;
    [self reset];
    _row = row;
    self.frame = row.photoRect;
    _imageView.frame = self.bounds;
    _emoji.frame = self.bounds;
    _emoji.hidden = NO;
    if ([alt length]) {
        _emoji.font = [UIFont systemFontOfSize:floor(h * 0.55)];
        _emoji.textColor = [UIColor blackColor];
        _emoji.text = alt;
    } else {                                           /* no emoji announced: the word, small, so the space is not empty */
        _emoji.font = [UIFont systemFontOfSize:14];
        _emoji.textColor = [UIColor colorWithWhite:0.55 alpha:1];
        _emoji.text = NSLocalizedString(@"msg.sticker", nil);
    }
    _pill.frame = CGRectMake(row.timePillRect.origin.x - row.photoRect.origin.x, row.timePillRect.origin.y - row.photoRect.origin.y,
                             row.timePillRect.size.width, row.timePillRect.size.height);
    _pill.time = row.timeString;
    _pill.status = row.statusImage;
    [_pill setNeedsDisplay];
    [self startForRow:row];
}

- (void)retryNotification
{
    if (_row && !_imageView.image && !_token) [self startForRow:_row];
}
@end

/* ---- voice in a bubble ---------------------------------------------------------------------------------- */

/* Draws the button, the waveform and the length; everything it shows comes from the message and from TGLVoicePlayer (state kept
 * there, by message key), so a recycled cell or a reloaded table asks again and never loses its place. The only gesture here is
 * the horizontal drag on the waveform of the message that is playing (seek); taps are handled by the table's recognizer. */
@interface TGLChatVoiceView : UIView <UIGestureRecognizerDelegate>
- (void)configureForRow:(TGLChatRow *)row;
- (void)reset;
@end

@implementation TGLChatVoiceView {
    TGLChatRow *_row;
    NSString *_key;
    UIPanGestureRecognizer *_pan;
}

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        self.opaque = NO;
        self.backgroundColor = [UIColor clearColor];
        self.contentMode = UIViewContentModeRedraw;
        self.isAccessibilityElement = NO;
        _pan = [[UIPanGestureRecognizer alloc] initWithTarget:self action:@selector(panned:)];
        _pan.delegate = self;
        [self addGestureRecognizer:_pan];
        [nc addObserver:self selector:@selector(refresh) name:TGLVoicePlayerDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(tick) name:TGLVoicePlayerTickNotification object:nil];
        [nc addObserver:self selector:@selector(progress) name:TGLChatsVoiceProgressNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (void)configureForRow:(TGLChatRow *)row
{
    TGLPeer *peer = [TGLChats sharedChats].openPeer;
    TGLMessage *m = row.message;
    _row = row;
    self.frame = row.voiceRect;
    _key = (peer && m.messageID > 0) ? [TGLVoicePlayer keyForPeer:peer messageID:m.messageID] : nil;
    [self setNeedsDisplay];
}

- (void)reset
{
    _row = nil;
    _key = nil;
    [self setNeedsDisplay];
}

- (void)refresh { if (_row) [self setNeedsDisplay]; }
- (void)tick { if (_row && _key && [[TGLVoicePlayer sharedPlayer] stateForKey:_key] != TGLVoiceStateIdle) [self setNeedsDisplay]; }
- (void)progress { if (_row && _row.message.sendState == TGLSendStatePending) [self setNeedsDisplay]; }

- (CGFloat)waveLeft { return kVoiceBtn + kVoiceGap; }

- (BOOL)gestureRecognizerShouldBegin:(UIGestureRecognizer *)g
{
    CGPoint v, p;
    if (g != _pan) return YES;
    if (!_key || !_row) return NO;
    switch ([[TGLVoicePlayer sharedPlayer] stateForKey:_key]) {
    case TGLVoiceStatePlaying: case TGLVoiceStatePaused: break;
    default: return NO;
    }
    v = [_pan velocityInView:self];
    p = [_pan locationInView:self];
    return fabs(v.x) > fabs(v.y) && p.x >= [self waveLeft] - 14;      /* a vertical drag is the table's: it scrolls */
}

- (void)panned:(UIPanGestureRecognizer *)g
{
    TGLVoicePlayer *pl = [TGLVoicePlayer sharedPlayer];
    CGFloat waveW = self.bounds.size.width - [self waveLeft];
    if (!_key || waveW < 20) return;
    switch (g.state) {
    case UIGestureRecognizerStateBegan:
        if (![pl beginScrubForKey:_key]) { g.enabled = NO; g.enabled = YES; return; }
        /* fall through */
    case UIGestureRecognizerStateChanged:
        [pl scrubToFraction:(float)(([g locationInView:self].x - [self waveLeft]) / waveW)];
        break;
    case UIGestureRecognizerStateEnded:
    case UIGestureRecognizerStateCancelled:
    case UIGestureRecognizerStateFailed:
        [pl endScrub];
        break;
    default: break;
    }
}

static NSString *TGLDurationString(NSInteger seconds)
{
    if (seconds < 0) seconds = 0;
    return [NSString stringWithFormat:@"%ld:%02ld", (long)(seconds / 60), (long)(seconds % 60)];
}

- (void)drawReactions:(TGLChatRow *)r
{
    NSArray *rects = r.reactionRects, *list = r.message.reactions;
    NSUInteger i;
    for (i = 0; i < [rects count] && i < [list count]; i++) {
        TGLReaction *x = [list objectAtIndex:i];
        CGRect q = [[rects objectAtIndex:i] CGRectValue];
        CGFloat ew = ceil([TGLEmojiText widthOfText:x.emoji font:TGLReactionFont()]);
        UIColor *ink = x.mine ? [UIColor whiteColor] : [TGLTheme accentColor];
        [(x.mine ? [TGLTheme accentColor] : [UIColor colorWithWhite:1 alpha:0.92]) setFill];
        [[UIBezierPath bezierPathWithRoundedRect:q cornerRadius:q.size.height / 2] fill];
        [TGLEmojiText drawText:x.emoji inRect:CGRectMake(q.origin.x + 8, q.origin.y + 3, ew + 2, 20) font:TGLReactionFont()
                         color:ink maxLines:1];
        [ink set];
        [[NSString stringWithFormat:@"%ld", (long)x.count] drawAtPoint:CGPointMake(q.origin.x + 12 + ew, q.origin.y + 4) withFont:TGLPillFont()];
    }
}

- (void)drawRect:(CGRect)rect
{
    TGLChatRow *r = _row;
    TGLMessage *m = r.message;
    TGLVoicePlayer *pl = [TGLVoicePlayer sharedPlayer];
    CGContextRef c = UIGraphicsGetCurrentContext();
    BOOL out, pending, loading, playing;
    TGLVoiceState st;
    float frac = 0, up = -1;
    UIColor *strong, *weak, *timeColor;
    CGFloat waveX = [self waveLeft], waveW = self.bounds.size.width - waveX, cx = kVoiceBtn / 2, cy = kVoiceBtn / 2, R = 17;
    NSData *bars;
    NSInteger i, n, played;
    if (!r || !m) return;
    out = m.outgoing;
    pending = out && m.sendState == TGLSendStatePending;
    st = _key ? [pl stateForKey:_key] : TGLVoiceStateIdle;
    loading = st == TGLVoiceStateLoading;
    playing = st == TGLVoiceStatePlaying;
    if (st != TGLVoiceStateIdle) frac = [pl fractionForKey:_key];
    if (pending) up = [[TGLChats sharedChats] uploadFractionForMessage:m];
    strong = out ? [UIColor colorWithRed:0.34 green:0.68 blue:0.27 alpha:1] : [UIColor colorWithRed:0.20 green:0.53 blue:0.84 alpha:1];
    weak = out ? [UIColor colorWithRed:0.66 green:0.84 blue:0.56 alpha:1] : [UIColor colorWithRed:0.70 green:0.80 blue:0.90 alpha:1];
    timeColor = out ? [UIColor colorWithRed:0.36 green:0.58 blue:0.30 alpha:1] : [UIColor colorWithWhite:0.58 alpha:1];

    /* the round button */
    [strong setFill];
    CGContextFillEllipseInRect(c, CGRectMake(cx - R, cy - R, 2 * R, 2 * R));
    [[UIColor whiteColor] setFill];
    [[UIColor whiteColor] setStroke];
    CGContextSetLineWidth(c, 2);
    CGContextSetLineCap(c, kCGLineCapRound);
    if (pending) {                                                  /* upload: a ring that fills, a cross cancels */
        [[UIColor colorWithWhite:1 alpha:0.35] setStroke];
        CGContextAddArc(c, cx, cy, R - 3, 0, 2 * M_PI, 0);
        CGContextStrokePath(c);
        [[UIColor whiteColor] setStroke];
        CGContextAddArc(c, cx, cy, R - 3, -M_PI_2, -M_PI_2 + 2 * M_PI * (up < 0.03 ? 0.03 : up), 0);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - 5, cy - 5); CGContextAddLineToPoint(c, cx + 5, cy + 5);
        CGContextMoveToPoint(c, cx + 5, cy - 5); CGContextAddLineToPoint(c, cx - 5, cy + 5);
        CGContextStrokePath(c);
    } else if (loading) {                                           /* download or start: a turning arc, a cross cancels */
        CGFloat a = fmod(CACurrentMediaTime() * 5, 2 * M_PI);
        CGContextAddArc(c, cx, cy, R - 3, a, a + 1.5 * M_PI, 0);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, cx - 4, cy - 4); CGContextAddLineToPoint(c, cx + 4, cy + 4);
        CGContextMoveToPoint(c, cx + 4, cy - 4); CGContextAddLineToPoint(c, cx - 4, cy + 4);
        CGContextStrokePath(c);
    } else if (playing) {                                           /* pause */
        CGContextFillRect(c, CGRectMake(cx - 6, cy - 7, 4.5, 14));
        CGContextFillRect(c, CGRectMake(cx + 1.5, cy - 7, 4.5, 14));
    } else {                                                        /* play */
        CGContextMoveToPoint(c, cx - 4, cy - 8);
        CGContextAddLineToPoint(c, cx + 8, cy);
        CGContextAddLineToPoint(c, cx - 4, cy + 8);
        CGContextClosePath(c);
        CGContextFillPath(c);
    }

    /* the waveform: bars up to the position are drawn strong */
    bars = r.voiceBars;
    n = (NSInteger)[bars length];
    played = (NSInteger)floor(frac * n + 0.5);
    {
        const uint8_t *b = (const uint8_t *)[bars bytes];
        CGFloat h0 = 22;
        for (i = 0; i < n; i++) {
            CGFloat h = 3 + (h0 - 3) * (b[i] / 31.0);
            CGFloat x = waveX + i * (kBarW + kBarGap);
            if (x + kBarW > waveX + waveW + 0.5) break;
            [(i < played ? strong : weak) setFill];
            CGContextFillRect(c, CGRectMake(x, 2 + (h0 - h) / 2, kBarW, h));
        }
    }

    /* length (or position), and the dot of a message not listened to yet */
    {
        NSInteger secs = m.voiceDuration;
        NSString *t;
        CGSize ts;
        if (st != TGLVoiceStateIdle && frac > 0) secs = (NSInteger)[pl positionForKey:_key];
        t = TGLDurationString(secs);
        [timeColor set];
        [t drawAtPoint:CGPointMake(waveX, 25) withFont:TGLTimeFont()];
        ts = [t sizeWithFont:TGLTimeFont()];
        if (!out && m.voiceUnread) {
            [strong setFill];
            CGContextFillEllipseInRect(c, CGRectMake(waveX + ts.width + 6, 29, 7, 7));
        }
    }
}
@end

/* ---- video in a bubble ---------------------------------------------------------------------------------- */

/* The disc over a video: a play triangle, or the same crossed out when this device cannot play it. Our own drawing, cached. */
UIImage *TGLVideoGlyph(BOOL unplayable)
{
    static UIImage *images[2];
    UIImage *img = images[unplayable ? 1 : 0];
    CGContextRef c;
    if (img) return img;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(44, 44), NO, 0);
    c = UIGraphicsGetCurrentContext();
    [[UIColor colorWithWhite:0 alpha:0.5] setFill];
    CGContextFillEllipseInRect(c, CGRectMake(0, 0, 44, 44));
    [[UIColor whiteColor] setFill];
    CGContextMoveToPoint(c, 17, 12); CGContextAddLineToPoint(c, 17, 32); CGContextAddLineToPoint(c, 33, 22);
    CGContextFillPath(c);
    if (unplayable) {
        [[UIColor whiteColor] setStroke];
        CGContextSetLineWidth(c, 3);
        CGContextSetLineCap(c, kCGLineCapRound);
        CGContextMoveToPoint(c, 10, 34); CGContextAddLineToPoint(c, 34, 10);
        CGContextStrokePath(c);
    }
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    images[unplayable ? 1 : 0] = img;
    return img;
}

/* The length (or the time left while a round video plays) in a small dark pill at the top left. */
@implementation TGLVideoTag
@synthesize text;
- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.opaque = NO;
        self.backgroundColor = [UIColor clearColor];
        self.userInteractionEnabled = NO;
        self.isAccessibilityElement = NO;
    }
    return self;
}
- (void)drawRect:(CGRect)rect
{
    CGRect b = self.bounds;
    [[UIColor colorWithWhite:0 alpha:0.45] setFill];
    [[UIBezierPath bezierPathWithRoundedRect:b cornerRadius:b.size.height / 2] fill];
    [[UIColor whiteColor] set];
    if (text) [text drawAtPoint:CGPointMake(7, floor((b.size.height - [text sizeWithFont:TGLTimeFont()].height) / 2)) withFont:TGLTimeFont()];
}
@end

/* The thumbnail of a video: the blurred inline one at once, the real one when it arrives (both through TGLImages, never decoded here),
 * and on top what the player says: a play disc, the download ring with its cross, a spinner while the file is checked, or, for a round
 * video that plays, the moving picture (TGLVideoSurface) clipped to the circle. Everything is decided from the state of TGLVideoPlayer. */
@interface TGLChatVideoView : UIView
- (void)configureForRow:(TGLChatRow *)row;
- (void)reset;
@end

@implementation TGLChatVideoView {
    UIImageView *_thumbView, *_sharpView, *_glyph;
    UIActivityIndicatorView *_spinner;
    TGLPhotoPill *_pill;
    TGLUploadRing *_ring;
    TGLVideoTag *_tag;
    TGLImageToken *_thumbToken, *_sharpToken;
    TGLVideoSurface *_surface;
    NSUInteger _generation;
    TGLChatRow *_row;
    NSString *_key;
}

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor colorWithWhite:0.80 alpha:1];
        self.userInteractionEnabled = NO;               /* taps are handled by the table's recognizer */
        self.isAccessibilityElement = NO;
        self.clipsToBounds = YES;
        _thumbView = [[UIImageView alloc] initWithFrame:self.bounds];
        _sharpView = [[UIImageView alloc] initWithFrame:self.bounds];
        _sharpView.alpha = 0;
        _glyph = [[UIImageView alloc] initWithFrame:CGRectMake(0, 0, 44, 44)];
        _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
        _pill = [[TGLPhotoPill alloc] initWithFrame:CGRectZero];
        _ring = [[TGLUploadRing alloc] initWithFrame:CGRectMake(0, 0, 44, 44)];
        _tag = [[TGLVideoTag alloc] initWithFrame:CGRectMake(6, 6, 40, 18)];
        [self addSubview:_thumbView];
        [self addSubview:_sharpView];
        [self addSubview:_pill];
        [self addSubview:_tag];
        [self addSubview:_glyph];
        [self addSubview:_ring];
        [self addSubview:_spinner];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refresh) name:TGLVideoPlayerDidChangeNotification object:nil];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(tick) name:TGLVideoPlayerTickNotification object:nil];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [[TGLImages sharedImages] cancel:_thumbToken];
    [[TGLImages sharedImages] cancel:_sharpToken];
}

- (void)reset
{
    _generation++;
    [[TGLImages sharedImages] cancel:_thumbToken];
    [[TGLImages sharedImages] cancel:_sharpToken];
    _thumbToken = _sharpToken = nil;
    _thumbView.image = nil;
    _sharpView.image = nil;
    _sharpView.alpha = 0;
    [_spinner stopAnimating];
    [_surface removeFromSuperview];
    _surface = nil;
    _row = nil;
    _key = nil;
}

- (void)requestThumbsForRow:(TGLChatRow *)row
{
    TGLMessage *m = row.message;
    TGLPeer *peer = [TGLChats sharedChats].openPeer;
    CGFloat scale = [UIScreen mainScreen].scale;
    CGSize px = CGSizeMake(row.photoRect.size.width * scale, row.photoRect.size.height * scale);
    CGFloat corner = (m.videoRound ? row.photoRect.size.width / 2 : kPhotoCorner) * scale;
    __weak TGLChatVideoView *weak = self;
    NSUInteger gen = _generation;
    if ([m.videoThumb length]) {
        TGLImageSpec *thumb = [[TGLImageSpec alloc] init];
        thumb.kind = TGLImageKindInline;
        thumb.mode = TGLImageModeFill;
        thumb.photoID = -(int64_t)(peer.peerID * 31 + m.messageID) - 1;       /* only a memory key: never collides with a server id */
        thumb.inlineData = m.videoThumb;
        thumb.pixels = CGSizeMake(MAX(floor(px.width / 4), 8), MAX(floor(px.height / 4), 8));
        thumb.corner = corner / 4;
        _thumbToken = [[TGLImages sharedImages] requestSpec:thumb force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLChatVideoView *s = weak;
            if (!s || s->_generation != gen) return;
            s->_thumbToken = nil;
            if (img) s->_thumbView.image = img;
        }];
    }
    if (m.videoThumbDownload && peer) {
        TGLImageSpec *sharp = [[TGLImageSpec alloc] init];
        sharp.kind = TGLImageKindVideoThumb;
        sharp.mode = TGLImageModeFill;
        sharp.peerType = peer.type;
        sharp.peerID = peer.peerID;
        sharp.messageID = m.messageID;
        sharp.pixels = px;
        sharp.corner = corner;
        _sharpToken = [[TGLImages sharedImages] requestSpec:sharp force:NO completion:^(UIImage *img, TGLImageState st) {
            TGLChatVideoView *s = weak;
            if (!s || s->_generation != gen) return;
            s->_sharpToken = nil;
            if (img) {
                s->_sharpView.image = img;
                [UIView animateWithDuration:0.2 animations:^{ s->_sharpView.alpha = 1; }];
            }
        }];
    }
}

- (void)configureForRow:(TGLChatRow *)row
{
    TGLMessage *m = row.message;
    TGLPeer *peer = [TGLChats sharedChats].openPeer;
    [self reset];
    _row = row;
    _key = (peer && m.messageID > 0) ? [TGLVideoPlayer keyForPeer:peer messageID:m.messageID] : nil;
    self.frame = row.photoRect;
    self.layer.cornerRadius = m.videoRound ? row.photoRect.size.width / 2 : kPhotoCorner;
    _thumbView.frame = self.bounds;
    _sharpView.frame = self.bounds;
    self.backgroundColor = [UIColor colorWithWhite:0.80 alpha:1];
    if (row.timeOnPhoto) {
        _pill.frame = CGRectMake(row.timePillRect.origin.x - row.photoRect.origin.x, row.timePillRect.origin.y - row.photoRect.origin.y,
                                 row.timePillRect.size.width, row.timePillRect.size.height);
        _pill.time = row.timeString;
        _pill.status = row.statusImage;
        _pill.hidden = NO;
        [_pill setNeedsDisplay];
    } else {
        _pill.hidden = YES;
    }
    _glyph.center = _ring.center = _spinner.center = CGPointMake(self.bounds.size.width / 2, self.bounds.size.height / 2);
    if (_key) [self requestThumbsForRow:row];
    [self refresh];
}

static NSString *TGLVideoClock(NSTimeInterval t)
{
    NSInteger s = t < 0 ? 0 : (NSInteger)(t + 0.5);
    return [NSString stringWithFormat:@"%ld:%02ld", (long)(s / 60), (long)(s % 60)];
}

- (void)refresh
{
    TGLVideoPlayer *p = [TGLVideoPlayer sharedPlayer];
    TGLVideoState st;
    TGLMessage *m = _row.message;
    BOOL inlinePlay;
    if (!_row || !m) return;
    st = _key ? [p stateForKey:_key] : TGLVideoStateIdle;
    inlinePlay = m.videoRound && (st == TGLVideoStatePlaying || st == TGLVideoStatePaused) && p.hasPicture;
    if (inlinePlay && !_surface) {                      /* the round video plays in its own circle, with sound */
        _surface = [[TGLVideoSurface alloc] initWithFrame:self.bounds fill:YES round:YES];
        [self insertSubview:_surface aboveSubview:_sharpView];
    } else if (!inlinePlay && _surface) {
        [_surface removeFromSuperview];
        _surface = nil;
    }
    [_surface update];
    _ring.hidden = st != TGLVideoStateDownloading;
    if (st == TGLVideoStateDownloading) {
        float f = [p downloadFractionForKey:_key];
        _ring.fraction = f < 0 ? 0.05f : f;
    }
    if (st == TGLVideoStatePreparing) [_spinner startAnimating]; else [_spinner stopAnimating];
    _glyph.hidden = !(st == TGLVideoStateIdle || st == TGLVideoStatePaused);
    _glyph.image = TGLVideoGlyph(_key && [p isUnplayableKey:_key]);
    [self tick];
}

- (void)tick
{
    TGLVideoPlayer *p = [TGLVideoPlayer sharedPlayer];
    TGLMessage *m = _row.message;
    NSString *t;
    CGFloat w;
    if (!m) return;
    if (m.videoRound && _surface && _key) t = TGLVideoClock([p durationForKey:_key] - [p positionForKey:_key]);
    else t = m.videoDuration > 0 ? TGLVideoClock(m.videoDuration) : nil;
    _tag.hidden = t == nil;
    if (!t || [t isEqualToString:_tag.text]) return;
    _tag.text = t;
    w = ceil([t sizeWithFont:TGLTimeFont()].width) + 14;
    _tag.frame = CGRectMake(m.videoRound ? floor((self.bounds.size.width - w) / 2) : 6, 6, w, 18);
    [_tag setNeedsDisplay];
}
@end

/* ---- photo sent as a file ------------------------------------------------------------------------------- */

/* The thumbnail (blurred inline, then the real one), a download ring while the original comes, and the name and size beside it. */
@interface TGLChatImageFileView : UIView
- (void)configureForRow:(TGLChatRow *)row;
- (void)reset;
@end

@implementation TGLChatImageFileView {
    UIImageView *_thumbView, *_sharpView;
    UILabel *_title, *_detail, *_badge;          /* _badge: the ending of a file that has no picture */
    TGLUploadRing *_ring;
    TGLImageToken *_thumbToken, *_sharpToken;
    NSUInteger _generation;
    TGLChatRow *_row;
}

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.userInteractionEnabled = NO;
        self.isAccessibilityElement = NO;
        _thumbView = [[UIImageView alloc] initWithFrame:CGRectMake(0, 0, kFileThumb, kFileThumb)];
        _thumbView.backgroundColor = [UIColor colorWithWhite:0.80 alpha:1];
        _sharpView = [[UIImageView alloc] initWithFrame:_thumbView.frame];
        _title = [[UILabel alloc] initWithFrame:CGRectZero];
        _title.font = TGLNameFont();
        _title.lineBreakMode = NSLineBreakByTruncatingMiddle;
        _detail = [[UILabel alloc] initWithFrame:CGRectZero];
        _detail.font = TGLTimeFont();
        _detail.textColor = [UIColor colorWithWhite:0.45 alpha:1];
        _title.backgroundColor = _detail.backgroundColor = [UIColor clearColor];
        _ring = [[TGLUploadRing alloc] initWithFrame:CGRectMake((kFileThumb - 44) / 2, (kFileThumb - 44) / 2, 44, 44)];
        [self addSubview:_thumbView];
        [self addSubview:_sharpView];
        _badge = [[UILabel alloc] initWithFrame:_thumbView.frame];
        _badge.font = [UIFont boldSystemFontOfSize:14];
        _badge.textColor = [UIColor whiteColor];
        _badge.textAlignment = NSTextAlignmentCenter;
        _badge.backgroundColor = [UIColor clearColor];
        [self addSubview:_badge];
        [self addSubview:_ring];
        [self addSubview:_title];
        [self addSubview:_detail];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refresh) name:TGLImageFileDidChangeNotification object:nil];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refresh) name:TGLFileOpenerDidChangeNotification object:nil];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refresh) name:TGLChatsVoiceProgressNotification object:nil];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [[TGLImages sharedImages] cancel:_thumbToken];
    [[TGLImages sharedImages] cancel:_sharpToken];
}

- (void)reset
{
    _generation++;
    [[TGLImages sharedImages] cancel:_thumbToken];
    [[TGLImages sharedImages] cancel:_sharpToken];
    _thumbToken = _sharpToken = nil;
    _thumbView.image = nil;
    _sharpView.image = nil;
    _row = nil;
}

- (void)requestSpec:(TGLImageSpec *)spec into:(UIImageView *)view token:(TGLImageToken *__strong *)token
{
    __weak TGLChatImageFileView *weak = self;
    __weak UIImageView *target = view;
    NSUInteger gen = _generation;
    *token = [[TGLImages sharedImages] requestSpec:spec force:NO completion:^(UIImage *img, TGLImageState st) {
        TGLChatImageFileView *s = weak;
        if (!s || s->_generation != gen || !img) return;
        target.image = img;
    }];
}

- (void)configureForRow:(TGLChatRow *)row
{
    TGLMessage *m = row.message;
    TGLPeer *peer = [TGLChats sharedChats].openPeer;
    CGFloat scale = [UIScreen mainScreen].scale, textW;
    [self reset];
    _row = row;
    self.frame = row.voiceRect;
    textW = MAX(self.bounds.size.width - kFileThumb - kFileGap, 0);
    _title.frame = CGRectMake(kFileThumb + kFileGap, 12, textW, 20);
    _detail.frame = CGRectMake(kFileThumb + kFileGap, 34, textW, 18);
    _title.text = TGLFileTitle(m);
    _detail.text = TGLFileDetail(m);
    _badge.hidden = m.hasImage;
    _thumbView.backgroundColor = m.hasImage ? [UIColor colorWithWhite:0.80 alpha:1] : [TGLFileOpener badgeColorForName:m.fileName mime:m.fileMime];
    _badge.text = m.hasImage ? nil : [TGLFileOpener badgeForName:m.fileName mime:m.fileMime];
    if (peer && [m.imageThumb length]) {
        TGLImageSpec *thumb = [[TGLImageSpec alloc] init];
        thumb.kind = TGLImageKindInline;
        thumb.mode = TGLImageModeFill;
        thumb.photoID = -(int64_t)(peer.peerID * 37 + m.messageID) - 1;       /* only a memory key */
        thumb.inlineData = m.imageThumb;
        thumb.pixels = CGSizeMake(kFileThumb * scale / 4, kFileThumb * scale / 4);
        [self requestSpec:thumb into:_thumbView token:&_thumbToken];
    }
    if (peer && m.imageThumbDownload) {
        TGLImageSpec *sharp = [[TGLImageSpec alloc] init];
        sharp.kind = TGLImageKindVideoThumb;                                   /* any document thumbnail */
        sharp.mode = TGLImageModeFill;
        sharp.peerType = peer.type;
        sharp.peerID = peer.peerID;
        sharp.messageID = m.messageID;
        sharp.pixels = CGSizeMake(kFileThumb * scale, kFileThumb * scale);
        [self requestSpec:sharp into:_sharpView token:&_sharpToken];
    }
    [self refresh];
}

- (void)refresh
{
    TGLPeer *peer = [TGLChats sharedChats].openPeer;
    float f;
    if (!_row) return;
    if (_row.message.sendState == TGLSendStatePending)                 /* a file of ours going out: the ring is the upload */
        f = [[TGLChats sharedChats] uploadFractionForMessage:_row.message];
    else
        f = peer ? [[TGLFileOpener shared] downloadFractionForPeer:peer messageID:_row.message.messageID] : -1;
    _ring.hidden = f < 0;
    if (f >= 0) _ring.fraction = f < 0.05f ? 0.05f : f;
}
@end

/* ---- cell ----------------------------------------------------------------------------------------------- */

@implementation TGLChatCellView {
    TGLChatRow *_row;
    NSString *_menuText;
    TGLChatPhotoView *_photoView;
    TGLChatVoiceView *_voiceView;
    TGLChatVideoView *_videoView;
    TGLChatImageFileView *_fileView;
    TGLChatStickerView *_stickerView;
    TGLGifView *_gifView;
    NSMutableArray *_albumViews;
    TGLBotButtonsView *_botView;
    TGLThreadBarView *_threadView;
    UIView *_threadBubbleElement;            /* VoiceOver: the message itself, next to the comment bar */
    BOOL _flash;
}
@synthesize row = _row, menuText = _menuText, menuMask, menuMessageID, menuTarget;

- (BOOL)flash { return _flash; }
- (void)setFlash:(BOOL)flash
{
    if (flash == _flash) return;
    _flash = flash;
    [self setNeedsDisplay];
}

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.contentMode = UIViewContentModeRedraw;
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    }
    return self;
}

- (void)setRow:(TGLChatRow *)r
{
    _row = r;
    _menuText = nil;
    menuMask = 0;
    menuMessageID = 0;
    [self setNeedsDisplay];
}

/* Called by the cell after the row's layout is known. */
- (void)showPhotoIfNeeded
{
    TGLChatRow *r = _row;
    if (r && r.kind == TGLRowMessage && r.hasPhoto) {
        if (!_photoView) {
            _photoView = [[TGLChatPhotoView alloc] initWithFrame:r.photoRect];
            [self addSubview:_photoView];
        }
        _photoView.hidden = NO;
        [_photoView configureForRow:r];
    } else if (_photoView) {
        [_photoView reset];
        _photoView.hidden = YES;
    }
}

- (void)showVoiceIfNeeded
{
    TGLChatRow *r = _row;
    if (r && r.kind == TGLRowMessage && r.hasVoice) {
        if (!_voiceView) {
            _voiceView = [[TGLChatVoiceView alloc] initWithFrame:r.voiceRect];
            [self addSubview:_voiceView];
        }
        _voiceView.hidden = NO;
        [_voiceView configureForRow:r];
    } else if (_voiceView) {
        [_voiceView reset];
        _voiceView.hidden = YES;
    }
}

- (void)showVideoIfNeeded
{
    TGLChatRow *r = _row;
    if (r && r.kind == TGLRowMessage && r.hasVideo) {
        if (!_videoView) {
            _videoView = [[TGLChatVideoView alloc] initWithFrame:r.photoRect];
            [self addSubview:_videoView];
        }
        _videoView.hidden = NO;
        [_videoView configureForRow:r];
    } else if (_videoView) {
        [_videoView reset];
        _videoView.hidden = YES;
    }
}

- (void)showGifIfNeeded
{
    TGLChatRow *r = _row;
    if (r && r.kind == TGLRowMessage && r.hasGif) {
        if (!_gifView) {
            _gifView = [[TGLGifView alloc] initWithFrame:r.photoRect];
            [self addSubview:_gifView];
        }
        _gifView.hidden = NO;
        [_gifView configureForRow:r];
    } else if (_gifView) {
        [_gifView reset];
        _gifView.hidden = YES;
    }
}

- (void)showImageFileIfNeeded
{
    TGLChatRow *r = _row;
    if (r && r.kind == TGLRowMessage && r.hasImageFile) {
        if (!_fileView) {
            _fileView = [[TGLChatImageFileView alloc] initWithFrame:r.voiceRect];
            [self addSubview:_fileView];
        }
        _fileView.hidden = NO;
        [_fileView configureForRow:r];
    } else if (_fileView) {
        [_fileView reset];
        _fileView.hidden = YES;
    }
}

- (void)showStickerIfNeeded
{
    TGLChatRow *r = _row;
    if (r && r.kind == TGLRowMessage && r.hasSticker) {
        if (!_stickerView) {
            _stickerView = [[TGLChatStickerView alloc] initWithFrame:r.photoRect];
            [self addSubview:_stickerView];
        }
        _stickerView.hidden = NO;
        [_stickerView configureForRow:r];
    } else if (_stickerView) {
        [_stickerView reset];
        _stickerView.hidden = YES;
    }
}

- (void)cancelImageFile { [_fileView reset]; }
- (void)cancelGif { [_gifView reset]; }
- (void)cancelSticker { [_stickerView reset]; }
- (void)cancelVideo { [_videoView reset]; }
- (void)cancelVoice { [_voiceView reset]; }

- (BOOL)photoCanRetry
{
    return _photoView && !_photoView.hidden && (_photoView.state == TGLPhotoStateFailed || _photoView.state == TGLPhotoStateOffline);
}

- (void)retryPhoto { if ([self photoCanRetry]) [_photoView requestSharp:YES]; }
- (void)cancelPhoto
{
    [_photoView reset];
    for (id v in _albumViews) [v reset];
}

- (BOOL)retryAlbumTile:(NSUInteger)index
{
    id v = index < [_albumViews count] ? [_albumViews objectAtIndex:index] : nil;
    if (![v isKindOfClass:[TGLChatPhotoView class]] || ([v state] != TGLPhotoStateFailed && [v state] != TGLPhotoStateOffline)) return NO;
    [v requestSharp:YES];
    return YES;
}

/* One picture or video view per tile, reused while the kind fits. */
- (void)showAlbumIfNeeded
{
    NSArray *tiles = _row.kind == TGLRowMessage ? _row.tiles : nil;
    NSUInteger i;
    if (!_albumViews) _albumViews = [[NSMutableArray alloc] init];
    for (i = 0; i < [tiles count]; i++) {
        TGLChatRow *t = [tiles objectAtIndex:i];
        Class wanted = t.hasVideo ? [TGLChatVideoView class] : [TGLChatPhotoView class];
        id v = i < [_albumViews count] ? [_albumViews objectAtIndex:i] : nil;
        if (![v isMemberOfClass:wanted]) {
            [v reset];
            [v removeFromSuperview];
            v = [[wanted alloc] initWithFrame:t.photoRect];
            if (i < [_albumViews count]) [_albumViews replaceObjectAtIndex:i withObject:v];
            else [_albumViews addObject:v];
            [self addSubview:v];
        }
        [v setHidden:NO];
        [v configureForRow:t];
    }
    for (; i < [_albumViews count]; i++) {
        [[_albumViews objectAtIndex:i] reset];
        [[_albumViews objectAtIndex:i] setHidden:YES];
    }
}

- (BOOL)canBecomeFirstResponder { return YES; }
- (BOOL)canPerformAction:(SEL)action withSender:(id)sender
{
    if (action == @selector(copy:)) return (menuMask & TGLMenuCopy) && [_menuText length] > 0;
    if (action == @selector(tglOpen:)) return (menuMask & TGLMenuOpen) != 0;
    if (action == @selector(tglSaveGif:)) return (menuMask & TGLMenuSaveGif) != 0;
    if (action == @selector(tglRemoveGif:)) return (menuMask & TGLMenuRemoveGif) != 0;
    if (action == @selector(tglPin:)) return (menuMask & TGLMenuPin) != 0;
    if (action == @selector(tglUnpin:)) return (menuMask & TGLMenuUnpin) != 0;
    if (action == @selector(tglReply:)) return (menuMask & TGLMenuReply) != 0;
    if (action == @selector(tglForward:)) return (menuMask & TGLMenuForward) != 0;
    if (action == @selector(tglEdit:)) return (menuMask & TGLMenuEdit) != 0;
    if (action == @selector(tglDelete:)) return (menuMask & TGLMenuDelete) != 0;
    if (action == @selector(tglMore:)) return (menuMask & TGLMenuMore) != 0;
    if (action == @selector(tglSeen:)) return (menuMask & TGLMenuSeen) != 0;
    if (action == @selector(tglListened:)) return (menuMask & TGLMenuListened) != 0;
    if (action == @selector(tglReadAt:)) return (menuMask & TGLMenuReadAt) != 0;
    if (action == @selector(tglReact:)) return (menuMask & TGLMenuReact) != 0;
    if (action == @selector(tglReactions:)) return (menuMask & TGLMenuReactions) != 0;
    if (action == @selector(tglRetract:)) return (menuMask & TGLMenuRetract) != 0;
    if (action == @selector(tglStopPoll:)) return (menuMask & TGLMenuStopPoll) != 0;
    return NO;
}
- (void)tglPin:(id)sender     { [menuTarget chatCellView:self menuAction:TGLChatMenuPin messageID:menuMessageID]; }
- (void)tglUnpin:(id)sender   { [menuTarget chatCellView:self menuAction:TGLChatMenuUnpin messageID:menuMessageID]; }
- (void)tglReact:(id)sender     { [menuTarget chatCellView:self menuAction:TGLChatMenuReact messageID:menuMessageID]; }
- (void)tglReactions:(id)sender { [menuTarget chatCellView:self menuAction:TGLChatMenuReactions messageID:menuMessageID]; }
- (void)tglRetract:(id)sender  { [menuTarget chatCellView:self menuAction:TGLChatMenuRetract messageID:menuMessageID]; }
- (void)tglStopPoll:(id)sender { [menuTarget chatCellView:self menuAction:TGLChatMenuStopPoll messageID:menuMessageID]; }
- (void)tglSaveGif:(id)sender   { [menuTarget chatCellView:self menuAction:TGLChatMenuSaveGif messageID:menuMessageID]; }
- (void)tglRemoveGif:(id)sender { [menuTarget chatCellView:self menuAction:TGLChatMenuRemoveGif messageID:menuMessageID]; }
- (void)tglOpen:(id)sender    { [menuTarget chatCellView:self menuAction:TGLChatMenuOpen messageID:menuMessageID]; }
- (void)tglReply:(id)sender   { [menuTarget chatCellView:self menuAction:TGLChatMenuReply messageID:menuMessageID]; }
- (void)tglForward:(id)sender { [menuTarget chatCellView:self menuAction:TGLChatMenuForward messageID:menuMessageID]; }
- (void)tglEdit:(id)sender    { [menuTarget chatCellView:self menuAction:TGLChatMenuEdit messageID:menuMessageID]; }
- (void)tglDelete:(id)sender  { [menuTarget chatCellView:self menuAction:TGLChatMenuDelete messageID:menuMessageID]; }
- (void)tglMore:(id)sender    { [menuTarget chatCellView:self menuAction:TGLChatMenuMore messageID:menuMessageID]; }
- (void)tglSeen:(id)sender     { [menuTarget chatCellView:self menuAction:TGLChatMenuSeen messageID:menuMessageID]; }
- (void)tglListened:(id)sender { [menuTarget chatCellView:self menuAction:TGLChatMenuSeen messageID:menuMessageID]; }
- (void)tglReadAt:(id)sender   { [menuTarget chatCellView:self menuAction:TGLChatMenuSeen messageID:menuMessageID]; }
- (void)copy:(id)sender
{
    if (![_menuText length]) return;
    [UIPasteboard generalPasteboard].string = _menuText;       /* plain text; the core remembers the formatting */
    [menuTarget chatCellView:self menuAction:TGLChatMenuCopied messageID:menuMessageID];
}

- (void)drawReactions:(TGLChatRow *)r
{
    NSArray *rects = r.reactionRects, *list = r.message.reactions;
    NSUInteger i;
    for (i = 0; i < [rects count] && i < [list count]; i++) {
        TGLReaction *x = [list objectAtIndex:i];
        CGRect q = [[rects objectAtIndex:i] CGRectValue];
        CGFloat ew = ceil([TGLEmojiText widthOfText:x.emoji font:TGLReactionFont()]);
        UIColor *ink = x.mine ? [UIColor whiteColor] : [TGLTheme accentColor];
        [(x.mine ? [TGLTheme accentColor] : [UIColor colorWithWhite:1 alpha:0.92]) setFill];
        [[UIBezierPath bezierPathWithRoundedRect:q cornerRadius:q.size.height / 2] fill];
        [TGLEmojiText drawText:x.emoji inRect:CGRectMake(q.origin.x + 8, q.origin.y + 3, ew + 2, 20) font:TGLReactionFont()
                         color:ink maxLines:1];
        [ink set];
        [[NSString stringWithFormat:@"%ld", (long)x.count] drawAtPoint:CGPointMake(q.origin.x + 12 + ew, q.origin.y + 4) withFont:TGLPillFont()];
    }
}

- (void)drawRect:(CGRect)rect
{
    TGLChatRow *r = _row;
    TGLMessage *m;
    if (!r) return;
    [r layoutForWidth:self.bounds.size.width];
    m = r.message;

    if (r.kind == TGLRowPill) {
        CGContextRef ctx = UIGraphicsGetCurrentContext();
        [[UIColor colorWithWhite:0.15 alpha:[TGLWallpaper pillAlpha]] setFill];
        [[UIBezierPath bezierPathWithRoundedRect:r.pillRect cornerRadius:MIN(r.pillRect.size.height / 2, 12)] fill];
        CGContextSetShadowWithColor(ctx, CGSizeMake(0, -1), 0, [UIColor colorWithWhite:0 alpha:0.35].CGColor);
        [[UIColor whiteColor] set];
        [TGLEmojiText drawText:r.text inRect:CGRectMake(r.textOrigin.x, r.textOrigin.y, r.pillRect.size.width - 2 * 10, r.pillRect.size.height - 8)
                          font:TGLPillFont() color:[UIColor whiteColor] maxLines:0 alignment:NSTextAlignmentCenter];
        return;
    }

    if (_flash) {                                     /* the original a quote was tapped for: a tint behind the whole row for a moment */
        [[UIColor colorWithRed:0.20 green:0.45 blue:0.85 alpha:0.22] setFill];
        UIRectFillUsingBlendMode(CGRectMake(0, 1, self.bounds.size.width, MAX(r.height - 2, 1)), kCGBlendModeNormal);
    }
    {
        UIImage *bubble = TGLBubbleImage(m.outgoing);
        UIColor *timeColor = m.outgoing ? [UIColor colorWithRed:0.36 green:0.58 blue:0.30 alpha:1] : [UIColor colorWithWhite:0.58 alpha:1];
        if (r.bubbleless) {
            /* round video without header, or a sticker: the picture is the whole message */
        } else if (bubble) {
            [bubble drawInRect:r.bubbleRect];
        } else {
            [(m.outgoing ? [UIColor colorWithRed:0.85 green:0.96 blue:0.76 alpha:1] : [UIColor whiteColor]) setFill];
            [[UIBezierPath bezierPathWithRoundedRect:r.bubbleRect cornerRadius:14] fill];
        }
        if (r.showSender && [m.fromName length]) {
            [TGLEmojiText drawText:m.fromName inRect:r.nameRect font:TGLNameFont() color:[TGLTheme senderColorForID:m.fromID] maxLines:1];
        }
        if (!CGRectIsEmpty(r.fwdRect)) {
            CGRect f = r.fwdRect;
            [(m.outgoing ? [UIColor colorWithRed:0.36 green:0.58 blue:0.30 alpha:1] : [UIColor colorWithWhite:0.50 alpha:1]) set];
            [NSLocalizedString(@"chat.fwd.from", nil) drawInRect:CGRectMake(f.origin.x, f.origin.y, f.size.width, 15) withFont:TGLFwdTitleFont()
                                                  lineBreakMode:NSLineBreakByTruncatingTail];
            [TGLEmojiText drawText:m.forwardName inRect:CGRectMake(f.origin.x, f.origin.y + 14, f.size.width, 16) font:TGLFwdNameFont()
                             color:(m.outgoing ? [UIColor colorWithRed:0.22 green:0.46 blue:0.18 alpha:1] : [TGLTheme accentColor]) maxLines:1];
        }
        if (!CGRectIsEmpty(r.quoteRect)) {
            CGRect q = r.quoteRect;
            BOOL ready = m.replyState == 1;
            UIColor *lineColor = m.outgoing ? [UIColor colorWithRed:0.36 green:0.62 blue:0.28 alpha:1] : [TGLTheme accentColor];
            [lineColor setFill];
            UIRectFill(CGRectMake(q.origin.x, q.origin.y + 1, kQuoteLineW, q.size.height - 2));
            if (ready)
                [TGLEmojiText drawText:[r quoteName] inRect:CGRectMake(q.origin.x + kQuoteGap + 1, q.origin.y, q.size.width - kQuoteGap - 1, 16)
                                  font:TGLQuoteNameFont() color:lineColor maxLines:1];
            [TGLEmojiText drawText:[r quoteText]
                            inRect:CGRectMake(q.origin.x + kQuoteGap + 1, q.origin.y + (ready ? 16 : 8), q.size.width - kQuoteGap - 1, 16)
                              font:TGLQuoteTextFont() color:(ready ? [UIColor colorWithWhite:0.22 alpha:1] : [UIColor colorWithWhite:0.55 alpha:1])
                          maxLines:1];
        }
        [r drawText];
        if (r.pollBubble) [r.pollBubble drawAtPoint:r.textOrigin outgoing:m.outgoing];
        if (r.hasSecret)
            TGLSecretDraw(r.photoRect, m, r.timeOnPhoto ? r.timeString : nil, r.timeOnPhoto ? r.statusImage : nil);
        if (!r.timeOnPhoto) {
            [timeColor set];
            [r.timeString drawAtPoint:r.timeOrigin withFont:TGLTimeFont()];
            if (r.statusImage) [r.statusImage drawAtPoint:r.statusOrigin];
        }
        if (!CGRectIsEmpty(r.failedRect)) [[UIImage imageNamed:@"TGLFailed"] drawInRect:r.failedRect];
        [self drawReactions:r];
    }
}

- (void)showButtonsIfNeeded
{
    if (!_row.buttonRects) {
        _botView.hidden = YES;
        return;
    }
    if (!_botView) {
        _botView = [[TGLBotButtonsView alloc] initWithFrame:self.bounds];
        _botView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    }
    [self addSubview:_botView];                   /* above the pictures */
    _botView.hidden = NO;
    [_botView configureForRow:_row target:menuTarget];
}

- (void)showThreadBarIfNeeded
{
    TGLMessage *m = [_row threadMessage];
    BOOL element = m && !_row.buttonRects;       /* the bot buttons' view already stands for the message */
    _threadBubbleElement.hidden = !element;
    if (!m) {
        _threadView.hidden = YES;
        return;
    }
    if (!_threadView) {
        _threadView = [[TGLThreadBarView alloc] initWithFrame:_row.threadRect];
        [_threadView addTarget:self action:@selector(threadTapped) forControlEvents:UIControlEventTouchUpInside];
        _threadBubbleElement = [[UIView alloc] initWithFrame:CGRectZero];
        _threadBubbleElement.userInteractionEnabled = NO;
        _threadBubbleElement.isAccessibilityElement = YES;
        [self addSubview:_threadBubbleElement];
        _threadBubbleElement.hidden = !element;
    }
    _threadBubbleElement.frame = _row.bubbleRect;
    _threadBubbleElement.accessibilityLabel = _row.accessibilityText;
    _threadView.frame = _row.threadRect;
    [self addSubview:_threadView];               /* above the pictures */
    _threadView.hidden = NO;
    [_threadView configureWithInfo:m.threadInfo boxed:_row.bubbleless];
}

- (void)threadTapped
{
    TGLMessage *m = [_row threadMessage];
    if (m) [menuTarget threadTappedInMessage:m];
}

- (BOOL)isAccessibilityElement { return NO; }
@end

#define TGL_SEL_GUTTER 34.0

/* The check circle of the selection mode: an empty ring, or a blue disc with a white tick. Our own drawing, cached. */
static UIImage *TGLSelectionImage(BOOL checked)
{
    static UIImage *images[2];
    UIImage *img = images[checked ? 1 : 0];
    CGContextRef c;
    if (img) return img;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(26, 26), NO, 0);
    c = UIGraphicsGetCurrentContext();
    if (checked) {
        [[TGLTheme accentColor] setFill];
        CGContextFillEllipseInRect(c, CGRectMake(1, 1, 24, 24));
        [[UIColor whiteColor] setStroke];
        CGContextSetLineWidth(c, 2.5);
        CGContextSetLineCap(c, kCGLineCapRound);
        CGContextSetLineJoin(c, kCGLineJoinRound);
        CGContextMoveToPoint(c, 7, 13.5); CGContextAddLineToPoint(c, 11.5, 18); CGContextAddLineToPoint(c, 19, 8.5);
        CGContextStrokePath(c);
    } else {
        [[UIColor colorWithWhite:1 alpha:0.85] setFill];
        CGContextFillEllipseInRect(c, CGRectMake(1.5, 1.5, 23, 23));
        [[UIColor colorWithWhite:0.62 alpha:1] setStroke];
        CGContextSetLineWidth(c, 1.5);
        CGContextStrokeEllipseInRect(c, CGRectMake(1.5, 1.5, 23, 23));
    }
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    images[checked ? 1 : 0] = img;
    return img;
}

@implementation TGLChatCell {
    TGLChatCellView *_chatView;
    UIImageView *_check;
    BOOL _selecting, _selected;
}
@synthesize chatView = _chatView;

+ (CGFloat)selectionGutter { return TGL_SEL_GUTTER; }

- (void)setSelecting:(BOOL)selecting selected:(BOOL)selected
{
    if (selecting == _selecting && selected == _selected) return;
    _selecting = selecting;
    _selected = selected;
    if (selecting && !_check) {
        _check = [[UIImageView alloc] initWithFrame:CGRectMake(6, 0, 26, 26)];
        _check.isAccessibilityElement = NO;
        [self.contentView addSubview:_check];
    }
    _check.hidden = !selecting;
    _check.image = TGLSelectionImage(selected);
    self.accessibilityTraits = selecting && selected ? UIAccessibilityTraitSelected : UIAccessibilityTraitNone;
    [self setNeedsLayout];
}

- (id)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)rid
{
    self = [super initWithStyle:UITableViewCellStyleDefault reuseIdentifier:rid];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.selectionStyle = UITableViewCellSelectionStyleNone;
        _chatView = [[TGLChatCellView alloc] initWithFrame:self.contentView.bounds];
        [self.contentView addSubview:_chatView];
        self.isAccessibilityElement = YES;
    }
    return self;
}

- (void)layoutSubviews
{
    CGRect b = self.contentView.bounds;
    CGFloat g = _selecting ? TGL_SEL_GUTTER : 0;
    [super layoutSubviews];
    b = self.contentView.bounds;
    _chatView.frame = CGRectMake(g, 0, MAX(b.size.width - g, 0), b.size.height);
    _check.center = CGPointMake(6 + 13, floor(b.size.height / 2));
}

- (void)setRow:(TGLChatRow *)row width:(CGFloat)width
{
    [row layoutForWidth:width];
    _chatView.row = row;
    [_chatView showPhotoIfNeeded];
    [_chatView showAlbumIfNeeded];
    [_chatView showVoiceIfNeeded];
    [_chatView showVideoIfNeeded];
    [_chatView showImageFileIfNeeded];
    [_chatView showStickerIfNeeded];
    [_chatView showGifIfNeeded];
    [_chatView showThreadBarIfNeeded];
    [_chatView showButtonsIfNeeded];
    self.accessibilityLabel = row.accessibilityText;
    self.isAccessibilityElement = row.buttonRects == nil && ![row threadMessage];   /* else the bubble and each button are their own */
}

/* A voice bubble says what a tap does now (asked when VoiceOver reads it, so it is always current). */
- (NSString *)accessibilityHint
{
    TGLChatRow *r = _chatView.row;
    TGLPeer *peer = [TGLChats sharedChats].openPeer;
    if (r.hasVideo && peer && r.message.messageID > 0) {
        NSString *k = [TGLVideoPlayer keyForPeer:peer messageID:r.message.messageID];
        if ([[TGLVideoPlayer sharedPlayer] stateForKey:k] == TGLVideoStateDownloading) return NSLocalizedString(@"a11y.video.cancel", nil);
        if ([[TGLVideoPlayer sharedPlayer] isUnplayableKey:k]) return NSLocalizedString(@"a11y.video.unplayable", nil);
        return NSLocalizedString(@"a11y.video.play", nil);
    }
    if (r.hasGif) return NSLocalizedString(@"a11y.video.play", nil);
    if (!r.hasVoice || !peer || r.message.messageID <= 0) return nil;
    return [[TGLVoicePlayer sharedPlayer] stateForKey:[TGLVoicePlayer keyForPeer:peer messageID:r.message.messageID]] == TGLVoiceStatePlaying
        ? NSLocalizedString(@"a11y.voice.pause", nil) : NSLocalizedString(@"a11y.voice.play", nil);
}

- (void)prepareForReuse
{
    [super prepareForReuse];
    [_chatView cancelPhoto];                    /* the picture of the old row must never land in the new one */
    [_chatView cancelVoice];
    [_chatView cancelVideo];
    [_chatView cancelSticker];
    [_chatView cancelGif];
    [_chatView cancelImageFile];
    _selecting = _selected = NO;
    _check.hidden = YES;
}
@end

/* ---- input bar ------------------------------------------------------------------------------------------ */

/* The microphone glyph on the Send button: our own drawing (white capsule, cradle, stem). */
static UIImage *TGLMicGlyph(void)
{
    static UIImage *img;
    CGContextRef c;
    if (img) return img;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(18, 24), NO, 0);
    c = UIGraphicsGetCurrentContext();
    [[UIColor whiteColor] setFill];
    [[UIColor whiteColor] setStroke];
    [[UIBezierPath bezierPathWithRoundedRect:CGRectMake(5.5, 1, 7, 13) cornerRadius:3.5] fill];
    CGContextSetLineWidth(c, 1.8);
    CGContextSetLineCap(c, kCGLineCapRound);
    CGContextAddArc(c, 9, 10.5, 6.2, 0, M_PI, 0);                  /* the cradle under the capsule */
    CGContextStrokePath(c);
    CGContextMoveToPoint(c, 9, 16.7); CGContextAddLineToPoint(c, 9, 21);
    CGContextMoveToPoint(c, 5.5, 21.5); CGContextAddLineToPoint(c, 12.5, 21.5);
    CGContextStrokePath(c);
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

/* The paperclip: a stroked path of our own (three nested strands), grey like the field's frame. */
static UIImage *TGLPaperclipGlyph(void)
{
    static UIImage *img;
    CGContextRef c;
    if (img) return img;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(24, 26), NO, 0);
    c = UIGraphicsGetCurrentContext();
    [[UIColor colorWithRed:0.42 green:0.47 blue:0.56 alpha:1] setStroke];
    CGContextSetLineWidth(c, 1.7);
    CGContextSetLineCap(c, kCGLineCapRound);
    CGContextSetLineJoin(c, kCGLineJoinRound);
    CGContextMoveToPoint(c, 17.25, 6);
    CGContextAddLineToPoint(c, 17.25, 17.5);
    CGContextAddArc(c, 12.5, 17.5, 4.75, 0, M_PI, 0);                 /* the outer U at the bottom */
    CGContextAddLineToPoint(c, 7.75, 5.5);
    CGContextAddArc(c, 11, 5.5, 3.25, M_PI, 2 * M_PI, 0);             /* over the top */
    CGContextAddLineToPoint(c, 14.25, 15.5);
    CGContextAddArc(c, 12.5, 15.5, 1.75, 0, M_PI, 0);                 /* the inner U */
    CGContextAddLineToPoint(c, 10.75, 8);
    CGContextStrokePath(c);
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

/* A camera: the body and the lens to the right. */
static UIImage *TGLCameraGlyph(void)
{
    UIImage *img;
    UIBezierPath *p;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(24, 22), NO, 0);
    [[UIColor whiteColor] setFill];
    [[UIBezierPath bezierPathWithRoundedRect:CGRectMake(1, 5, 15, 12) cornerRadius:2.5] fill];
    p = [UIBezierPath bezierPath];
    [p moveToPoint:CGPointMake(17, 11)];
    [p addLineToPoint:CGPointMake(23, 6)];
    [p addLineToPoint:CGPointMake(23, 16)];
    [p closePath];
    [p fill];
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

@implementation TGLMicButton {
    CGFloat _startX;
    BOOL _active;
}
@synthesize micDelegate;

- (void)touchesBegan:(NSSet *)touches withEvent:(UIEvent *)event
{
    [super touchesBegan:touches withEvent:event];
    if (_active) return;
    _active = YES;
    _startX = [[touches anyObject] locationInView:self.window].x;
    [micDelegate micButtonDidBegin:self];
}

- (void)touchesMoved:(NSSet *)touches withEvent:(UIEvent *)event
{
    [super touchesMoved:touches withEvent:event];
    if (_active) {
        CGPoint p = [[touches anyObject] locationInView:self.window];
        [micDelegate micButton:self didMoveBy:p.x - _startX at:p];
    }
}

- (void)touchesEnded:(NSSet *)touches withEvent:(UIEvent *)event
{
    [super touchesEnded:touches withEvent:event];
    if (!_active) return;
    _active = NO;
    [micDelegate micButtonDidEnd:self systemCancelled:NO];
}

- (void)touchesCancelled:(NSSet *)touches withEvent:(UIEvent *)event
{
    [super touchesCancelled:touches withEvent:event];
    if (!_active) return;
    _active = NO;
    [micDelegate micButtonDidEnd:self systemCancelled:YES];
}
@end

#define TGL_SEND_W 62.0
#define TGL_MAX_LINES 5

/* Inside the field: a sticker (a square with a curled corner), or a keyboard while the panel is open. */
static UIImage *TGLStickerGlyph(BOOL keyboard)
{
    CGContextRef c;
    UIImage *img;
    int i;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(22, 22), NO, 0);
    c = UIGraphicsGetCurrentContext();
    CGContextSetStrokeColorWithColor(c, [UIColor colorWithRed:0.42 green:0.48 blue:0.56 alpha:1].CGColor);
    CGContextSetFillColorWithColor(c, [UIColor colorWithRed:0.42 green:0.48 blue:0.56 alpha:1].CGColor);
    CGContextSetLineWidth(c, 1.5);
    CGContextSetLineJoin(c, kCGLineJoinRound);
    if (keyboard) {
        CGContextStrokeRect(c, CGRectMake(1.5, 5, 19, 12.5));
        for (i = 0; i < 4; i++) {
            CGContextFillRect(c, CGRectMake(4 + i * 4, 7.5, 2, 2));
            CGContextFillRect(c, CGRectMake(4 + i * 4, 11, 2, 2));
        }
        CGContextFillRect(c, CGRectMake(6, 14.5, 10, 1.5));
    } else {
        CGContextMoveToPoint(c, 6, 2.5);
        CGContextAddArcToPoint(c, 19.5, 2.5, 19.5, 19.5, 4);
        CGContextAddLineToPoint(c, 19.5, 12);
        CGContextAddLineToPoint(c, 12, 19.5);
        CGContextAddArcToPoint(c, 2.5, 19.5, 2.5, 2.5, 4);
        CGContextAddArcToPoint(c, 2.5, 2.5, 19.5, 2.5, 4);
        CGContextClosePath(c);
        CGContextStrokePath(c);
        CGContextMoveToPoint(c, 19.5, 12);
        CGContextAddQuadCurveToPoint(c, 12, 12, 12, 19.5);
        CGContextStrokePath(c);
    }
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

#define TGL_STICKER_W 32.0

#define TGL_CLOCK_W 30.0

/* A small clock face, drawn once. */
static UIImage *TGLClockGlyph(void)
{
    static UIImage *image;
    if (!image) {
        CGContextRef c;
        UIGraphicsBeginImageContextWithOptions(CGSizeMake(20, 20), NO, 0);
        c = UIGraphicsGetCurrentContext();
        CGContextSetRGBStrokeColor(c, 0.45, 0.50, 0.58, 1);
        CGContextSetLineWidth(c, 1.6);
        CGContextStrokeEllipseInRect(c, CGRectMake(2, 2, 16, 16));
        CGContextMoveToPoint(c, 10, 5.5);
        CGContextAddLineToPoint(c, 10, 10);
        CGContextAddLineToPoint(c, 13.5, 11.5);
        CGContextStrokePath(c);
        image = UIGraphicsGetImageFromCurrentImageContext();
        UIGraphicsEndImageContext();
    }
    return image;
}

@implementation TGLInputBar {
    UIImageView *_background, *_field;
    UITextView *_textView;
    UIButton *_sendButton;
    UILabel *_blockedLabel;
    NSString *_blockedText, *_editText;
    UIView *_editBar;
    UILabel *_editTitle, *_editPreview;
    UIButton *_cancelEdit;
    UIView *_replyBar, *_replyLine;                    /* reply panel: line, sender, one line of the original, cancel */
    TGLEmojiLabel *_replyName, *_replyText;
    UIButton *_cancelReply;
    BOOL _replying;
    TGLMicButton *_micButton;
    BOOL _micRecordsVideo;
    UIButton *_attachButton;
    BOOL _attachEnabled;
    UIView *_recView, *_recDot;
    UILabel *_recTime, *_recSlide;
    BOOL _recording;
    UIButton *_stickerButton, *_botButton;
    BOOL _stickerOpen;
    UIButton *_scheduledButton;
    BOOL _hasScheduled, _textOnly;
}
@synthesize textOnly = _textOnly;
@synthesize botButton = _botButton;
@synthesize stickerButton = _stickerButton, stickerPanelOpen = _stickerOpen;
@synthesize scheduledButton = _scheduledButton, hasScheduled = _hasScheduled;
@synthesize micRecordsVideo = _micRecordsVideo, micButton = _micButton, recording = _recording, attachButton = _attachButton, attachEnabled = _attachEnabled;
@synthesize textView = _textView, sendButton = _sendButton, blockedText = _blockedText, editText = _editText, cancelEditButton = _cancelEdit;
@synthesize cancelReplyButton = _cancelReply, replying = _replying;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        UIImage *bg = [TGLTheme stretchableImageNamed:@"TGLInputBar" caps:UIEdgeInsetsMake(4, 0, 4, 0)];
        UIImage *fi = [TGLTheme stretchableImageNamed:@"TGLInputField" caps:UIEdgeInsetsMake(15, 15, 15, 15)];
        UIImage *n = [TGLTheme stretchableImageNamed:@"TGLSendButton" caps:UIEdgeInsetsMake(0, 10, 0, 10)];
        UIImage *p = [TGLTheme stretchableImageNamed:@"TGLSendButtonPressed" caps:UIEdgeInsetsMake(0, 10, 0, 10)];
        UIImage *d = [TGLTheme stretchableImageNamed:@"TGLSendButtonDisabled" caps:UIEdgeInsetsMake(0, 10, 0, 10)];
        self.backgroundColor = [UIColor colorWithRed:0.82 green:0.85 blue:0.90 alpha:1];
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin;
        _background = [[UIImageView alloc] initWithImage:bg];
        _background.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        [self addSubview:_background];
        _field = [[UIImageView alloc] initWithImage:fi];
        [self addSubview:_field];

        _textView = [[UITextView alloc] initWithFrame:CGRectZero];
        _textView.font = [UIFont systemFontOfSize:16];
        _textView.backgroundColor = [UIColor clearColor];
        _textView.contentInset = UIEdgeInsetsMake(-4, 0, -4, 0);
        _textView.scrollEnabled = NO;
        _textView.showsHorizontalScrollIndicator = NO;
        _textView.accessibilityLabel = NSLocalizedString(@"chat.input.a11y", nil);
        [self addSubview:_textView];

        _sendButton = [UIButton buttonWithType:UIButtonTypeCustom];
        if (n) {
            [_sendButton setBackgroundImage:n forState:UIControlStateNormal];
            if (p) [_sendButton setBackgroundImage:p forState:UIControlStateHighlighted];
            if (d) [_sendButton setBackgroundImage:d forState:UIControlStateDisabled];
        } else {
            _sendButton.backgroundColor = [TGLTheme accentColor];
        }
        _sendButton.titleLabel.font = [UIFont boldSystemFontOfSize:15];
        _sendButton.titleLabel.shadowOffset = CGSizeMake(0, -1);
        _sendButton.reversesTitleShadowWhenHighlighted = NO;
        [_sendButton setTitle:NSLocalizedString(@"chat.send", nil) forState:UIControlStateNormal];
        [_sendButton setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
        [_sendButton setTitleColor:[UIColor colorWithWhite:1 alpha:0.75] forState:UIControlStateDisabled];
        [_sendButton setTitleShadowColor:[UIColor colorWithWhite:0 alpha:0.5] forState:UIControlStateNormal];
        [_sendButton setTitleShadowColor:[UIColor colorWithWhite:0 alpha:0.15] forState:UIControlStateDisabled];
        _sendButton.enabled = NO;
        [self addSubview:_sendButton];

        /* the microphone takes the place of Send while the field is empty: same look, hold to record */
        _micButton = [TGLMicButton buttonWithType:UIButtonTypeCustom];
        if (n) {
            [_micButton setBackgroundImage:n forState:UIControlStateNormal];
            if (p) [_micButton setBackgroundImage:p forState:UIControlStateHighlighted];
        } else {
            _micButton.backgroundColor = [TGLTheme accentColor];
        }
        [_micButton setImage:TGLMicGlyph() forState:UIControlStateNormal];
        _micButton.accessibilityLabel = NSLocalizedString(@"a11y.voice.record", nil);
        [self addSubview:_micButton];

        _stickerButton = [UIButton buttonWithType:UIButtonTypeCustom];
        [_stickerButton setImage:TGLStickerGlyph(NO) forState:UIControlStateNormal];
        _stickerButton.accessibilityLabel = NSLocalizedString(@"a11y.stickers", nil);
        [self addSubview:_stickerButton];
        _scheduledButton = [UIButton buttonWithType:UIButtonTypeCustom];
        [_scheduledButton setImage:TGLClockGlyph() forState:UIControlStateNormal];
        _scheduledButton.accessibilityLabel = NSLocalizedString(@"sched.title", nil);
        _scheduledButton.hidden = YES;
        [self addSubview:_scheduledButton];
        _botButton = [UIButton buttonWithType:UIButtonTypeCustom];
        _botButton.hidden = YES;
        [self addSubview:_botButton];

        _attachButton = [UIButton buttonWithType:UIButtonTypeCustom];
        [_attachButton setImage:TGLPaperclipGlyph() forState:UIControlStateNormal];
        _attachButton.accessibilityLabel = NSLocalizedString(@"a11y.photo.attach", nil);
        _attachButton.hidden = YES;
        [self addSubview:_attachButton];
        _attachEnabled = YES;

        _recView = [[UIView alloc] initWithFrame:CGRectZero];
        _recView.hidden = YES;
        _recView.userInteractionEnabled = NO;
        _recDot = [[UIView alloc] initWithFrame:CGRectMake(12, 0, 11, 11)];
        _recDot.backgroundColor = [UIColor colorWithRed:0.90 green:0.16 blue:0.14 alpha:1];
        _recDot.layer.cornerRadius = 5.5;
        _recTime = [[UILabel alloc] initWithFrame:CGRectZero];
        _recTime.backgroundColor = [UIColor clearColor];
        _recTime.font = [UIFont boldSystemFontOfSize:16];
        _recTime.textColor = [TGLTheme primaryTextColor];
        _recTime.text = @"0:00";
        _recSlide = [[UILabel alloc] initWithFrame:CGRectZero];
        _recSlide.backgroundColor = [UIColor clearColor];
        _recSlide.font = [UIFont systemFontOfSize:15];
        _recSlide.textColor = [TGLTheme secondaryTextColor];
        _recSlide.textAlignment = NSTextAlignmentRight;
        _recSlide.text = [NSString stringWithFormat:@"\u2039  %@", NSLocalizedString(@"chat.voice.slide", nil)];
        [_recView addSubview:_recDot];
        [_recView addSubview:_recTime];
        [_recView addSubview:_recSlide];
        [self addSubview:_recView];

        _editBar = [[UIView alloc] initWithFrame:CGRectZero];
        _editBar.hidden = YES;
        _editTitle = [[UILabel alloc] initWithFrame:CGRectZero];
        _editTitle.backgroundColor = [UIColor clearColor];
        _editTitle.font = [UIFont boldSystemFontOfSize:13];
        _editTitle.textColor = [TGLTheme accentColor];
        _editTitle.text = NSLocalizedString(@"chat.edit.title", nil);
        _editPreview = [[UILabel alloc] initWithFrame:CGRectZero];
        _editPreview.backgroundColor = [UIColor clearColor];
        _editPreview.font = [UIFont systemFontOfSize:13];
        _editPreview.textColor = [TGLTheme secondaryTextColor];
        _editPreview.lineBreakMode = NSLineBreakByTruncatingTail;
        _cancelEdit = [UIButton buttonWithType:UIButtonTypeCustom];
        _cancelEdit.titleLabel.font = [UIFont boldSystemFontOfSize:20];
        [_cancelEdit setTitle:@"\u2715" forState:UIControlStateNormal];            /* a cross, from the font: no image needed */
        [_cancelEdit setTitleColor:[TGLTheme secondaryTextColor] forState:UIControlStateNormal];
        _cancelEdit.accessibilityLabel = NSLocalizedString(@"a11y.edit.cancel", nil);
        [_editBar addSubview:_editTitle];
        [_editBar addSubview:_editPreview];
        [_editBar addSubview:_cancelEdit];
        [self addSubview:_editBar];

        _replyBar = [[UIView alloc] initWithFrame:CGRectZero];
        _replyBar.hidden = YES;
        _replyLine = [[UIView alloc] initWithFrame:CGRectZero];
        _replyLine.backgroundColor = [TGLTheme accentColor];
        _replyName = [[TGLEmojiLabel alloc] initWithFrame:CGRectZero];       /* names and previews may hold emoji pictures */
        _replyName.font = [UIFont boldSystemFontOfSize:13];
        _replyName.textColor = [TGLTheme accentColor];
        _replyText = [[TGLEmojiLabel alloc] initWithFrame:CGRectZero];
        _replyText.font = [UIFont systemFontOfSize:13];
        _replyText.textColor = [TGLTheme secondaryTextColor];
        _cancelReply = [UIButton buttonWithType:UIButtonTypeCustom];
        _cancelReply.titleLabel.font = [UIFont boldSystemFontOfSize:20];
        [_cancelReply setTitle:@"\u2715" forState:UIControlStateNormal];
        [_cancelReply setTitleColor:[TGLTheme secondaryTextColor] forState:UIControlStateNormal];
        _cancelReply.accessibilityLabel = NSLocalizedString(@"a11y.reply.cancel", nil);
        [_replyBar addSubview:_replyLine];
        [_replyBar addSubview:_replyName];
        [_replyBar addSubview:_replyText];
        [_replyBar addSubview:_cancelReply];
        [self addSubview:_replyBar];

        _blockedLabel = [[UILabel alloc] init];
        _blockedLabel.backgroundColor = [UIColor clearColor];
        _blockedLabel.font = [UIFont systemFontOfSize:14];
        _blockedLabel.textColor = [TGLTheme secondaryTextColor];
        _blockedLabel.shadowColor = [UIColor whiteColor];
        _blockedLabel.shadowOffset = CGSizeMake(0, 1);
        _blockedLabel.textAlignment = NSTextAlignmentCenter;
        _blockedLabel.numberOfLines = 2;
        _blockedLabel.hidden = YES;
        [self addSubview:_blockedLabel];
        [self refreshButtons];
    }
    return self;
}

- (void)setBlockedText:(NSString *)t
{
    _blockedText = [t copy];
    _blockedLabel.text = t;
    _blockedLabel.hidden = (t == nil);
    _field.hidden = _textView.hidden = (t != nil);
    _editBar.hidden = (t != nil) || _editText == nil;
    _replyBar.hidden = (t != nil) || !_replying || _editText != nil;
    if (t) [_textView resignFirstResponder];
    [self refreshButtons];
    [self setNeedsLayout];
}

#define TGL_EDIT_BAR_H 38.0

- (void)setEditText:(NSString *)t
{
    _editText = [t copy];
    _editPreview.text = t;
    _editBar.hidden = (t == nil) || _blockedText != nil;
    _replyBar.hidden = !_replying || t != nil || _blockedText != nil;          /* an edit and a reply never show together */
    [_sendButton setTitle:(t ? NSLocalizedString(@"chat.edit.save", nil) : NSLocalizedString(@"chat.send", nil)) forState:UIControlStateNormal];
    [self refreshButtons];
    [self setNeedsLayout];
}

/* Send when there is text (or an edit), else the microphone. Neither while the chat is read-only. */
- (void)refreshButtons
{
    BOOL hasText = [[_textView.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] length] > 0;
    BOOL mic = !_textOnly && !_blockedText && _editText == nil && (!hasText || _recording), attach;
    _micButton.hidden = !mic && !_recording;
    _sendButton.hidden = _blockedText != nil || mic || _recording;
    _stickerButton.hidden = _textOnly || _blockedText != nil || _editText != nil || _recording;
    _botButton.alpha = _stickerButton.hidden ? 0 : 1;            /* its own `hidden` says whether there is a bot keyboard */
    attach = _attachEnabled && !_blockedText && _editText == nil && !_recording;
    if (_attachButton.hidden == attach) {                              /* the field makes room for the paperclip, or takes it back */
        _attachButton.hidden = !attach;
        [self setNeedsLayout];
    }
}

- (void)setTextOnly:(BOOL)on
{
    _textOnly = on;
    [self refreshButtons];
    [self setNeedsLayout];
}

- (void)setAttachEnabled:(BOOL)on
{
    if (on == _attachEnabled) return;
    _attachEnabled = on;
    [self refreshButtons];
    [self setNeedsLayout];
}

- (void)setMicRecordsVideo:(BOOL)video
{
    _micRecordsVideo = video;
    [_micButton setImage:video ? TGLCameraGlyph() : TGLMicGlyph() forState:UIControlStateNormal];
    _micButton.accessibilityLabel = video ? NSLocalizedString(@"a11y.video.record", nil) : NSLocalizedString(@"a11y.voice.record", nil);
}

- (void)setRecording:(BOOL)recording
{
    if (recording == _recording) return;
    _recording = recording;
    _recView.hidden = !recording;
    _textView.hidden = recording || _blockedText != nil;
    if (recording) {
        CABasicAnimation *a = [CABasicAnimation animationWithKeyPath:@"opacity"];
        [_textView resignFirstResponder];
        _recTime.text = @"0:00";
        _recSlide.alpha = 1;
        _recSlide.transform = CGAffineTransformIdentity;
        a.fromValue = [NSNumber numberWithFloat:1];
        a.toValue = [NSNumber numberWithFloat:0.15];
        a.duration = 0.6;
        a.autoreverses = YES;
        a.repeatCount = HUGE_VALF;
        /* one core: a blinking dot has the whole screen put together again 60 times a second, and the video loses pictures */
        if (!_micRecordsVideo || TGLVideoDevice() == TGL_VDEV_A5) [_recDot.layer addAnimation:a forKey:@"blink"];
    } else {
        [_recDot.layer removeAllAnimations];
    }
    [self refreshButtons];
    [self setNeedsLayout];
}

- (void)setRecordingElapsedMs:(NSInteger)ms
{
    NSInteger t = ms / 1000;
    NSString *s = [NSString stringWithFormat:@"%ld:%02ld", (long)(t / 60), (long)(t % 60)];
    if (![s isEqualToString:_recTime.text]) _recTime.text = s;
}

/* The label follows the finger to the left and fades; the screen cancels past a threshold. */
- (void)setSlideOffset:(CGFloat)dx
{
    if (dx > 0) dx = 0;
    _recSlide.transform = CGAffineTransformMakeTranslation(dx * 0.6, 0);
    _recSlide.alpha = MAX(1 + dx / 130.0, 0.15);
}

- (void)setReplyName:(NSString *)name text:(NSString *)text
{
    _replying = name != nil || text != nil;
    _replyName.text = name ? name : @"";
    _replyText.text = text ? [text stringByReplacingOccurrencesOfString:@"\n" withString:@" "] : @"";
    _replyBar.hidden = !_replying || _editText != nil || _blockedText != nil;
    [self setNeedsLayout];
}

- (void)setStickerPanelOpen:(BOOL)open
{
    if (open == _stickerOpen) return;
    _stickerOpen = open;
    [_stickerButton setImage:TGLStickerGlyph(open) forState:UIControlStateNormal];
    _stickerButton.accessibilityLabel = open ? NSLocalizedString(@"a11y.keyboard", nil) : NSLocalizedString(@"a11y.stickers", nil);
}

/* The room the button takes inside the field (none while editing). */
- (CGFloat)stickerWidth { return (_editText == nil && !_textOnly ? TGL_STICKER_W + (_botButton.hidden ? 0 : TGL_STICKER_W) : 0) + [self clockWidth]; }

- (CGFloat)clockWidth { return _hasScheduled && _editText == nil && ![_textView.text length] ? TGL_CLOCK_W : 0; }

- (void)setHasScheduled:(BOOL)has
{
    _hasScheduled = has;
    [self setNeedsLayout];
}

/* The panel above the field: the edit bar or the reply panel (never both). */
- (CGFloat)editHeight { return (_editText || _replying) && !_blockedText ? TGL_EDIT_BAR_H : 0; }

#define TGL_ATTACH_W 36.0
- (CGFloat)attachWidth { return _attachButton.hidden ? 0 : TGL_ATTACH_W; }
- (CGFloat)fieldWidthForWidth:(CGFloat)w { return w - 8 - 8 - 6 - TGL_SEND_W - [self attachWidth]; }

- (NSInteger)lineCountForWidth:(CGFloat)w
{
    UIFont *f = _textView.font;
    CGFloat lineH = ceil(f.lineHeight);
    CGFloat tw = [self fieldWidthForWidth:w] - [self stickerWidth] - 8 - 16;           /* text view inset, then UITextView's own padding */
    CGSize s = [[_textView.text stringByAppendingString:@"x"] sizeWithFont:f constrainedToSize:CGSizeMake(MAX(tw, 40), 10000)
                                                              lineBreakMode:NSLineBreakByWordWrapping];
    NSInteger n = (NSInteger)floor(s.height / lineH + 0.5);
    return n < 1 ? 1 : n;
}

- (CGFloat)heightForWidth:(CGFloat)w
{
    NSInteger n;
    if (_blockedText) return 44;
    n = MIN(MAX([self lineCountForWidth:w], 1), TGL_MAX_LINES);
    return ceil(_textView.font.lineHeight) * n + 8 + 4 + 13 + [self editHeight];
}

- (void)layoutSubviews
{
    CGRect b = self.bounds;
    CGFloat eh = [self editHeight];
    CGFloat fw = [self fieldWidthForWidth:b.size.width], fh = b.size.height - 13 - eh, tvH = fh - 4;
    [super layoutSubviews];
    _background.frame = b;
    if (_blockedText) {
        _blockedLabel.frame = CGRectMake(12, 4, b.size.width - 24, b.size.height - 8);
        _scheduledButton.hidden = YES;
        return;
    }
    _editBar.frame = CGRectMake(0, 0, b.size.width, eh);
    _editTitle.frame = CGRectMake(14, 5, b.size.width - 60, 16);
    _editPreview.frame = CGRectMake(14, 20, b.size.width - 60, 16);
    _cancelEdit.frame = CGRectMake(b.size.width - 44, 0, 44, eh);
    _replyBar.frame = CGRectMake(0, 0, b.size.width, eh);
    _replyLine.frame = CGRectMake(10, 5, 3, eh - 8);
    _replyName.frame = CGRectMake(20, 4, b.size.width - 70, 17);
    _replyText.frame = CGRectMake(20, 20, b.size.width - 70, 17);
    _cancelReply.frame = CGRectMake(b.size.width - 44, 0, 44, eh);
    _attachButton.frame = CGRectMake(0, b.size.height - 6 - 31, TGL_ATTACH_W, 31);
    _field.frame = CGRectMake(8 + [self attachWidth], 7 + eh, fw, fh);
    _textView.frame = CGRectMake(12 + [self attachWidth], 7 + 2 + eh, fw - 8 - [self stickerWidth], tvH);
    _stickerButton.frame = CGRectMake(CGRectGetMaxX(_field.frame) - TGL_STICKER_W - 2, b.size.height - 6 - 31, TGL_STICKER_W, 31);
    _scheduledButton.hidden = [self clockWidth] == 0 || _recording;
    _scheduledButton.frame = CGRectMake(CGRectGetMinX(_stickerButton.frame) - TGL_CLOCK_W, _stickerButton.frame.origin.y, TGL_CLOCK_W, 31);
    _botButton.frame = CGRectOffset(_stickerButton.frame, -TGL_STICKER_W - [self clockWidth], 0);
    _sendButton.frame = CGRectMake(b.size.width - 8 - TGL_SEND_W, b.size.height - 6 - 29 - 1, TGL_SEND_W, 29);
    _micButton.frame = _sendButton.frame;
    _recView.frame = _field.frame;
    _recDot.frame = CGRectMake(12, floor((_recView.bounds.size.height - 11) / 2), 11, 11);
    _recTime.frame = CGRectMake(30, 0, 56, _recView.bounds.size.height);
    _recSlide.frame = CGRectMake(86, 0, MAX(_recView.bounds.size.width - 96, 40), _recView.bounds.size.height);
    _textView.scrollEnabled = [self lineCountForWidth:b.size.width] > TGL_MAX_LINES;
    if (!_textView.scrollEnabled) _textView.contentOffset = CGPointMake(0, -_textView.contentInset.top);
}

- (void)textChanged
{
    NSString *t = [_textView.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    _sendButton.enabled = [t length] > 0;
    [self refreshButtons];
    if (_hasScheduled) [self setNeedsLayout];
}
@end
