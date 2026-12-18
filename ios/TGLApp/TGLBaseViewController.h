/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLBaseViewController: common behaviour of the login screens: a scroll view that avoids the keyboard, a centered
 * content column (also on iPad), the "busy" state (spinner in the navigation bar, controls disabled so a request
 * cannot be submitted twice) and error alerts. Layout is by frames; subclasses implement -layoutContent. */
#import <UIKit/UIKit.h>

@interface TGLBaseViewController : UIViewController
@property (nonatomic, readonly, strong) UIScrollView *scrollView;
@property (nonatomic, readonly) BOOL busy;
/* Bar button shown when not busy (typically "Next"); replaced by a spinner while busy. */
@property (nonatomic, strong) UIBarButtonItem *primaryItem;

/* Subclasses: controls to disable while busy (UIControl subclasses and text fields). */
- (NSArray *)controlsToDisable;
/* Subclasses: position subviews. Called on every layout; use -columnFrame for the horizontal extent. */
- (void)layoutContent;
/* Centered column (max 480 pt) in scroll view coordinates, y = 0. */
- (CGRect)columnFrame;
/* Declares the content height after layout. */
- (void)setContentHeight:(CGFloat)h;

/* Multi-line centered label helpers: size a label to the column minus margins at y; returns its bottom edge. */
+ (UILabel *)labelWithFont:(UIFont *)font color:(UIColor *)color;
- (CGFloat)placeLabel:(UILabel *)l atY:(CGFloat)y margin:(CGFloat)m;

- (void)setBusy:(BOOL)busy;
/* Alert with the human-readable text for an error; silent for errors the root controller already explains. */
- (void)presentError:(NSError *)error;
- (void)presentMessage:(NSString *)message;
@end
