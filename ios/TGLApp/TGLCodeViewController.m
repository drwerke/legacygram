/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLCodeViewController.m */
#import "TGLCodeViewController.h"
#import "TGLClient.h"
#import "TGLCountries.h"
#import "TGLTheme.h"

@implementation TGLCodeViewController {
    UILabel *_numberLabel, *_explanation, *_countdown;
    UIImageView *_panel;
    UITextField *_codeField;
    UIButton *_resendButton;
    TGLLoginInfo *_info;
    NSString *_key;                 /* phone|type|hint: a change restarts the countdown */
    NSTimeInterval _deadline;
    NSTimer *_timer;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.primaryItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"code.next", nil)
                                                        style:UIBarButtonItemStyleDone target:self action:@selector(submit)];
    _numberLabel = [TGLBaseViewController labelWithFont:[UIFont boldSystemFontOfSize:26] color:[TGLTheme primaryTextColor]];
    _explanation = [TGLTheme explanationLabelWithFrame:CGRectZero];
    _panel = [TGLTheme fieldPanelWithFrame:CGRectMake(0, 0, 300, 44)];
    _codeField = [TGLTheme fieldWithFrame:CGRectZero placeholder:NSLocalizedString(@"code.placeholder", nil)];
    _codeField.textAlignment = NSTextAlignmentCenter;
    _codeField.font = [UIFont systemFontOfSize:22];
    _codeField.autocorrectionType = UITextAutocorrectionTypeNo;
    _codeField.autocapitalizationType = UITextAutocapitalizationTypeNone;
    [_codeField addTarget:self action:@selector(codeChanged) forControlEvents:UIControlEventEditingChanged];
    [_panel addSubview:_codeField];
    _countdown = [TGLBaseViewController labelWithFont:[UIFont systemFontOfSize:14] color:[TGLTheme secondaryTextColor]];
    _resendButton = [TGLTheme buttonWithStyle:TGLButtonGrey title:NSLocalizedString(@"code.resend", nil)];
    [_resendButton addTarget:self action:@selector(resendTapped) forControlEvents:UIControlEventTouchUpInside];
    for (UIView *v in [NSArray arrayWithObjects:_numberLabel, _explanation, _panel, _countdown, _resendButton, nil])
        [self.scrollView addSubview:v];
}

- (NSArray *)controlsToDisable { return [NSArray arrayWithObjects:_codeField, _resendButton, nil]; }

- (void)setBusy:(BOOL)busy
{
    [super setBusy:busy];
    [self.navigationItem setHidesBackButton:busy animated:YES];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(loginChanged)
                                                 name:TGLClientLoginDidChangeNotification object:nil];
    [self applyInfo:[[TGLClient sharedClient] loginInfo]];
    _timer = [NSTimer scheduledTimerWithTimeInterval:1.0 target:self selector:@selector(tick) userInfo:nil repeats:YES];
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    if (!self.busy) [_codeField becomeFirstResponder];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [_timer invalidate];
    _timer = nil;
    [[NSNotificationCenter defaultCenter] removeObserver:self name:TGLClientLoginDidChangeNotification object:nil];
    /* Back button = "wrong number": abort the attempt (only if the server still waits for a code). */
    if ([self isMovingFromParentViewController] && [[TGLClient sharedClient] loginInfo].state == TGLLoginStateCode)
        [[TGLClient sharedClient] cancelWithCompletion:nil];
}

- (void)loginChanged
{
    TGLLoginInfo *i = [[TGLClient sharedClient] loginInfo];
    if (i.state == TGLLoginStateCode) [self applyInfo:i];
}

/* ---- text for the code type ---- */

- (NSString *)explanationForInfo:(TGLLoginInfo *)i
{
    NSString *hint = i.codeHint;
    switch (i.codeType) {
    case TGLCodeTypeApp:        return NSLocalizedString(@"code.type.app", nil);
    case TGLCodeTypeSMS:        return NSLocalizedString(@"code.type.sms", nil);
    case TGLCodeTypeCall:       return NSLocalizedString(@"code.type.call", nil);
    case TGLCodeTypeFlashCall:
    case TGLCodeTypeMissedCall: return [NSString stringWithFormat:NSLocalizedString(@"code.type.flash", nil), hint];
    case TGLCodeTypeEmail:      return [NSString stringWithFormat:NSLocalizedString(@"code.type.email", nil), hint];
    case TGLCodeTypeFragment:   return [NSString stringWithFormat:NSLocalizedString(@"code.type.fragment", nil), hint];
    case TGLCodeTypeWord:       return [NSString stringWithFormat:NSLocalizedString(@"code.type.word", nil), hint];
    }
    return NSLocalizedString(@"code.type.sms", nil);
}

- (BOOL)freeTextCode { return _info.codeType == TGLCodeTypeWord; }

- (void)applyInfo:(TGLLoginInfo *)i
{
    NSString *key;
    if (!i || i.state != TGLLoginStateCode) return;
    _info = i;
    key = [NSString stringWithFormat:@"%@|%d|%@", i.phone, (int)i.codeType, i.codeHint];
    if (![key isEqualToString:_key]) {
        _key = key;
        _deadline = i.resendTimeout > 0 ? [NSDate timeIntervalSinceReferenceDate] + i.resendTimeout : 0;
    }
    _numberLabel.text = [TGLCountries displayPhone:i.phone];
    self.title = _numberLabel.text;
    _explanation.text = [self explanationForInfo:i];
    _codeField.keyboardType = [self freeTextCode] ? UIKeyboardTypeDefault : UIKeyboardTypeNumberPad;
    [self.view setNeedsLayout];
    [self tick];
}

- (void)tick
{
    BOOL canResend = _info && (_info.nextTypeAvailable != 0 || _info.resendTimeout > 0);
    NSInteger left = (NSInteger)ceil(_deadline - [NSDate timeIntervalSinceReferenceDate]);
    if (!canResend) {
        _countdown.hidden = YES;
        _resendButton.hidden = YES;
    } else if (left > 0) {
        _countdown.text = [NSString stringWithFormat:NSLocalizedString(@"code.resend.countdown", nil),
                           (long)(left / 60), (long)(left % 60)];
        _countdown.hidden = NO;
        _resendButton.hidden = YES;
    } else {
        _countdown.hidden = YES;
        _resendButton.hidden = NO;
    }
    [self.view setNeedsLayout];
}

- (void)layoutContent
{
    CGRect col = [self columnFrame];
    CGFloat y = [self placeLabel:_numberLabel atY:22 margin:10];
    y = [self placeLabel:_explanation atY:y + 8 margin:24];
    _panel.frame = CGRectMake(col.origin.x + 10, y + 16, col.size.width - 20, 44);
    _codeField.frame = CGRectMake(10, 0, _panel.bounds.size.width - 20, 44);
    y = CGRectGetMaxY(_panel.frame) + 18;
    if (!_countdown.hidden) y = [self placeLabel:_countdown atY:y margin:20];
    if (!_resendButton.hidden) {
        _resendButton.frame = CGRectMake(col.origin.x + 30, y, col.size.width - 60, 45);
        y = CGRectGetMaxY(_resendButton.frame);
    }
    [self setContentHeight:y + 20];
}

/* ---- actions ---- */

- (void)codeChanged
{
    NSString *t = _codeField.text ? _codeField.text : @"";
    NSInteger n;
    if ([self freeTextCode]) return;
    t = [TGLCountries digitsOf:t];
    n = _info.codeLength;
    if (n > 0 && (NSInteger)[t length] > n) t = [t substringToIndex:n];
    _codeField.text = t;
    if (n > 0 && (NSInteger)[t length] == n) [self submit];       /* auto-submit */
}

- (void)submit
{
    NSString *code = _codeField.text;
    __weak TGLCodeViewController *weakSelf = self;
    if (self.busy || ![code length]) return;
    if (![self freeTextCode]) code = [TGLCountries digitsOf:code];
    [self setBusy:YES];
    [[TGLClient sharedClient] signInWithCode:code completion:^(TGLLoginInfo *info, NSError *error) {
        TGLCodeViewController *s = weakSelf;
        if (!s) return;
        s->_codeField.text = @"";                     /* a used (or wrong) code is never kept */
        [s setBusy:NO];
        if (error) {
            [s presentError:error];
            if ([s.view window]) [s->_codeField becomeFirstResponder];
        }
    }];
    _codeField.text = @"";
}

- (void)resendTapped
{
    __weak TGLCodeViewController *weakSelf = self;
    if (self.busy) return;
    [self setBusy:YES];
    [[TGLClient sharedClient] resendCodeWithCompletion:^(TGLLoginInfo *info, NSError *error) {
        TGLCodeViewController *s = weakSelf;
        if (!s) return;
        [s setBusy:NO];
        if (error) { [s presentError:error]; return; }
        if (info && info.state == TGLLoginStateCode) {
            s->_deadline = info.resendTimeout > 0 ? [NSDate timeIntervalSinceReferenceDate] + info.resendTimeout : 0;
            [s applyInfo:info];
        }
    }];
}

@end
