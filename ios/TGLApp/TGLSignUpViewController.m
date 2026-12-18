/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSignUpViewController.m */
#import "TGLSignUpViewController.h"
#import "TGLClient.h"
#import "TGLTheme.h"

@implementation TGLSignUpViewController {
    UIImageView *_panel;
    UITextField *_first, *_last;
    UIView *_separator;
    UILabel *_explanation;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.title = NSLocalizedString(@"signup.title", nil);
    self.primaryItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"signup.next", nil)
                                                        style:UIBarButtonItemStyleDone target:self action:@selector(submit)];
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                        style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
    _panel = [TGLTheme fieldPanelWithFrame:CGRectMake(0, 0, 300, 89)];
    _first = [TGLTheme fieldWithFrame:CGRectZero placeholder:NSLocalizedString(@"signup.first", nil)];
    _last = [TGLTheme fieldWithFrame:CGRectZero placeholder:NSLocalizedString(@"signup.last", nil)];
    _first.autocapitalizationType = _last.autocapitalizationType = UITextAutocapitalizationTypeWords;
    _first.autocorrectionType = _last.autocorrectionType = UITextAutocorrectionTypeNo;
    _first.returnKeyType = UIReturnKeyNext;
    _last.returnKeyType = UIReturnKeyDone;
    _first.delegate = _last.delegate = self;
    _separator = [TGLTheme separatorWithWidth:300];
    [_panel addSubview:_first];
    [_panel addSubview:_separator];
    [_panel addSubview:_last];
    _explanation = [TGLTheme explanationLabelWithFrame:CGRectZero];
    _explanation.text = NSLocalizedString(@"signup.explanation", nil);
    [self.scrollView addSubview:_panel];
    [self.scrollView addSubview:_explanation];
}

- (NSArray *)controlsToDisable { return [NSArray arrayWithObjects:_first, _last, nil]; }

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    if (!self.busy) [_first becomeFirstResponder];
}

- (void)layoutContent
{
    CGRect col = [self columnFrame];
    CGFloat w = col.size.width - 20, y;
    _panel.frame = CGRectMake(col.origin.x + 10, 20, w, 89);
    _first.frame = CGRectMake(12, 0, w - 24, 44);
    _separator.frame = CGRectMake(0, 44, w, 1.0 / [[UIScreen mainScreen] scale]);
    _last.frame = CGRectMake(12, 45, w - 24, 44);
    y = [self placeLabel:_explanation atY:CGRectGetMaxY(_panel.frame) + 14 margin:20];
    [self setContentHeight:y + 20];
}

- (BOOL)textFieldShouldReturn:(UITextField *)tf
{
    if (tf == _first) [_last becomeFirstResponder]; else [self submit];
    return NO;
}

- (void)submit
{
    NSString *f = [_first.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    NSString *l = [_last.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    __weak TGLSignUpViewController *weakSelf = self;
    if (self.busy) return;
    if (![f length]) { [self presentMessage:NSLocalizedString(@"signup.name_required", nil)]; return; }
    [self setBusy:YES];
    [[TGLClient sharedClient] signUpWithFirstName:f lastName:l completion:^(TGLLoginInfo *info, NSError *error) {
        TGLSignUpViewController *s = weakSelf;
        [s setBusy:NO];
        if (error) [s presentError:error];
    }];
}

- (void)cancelTapped
{
    if (self.busy) return;
    [[TGLClient sharedClient] cancelWithCompletion:nil];
}

@end
