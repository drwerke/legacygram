/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPhoneViewController.m */
#import "TGLPhoneViewController.h"
#import "TGLClient.h"
#import "TGLCountries.h"
#import "TGLCountryListViewController.h"
#import "TGLTheme.h"

#define TGL_ROW_H 44.0
#define TGL_MAX_PHONE_DIGITS 15

@implementation TGLPhoneViewController {
    UILabel *_testLabel, *_explanation, *_testNote;
    UIImageView *_panel;
    UIButton *_countryButton;
    UILabel *_countryLabel, *_chevron;
    UIView *_rowSeparator, *_columnSeparator;
    UITextField *_codeField, *_numberField;
    TGLCountry *_country;
    NSString *_pendingNumber;
    BOOL _focusedOnce;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.title = NSLocalizedString(@"phone.title", nil);
    self.primaryItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"phone.next", nil)
                                                        style:UIBarButtonItemStyleDone target:self action:@selector(nextTapped)];

    _panel = [TGLTheme fieldPanelWithFrame:CGRectMake(0, 0, 300, 2 * TGL_ROW_H + 1)];
    _countryButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [_countryButton addTarget:self action:@selector(countryTapped) forControlEvents:UIControlEventTouchUpInside];
    _countryLabel = [[UILabel alloc] initWithFrame:CGRectZero];
    _countryLabel.backgroundColor = [UIColor clearColor];
    _countryLabel.font = [UIFont systemFontOfSize:17];
    _countryLabel.userInteractionEnabled = NO;
    _chevron = [[UILabel alloc] initWithFrame:CGRectZero];
    _chevron.backgroundColor = [UIColor clearColor];
    _chevron.font = [UIFont boldSystemFontOfSize:26];
    _chevron.textColor = [UIColor colorWithWhite:0.65 alpha:1];
    _chevron.text = @"›";
    _chevron.textAlignment = NSTextAlignmentCenter;
    _rowSeparator = [TGLTheme separatorWithWidth:300];
    _columnSeparator = [[UIView alloc] initWithFrame:CGRectZero];
    _columnSeparator.backgroundColor = [UIColor colorWithWhite:0.78 alpha:1];

    _codeField = [TGLTheme fieldWithFrame:CGRectZero placeholder:@"+"];
    _codeField.keyboardType = UIKeyboardTypeNumberPad;
    _codeField.textAlignment = NSTextAlignmentCenter;
    _codeField.font = [UIFont systemFontOfSize:17];
    _codeField.delegate = self;
    [_codeField addTarget:self action:@selector(codeChanged) forControlEvents:UIControlEventEditingChanged];
    _numberField = [TGLTheme fieldWithFrame:CGRectZero placeholder:NSLocalizedString(@"phone.number.placeholder", nil)];
    _numberField.keyboardType = UIKeyboardTypeNumberPad;
    _numberField.font = [UIFont systemFontOfSize:17];
    _numberField.delegate = self;
    [_numberField addTarget:self action:@selector(numberChanged) forControlEvents:UIControlEventEditingChanged];

    [_panel addSubview:_countryButton];
    [_panel addSubview:_countryLabel];
    [_panel addSubview:_chevron];
    [_panel addSubview:_rowSeparator];
    [_panel addSubview:_codeField];
    [_panel addSubview:_columnSeparator];
    [_panel addSubview:_numberField];

    _explanation = [TGLTheme explanationLabelWithFrame:CGRectZero];
    _explanation.text = NSLocalizedString(@"phone.explanation", nil);
    if ([[TGLClient sharedClient] testServer]) {
        _testLabel = [TGLBaseViewController labelWithFont:[UIFont boldSystemFontOfSize:12] color:[TGLTheme secondaryTextColor]];
        _testLabel.text = NSLocalizedString(@"phone.test.label", nil);
        _testNote = [TGLTheme explanationLabelWithFrame:CGRectZero];
        _testNote.font = [UIFont systemFontOfSize:12];
        _testNote.text = NSLocalizedString(@"phone.test.note", nil);
        [self.scrollView addSubview:_testLabel];
        [self.scrollView addSubview:_testNote];
    }
    [self.scrollView addSubview:_panel];
    [self.scrollView addSubview:_explanation];

    [self selectCountry:[TGLCountries defaultCountryForTest:[[TGLClient sharedClient] testServer]]];
}

- (NSArray *)controlsToDisable
{
    return [NSArray arrayWithObjects:_countryButton, _codeField, _numberField, nil];
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    if (!_focusedOnce) {
        _focusedOnce = YES;
        [_numberField becomeFirstResponder];
    }
}

- (void)layoutContent
{
    CGRect col = [self columnFrame];
    CGFloat y = 20, x = col.origin.x + 10, w = col.size.width - 20, codeW = 74;
    CGFloat px = 1.0 / [[UIScreen mainScreen] scale];
    if (_testLabel) {
        _testLabel.frame = CGRectMake(col.origin.x, 8, col.size.width, 16);
        y = 30;
    }
    _panel.frame = CGRectMake(x, y, w, 2 * TGL_ROW_H + 1);
    _countryButton.frame = CGRectMake(0, 0, w, TGL_ROW_H);
    _countryLabel.frame = CGRectMake(14, 0, w - 14 - 36, TGL_ROW_H);
    _chevron.frame = CGRectMake(w - 36, 0, 30, TGL_ROW_H - 2);
    _rowSeparator.frame = CGRectMake(0, TGL_ROW_H, w, px);
    _codeField.frame = CGRectMake(4, TGL_ROW_H + 1, codeW - 4, TGL_ROW_H);
    _columnSeparator.frame = CGRectMake(codeW, TGL_ROW_H + 6, px, TGL_ROW_H - 12);
    _numberField.frame = CGRectMake(codeW + 12, TGL_ROW_H + 1, w - codeW - 20, TGL_ROW_H);
    y = [self placeLabel:_explanation atY:CGRectGetMaxY(_panel.frame) + 14 margin:20];
    if (_testNote) y = [self placeLabel:_testNote atY:y + 10 margin:20];
    [self setContentHeight:y + 20];
}

/* ---- country / code ---- */

- (void)selectCountry:(TGLCountry *)c
{
    _country = c;
    if (c) {
        _countryLabel.text = [c name];
        _countryLabel.textColor = [TGLTheme primaryTextColor];
        _codeField.text = [@"+" stringByAppendingString:[c code]];
    } else {
        _countryLabel.text = NSLocalizedString(@"phone.country.choose", nil);
        _countryLabel.textColor = [UIColor colorWithWhite:0.6 alpha:1];
    }
}

- (void)countryTapped
{
    TGLCountryListViewController *list = [[TGLCountryListViewController alloc] init];
    __weak TGLPhoneViewController *weakSelf = self;
    list.selectedCountry = _country;
    list.includeTest = [[TGLClient sharedClient] testServer];
    list.selectionHandler = ^(TGLCountry *c) {
        TGLPhoneViewController *s = weakSelf;
        if (!s) return;
        [s selectCountry:c];
        s->_focusedOnce = YES;
        [s->_numberField becomeFirstResponder];
    };
    [self.view endEditing:YES];
    [self.navigationController pushViewController:list animated:YES];
}

- (void)codeChanged
{
    NSString *digits = [TGLCountries digitsOf:_codeField.text];
    TGLCountry *c;
    if ([digits length] > 4) digits = [digits substringToIndex:4];
    _codeField.text = [@"+" stringByAppendingString:digits];
    c = [TGLCountries countryForCode:digits preferring:_country includeTest:[[TGLClient sharedClient] testServer]];
    _country = c;
    if (c) {
        _countryLabel.text = [c name];
        _countryLabel.textColor = [TGLTheme primaryTextColor];
    } else {
        _countryLabel.text = NSLocalizedString(@"phone.country.choose", nil);
        _countryLabel.textColor = [UIColor colorWithWhite:0.6 alpha:1];
    }
}

/* Regroups the digits while typing and keeps the caret next to the same digit. */
- (void)numberChanged
{
    UITextField *f = _numberField;
    NSString *text = f.text ? f.text : @"";
    UITextRange *sel = f.selectedTextRange;
    NSInteger cursor = sel ? [f offsetFromPosition:f.beginningOfDocument toPosition:sel.start] : (NSInteger)[text length];
    NSInteger before = 0, i, pos = 0, seen = 0;
    NSString *digits, *formatted;

    for (i = 0; i < cursor && i < (NSInteger)[text length]; i++) {
        unichar ch = [text characterAtIndex:i];
        if (ch >= '0' && ch <= '9') before++;
    }
    digits = [TGLCountries digitsOf:text];
    if ([digits length] > TGL_MAX_PHONE_DIGITS) digits = [digits substringToIndex:TGL_MAX_PHONE_DIGITS];
    formatted = [TGLCountries groupedNumber:digits];
    if ([formatted isEqualToString:text]) return;
    f.text = formatted;
    while (pos < (NSInteger)[formatted length] && seen < before) {
        unichar ch = [formatted characterAtIndex:pos];
        if (ch >= '0' && ch <= '9') seen++;
        pos++;
    }
    {
        UITextPosition *p = [f positionFromPosition:f.beginningOfDocument offset:pos];
        if (p) f.selectedTextRange = [f textRangeFromPosition:p toPosition:p];
    }
}

/* ---- sending ---- */

- (void)nextTapped
{
    NSString *code = [TGLCountries digitsOf:_codeField.text];
    NSString *number = [TGLCountries digitsOf:_numberField.text];
    UIAlertView *a;
    if (self.busy) return;
    if (![code length] || [number length] < 4) {
        [self presentMessage:NSLocalizedString(@"phone.invalid_input", nil)];
        return;
    }
    _pendingNumber = [code stringByAppendingString:number];     /* digits only: this is what is sent */
    a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"phone.confirm.title", nil)
                                   message:[TGLCountries displayPhone:_pendingNumber]
                                  delegate:self cancelButtonTitle:NSLocalizedString(@"phone.confirm.edit", nil)
                         otherButtonTitles:NSLocalizedString(@"phone.confirm.yes", nil), nil];
    [a show];
}

- (void)alertView:(UIAlertView *)alertView clickedButtonAtIndex:(NSInteger)buttonIndex
{
    __weak TGLPhoneViewController *weakSelf = self;
    if (buttonIndex == [alertView cancelButtonIndex] || !_pendingNumber || self.busy) return;
    [self setBusy:YES];
    [[TGLClient sharedClient] sendCode:_pendingNumber completion:^(TGLLoginInfo *info, NSError *error) {
        TGLPhoneViewController *s = weakSelf;
        [s setBusy:NO];
        if (error) [s presentError:error];
    }];
}

@end
