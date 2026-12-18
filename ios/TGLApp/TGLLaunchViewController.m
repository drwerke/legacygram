/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLLaunchViewController.m */
#import "TGLLaunchViewController.h"
#import "TGLTheme.h"

@implementation TGLLaunchViewController {
    UIImageView *_emblem;
    UILabel *_label;
    UIActivityIndicatorView *_spinner;
    UIButton *_retry;
    NSString *_text;
    BOOL _spinning, _showRetry;
}

@synthesize retryHandler, retryTitle;

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = [TGLTheme backgroundColor];
    _emblem = [[UIImageView alloc] initWithImage:[TGLTheme emblem]];
    _emblem.contentMode = UIViewContentModeScaleAspectFit;
    _label = [[UILabel alloc] initWithFrame:CGRectZero];
    _label.backgroundColor = [UIColor clearColor];
    _label.font = [UIFont systemFontOfSize:15];
    _label.textColor = [TGLTheme secondaryTextColor];
    _label.shadowColor = [UIColor whiteColor];
    _label.shadowOffset = CGSizeMake(0, 1);
    _label.textAlignment = NSTextAlignmentCenter;
    _label.numberOfLines = 0;
    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    _retry = [TGLTheme buttonWithStyle:TGLButtonBlue title:NSLocalizedString(@"launch.retry", nil)];
    [_retry addTarget:self action:@selector(retryTapped) forControlEvents:UIControlEventTouchUpInside];
    for (UIView *v in [NSArray arrayWithObjects:_emblem, _label, _spinner, _retry, nil]) [self.view addSubview:v];
    [self showStatus:_text spinning:_spinning retry:_showRetry];
}

- (void)retryTapped { if (self.retryHandler) self.retryHandler(); }

- (void)showStatus:(NSString *)text spinning:(BOOL)spinning retry:(BOOL)retry
{
    _text = [text copy];
    _spinning = spinning;
    _showRetry = retry;
    if (![self isViewLoaded]) return;
    _label.text = text;
    _retry.hidden = !retry;
    [_retry setTitle:[self.retryTitle length] ? self.retryTitle : NSLocalizedString(@"launch.retry", nil) forState:UIControlStateNormal];
    if (spinning) [_spinner startAnimating]; else [_spinner stopAnimating];
    [self.view setNeedsLayout];
}

- (void)viewDidLayoutSubviews
{
    [super viewDidLayoutSubviews];
    CGFloat w = self.view.bounds.size.width, h = self.view.bounds.size.height;
    CGFloat lw = (w > 400 ? 400 : w) - 48;
    CGSize sz = [_text ? _text : @"" sizeWithFont:_label.font constrainedToSize:CGSizeMake(lw, 1000)
                                    lineBreakMode:NSLineBreakByWordWrapping];
    CGFloat y = h / 2 - 110;
    if (y < 10) y = 10;
    _emblem.frame = CGRectMake(floor((w - 96) / 2), y, 96, 96);
    y += 96 + 24;
    _spinner.center = CGPointMake(w / 2, y + 10);
    if (_spinning) y += 34;
    _label.frame = CGRectMake(floor((w - lw) / 2), y, lw, ceil(sz.height) + 2);
    _retry.frame = CGRectMake(floor((w - 200) / 2), CGRectGetMaxY(_label.frame) + 20, 200, 45);
}

@end
