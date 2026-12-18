/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLTextLayout.m */
#import "TGLTextLayout.h"
#import <CoreText/CoreText.h>
#import "TGLEmojiText.h"

#define TGL_TEXT_SIZE 16.0
#define TGL_MAX_LINKS 24

@implementation TGLTextLayout {
    NSString *_text;
    NSString *_display;                       /* _text with each emoji picture cluster as one U+FFFC: all indexes below refer to it */
    NSMutableArray *_ranges, *_urls;          /* NSValue(NSRange), NSURL; parallel */
    CTFramesetterRef _framesetter;
    CTFrameRef _frame;
    CGFloat _frameWidth, _pathHeight, _lastLine;
    CGSize _size;
}

- (id)initWithText:(NSString *)text
{
    self = [super init];
    if (self) { _text = [text copy]; _display = [TGLEmojiText displayTextForText:_text]; }
    return self;
}

- (void)dealloc
{
    if (_frame) CFRelease(_frame);
    if (_framesetter) CFRelease(_framesetter);
}

- (void)discardFrame
{
    if (_frame) { CFRelease(_frame); _frame = NULL; }
}

/* Links are found once, when the framesetter is built. Only http and https are ever highlighted or opened. */
- (void)findLinks
{
    static NSDataDetector *detector;
    static dispatch_once_t once;
    _ranges = [NSMutableArray array];
    _urls = [NSMutableArray array];
    dispatch_once(&once, ^{ detector = [NSDataDetector dataDetectorWithTypes:NSTextCheckingTypeLink error:NULL]; });
    if (!detector || [_display length] < 4) return;
    [detector enumerateMatchesInString:_display options:0 range:NSMakeRange(0, [_display length])
                            usingBlock:^(NSTextCheckingResult *m, NSMatchingFlags f, BOOL *stop) {
        NSString *scheme = [[[m URL] scheme] lowercaseString];
        if (![scheme isEqualToString:@"http"] && ![scheme isEqualToString:@"https"]) return;
        [_ranges addObject:[NSValue valueWithRange:[m range]]];
        [_urls addObject:[m URL]];
        if ([_ranges count] >= TGL_MAX_LINKS) *stop = YES;
    }];
}

- (void)buildFramesetter
{
    CFMutableAttributedStringRef as = CFAttributedStringCreateMutable(NULL, 0);
    CFRange all;
    CTFontRef font = CTFontCreateUIFontForLanguage(kCTFontSystemFontType, TGL_TEXT_SIZE, NULL);
    CGColorRef textColor = CGColorRetain([UIColor colorWithWhite:0.08 alpha:1].CGColor);      /* outlive the UIColor */
    CGColorRef linkColor = CGColorRetain([UIColor colorWithRed:0.10 green:0.34 blue:0.74 alpha:1].CGColor);
    int32_t single = kCTUnderlineStyleSingle;
    CFNumberRef underline = CFNumberCreate(NULL, kCFNumberSInt32Type, &single);
    NSUInteger i;

    [self findLinks];
    CFAttributedStringReplaceString(as, CFRangeMake(0, 0), (__bridge CFStringRef)_display);
    all = CFRangeMake(0, CFAttributedStringGetLength(as));
    if (!font) font = CTFontCreateWithName(CFSTR("Helvetica"), TGL_TEXT_SIZE, NULL);
    CFAttributedStringSetAttribute(as, all, kCTFontAttributeName, font);
    CFAttributedStringSetAttribute(as, all, kCTForegroundColorAttributeName, textColor);
    [TGLEmojiText applyPicturesToAttributedString:(__bridge NSMutableAttributedString *)as forText:_text fontSize:TGL_TEXT_SIZE];
    for (i = 0; i < [_ranges count]; i++) {
        NSRange r = [[_ranges objectAtIndex:i] rangeValue];
        CFRange cr = CFRangeMake((CFIndex)r.location, (CFIndex)r.length);
        CFAttributedStringSetAttribute(as, cr, kCTForegroundColorAttributeName, linkColor);
        CFAttributedStringSetAttribute(as, cr, kCTUnderlineStyleAttributeName, underline);
    }
    _framesetter = CTFramesetterCreateWithAttributedString(as);
    CFRelease(underline);
    CGColorRelease(textColor);
    CGColorRelease(linkColor);
    if (font) CFRelease(font);
    CFRelease(as);
}

- (BOOL)buildFrameForWidth:(CGFloat)w
{
    CGSize fit;
    CGMutablePathRef path;
    CFArrayRef lines;
    CFIndex n;
    if (!_framesetter) [self buildFramesetter];
    if (!_framesetter) return NO;
    [self discardFrame];
    fit = CTFramesetterSuggestFrameSizeWithConstraints(_framesetter, CFRangeMake(0, 0), NULL, CGSizeMake(w, 100000), NULL);
    _size = CGSizeMake(MIN(ceil(fit.width) + 1, w), ceil(fit.height));
    _pathHeight = _size.height + 8;                  /* spare room: a path that is too short drops the last line */
    _frameWidth = w;
    path = CGPathCreateMutable();
    CGPathAddRect(path, NULL, CGRectMake(0, 0, w, _pathHeight));
    _frame = CTFramesetterCreateFrame(_framesetter, CFRangeMake(0, 0), path, NULL);
    CGPathRelease(path);
    _lastLine = 0;
    lines = _frame ? CTFrameGetLines(_frame) : NULL;
    n = lines ? CFArrayGetCount(lines) : 0;
    if (n > 0) {
        CTLineRef last = (CTLineRef)CFArrayGetValueAtIndex(lines, n - 1);
        _lastLine = (CGFloat)(CTLineGetTypographicBounds(last, NULL, NULL, NULL) - CTLineGetTrailingWhitespaceWidth(last));
        if (_lastLine < 0) _lastLine = 0;
    }
    return _frame != NULL;
}

- (CGSize)measureWithMaxWidth:(CGFloat)maxWidth lastLineWidth:(CGFloat *)lastLineWidth
{
    if (maxWidth < 20) maxWidth = 20;
    if (!_frame || _frameWidth != maxWidth) {
        if (![self buildFrameForWidth:maxWidth]) { if (lastLineWidth) *lastLineWidth = 0; return CGSizeMake(0, 20); }
    }
    if (lastLineWidth) *lastLineWidth = _lastLine;
    return _size;
}

- (void)drawAtPoint:(CGPoint)p
{
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if (!_frame && _frameWidth > 0) [self buildFrameForWidth:_frameWidth];
    if (!_frame || !ctx) return;
    CGContextSaveGState(ctx);
    CGContextTranslateCTM(ctx, p.x, p.y + _pathHeight);
    CGContextScaleCTM(ctx, 1, -1);                    /* CoreText has its origin at the bottom left */
    CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
    CTFrameDraw(_frame, ctx);
    [TGLEmojiText drawPicturesInFrame:_frame context:ctx];     /* same coordinate system as the frame */
    CGContextRestoreGState(ctx);
}

- (NSURL *)URLAtPoint:(CGPoint)p
{
    CFArrayRef lines;
    CFIndex i, n;
    CGFloat y = _pathHeight - p.y;                    /* CoreText coordinates */
    CGPoint *origins;
    NSMutableData *buf;
    NSURL *hit = nil;

    if ([_ranges count] == 0) return nil;             /* also covers "never measured" */
    if (!_frame && _frameWidth > 0) [self buildFrameForWidth:_frameWidth];
    if (!_frame) return nil;
    lines = CTFrameGetLines(_frame);
    n = CFArrayGetCount(lines);
    if (n == 0 || n > 4096) return nil;
    buf = [NSMutableData dataWithLength:sizeof(CGPoint) * (size_t)n];
    origins = (CGPoint *)[buf mutableBytes];
    CTFrameGetLineOrigins(_frame, CFRangeMake(0, 0), origins);
    for (i = 0; i < n; i++) {
        CTLineRef line = (CTLineRef)CFArrayGetValueAtIndex(lines, i);
        CGFloat asc, desc, lead, w = (CGFloat)CTLineGetTypographicBounds(line, &asc, &desc, &lead);
        if (y > origins[i].y + asc + 2 || y < origins[i].y - desc - 2) continue;
        if (p.x < origins[i].x - 4 || p.x > origins[i].x + w + 4) break;
        {
            CFIndex idx = CTLineGetStringIndexForPosition(line, CGPointMake(p.x - origins[i].x, y - origins[i].y));
            NSUInteger k;
            for (k = 0; k < [_ranges count]; k++) {
                NSRange r = [[_ranges objectAtIndex:k] rangeValue];
                if (idx >= (CFIndex)r.location && idx <= (CFIndex)(r.location + r.length)) { hit = [_urls objectAtIndex:k]; break; }
            }
        }
        break;
    }
    return hit;
}

@end
