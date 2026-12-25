/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLOnceButton.h"
#import "TGLTheme.h"
#import <QuartzCore/QuartzCore.h>
#include "tgl_chats.h"

static const NSInteger kChoices[] = { 0, TGL_TTL_ONCE, 3, 10, 30, 60 };
#define TGL_CHOICES (sizeof kChoices / sizeof kChoices[0])

static NSString *TGLChoiceTitle(NSInteger ttl)
{
    if (ttl == 0) return NSLocalizedString(@"once.off", nil);
    if (ttl == TGL_TTL_ONCE) return NSLocalizedString(@"once.once", nil);
    return [NSString stringWithFormat:NSLocalizedString(@"once.seconds", nil), (long)ttl];
}

static UIImage *TGLOnceClock(void)
{
    static UIImage *img;
    CGContextRef c;
    if (img) return img;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(18, 18), NO, 0);
    c = UIGraphicsGetCurrentContext();
    CGContextSetStrokeColorWithColor(c, [UIColor whiteColor].CGColor);
    CGContextSetLineWidth(c, 1.6);
    CGContextSetLineCap(c, kCGLineCapRound);
    CGContextStrokeEllipseInRect(c, CGRectMake(1, 1, 16, 16));
    CGContextMoveToPoint(c, 9, 4.5);
    CGContextAddLineToPoint(c, 9, 9);
    CGContextAddLineToPoint(c, 12.5, 11);
    CGContextStrokePath(c);
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

@implementation TGLOnceButton {
    UIActionSheet *_sheet;
}
@synthesize ttl = _ttl, toggle = _toggle;

- (id)initWithFrame:(CGRect)frame
{
    self = [super initWithFrame:frame];
    if (self) {
        self.layer.cornerRadius = TGL_ONCE_SIDE / 2;
        self.layer.borderWidth = 1.5;
        self.layer.borderColor = [UIColor whiteColor].CGColor;
        self.titleLabel.font = [UIFont boldSystemFontOfSize:15];
        [self addTarget:self action:@selector(tapped) forControlEvents:UIControlEventTouchUpInside];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(dismissChoices)
                                                     name:UIApplicationWillChangeStatusBarOrientationNotification object:nil];
        [self refresh];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _sheet.delegate = nil;
}

- (void)refresh
{
    self.backgroundColor = _ttl ? [TGLTheme accentColor] : [UIColor colorWithWhite:0.35 alpha:0.9];
    [self setImage:_ttl ? nil : TGLOnceClock() forState:UIControlStateNormal];
    [self setTitle:!_ttl ? nil : _ttl == TGL_TTL_ONCE ? @"1" : [NSString stringWithFormat:@"%ld", (long)_ttl] forState:UIControlStateNormal];
    self.accessibilityLabel = _toggle ? NSLocalizedString(@"once.once", nil) : NSLocalizedString(@"once.a11y", nil);
    self.accessibilityValue = _toggle ? nil : TGLChoiceTitle(_ttl);
    self.accessibilityTraits = UIAccessibilityTraitButton | (_ttl ? UIAccessibilityTraitSelected : 0);
}

- (void)setTtl:(NSInteger)ttl
{
    _ttl = ttl;
    [self refresh];
}

- (void)setToggle:(BOOL)toggle
{
    _toggle = toggle;
    [self refresh];
}

/* A bigger target than the circle: it sits next to other controls a thumb reaches for. */
- (BOOL)pointInside:(CGPoint)p withEvent:(UIEvent *)event
{
    return CGRectContainsPoint(CGRectInset(self.bounds, -6, -6), p);
}

- (void)switchOnce
{
    self.ttl = _ttl ? 0 : TGL_TTL_ONCE;
    UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, TGLChoiceTitle(_ttl));
}

- (void)tapped
{
    UIActionSheet *s;
    size_t i;
    if (_toggle) {
        [self switchOnce];
        return;
    }
    if (_sheet) return;
    [self.window endEditing:YES];                      /* the keyboard would cover the sheet */
    s = [[UIActionSheet alloc] initWithTitle:nil delegate:self cancelButtonTitle:nil destructiveButtonTitle:nil otherButtonTitles:nil];
    for (i = 0; i < TGL_CHOICES; i++) [s addButtonWithTitle:TGLChoiceTitle(kChoices[i])];
    s.cancelButtonIndex = [s addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    _sheet = s;
    if (UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad) [s showFromRect:self.frame inView:self.superview animated:YES];
    else [s showInView:self.window];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    if (index >= 0 && index < (NSInteger)TGL_CHOICES && index != sheet.cancelButtonIndex) self.ttl = kChoices[index];
}

- (void)actionSheet:(UIActionSheet *)sheet didDismissWithButtonIndex:(NSInteger)index
{
    if (_sheet == sheet) _sheet = nil;
}

- (void)dismissChoices
{
    UIActionSheet *s = _sheet;
    _sheet = nil;
    s.delegate = nil;
    [s dismissWithClickedButtonIndex:s.cancelButtonIndex animated:NO];
}
@end
