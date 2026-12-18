/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPasswordViewController.m */
#import "TGLPasswordViewController.h"
#import "TGLClient.h"
#import "TGLTheme.h"

@implementation TGLPasswordViewController {
    UIImageView *_panel;
    UITextField *_field;
    UILabel *_explanation, *_hint;
    UIButton *_forgot;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.title = NSLocalizedString(@"password.title", nil);
    self.primaryItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"password.next", nil)
                                                        style:UIBarButtonItemStyleDone target:self action:@selector(submit)];
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                        style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
    _panel = [TGLTheme fieldPanelWithFrame:CGRectMake(0, 0, 300, 44)];
    _field = [TGLTheme fieldWithFrame:CGRectZero placeholder:NSLocalizedString(@"password.placeholder", nil)];
    _field.secureTextEntry = YES;
    _field.autocorrectionType = UITextAutocorrectionTypeNo;
    _field.autocapitalizationType = UITextAutocapitalizationTypeNone;
    _field.returnKeyType = UIReturnKeyDone;
    _field.delegate = self;
    [_panel addSubview:_field];
    _explanation = [TGLTheme explanationLabelWithFrame:CGRectZero];
    _explanation.text = NSLocalizedString(@"password.explanation", nil);
    _hint = [TGLBaseViewController labelWithFont:[UIFont systemFontOfSize:14] color:[TGLTheme secondaryTextColor]];
    _forgot = [UIButton buttonWithType:UIButtonTypeCustom];
    [_forgot setTitle:NSLocalizedString(@"password.forgot", nil) forState:UIControlStateNormal];
    [_forgot setTitleColor:[TGLTheme accentColor] forState:UIControlStateNormal];
    [_forgot setTitleColor:[UIColor grayColor] forState:UIControlStateDisabled];
    _forgot.titleLabel.font = [UIFont systemFontOfSize:15];
    [_forgot addTarget:self action:@selector(forgotTapped) forControlEvents:UIControlEventTouchUpInside];
    for (UIView *v in [NSArray arrayWithObjects:_panel, _explanation, _hint, _forgot, nil]) [self.scrollView addSubview:v];
}

- (NSArray *)controlsToDisable { return [NSArray arrayWithObjects:_field, _forgot, nil]; }

- (void)viewWillAppear:(BOOL)animated
{
    NSString *h = [[TGLClient sharedClient] loginInfo].passwordHint;
    [super viewWillAppear:animated];
    _hint.text = [h length] ? [NSString stringWithFormat:NSLocalizedString(@"password.hint", nil), h] : @"";
    [self.view setNeedsLayout];
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    if (!self.busy) [_field becomeFirstResponder];
}

- (void)layoutContent
{
    CGRect col = [self columnFrame];
    CGFloat y;
    _panel.frame = CGRectMake(col.origin.x + 10, 20, col.size.width - 20, 44);
    _field.frame = CGRectMake(10, 0, _panel.bounds.size.width - 20, 44);
    y = [self placeLabel:_explanation atY:CGRectGetMaxY(_panel.frame) + 14 margin:20];
    if ([_hint.text length]) y = [self placeLabel:_hint atY:y + 6 margin:20];
    _forgot.frame = CGRectMake(col.origin.x + 20, y + 10, col.size.width - 40, 36);
    [self setContentHeight:CGRectGetMaxY(_forgot.frame) + 20];
}

- (BOOL)textFieldShouldReturn:(UITextField *)tf
{
    [self submit];
    return NO;
}

- (void)submit
{
    NSString *pw = _field.text;
    __weak TGLPasswordViewController *weakSelf = self;
    if (self.busy || ![pw length]) return;
    _field.text = @"";                                  /* cleared right away: never kept in the UI */
    [self setBusy:YES];
    [[TGLClient sharedClient] checkPassword:pw completion:^(TGLLoginInfo *info, NSError *error) {
        TGLPasswordViewController *s = weakSelf;
        if (!s) return;
        [s setBusy:NO];
        if (error) {
            [s presentError:error];
            if ([s.view window]) [s->_field becomeFirstResponder];
        }
    }];
}

- (void)forgotTapped
{
    [self presentMessage:NSLocalizedString(@"password.forgot.text", nil)];
}

- (void)cancelTapped
{
    if (self.busy) return;
    [[TGLClient sharedClient] cancelWithCompletion:nil];
}

@end
