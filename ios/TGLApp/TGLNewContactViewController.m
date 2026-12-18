/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLNewContactViewController.m: country and number as in the login, then the name the contact gets in this account. */
#import "TGLNewContactViewController.h"
#import "TGLChats.h"
#import "TGLClient.h"
#import "TGLCountries.h"
#import "TGLCountryListViewController.h"
#import "TGLTheme.h"

#define TGL_ROW_H 44.0
#define TGL_MAX_PHONE_DIGITS 15

@implementation TGLNewContactViewController {
    UIImageView *_phonePanel, *_namePanel;
    UIButton *_countryButton;
    UILabel *_countryLabel, *_chevron, *_explanation;
    UIView *_rowSeparator, *_columnSeparator, *_nameSeparator;
    UITextField *_codeField, *_numberField, *_firstField, *_lastField;
    TGLCountry *_country;
    BOOL _focusedOnce;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.title = NSLocalizedString(@"newcontact.title", nil);
    self.primaryItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"newcontact.save", nil)
                                                        style:UIBarButtonItemStyleDone target:self action:@selector(saveTapped)];

    _phonePanel = [TGLTheme fieldPanelWithFrame:CGRectMake(0, 0, 300, 2 * TGL_ROW_H + 1)];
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
    _chevron.isAccessibilityElement = NO;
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
    [_phonePanel addSubview:_countryButton];
    [_phonePanel addSubview:_countryLabel];
    [_phonePanel addSubview:_chevron];
    [_phonePanel addSubview:_rowSeparator];
    [_phonePanel addSubview:_codeField];
    [_phonePanel addSubview:_columnSeparator];
    [_phonePanel addSubview:_numberField];

    _namePanel = [TGLTheme fieldPanelWithFrame:CGRectMake(0, 0, 300, 89)];
    _firstField = [TGLTheme fieldWithFrame:CGRectZero placeholder:NSLocalizedString(@"newcontact.first", nil)];
    _lastField = [TGLTheme fieldWithFrame:CGRectZero placeholder:NSLocalizedString(@"newcontact.last", nil)];
    _firstField.autocapitalizationType = _lastField.autocapitalizationType = UITextAutocapitalizationTypeWords;
    _firstField.autocorrectionType = _lastField.autocorrectionType = UITextAutocorrectionTypeNo;
    _firstField.returnKeyType = UIReturnKeyNext;
    _lastField.returnKeyType = UIReturnKeyDone;
    _firstField.delegate = _lastField.delegate = self;
    _nameSeparator = [TGLTheme separatorWithWidth:300];
    [_namePanel addSubview:_firstField];
    [_namePanel addSubview:_nameSeparator];
    [_namePanel addSubview:_lastField];

    _explanation = [TGLTheme explanationLabelWithFrame:CGRectZero];
    _explanation.text = NSLocalizedString(@"newcontact.explanation", nil);
    [self.scrollView addSubview:_phonePanel];
    [self.scrollView addSubview:_namePanel];
    [self.scrollView addSubview:_explanation];
    [self selectCountry:[TGLCountries defaultCountryForTest:NO]];
}

- (NSArray *)controlsToDisable
{
    return [NSArray arrayWithObjects:_countryButton, _codeField, _numberField, _firstField, _lastField, nil];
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
    CGFloat x = col.origin.x + 10, w = col.size.width - 20, codeW = 74, y;
    CGFloat px = 1.0 / [[UIScreen mainScreen] scale];
    _phonePanel.frame = CGRectMake(x, 20, w, 2 * TGL_ROW_H + 1);
    _countryButton.frame = CGRectMake(0, 0, w, TGL_ROW_H);
    _countryLabel.frame = CGRectMake(14, 0, w - 14 - 36, TGL_ROW_H);
    _chevron.frame = CGRectMake(w - 36, 0, 30, TGL_ROW_H - 2);
    _rowSeparator.frame = CGRectMake(0, TGL_ROW_H, w, px);
    _codeField.frame = CGRectMake(4, TGL_ROW_H + 1, codeW - 4, TGL_ROW_H);
    _columnSeparator.frame = CGRectMake(codeW, TGL_ROW_H + 6, px, TGL_ROW_H - 12);
    _numberField.frame = CGRectMake(codeW + 12, TGL_ROW_H + 1, w - codeW - 20, TGL_ROW_H);
    _namePanel.frame = CGRectMake(x, CGRectGetMaxY(_phonePanel.frame) + 16, w, 89);
    _firstField.frame = CGRectMake(12, 0, w - 24, 44);
    _nameSeparator.frame = CGRectMake(0, 44, w, px);
    _lastField.frame = CGRectMake(12, 45, w - 24, 44);
    y = [self placeLabel:_explanation atY:CGRectGetMaxY(_namePanel.frame) + 14 margin:20];
    [self setContentHeight:y + 20];
}

/* ---- country and number (same rules as the login) ---- */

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
    __weak TGLNewContactViewController *weakSelf = self;
    list.selectedCountry = _country;
    list.includeTest = [[TGLClient sharedClient] testServer];
    list.selectionHandler = ^(TGLCountry *c) {
        TGLNewContactViewController *s = weakSelf;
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

- (BOOL)textFieldShouldReturn:(UITextField *)tf
{
    if (tf == _firstField) { [_lastField becomeFirstResponder]; return NO; }
    if (tf == _lastField) { [self saveTapped]; return NO; }
    return YES;
}

/* ---- save ---- */

- (void)saveTapped
{
    __weak TGLNewContactViewController *weakSelf = self;
    NSString *code = [TGLCountries digitsOf:_codeField.text], *number = [TGLCountries digitsOf:_numberField.text];
    NSCharacterSet *ws = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    NSString *first = [_firstField.text stringByTrimmingCharactersInSet:ws], *last = [_lastField.text stringByTrimmingCharactersInSet:ws];
    NSString *phone;
    if (self.busy) return;
    if (![code length] || [number length] < 4 || ![first length]) {
        [self presentMessage:NSLocalizedString(@"newcontact.invalid", nil)];
        return;
    }
    phone = [code stringByAppendingString:number];            /* digits only, as the login sends it */
    [self.view endEditing:YES];
    [self setBusy:YES];
    [[TGLChats sharedChats] addContactWithPhone:phone firstName:first lastName:last completion:^(TGLPeer *peer, NSError *error) {
        TGLNewContactViewController *s = weakSelf;
        if (!s) return;
        [s setBusy:NO];
        if (error) { [s presentError:error]; return; }
        if (!peer) { [s presentMessage:NSLocalizedString(@"newcontact.notfound", nil)]; return; }
        [s.navigationController popViewControllerAnimated:YES];
    }];
}

@end
