/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLTextLayout.m */
#import "TGLTextLayout.h"
#import <CoreText/CoreText.h>
#import "TGLEmojiText.h"
#import "TGLRich.h"

#define TGL_TEXT_SIZE 16.0
#define TGL_MAX_LINKS 24
#define TGL_QUOTE_INDENT 9.0

enum { kBold = 1, kItalic = 2, kUnderline = 4, kStrike = 8, kCode = 16, kQuote = 32, kSpoiler = 64, kLink = 128 };

@implementation TGLTextHit
@synthesize kind, url, string, userID, confirm;
@end

/* An address as it may be opened: only web, mail and telephone. */
static NSURL *TGLSafeURL(NSString *s)
{
    NSUInteger colon, mark;
    NSURL *u;
    NSString *scheme;
    s = [s stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (![s length] || [s length] > 2048) return nil;
    colon = [s rangeOfString:@":"].location;
    mark = [s rangeOfCharacterFromSet:[NSCharacterSet characterSetWithCharactersInString:@"./?#"]].location;
    if (colon == NSNotFound || colon > mark) s = [@"http://" stringByAppendingString:s];      /* "example.com/a": no scheme given */
    u = [NSURL URLWithString:s];
    if (!u) u = [NSURL URLWithString:[s stringByAddingPercentEscapesUsingEncoding:NSUTF8StringEncoding]];
    scheme = [[u scheme] lowercaseString];
    if (!([scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"] || [scheme isEqualToString:@"mailto"] ||
          [scheme isEqualToString:@"tel"])) return nil;
    return u;
}

/* Is the visible text really the address? Anything outside plain ASCII (look-alike letters, direction marks) is not trusted. */
static BOOL TGLShowsItself(NSString *visible, NSURL *u)
{
    NSString *a = [u absoluteString], *v = visible;
    NSUInteger i;
    for (i = 0; i < [v length]; i++) if ([v characterAtIndex:i] < 0x21 || [v characterAtIndex:i] > 0x7E) return NO;
    if ([[[u scheme] lowercaseString] isEqualToString:@"tel"]) return NO;           /* dialling is always confirmed */
    for (NSString *p in [NSArray arrayWithObjects:@"", @"http://", @"mailto:", nil]) {
        NSString *w = [p stringByAppendingString:v];
        if ([a isEqualToString:w] || [a isEqualToString:[w stringByAppendingString:@"/"]]) return YES;
    }
    return NO;
}

@implementation TGLTextLayout {
    NSString *_text;
    NSString *_display;                       /* _text with each emoji picture cluster as one U+FFFC: all indexes below refer to it */
    NSArray *_entities;
    NSMutableArray *_ranges, *_hits;          /* NSValue(NSRange), TGLTextHit; parallel */
    NSMutableData *_map;                      /* text index -> display index; only with entities */
    NSMutableData *_flags;                    /* one byte per display character; only with entities */
    CTFramesetterRef _framesetter;
    CTFrameRef _frame;
    CGFloat _frameWidth, _pathHeight, _lastLine;
    CGSize _size;
    BOOL _revealed, _indented, _linksFound;
}
@synthesize revealed = _revealed;

- (id)initWithText:(NSString *)text entities:(NSArray *)entities
{
    self = [super init];
    if (self) {
        _text = [text copy];
        _entities = [entities count] ? [entities copy] : nil;
        if (_entities) {
            _map = [[NSMutableData alloc] init];
            _display = [TGLEmojiText displayTextForText:_text indexMap:_map];
        } else {
            _display = [TGLEmojiText displayTextForText:_text];
        }
    }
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

- (NSRange)displayRange:(NSRange)r
{
    const uint32_t *map = (const uint32_t *)[_map bytes];
    NSUInteger n = [_text length], a, b;
    if (r.location >= n) return NSMakeRange(0, 0);
    a = map[r.location];
    b = map[MIN(NSMaxRange(r), n)];
    if (b <= a) b = a + 1;                          /* inside one picture */
    b = MIN(b, [_display length]);
    return NSMakeRange(a, b > a ? b - a : 0);
}

- (void)addHit:(TGLTextHit *)h range:(NSRange)r
{
    [_ranges addObject:[NSValue valueWithRange:r]];
    [_hits addObject:h];
}

/* Formatting flags and tap targets, once. */
- (void)prepare
{
    static NSDataDetector *detector;
    static dispatch_once_t once;
    uint8_t *flags = NULL;
    if (_linksFound) return;
    _linksFound = YES;
    _ranges = [NSMutableArray array];
    _hits = [NSMutableArray array];
    if (_entities) {
        _flags = [[NSMutableData alloc] initWithLength:[_display length] + 1];
        flags = (uint8_t *)[_flags mutableBytes];
    }
    for (TGLEntity *e in _entities) {
        NSRange r = [self displayRange:e.range], source = e.range;
        NSString *visible;
        TGLTextHit *h = nil;
        uint8_t f = 0;
        NSUInteger i;
        if (!r.length || NSMaxRange(source) > [_text length]) continue;
        visible = [_text substringWithRange:source];
        switch (e.type) {
        case TGL_FMT_BOLD:      f = kBold; break;
        case TGL_FMT_ITALIC:    f = kItalic; break;
        case TGL_FMT_UNDERLINE: f = kUnderline; break;
        case TGL_FMT_STRIKE:    f = kStrike; break;
        case TGL_FMT_QUOTE:     f = kQuote; break;
        case TGL_FMT_SPOILER:   f = kSpoiler; h = [[TGLTextHit alloc] init]; h.kind = TGLHitSpoiler; break;
        case TGL_FMT_CODE:
        case TGL_FMT_PRE:       f = kCode; h = [[TGLTextHit alloc] init]; h.kind = TGLHitCode; h.string = visible; break;
        case TGL_FMT_HASHTAG:   f = kLink; break;
        case TGL_FMT_MENTION:
            f = kLink;
            h = [[TGLTextHit alloc] init]; h.kind = TGLHitMention;
            h.string = [visible hasPrefix:@"@"] ? [visible substringFromIndex:1] : visible;
            break;
        case TGL_FMT_MENTION_NAME:
            f = kLink; h = [[TGLTextHit alloc] init]; h.kind = TGLHitUser; h.userID = e.userID;
            break;
        case TGL_FMT_TEXT_URL:
        case TGL_FMT_URL:
        case TGL_FMT_EMAIL:
        case TGL_FMT_PHONE: {
            NSString *address = e.type == TGL_FMT_TEXT_URL ? e.string : visible;
            NSURL *u;
            if (e.type == TGL_FMT_EMAIL) address = [@"mailto:" stringByAppendingString:visible];
            if (e.type == TGL_FMT_PHONE) {
                NSMutableString *digits = [NSMutableString stringWithString:@"tel:"];
                for (i = 0; i < [visible length]; i++) {
                    unichar c = [visible characterAtIndex:i];
                    if ((c >= '0' && c <= '9') || c == '+') [digits appendFormat:@"%C", c];
                }
                address = digits;
            }
            u = TGLSafeURL(address);
            if (u) {
                f = kLink;
                h = [[TGLTextHit alloc] init]; h.kind = TGLHitLink; h.url = u;
                h.confirm = !TGLShowsItself(visible, u);
            }
            break;
        }
        default: break;
        }
        for (i = r.location; flags && f && i < NSMaxRange(r); i++) flags[i] |= f;
        if (h) [self addHit:h range:r];
    }
    /* Addresses the server did not mark (a message still being sent): found as before. */
    dispatch_once(&once, ^{ detector = [NSDataDetector dataDetectorWithTypes:NSTextCheckingTypeLink error:NULL]; });
    if (!detector || [_display length] < 4) return;
    [detector enumerateMatchesInString:_display options:0 range:NSMakeRange(0, [_display length])
                            usingBlock:^(NSTextCheckingResult *m, NSMatchingFlags mf, BOOL *stop) {
        NSString *scheme = [[[m URL] scheme] lowercaseString];
        NSRange r = [m range];
        TGLTextHit *h;
        NSUInteger i;
        if (![scheme isEqualToString:@"http"] && ![scheme isEqualToString:@"https"]) return;
        for (NSValue *v in _ranges) if (NSIntersectionRange([v rangeValue], r).length) return;
        for (i = r.location; flags && i < NSMaxRange(r); i++) if (flags[i] & (kLink | kCode)) return;
        h = [[TGLTextHit alloc] init];
        h.kind = TGLHitLink;
        h.url = [m URL];
        h.confirm = !TGLShowsItself([_display substringWithRange:r], [m URL]);
        [self addHit:h range:r];
        if ([_ranges count] >= TGL_MAX_LINKS * 4) *stop = YES;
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
    NSUInteger i, n = [_display length];

    [self prepare];
    CFAttributedStringReplaceString(as, CFRangeMake(0, 0), (__bridge CFStringRef)_display);
    all = CFRangeMake(0, CFAttributedStringGetLength(as));
    if (!font) font = CTFontCreateWithName(CFSTR("Helvetica"), TGL_TEXT_SIZE, NULL);
    CFAttributedStringSetAttribute(as, all, kCTFontAttributeName, font);
    CFAttributedStringSetAttribute(as, all, kCTForegroundColorAttributeName, textColor);
    [TGLEmojiText applyPicturesToAttributedString:(__bridge NSMutableAttributedString *)as forText:_text fontSize:TGL_TEXT_SIZE];
    _indented = NO;
    if (_flags) {
        const uint8_t *flags = (const uint8_t *)[_flags bytes];
        NSUInteger a = 0;
        while (a < n) {
            NSUInteger b = a + 1;
            uint8_t f = flags[a];
            CFRange cr;
            while (b < n && flags[b] == f) b++;
            cr = CFRangeMake((CFIndex)a, (CFIndex)(b - a));
            if (f & (kCode | kBold | kItalic)) {
                CTFontRef other;
                if (f & kCode) other = CTFontCreateWithName((f & kBold) ? CFSTR("Courier-Bold") : CFSTR("Courier"), TGL_TEXT_SIZE, NULL);
                else if (f & kItalic)
                    other = CTFontCreateWithName((f & kBold) ? CFSTR("Helvetica-BoldOblique") : CFSTR("Helvetica-Oblique"), TGL_TEXT_SIZE, NULL);
                else other = CTFontCreateUIFontForLanguage(kCTFontEmphasizedSystemFontType, TGL_TEXT_SIZE, NULL);
                if (other) {
                    CFAttributedStringSetAttribute(as, cr, kCTFontAttributeName, other);
                    CFRelease(other);
                }
            }
            if (f & kLink) CFAttributedStringSetAttribute(as, cr, kCTForegroundColorAttributeName, linkColor);
            if (f & (kLink | kUnderline)) CFAttributedStringSetAttribute(as, cr, kCTUnderlineStyleAttributeName, underline);
            a = b;
        }
        /* a quote that is a paragraph of its own is set in, beside its bar */
        for (TGLEntity *e in _entities) {
            NSRange r;
            CGFloat indent = TGL_QUOTE_INDENT;
            CTParagraphStyleSetting set[2];
            CTParagraphStyleRef ps;
            if (e.type != TGL_FMT_QUOTE) continue;
            r = [self displayRange:e.range];
            if (!r.length || (r.location && [_display characterAtIndex:r.location - 1] != '\n')) continue;
            set[0].spec = kCTParagraphStyleSpecifierFirstLineHeadIndent;
            set[1].spec = kCTParagraphStyleSpecifierHeadIndent;
            set[0].valueSize = set[1].valueSize = sizeof indent;
            set[0].value = set[1].value = &indent;
            ps = CTParagraphStyleCreate(set, 2);
            CFAttributedStringSetAttribute(as, CFRangeMake((CFIndex)r.location, (CFIndex)r.length), kCTParagraphStyleAttributeName, ps);
            CFRelease(ps);
            _indented = YES;
        }
    }
    for (i = 0; i < [_ranges count]; i++) {
        NSRange r;
        CFRange cr;
        if (((TGLTextHit *)[_hits objectAtIndex:i]).kind != TGLHitLink) continue;
        r = [[_ranges objectAtIndex:i] rangeValue];
        cr = CFRangeMake((CFIndex)r.location, (CFIndex)r.length);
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
    _size = CGSizeMake(MIN(ceil(fit.width) + 1 + (_indented ? TGL_QUOTE_INDENT : 0), w), ceil(fit.height));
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

/* Calls block with the rectangle (CoreText coordinates) of every line piece of a display range. */
- (void)enumerateRects:(NSRange)r block:(void (^)(CGRect rect))block
{
    CFArrayRef lines = CTFrameGetLines(_frame);
    CFIndex i, n = CFArrayGetCount(lines);
    for (i = 0; i < n; i++) {
        CTLineRef line = (CTLineRef)CFArrayGetValueAtIndex(lines, i);
        CFRange lr = CTLineGetStringRange(line);
        NSRange x = NSIntersectionRange(r, NSMakeRange((NSUInteger)lr.location, (NSUInteger)lr.length));
        CGPoint o;
        CGFloat asc, desc, lead, a, b;
        if (!x.length) continue;
        CTFrameGetLineOrigins(_frame, CFRangeMake(i, 1), &o);
        CTLineGetTypographicBounds(line, &asc, &desc, &lead);
        a = CTLineGetOffsetForStringIndex(line, (CFIndex)x.location, NULL);
        b = CTLineGetOffsetForStringIndex(line, (CFIndex)NSMaxRange(x), NULL);
        block(CGRectMake(o.x + MIN(a, b), o.y - desc, ABS(b - a), asc + desc));
    }
}

/* What lies under the glyphs (behind = YES) or over them. */
- (void)decorate:(CGContextRef)ctx behind:(BOOL)behind
{
    CGFloat width = _frameWidth;
    for (TGLEntity *e in _entities) {
        NSRange r = [self displayRange:e.range];
        if (!r.length) continue;
        if (behind && (e.type == TGL_FMT_CODE || e.type == TGL_FMT_PRE)) {
            CGContextSetFillColorWithColor(ctx, [UIColor colorWithWhite:0 alpha:0.07].CGColor);
            [self enumerateRects:r block:^(CGRect q) { CGContextFillRect(ctx, q); }];
        } else if (behind && e.type == TGL_FMT_QUOTE) {
            __block CGRect all = CGRectNull;
            [self enumerateRects:r block:^(CGRect q) { all = CGRectUnion(all, q); }];
            if (CGRectIsNull(all)) continue;
            CGContextSetFillColorWithColor(ctx, [UIColor colorWithRed:0.10 green:0.34 blue:0.74 alpha:0.08].CGColor);
            CGContextFillRect(ctx, CGRectMake(0, all.origin.y, width, all.size.height));
            CGContextSetFillColorWithColor(ctx, [UIColor colorWithRed:0.10 green:0.34 blue:0.74 alpha:0.8].CGColor);
            CGContextFillRect(ctx, CGRectMake(0, all.origin.y, 3, all.size.height));
        } else if (!behind && e.type == TGL_FMT_STRIKE) {
            CGContextSetFillColorWithColor(ctx, [UIColor colorWithWhite:0.08 alpha:1].CGColor);
            [self enumerateRects:r block:^(CGRect q) { CGContextFillRect(ctx, CGRectMake(q.origin.x, q.origin.y + floor(q.size.height * 0.45), q.size.width, 1)); }];
        }
    }
    if (behind || _revealed) return;
    for (TGLEntity *e in _entities) {                  /* the covers go on top of everything */
        if (e.type != TGL_FMT_SPOILER) continue;
        CGContextSetFillColorWithColor(ctx, [UIColor colorWithWhite:0.62 alpha:1].CGColor);
        [self enumerateRects:[self displayRange:e.range] block:^(CGRect q) { CGContextFillRect(ctx, CGRectInset(q, -1, 1)); }];
    }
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
    if (_entities) [self decorate:ctx behind:YES];
    CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
    CTFrameDraw(_frame, ctx);
    [TGLEmojiText drawPicturesInFrame:_frame context:ctx];     /* same coordinate system as the frame */
    if (_entities) [self decorate:ctx behind:NO];
    CGContextRestoreGState(ctx);
}

- (TGLTextHit *)hitAtPoint:(CGPoint)p
{
    CFArrayRef lines;
    CFIndex i, n;
    CGFloat y = _pathHeight - p.y;                    /* CoreText coordinates */
    CGPoint o;
    TGLTextHit *hit = nil;

    if ([_ranges count] == 0) return nil;             /* also covers "never measured" */
    if (!_frame && _frameWidth > 0) [self buildFrameForWidth:_frameWidth];
    if (!_frame) return nil;
    lines = CTFrameGetLines(_frame);
    n = CFArrayGetCount(lines);
    for (i = 0; i < n && i < 4096; i++) {
        CTLineRef line = (CTLineRef)CFArrayGetValueAtIndex(lines, i);
        CGFloat asc, desc, lead, w = (CGFloat)CTLineGetTypographicBounds(line, &asc, &desc, &lead);
        CTFrameGetLineOrigins(_frame, CFRangeMake(i, 1), &o);
        if (y > o.y + asc + 2 || y < o.y - desc - 2) continue;
        if (p.x < o.x - 4 || p.x > o.x + w + 4) break;
        {
            CFIndex idx = CTLineGetStringIndexForPosition(line, CGPointMake(p.x - o.x, y - o.y));
            NSUInteger k;
            if (idx > 0 && CTLineGetOffsetForStringIndex(line, idx, NULL) > p.x - o.x) idx--;     /* the character, not the caret */
            for (k = 0; k < [_ranges count]; k++) {
                NSRange r = [[_ranges objectAtIndex:k] rangeValue];
                TGLTextHit *h = [_hits objectAtIndex:k];
                if (idx < (CFIndex)r.location || idx > (CFIndex)NSMaxRange(r)) continue;
                if (h.kind == TGLHitSpoiler) {
                    if (!_revealed) return h;          /* nothing under a cover can be tapped */
                    continue;
                }
                if (!hit || hit.kind == TGLHitCode) hit = h;
            }
        }
        break;
    }
    return hit;
}

@end
