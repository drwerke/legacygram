/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLBaseViewController.m */
#import "TGLBaseViewController.h"
#import "TGLTheme.h"
#import "TGLErrorText.h"

#define TGL_COLUMN_MAX 480.0

@implementation TGLBaseViewController {
    UIScrollView *_scrollView;
    BOOL _busy;
    UIBarButtonItem *_primaryItem;
    UIBarButtonItem *_spinnerItem;
}

@synthesize scrollView = _scrollView, busy = _busy, primaryItem = _primaryItem;

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[[UIScreen mainScreen] applicationFrame]];
    UITapGestureRecognizer *tap;
    v.backgroundColor = [TGLTheme backgroundColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _scrollView = [[UIScrollView alloc] initWithFrame:v.bounds];
    _scrollView.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _scrollView.alwaysBounceVertical = YES;
    [v addSubview:_scrollView];
    tap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(backgroundTapped)];
    tap.cancelsTouchesInView = NO;
    [_scrollView addGestureRecognizer:tap];
    self.view = v;
}

- (void)backgroundTapped { [self.view endEditing:YES]; }

- (CGRect)columnFrame
{
    CGFloat w = _scrollView.bounds.size.width;
    CGFloat cw = w > TGL_COLUMN_MAX ? TGL_COLUMN_MAX : w;
    return CGRectMake(floor((w - cw) / 2), 0, cw, 0);
}

- (CGFloat)placeLabel:(UILabel *)l atY:(CGFloat)y margin:(CGFloat)m
{
    CGRect col = [self columnFrame];
    CGFloat w = col.size.width - 2 * m;
    CGSize sz = [[l text] sizeWithFont:[l font] constrainedToSize:CGSizeMake(w, 1000) lineBreakMode:NSLineBreakByWordWrapping];
    l.frame = CGRectMake(col.origin.x + m, y, w, ceil(sz.height) + 2);
    return CGRectGetMaxY(l.frame);
}

+ (UILabel *)labelWithFont:(UIFont *)font color:(UIColor *)color
{
    UILabel *l = [[UILabel alloc] initWithFrame:CGRectZero];
    l.backgroundColor = [UIColor clearColor];
    l.font = font;
    l.textColor = color;
    l.textAlignment = NSTextAlignmentCenter;
    l.numberOfLines = 0;
    l.lineBreakMode = NSLineBreakByWordWrapping;
    l.shadowColor = [UIColor whiteColor];
    l.shadowOffset = CGSizeMake(0, 1);
    return l;
}

- (void)setContentHeight:(CGFloat)h
{
    _scrollView.contentSize = CGSizeMake(_scrollView.bounds.size.width, h);
}

- (NSArray *)controlsToDisable { return nil; }
- (void)layoutContent { }

- (void)viewDidLayoutSubviews
{
    [super viewDidLayoutSubviews];
    [self layoutContent];
}

/* ---- keyboard ---- */

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(keyboardChanged:)
                                                 name:UIKeyboardWillShowNotification object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(keyboardChanged:)
                                                 name:UIKeyboardWillHideNotification object:nil];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [[NSNotificationCenter defaultCenter] removeObserver:self name:UIKeyboardWillShowNotification object:nil];
    [[NSNotificationCenter defaultCenter] removeObserver:self name:UIKeyboardWillHideNotification object:nil];
}

- (void)keyboardChanged:(NSNotification *)n
{
    CGFloat inset = 0;
    if ([[n name] isEqualToString:UIKeyboardWillShowNotification]) {
        CGRect kb = [[[n userInfo] objectForKey:UIKeyboardFrameEndUserInfoKey] CGRectValue];
        kb = [self.view convertRect:kb fromView:nil];
        inset = CGRectGetMaxY(self.view.bounds) - kb.origin.y;
        if (inset < 0) inset = 0;
    }
    _scrollView.contentInset = UIEdgeInsetsMake(0, 0, inset, 0);
    _scrollView.scrollIndicatorInsets = _scrollView.contentInset;
}

/* ---- busy state ---- */

- (void)setPrimaryItem:(UIBarButtonItem *)item
{
    _primaryItem = item;
    if (!_busy) self.navigationItem.rightBarButtonItem = item;
}

- (void)setBusy:(BOOL)busy
{
    UIActivityIndicatorView *sp;
    _busy = busy;
    for (id c in [self controlsToDisable]) {
        if ([c respondsToSelector:@selector(setEnabled:)]) [c setEnabled:!busy];
    }
    if (busy) {
        if (!_spinnerItem) {
            sp = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
            [sp startAnimating];
            _spinnerItem = [[UIBarButtonItem alloc] initWithCustomView:sp];
        }
        self.navigationItem.rightBarButtonItem = _spinnerItem;
        [self.view endEditing:YES];
    } else {
        self.navigationItem.rightBarButtonItem = _primaryItem;
    }
}

/* ---- alerts ---- */

- (void)presentMessage:(NSString *)message
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:message delegate:nil
                                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
    [a show];
}

- (void)presentError:(NSError *)error
{
    if (!error || [TGLErrorText isHandledGlobally:error]) return;
    [self presentMessage:[TGLErrorText messageForError:error]];
}

@end
