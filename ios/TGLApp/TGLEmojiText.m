/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLEmojiText.m */
#import "TGLEmojiText.h"
#include "tgl_emoji.h"
#include <string.h>
#include <stdlib.h>

#define TGL_RUN_MAGIC 0x45544A49u
#define TGL_MAX_TEXT 16384      /* longer texts are not scanned: bounds time and memory on hostile input */
#define TGL_BATCH 128

typedef struct {
    uint32_t magic;             /* tells our delegates from any other */
    CGFloat size;
    uint16_t page;
    uint8_t cell;
} TGLPicRun;

static void picDealloc(void *ref) { free(ref); }
static CGFloat picAscent(void *ref) { return ((TGLPicRun *)ref)->size * TGL_PIC_ASC; }
static CGFloat picDescent(void *ref) { return ((TGLPicRun *)ref)->size * (1 - TGL_PIC_ASC); }
static CGFloat picWidth(void *ref) { return ((TGLPicRun *)ref)->size; }

static CTRunDelegateRef newDelegate(CGFloat size, uint16_t page, uint8_t cell)
{
    CTRunDelegateCallbacks cb;
    TGLPicRun *r = (TGLPicRun *)malloc(sizeof(TGLPicRun));
    CTRunDelegateRef d;
    if (!r) return NULL;
    r->magic = TGL_RUN_MAGIC; r->size = size; r->page = page; r->cell = cell;
    memset(&cb, 0, sizeof cb);
    cb.version = kCTRunDelegateVersion1;
    cb.dealloc = picDealloc;
    cb.getAscent = picAscent;
    cb.getDescent = picDescent;
    cb.getWidth = picWidth;
    d = CTRunDelegateCreate(&cb, r);
    if (!d) free(r);
    return d;
}

#define TGL_SLOTS 512
static NSCache *gPages;                   /* decoded atlas pages (few) */
/* Decoded cells in a direct-mapped table: a draw costs one multiply and a compare, no string keys, no allocation. A
 * collision just evicts the other cell (it is cut again from its page). Guarded by gPages. */
static UIImage *__strong gSlotImg[TGL_SLOTS];
static uint32_t gSlotKey[TGL_SLOTS];
static NSCache *gPrepared;                /* attributed strings of emoji texts drawn by drawText: (cells redraw every frame) */
static NSMutableDictionary *gGlyphs;      /* code point -> does Apple Color Emoji have it; guarded by gGlyphs */

@implementation TGLEmojiText

+ (void)initialize
{
    if (self != [TGLEmojiText class]) return;
    gPages = [[NSCache alloc] init];
    [gPages setCountLimit:3];             /* 3 pages * 640*640*4 = 5 MB at most on Retina, 1.2 MB at 1x */
    gPrepared = [[NSCache alloc] init];
    [gPrepared setCountLimit:120];
    gGlyphs = [[NSMutableDictionary alloc] init];
    [[NSNotificationCenter defaultCenter] addObserverForName:UIApplicationDidReceiveMemoryWarningNotification object:nil
                                                       queue:nil usingBlock:^(NSNotification *n) { [TGLEmojiText purgeCaches]; }];
}

+ (void)purgeCaches
{
    [gPages removeAllObjects];
    [gPrepared removeAllObjects];
    @synchronized (gPages) { int i; for (i = 0; i < TGL_SLOTS; i++) { gSlotImg[i] = nil; gSlotKey[i] = 0; } }
}

#pragma mark - system font probe

/* Does the system emoji font of this iOS version have a glyph for the code point? Asked once per code point.
 * If the font is missing (simulator without it) CoreText falls back to another font, so the name is checked. */
+ (BOOL)systemDraws:(uint32_t)cp
{
    NSNumber *key = [NSNumber numberWithUnsignedInt:cp], *hit;
    BOOL yes = NO;
    @synchronized (gGlyphs) { hit = [gGlyphs objectForKey:key]; }
    if (hit) return [hit boolValue];
    {
        CTFontRef f = CTFontCreateWithName(CFSTR("AppleColorEmoji"), 16, NULL);
        if (f) {
            CFStringRef ps = CTFontCopyPostScriptName(f);
            UniChar ch[2];
            CGGlyph g[2];
            CFIndex n = 1;
            if (cp >= 0x10000) { ch[0] = (UniChar)(0xD800 + ((cp - 0x10000) >> 10)); ch[1] = (UniChar)(0xDC00 + ((cp - 0x10000) & 0x3FF)); n = 2; }
            else ch[0] = (UniChar)cp;
            if (ps && CFStringFind(ps, CFSTR("Emoji"), 0).location != kCFNotFound) yes = CTFontGetGlyphsForCharacters(f, ch, g, n);
            if (ps) CFRelease(ps);
            CFRelease(f);
        }
    }
    @synchronized (gGlyphs) { [gGlyphs setObject:[NSNumber numberWithBool:yes] forKey:key]; }
    return yes;
}

static uint32_t firstCodePoint(const unichar *u, NSUInteger n)
{
    if (n >= 2 && u[0] >= 0xD800 && u[0] < 0xDC00 && u[1] >= 0xDC00 && u[1] < 0xE000)
        return 0x10000u + (((uint32_t)u[0] - 0xD800u) << 10) + ((uint32_t)u[1] - 0xDC00u);
    return n ? u[0] : 0;
}

#pragma mark - building

/* Indexes [from, to) of the text show at `at` onwards (advance) or all at `at` (one picture or a shortened cluster). */
static void TGLMapRun(uint32_t *map, NSUInteger from, NSUInteger to, NSUInteger at, BOOL advance)
{
    NSUInteger i;
    if (!map) return;
    for (i = from; i < to; i++) map[i] = (uint32_t)(advance ? at + (i - from) : at);
}

typedef struct { NSUInteger loc; uint16_t page; uint8_t cell; } TGLPicSlot;

/* One pass over the text. Appends the display text to `out`, and (when `slots` is given) the pictures to place.
 * Returns NO when the text has no picture (display text == text). */
+ (BOOL)buildDisplayForText:(NSString *)text into:(NSMutableString *)out slots:(NSMutableData *)slots
{
    return [self buildDisplayForText:text into:out slots:slots map:NULL];
}

/* map (optional, length of text + 1 entries): the display index of every index of the text. */
+ (BOOL)buildDisplayForText:(NSString *)text into:(NSMutableString *)out slots:(NSMutableData *)slots map:(uint32_t *)map
{
    NSUInteger n = [text length], pos = 0, base = 0;
    unichar *buf;
    BOOL any = NO;
    BOOL ascii = YES;
    NSUInteger i;
    if (map) for (i = 0; i <= n; i++) map[i] = (uint32_t)i;           /* right whenever the text is taken over as it is */
    if (n == 0 || n > TGL_MAX_TEXT) { [out appendString:text ? text : @""]; return NO; }
    buf = (unichar *)malloc(n * sizeof(unichar));
    if (!buf) { [out appendString:text]; return NO; }
    [text getCharacters:buf range:NSMakeRange(0, n)];
    for (i = 0; i < n; i++) if (buf[i] >= 0xA9) { ascii = NO; break; }     /* every emoji is above U+00A8; digits only start keycaps */
    if (ascii) { free(buf); [out appendString:text]; return NO; }
    while (base < n) {
        tgl_emoji_cluster cl[TGL_BATCH];
        int more = 0;
        size_t c, cnt = tgl_emoji_scan_utf16((const uint16_t *)(buf + base), n - base, cl, TGL_BATCH, &more);
        size_t lastEnd = 0;
        for (c = 0; c < cnt; c++) {
            NSUInteger off = base + cl[c].off, len = cl[c].len, keep = cl[c].keep;
            BOOL picture = NO;
            if (off > pos) {
                TGLMapRun(map, pos, off, [out length], YES);
                [out appendString:[text substringWithRange:NSMakeRange(pos, off - pos)]];
            }
            TGLMapRun(map, off, off + cl[c].len, [out length], NO);
            pos = off + len;
            lastEnd = cl[c].off + cl[c].len;
            switch (cl[c].cls) {
                case TGL_EMOJI_NATIVE: break;
                case TGL_EMOJI_IMAGE: picture = YES; break;
                default:   /* SIMPLIFIED: the first `keep` units, natively or as a picture */
                    picture = !(cl[c].flags & TGL_EMOJI_F_NATIVE_PREFIX);
                    break;
            }
            if (picture && (cl[c].flags & TGL_EMOJI_F_PROBE) && [self systemDraws:firstCodePoint(buf + off, len)]) {
                picture = NO;      /* this iOS has the glyph after all */
                if (cl[c].cls == TGL_EMOJI_SIMPLIFIED) len = keep;    /* keep the supported part only */
            }
            if (picture && slots && (cl[c].flags & TGL_EMOJI_F_HAS_IMAGE)) {
                TGLPicSlot s;
                s.loc = [out length]; s.page = cl[c].page; s.cell = cl[c].cell;
                [slots appendBytes:&s length:sizeof s];
                [out appendString:@"￼"];
                any = YES;
            } else if (picture) {
                [out appendString:[text substringWithRange:NSMakeRange(off, len)]];   /* no picture to draw: leave the text */
            } else {
                if (cl[c].cls == TGL_EMOJI_SIMPLIFIED && keep < len) len = keep;
                [out appendString:[text substringWithRange:NSMakeRange(off, len)]];
                if (len != cl[c].len) any = YES;                                       /* display text differs from the text */
            }
        }
        if (!more) break;
        base += lastEnd;           /* next batch starts after the last cluster handled */
    }
    TGLMapRun(map, pos, n, [out length], YES);
    if (pos < n) [out appendString:[text substringWithRange:NSMakeRange(pos, n - pos)]];
    if (map) map[n] = (uint32_t)[out length];
    free(buf);
    return any;
}

+ (BOOL)textNeedsImages:(NSString *)text
{
    NSMutableString *o = [NSMutableString string];
    NSMutableData *s = [NSMutableData data];
    [self buildDisplayForText:text into:o slots:s];
    return [s length] > 0;
}

+ (NSString *)displayTextForText:(NSString *)text indexMap:(NSMutableData *)map
{
    NSMutableString *o = [NSMutableString stringWithCapacity:[text length]];
    NSMutableData *s = [NSMutableData data];
    [map setLength:([text length] + 1) * sizeof(uint32_t)];
    if (![self buildDisplayForText:text into:o slots:s map:(uint32_t *)[map mutableBytes]]) {
        uint32_t *m = (uint32_t *)[map mutableBytes];
        NSUInteger i;
        for (i = 0; i <= [text length]; i++) m[i] = (uint32_t)i;
        return text ? text : @"";
    }
    return o;
}

+ (NSString *)displayTextForText:(NSString *)text
{
    NSMutableString *o = [NSMutableString stringWithCapacity:[text length]];
    NSMutableData *s = [NSMutableData data];
    if (![self buildDisplayForText:text into:o slots:s]) return text ? text : @"";
    return o;
}

+ (void)addDelegatesTo:(CFMutableAttributedStringRef)as slots:(NSData *)slots size:(CGFloat)size
{
    const TGLPicSlot *s = (const TGLPicSlot *)[slots bytes];
    NSUInteger i, n = [slots length] / sizeof(TGLPicSlot);
    CGFloat pic = ceil(size * TGL_PIC_SCALE);
    for (i = 0; i < n; i++) {
        CTRunDelegateRef d = newDelegate(pic, s[i].page, s[i].cell);
        if (!d) continue;
        CFAttributedStringSetAttribute(as, CFRangeMake((CFIndex)s[i].loc, 1), kCTRunDelegateAttributeName, d);
        CFRelease(d);
    }
}

+ (NSAttributedString *)attributedStringWithText:(NSString *)text font:(UIFont *)font color:(UIColor *)color
{
    NSMutableString *disp = [NSMutableString stringWithCapacity:[text length]];
    NSMutableData *slots = [NSMutableData data];
    CFMutableAttributedStringRef as = CFAttributedStringCreateMutable(NULL, 0);
    CTFontRef ct = CTFontCreateWithName((__bridge CFStringRef)[font fontName], [font pointSize], NULL);
    CFRange all;
    [self buildDisplayForText:text into:disp slots:slots];
    CFAttributedStringReplaceString(as, CFRangeMake(0, 0), (__bridge CFStringRef)disp);
    all = CFRangeMake(0, CFAttributedStringGetLength(as));
    if (ct) CFAttributedStringSetAttribute(as, all, kCTFontAttributeName, ct);
    if (color) CFAttributedStringSetAttribute(as, all, kCTForegroundColorAttributeName, [color CGColor]);
    [self addDelegatesTo:as slots:slots size:[font pointSize]];
    if (ct) CFRelease(ct);
    return (__bridge_transfer NSAttributedString *)as;
}

+ (void)applyPicturesToAttributedString:(NSMutableAttributedString *)as forText:(NSString *)text fontSize:(CGFloat)size
{
    NSMutableString *disp = [NSMutableString string];
    NSMutableData *slots = [NSMutableData data];
    [self buildDisplayForText:text into:disp slots:slots];
    if ([disp length] != [as length]) return;     /* the caller did not use displayTextForText: */
    [self addDelegatesTo:(__bridge CFMutableAttributedStringRef)as slots:slots size:size];
}

/* Text without pictures is measured by UIKit as before. */
+ (BOOL)plain:(NSString *)text
{
    NSUInteger i, n = [text length];
    NSMutableString *o;
    NSMutableData *slots;
    BOOL ascii = YES;
    if (n > TGL_MAX_TEXT) return YES;
    for (i = 0; i < n; i++) if ([text characterAtIndex:i] >= 0xA9) { ascii = NO; break; }
    if (ascii) return YES;
    o = [NSMutableString stringWithCapacity:n];
    slots = [NSMutableData data];
    [self buildDisplayForText:text into:o slots:slots];
    return [slots length] == 0 && [o isEqualToString:text];
}

+ (CGSize)sizeOfText:(NSString *)text font:(UIFont *)font constrainedToWidth:(CGFloat)width
{
    NSAttributedString *as;
    CTFramesetterRef fs;
    CGSize s;
    if ([text length] == 0) return CGSizeMake(0, ceil([font lineHeight]));
    if ([self plain:text]) {
        s = [text sizeWithFont:font constrainedToSize:CGSizeMake(width, 100000) lineBreakMode:NSLineBreakByWordWrapping];
        return CGSizeMake(ceil(s.width), ceil(s.height));
    }
    as = [self attributedStringWithText:text font:font color:nil];
    fs = CTFramesetterCreateWithAttributedString((__bridge CFAttributedStringRef)as);
    s = CTFramesetterSuggestFrameSizeWithConstraints(fs, CFRangeMake(0, 0), NULL, CGSizeMake(width, 100000), NULL);
    CFRelease(fs);
    return CGSizeMake(ceil(s.width), ceil(s.height));
}

+ (CGFloat)widthOfText:(NSString *)text font:(UIFont *)font
{
    if ([text length] == 0) return 0;
    if ([self plain:text]) return [text sizeWithFont:font].width;
    return [self sizeOfText:text font:font constrainedToWidth:100000].width;
}

#pragma mark - atlas

+ (UIImage *)atlasPage:(NSUInteger)page pixels:(int)px
{
    NSString *name = [NSString stringWithFormat:@"emoji%d_%03u", px, (unsigned)page], *key = name, *path;
    UIImage *img = [gPages objectForKey:key];
    if (img) return img;
    path = [[NSBundle mainBundle] pathForResource:name ofType:@"png"];
    if (!path) path = [[NSBundle mainBundle] pathForResource:name ofType:@"png" inDirectory:@"emoji"];
    if (!path) return nil;
    img = [UIImage imageWithContentsOfFile:path];
    if (img) [gPages setObject:img forKey:key];
    return img;
}

/* One decoded cell as its own small bitmap. Cutting a rect out of the lazily decoded PNG page would decode the
 * whole page again on every draw, which is slow on a 3GS. */
+ (UIImage *)cellImage:(uint16_t)page cell:(uint8_t)cell
{
    int px = ([[UIScreen mainScreen] scale] >= 1.5) ? 40 : 20;
    uint32_t key = ((uint32_t)px << 24) | ((uint32_t)page << 8) | cell, slot = (key * 2654435761u) >> 23;
    UIImage *hit = nil, *atlas;
    CGImageRef src, out;
    CGColorSpaceRef cs;
    CGContextRef bc;
    size_t W, H, col = cell % TGL_EMOJI_ATLAS_COLS, row = cell / TGL_EMOJI_ATLAS_COLS;
    @synchronized (gPages) { if (gSlotKey[slot] == key) hit = gSlotImg[slot]; }
    if (hit) return hit;
    atlas = [self atlasPage:page pixels:px];
    src = [atlas CGImage];
    if (!src) return nil;
    W = CGImageGetWidth(src); H = CGImageGetHeight(src);
    if (W != (size_t)px * TGL_EMOJI_ATLAS_COLS || H != (size_t)px * TGL_EMOJI_ATLAS_ROWS) return nil;   /* unexpected file */
    cs = CGColorSpaceCreateDeviceRGB();
    bc = CGBitmapContextCreate(NULL, (size_t)px, (size_t)px, 8, (size_t)px * 4, cs, kCGImageAlphaPremultipliedLast);
    CGColorSpaceRelease(cs);
    if (!bc) return nil;
    CGContextSetBlendMode(bc, kCGBlendModeCopy);
    CGContextDrawImage(bc, CGRectMake(-(CGFloat)(col * px), -(CGFloat)(H - (row + 1) * px), (CGFloat)W, (CGFloat)H), src);
    out = CGBitmapContextCreateImage(bc);
    CGContextRelease(bc);
    if (!out) return nil;
    hit = [UIImage imageWithCGImage:out scale:1 orientation:UIImageOrientationUp];
    CGImageRelease(out);
    if (hit) @synchronized (gPages) { gSlotImg[slot] = hit; gSlotKey[slot] = key; }
    return hit;
}

#pragma mark - drawing

+ (void)drawPicturesInLine:(CTLineRef)line origin:(CGPoint)o context:(CGContextRef)ctx
{
    CFArrayRef runs = CTLineGetGlyphRuns(line);
    CFIndex i, n = runs ? CFArrayGetCount(runs) : 0;
    for (i = 0; i < n; i++) {
        CTRunRef run = (CTRunRef)CFArrayGetValueAtIndex(runs, i);
        CFDictionaryRef attrs = CTRunGetAttributes(run);
        CTRunDelegateRef d = attrs ? (CTRunDelegateRef)CFDictionaryGetValue(attrs, kCTRunDelegateAttributeName) : NULL;
        TGLPicRun *r = d ? (TGLPicRun *)CTRunDelegateGetRefCon(d) : NULL;
        CGPoint p;
        UIImage *img;
        if (!r || r->magic != TGL_RUN_MAGIC || CTRunGetGlyphCount(run) < 1) continue;
        CTRunGetPositions(run, CFRangeMake(0, 1), &p);
        img = [self cellImage:r->page cell:r->cell];
        if (!img) continue;
        CGContextDrawImage(ctx, CGRectMake(o.x + p.x, o.y + p.y - r->size * (1 - TGL_PIC_ASC), r->size, r->size), [img CGImage]);
    }
}

+ (void)drawPicturesInFrame:(CTFrameRef)frame context:(CGContextRef)ctx
{
    CFArrayRef lines;
    CFIndex i, n;
    CGPoint *origins;
    if (!frame || !ctx) return;
    lines = CTFrameGetLines(frame);
    n = CFArrayGetCount(lines);
    if (n == 0 || n > 4096) return;
    origins = (CGPoint *)malloc(sizeof(CGPoint) * (size_t)n);
    if (!origins) return;
    CTFrameGetLineOrigins(frame, CFRangeMake(0, 0), origins);
    CGContextSaveGState(ctx);
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
    for (i = 0; i < n; i++) [self drawPicturesInLine:(CTLineRef)CFArrayGetValueAtIndex(lines, i) origin:origins[i] context:ctx];
    CGContextRestoreGState(ctx);
    free(origins);
}

+ (void)drawText:(NSString *)text inRect:(CGRect)rect font:(UIFont *)font color:(UIColor *)color maxLines:(NSUInteger)maxLines
{
    [self drawText:text inRect:rect font:font color:color maxLines:maxLines alignment:NSTextAlignmentLeft];
}

+ (void)drawText:(NSString *)text inRect:(CGRect)rect font:(UIFont *)font color:(UIColor *)color maxLines:(NSUInteger)maxLines
       alignment:(NSTextAlignment)alignment
{
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    NSAttributedString *as;
    CTTypesetterRef ts;
    CFIndex start = 0, len;
    CGFloat pitch = ceil([font lineHeight]), y = 0, w = rect.size.width;
    NSUInteger i;
    CFAttributedStringRef token = NULL;
    if (!ctx || w < 1 || rect.size.height < 1 || [text length] == 0) return;
    if ([self plain:text]) {
        CGFloat h = maxLines ? MIN(rect.size.height, maxLines * ceil([font lineHeight])) : rect.size.height;
        if (color) [color set];
        [text drawInRect:CGRectMake(rect.origin.x, rect.origin.y, w, h) withFont:font
           lineBreakMode:(maxLines == 1 ? NSLineBreakByTruncatingTail : NSLineBreakByWordWrapping) alignment:alignment];
        return;
    }
    {
        const CGFloat *cc = color ? CGColorGetComponents([color CGColor]) : NULL;
        size_t nc = color ? CGColorGetNumberOfComponents([color CGColor]) : 0;
        NSString *ck = [NSString stringWithFormat:@"%@|%.1f|%.2f,%.2f,%.2f,%.2f|%@", [font fontName], [font pointSize],
                        nc > 0 ? cc[0] : 0, nc > 1 ? cc[1] : 0, nc > 2 ? cc[2] : 0, nc > 3 ? cc[3] : 0, text];
        as = [gPrepared objectForKey:ck];
        if (!as) { as = [self attributedStringWithText:text font:font color:color]; [gPrepared setObject:as forKey:ck]; }
    }
    len = (CFIndex)[as length];
    ts = CTTypesetterCreateWithAttributedString((__bridge CFAttributedStringRef)as);
    if (!ts) return;
    CGContextSaveGState(ctx);
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
    for (i = 0; start < len; i++) {
        CFIndex count = CTTypesetterSuggestLineBreak(ts, start, w);
        BOOL last = (maxLines && i + 1 >= maxLines) || (y + 2 * pitch > rect.size.height + 0.5);
        CTLineRef line, shown;
        if (count < 1) break;
        if (last && start + count < len) {
            /* the line that ends the text: take all that is left and cut it with an ellipsis */
            CTLineRef rest = CTTypesetterCreateLine(ts, CFRangeMake(start, len - start)), tok;
            if (!token) {
                CFStringRef e = CFSTR("…");
                CTFontRef ct = CTFontCreateWithName((__bridge CFStringRef)[font fontName], [font pointSize], NULL);
                CFMutableDictionaryRef d = CFDictionaryCreateMutable(NULL, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
                if (ct) CFDictionarySetValue(d, kCTFontAttributeName, ct);
                if (color) CFDictionarySetValue(d, kCTForegroundColorAttributeName, [color CGColor]);
                token = CFAttributedStringCreate(NULL, e, d);
                CFRelease(d);
                if (ct) CFRelease(ct);
            }
            tok = CTLineCreateWithAttributedString(token);
            line = CTLineCreateTruncatedLine(rest, w, kCTLineTruncationEnd, tok);
            if (!line) line = (CTLineRef)CFRetain(rest);
            CFRelease(tok);
            CFRelease(rest);
        } else {
            line = CTTypesetterCreateLine(ts, CFRangeMake(start, count));
        }
        shown = line;
        CGContextSaveGState(ctx);
        CGContextTranslateCTM(ctx, rect.origin.x + CTLineGetPenOffsetForFlush(shown, alignment == NSTextAlignmentCenter ? 0.5 : (alignment == NSTextAlignmentRight ? 1.0 : 0.0), w),
                              rect.origin.y + y + [font ascender]);   /* baseline, UIKit coordinates */
        CGContextScaleCTM(ctx, 1, -1);                                                    /* CoreText is y up */
        CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
        CGContextSetTextPosition(ctx, 0, 0);
        CTLineDraw(shown, ctx);
        [self drawPicturesInLine:shown origin:CGPointZero context:ctx];
        CGContextRestoreGState(ctx);
        CFRelease(line);
        start += count;
        y += pitch;
        if (last || y + pitch > rect.size.height + 0.5) break;
    }
    CGContextRestoreGState(ctx);
    if (token) CFRelease(token);
    CFRelease(ts);
}

@end

@implementation TGLEmojiLabel
@synthesize text = _text, font = _font, textColor = _textColor, shadowColor = _shadowColor, textAlignment = _textAlignment,
    numberOfLines = _numberOfLines, shadowOffset = _shadowOffset;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor clearColor]; self.opaque = NO; self.userInteractionEnabled = NO;
        self.contentMode = UIViewContentModeRedraw;
        _numberOfLines = 1;
        self.isAccessibilityElement = YES;      /* a UILabel is read by VoiceOver, so this must be too */
    }
    return self;
}

- (void)setText:(NSString *)t { if (t == _text || [t isEqualToString:_text]) return; _text = [t copy]; self.accessibilityLabel = _text; [self setNeedsDisplay]; }
- (void)setFont:(UIFont *)f { _font = f; [self setNeedsDisplay]; }
- (void)setTextColor:(UIColor *)c { _textColor = c; [self setNeedsDisplay]; }
- (void)setNumberOfLines:(NSInteger)n { _numberOfLines = n; [self setNeedsDisplay]; }
- (void)setTextAlignment:(NSTextAlignment)a { _textAlignment = a; [self setNeedsDisplay]; }

- (void)drawRect:(CGRect)rect
{
    CGRect b = self.bounds;
    UIFont *f = _font ? _font : [UIFont systemFontOfSize:17];
    CGFloat lh = ceil([f lineHeight]), h = lh;
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    if ([_text length] == 0) return;
    if (_numberOfLines != 1) {
        h = [TGLEmojiText sizeOfText:_text font:f constrainedToWidth:b.size.width].height;
        if (_numberOfLines > 1) h = MIN(h, _numberOfLines * lh);
    }
    h = MIN(h, b.size.height);
    CGContextSaveGState(ctx);
    if (_shadowColor) CGContextSetShadowWithColor(ctx, _shadowOffset, 0, [_shadowColor CGColor]);
    [TGLEmojiText drawText:_text inRect:CGRectMake(0, floor((b.size.height - h) / 2), b.size.width, h) font:f
                     color:_textColor ? _textColor : [UIColor blackColor] maxLines:(NSUInteger)MAX(_numberOfLines, 0) alignment:_textAlignment];
    CGContextRestoreGState(ctx);
}
@end
