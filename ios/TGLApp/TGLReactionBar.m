/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLReactionBar.h. */
#import "TGLReactionBar.h"
#import <QuartzCore/QuartzCore.h>
#import "TGLEmojiText.h"
#import "TGLRich.h"

#define kCell 40.0
#define kBarH 46.0

@implementation TGLReactionBar {
    UIView *_panel;
    UIScrollView *_scroll;
    UIActivityIndicatorView *_spinner;
    NSArray *_emoji;
    void (^_pick)(NSString *);
}

- (id)initInView:(UIView *)host anchor:(CGRect)anchor pick:(void (^)(NSString *))pick
{
    self = [super initWithFrame:host.bounds];
    if (self) {
        CGFloat w = MIN(host.bounds.size.width - 16, 300), y = CGRectGetMinY(anchor) - kBarH - 4;
        if (y < 4) y = MIN(CGRectGetMaxY(anchor) + 4, host.bounds.size.height - kBarH - 4);
        _pick = [pick copy];
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        _panel = [[UIView alloc] initWithFrame:CGRectMake(floor((host.bounds.size.width - w) / 2), MAX(y, 4), w, kBarH)];
        _panel.backgroundColor = [UIColor colorWithWhite:0.12 alpha:0.92];
        _panel.layer.cornerRadius = kBarH / 2;
        _panel.clipsToBounds = YES;
        _scroll = [[UIScrollView alloc] initWithFrame:CGRectInset(_panel.bounds, 8, 3)];
        _scroll.showsHorizontalScrollIndicator = NO;
        [_panel addSubview:_scroll];
        _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
        _spinner.center = CGPointMake(floor(w / 2), floor(kBarH / 2));
        [_spinner startAnimating];
        [_panel addSubview:_spinner];
        [self addSubview:_panel];
        [host addSubview:self];
    }
    return self;
}

- (void)setEmoji:(NSArray *)emoji note:(NSString *)note
{
    NSUInteger i;
    if (!emoji) return;
    if ([emoji isEqualToArray:_emoji ? _emoji : [NSArray array]] && [emoji count]) return;      /* keep the scroll position */
    _emoji = [emoji copy];
    [_spinner stopAnimating];
    for (UIView *v in [_scroll.subviews copy]) [v removeFromSuperview];
    for (i = 0; i < [emoji count]; i++) {
        UIButton *b = [UIButton buttonWithType:UIButtonTypeCustom];
        TGLEmojiLabel *l = [[TGLEmojiLabel alloc] initWithFrame:CGRectMake(0, 0, kCell, kCell)];
        b.frame = CGRectMake(i * kCell, 0, kCell, kCell);
        b.tag = (NSInteger)i;
        b.accessibilityLabel = [emoji objectAtIndex:i];
        l.text = TGLReactionDisplay([emoji objectAtIndex:i]);
        l.font = [UIFont systemFontOfSize:24];
        l.textColor = [UIColor whiteColor];
        l.textAlignment = NSTextAlignmentCenter;
        l.userInteractionEnabled = NO;
        [b addSubview:l];
        [b addTarget:self action:@selector(picked:) forControlEvents:UIControlEventTouchUpInside];
        [_scroll addSubview:b];
    }
    _scroll.contentSize = CGSizeMake([emoji count] * kCell, kCell);
    if (![emoji count]) {
        UILabel *n = [[UILabel alloc] initWithFrame:_scroll.bounds];
        n.backgroundColor = [UIColor clearColor];
        n.textColor = [UIColor whiteColor];
        n.font = [UIFont systemFontOfSize:14];
        n.textAlignment = NSTextAlignmentCenter;
        n.adjustsFontSizeToFitWidth = YES;
        n.text = note;
        [_scroll addSubview:n];
    }
}

- (void)picked:(UIButton *)b
{
    NSString *e = (NSUInteger)b.tag < [_emoji count] ? [_emoji objectAtIndex:(NSUInteger)b.tag] : nil;
    void (^pick)(NSString *) = _pick;
    [self dismiss];
    if (e && pick) pick(e);
}

- (void)touchesBegan:(NSSet *)touches withEvent:(UIEvent *)event { [self dismiss]; }

- (void)dismiss
{
    _pick = nil;
    [self removeFromSuperview];
}
@end
