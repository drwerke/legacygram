/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLPollBubble.h. Rows: tick or percent in a left column, the option's text, a bar under it once results are shown. */
#import "TGLPollBubble.h"
#import "TGLEmojiText.h"
#import "TGLTheme.h"

static const CGFloat kLead = 36, kRowMin = 30, kRowPad = 10, kBarH = 4, kTypeH = 17, kFootH = 18, kButtonH = 32;

static UIFont *TGLPollQuestionFont(void) { return [UIFont boldSystemFontOfSize:15]; }
static UIFont *TGLPollTextFont(void) { return [UIFont systemFontOfSize:15]; }
static UIFont *TGLPollSmallFont(void) { return [UIFont systemFontOfSize:12]; }
static UIFont *TGLPollPercentFont(void) { return [UIFont boldSystemFontOfSize:13]; }

@implementation TGLPollBubble {
    CGFloat _width, _questionH, _solutionH, _optionsY, _footY, _buttonY;
    NSArray *_rows;                            /* CGRect of each option */
    NSInteger _button;                         /* TGLPollHitVote, TGLPollHitResults or TGLPollHitNone */
}
@synthesize poll = _poll, height = _height;

+ (TGLPollBubble *)bubbleWithPoll:(TGLPoll *)poll width:(CGFloat)width
{
    TGLPollBubble *b = [[TGLPollBubble alloc] init];
    CGFloat y;
    NSMutableArray *rows = [NSMutableArray arrayWithCapacity:[poll.options count]];
    b->_poll = poll;
    b->_width = width;
    b->_questionH = ceil([TGLEmojiText sizeOfText:poll.question font:TGLPollQuestionFont() constrainedToWidth:width].height);
    y = b->_questionH + 2 + kTypeH + 2;
    b->_optionsY = y;
    for (TGLPollOption *o in poll.options) {
        CGFloat h = ceil([TGLEmojiText sizeOfText:o.text font:TGLPollTextFont() constrainedToWidth:width - kLead].height) + kRowPad;
        if (poll.showsResults) h += kBarH + 3;
        h = MAX(h, kRowMin);
        [rows addObject:[NSValue valueWithCGRect:CGRectMake(0, y, width, h)]];
        y += h;
    }
    b->_rows = rows;
    if ([poll.solution length] && (poll.voted || poll.closed)) {
        b->_solutionH = ceil([TGLEmojiText sizeOfText:poll.solution font:TGLPollSmallFont() constrainedToWidth:width - 9].height);
        y += b->_solutionH + 8;
    }
    b->_footY = y + 2;
    y += 2 + kFootH;
    b->_button = poll.multiple && [poll canVote] ? TGLPollHitVote
               : poll.publicVoters && poll.showsResults && poll.total > 0 ? TGLPollHitResults : TGLPollHitNone;
    b->_buttonY = y;
    if (b->_button != TGLPollHitNone) y += kButtonH;
    b->_height = y;
    return b;
}

/* A round mark: a ring, or a disc with a tick or a cross. */
static void TGLPollMark(CGContextRef c, CGPoint at, CGFloat r, UIColor *color, int mark)
{
    CGRect q = CGRectMake(at.x - r, at.y - r, 2 * r, 2 * r);
    if (!mark) {
        [color setStroke];
        CGContextSetLineWidth(c, 1.5);
        CGContextStrokeEllipseInRect(c, CGRectInset(q, 0.75, 0.75));
        return;
    }
    [color setFill];
    CGContextFillEllipseInRect(c, q);
    [[UIColor whiteColor] setStroke];
    CGContextSetLineWidth(c, r > 8 ? 2 : 1.6);
    CGContextSetLineCap(c, kCGLineCapRound);
    if (mark > 0) {
        CGContextMoveToPoint(c, at.x - r * 0.5, at.y);
        CGContextAddLineToPoint(c, at.x - r * 0.1, at.y + r * 0.4);
        CGContextAddLineToPoint(c, at.x + r * 0.55, at.y - r * 0.35);
    } else {
        CGContextMoveToPoint(c, at.x - r * 0.4, at.y - r * 0.4); CGContextAddLineToPoint(c, at.x + r * 0.4, at.y + r * 0.4);
        CGContextMoveToPoint(c, at.x + r * 0.4, at.y - r * 0.4); CGContextAddLineToPoint(c, at.x - r * 0.4, at.y + r * 0.4);
    }
    CGContextStrokePath(c);
}

- (NSString *)footLine
{
    NSString *t = [_poll totalLine];
    if (_poll.voted && !_poll.showsResults && !_poll.closed)
        t = [NSString stringWithFormat:@"%@%@%@", t, [t length] ? @" \u00b7 " : @"", NSLocalizedString(@"poll.results.later", nil)];
    return t;
}

- (void)drawAtPoint:(CGPoint)o outgoing:(BOOL)outgoing
{
    CGContextRef c = UIGraphicsGetCurrentContext();
    UIColor *accent = outgoing ? [UIColor colorWithRed:0.30 green:0.60 blue:0.24 alpha:1] : [TGLTheme accentColor];
    UIColor *grey = outgoing ? [UIColor colorWithRed:0.36 green:0.54 blue:0.30 alpha:1] : [UIColor colorWithWhite:0.50 alpha:1];
    UIColor *green = [UIColor colorWithRed:0.24 green:0.66 blue:0.22 alpha:1], *red = [TGLTheme destructiveColor];
    unsigned ticks = TGLPollTicks(_poll.pollID);
    NSUInteger i;
    [TGLEmojiText drawText:_poll.question inRect:CGRectMake(o.x, o.y, _width, _questionH) font:TGLPollQuestionFont()
                     color:[UIColor blackColor] maxLines:0];
    [grey set];
    [[_poll typeLine] drawInRect:CGRectMake(o.x, o.y + _questionH + 2, _width, kTypeH) withFont:TGLPollSmallFont()
                   lineBreakMode:NSLineBreakByTruncatingTail];
    for (i = 0; i < [_rows count]; i++) {
        TGLPollOption *x = [_poll.options objectAtIndex:i];
        CGRect r = CGRectOffset([[_rows objectAtIndex:i] CGRectValue], o.x, o.y);
        CGFloat textH = r.size.height - kRowPad - (_poll.showsResults ? kBarH + 3 : 0);
        int mark = !_poll.quiz ? (x.chosen ? 1 : 0) : x.correct ? 1 : x.chosen ? -1 : 0;
        UIColor *ink = !_poll.quiz ? accent : x.correct ? green : red;
        [TGLEmojiText drawText:x.text inRect:CGRectMake(r.origin.x + kLead, r.origin.y + 5, _width - kLead, textH + 2)
                          font:TGLPollTextFont() color:[UIColor blackColor] maxLines:0];
        if (_poll.showsResults) {
            CGFloat barY = CGRectGetMaxY(r) - kBarH - 4, barW = MAX(floor((_width - kLead) * x.percent / 100), kBarH);
            [grey set];
            [[NSString stringWithFormat:@"%ld%%", (long)x.percent] drawInRect:CGRectMake(r.origin.x, r.origin.y + 5, kLead - 5, 17)
                    withFont:TGLPollPercentFont() lineBreakMode:NSLineBreakByClipping alignment:NSTextAlignmentRight];
            [(mark ? ink : accent) setFill];
            [[UIBezierPath bezierPathWithRoundedRect:CGRectMake(r.origin.x + kLead, barY, barW, kBarH) cornerRadius:kBarH / 2] fill];
            if (mark) TGLPollMark(c, CGPointMake(r.origin.x + kLead - 12, barY + 2), 6, ink, mark);
        } else {
            BOOL on = x.chosen || (_poll.multiple && !_poll.voted && (ticks & (1u << i)));
            TGLPollMark(c, CGPointMake(r.origin.x + 14, r.origin.y + 14), 10, on ? accent : grey, on ? 1 : 0);
        }
    }
    if (_solutionH > 0) {
        CGRect s = CGRectMake(o.x, o.y + _footY - _solutionH - 8, _width, _solutionH);
        [accent setFill];
        UIRectFill(CGRectMake(s.origin.x, s.origin.y + 1, 3, _solutionH - 2));
        [TGLEmojiText drawText:_poll.solution inRect:CGRectMake(s.origin.x + 9, s.origin.y, _width - 9, _solutionH)
                          font:TGLPollSmallFont() color:[UIColor colorWithWhite:0.25 alpha:1] maxLines:0];
    }
    [grey set];
    [[self footLine] drawInRect:CGRectMake(o.x, o.y + _footY, _width, kFootH) withFont:TGLPollSmallFont()
                  lineBreakMode:NSLineBreakByTruncatingTail];
    if (_button != TGLPollHitNone) {
        BOOL enabled = _button == TGLPollHitResults || ticks != 0;
        CGRect q = CGRectMake(o.x, o.y + _buttonY + 2, _width, kButtonH - 6);
        [(enabled ? accent : [UIColor colorWithWhite:0.6 alpha:1]) set];
        [[UIBezierPath bezierPathWithRoundedRect:CGRectInset(q, 0.5, 0.5) cornerRadius:6] stroke];
        [NSLocalizedString(_button == TGLPollHitVote ? @"poll.vote" : @"poll.view_results", nil)
              drawInRect:CGRectMake(q.origin.x, q.origin.y + 4, q.size.width, 18) withFont:TGLPollPercentFont()
           lineBreakMode:NSLineBreakByTruncatingTail alignment:NSTextAlignmentCenter];
    }
}

- (NSInteger)hitAtPoint:(CGPoint)p
{
    NSUInteger i;
    if (p.x < -6 || p.x > _width + 6) return TGLPollHitNone;
    if (_button != TGLPollHitNone && p.y >= _buttonY - 2 && p.y <= _buttonY + kButtonH + 4) return _button;
    for (i = 0; i < [_rows count]; i++) {
        CGRect r = [[_rows objectAtIndex:i] CGRectValue];
        if (p.y >= r.origin.y && p.y < CGRectGetMaxY(r)) return (NSInteger)i;
    }
    return TGLPollHitNone;
}

- (NSString *)accessibilityText
{
    NSMutableString *a = [NSMutableString stringWithFormat:@"%@, %@", [_poll typeLine], _poll.question];
    for (TGLPollOption *x in _poll.options) {
        [a appendFormat:@", %@", x.text];
        if (_poll.showsResults) [a appendFormat:@" %ld%%", (long)x.percent];
        if (x.chosen) [a appendFormat:@", %@", NSLocalizedString(@"poll.a11y.chosen", nil)];
        if (_poll.quiz && x.correct) [a appendFormat:@", %@", NSLocalizedString(@"poll.a11y.correct", nil)];
        else if (_poll.quiz && x.chosen) [a appendFormat:@", %@", NSLocalizedString(@"poll.a11y.wrong", nil)];
    }
    if ([_poll.solution length] && (_poll.voted || _poll.closed)) [a appendFormat:@", %@", _poll.solution];
    [a appendFormat:@", %@", [self footLine]];
    return a;
}
@end
