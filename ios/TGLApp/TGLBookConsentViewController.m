/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLBookConsentViewController.m */
#import "TGLBookConsentViewController.h"
#import "TGLBook.h"
#import "TGLTheme.h"

@implementation TGLBookConsentViewController {
    UILabel *_title, *_body;
    UIButton *_sync, *_cancel;
}

- (id)init
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) self.title = NSLocalizedString(@"book.title", nil);
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    _title = [TGLBaseViewController labelWithFont:[UIFont boldSystemFontOfSize:20] color:[TGLTheme primaryTextColor]];
    _title.text = NSLocalizedString(@"book.consent.title", nil);
    _body = [TGLBaseViewController labelWithFont:[UIFont systemFontOfSize:15] color:[TGLTheme primaryTextColor]];
    _body.textAlignment = NSTextAlignmentLeft;
    _body.text = NSLocalizedString(@"book.consent.body", nil);
    _sync = [TGLTheme buttonWithStyle:TGLButtonBlue title:NSLocalizedString(@"book.consent.sync", nil)];
    [_sync addTarget:self action:@selector(syncTapped) forControlEvents:UIControlEventTouchUpInside];
    _cancel = [TGLTheme buttonWithStyle:TGLButtonGrey title:NSLocalizedString(@"alert.cancel", nil)];
    [_cancel addTarget:self action:@selector(cancelTapped) forControlEvents:UIControlEventTouchUpInside];
    for (UIView *v in [NSArray arrayWithObjects:_title, _body, _sync, _cancel, nil]) [self.scrollView addSubview:v];
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
}

- (NSArray *)controlsToDisable { return [NSArray arrayWithObjects:_sync, _cancel, nil]; }

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)layoutContent
{
    CGRect col = [self columnFrame];
    CGFloat y = [self placeLabel:_title atY:18 margin:20];
    y = [self placeLabel:_body atY:y + 12 margin:20];
    _sync.frame = CGRectMake(col.origin.x + 20, y + 22, col.size.width - 40, 45);
    _cancel.frame = CGRectMake(col.origin.x + 20, CGRectGetMaxY(_sync.frame) + 12, col.size.width - 40, 45);
    [self setContentHeight:CGRectGetMaxY(_cancel.frame) + 24];
}

- (void)cancelTapped
{
    if (self.busy) return;
    [self.presentingViewController dismissViewControllerAnimated:YES completion:nil];
}

/* The only place where the address book is touched for the first time (through TGLBook). */
- (void)syncTapped
{
    __weak TGLBookConsentViewController *weakSelf = self;
    if (self.busy) return;
    [self setBusy:YES];
    [[TGLBook sharedBook] startSyncWithCompletion:^(NSString *message) {
        TGLBookConsentViewController *s = weakSelf;
        if (!s) return;
        [s setBusy:NO];
        if (message) [s presentMessage:message];
        else [s.presentingViewController dismissViewControllerAnimated:YES completion:nil];
    }];
}
@end
