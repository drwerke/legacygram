/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLApiKeysViewController.m */
#import "TGLApiKeysViewController.h"
#import "TGLApiKeys.h"
#import "TGLClient.h"
#import "TGLErrorText.h"
#import "TGLTheme.h"

#define TGL_ROW_H 44.0

@implementation TGLApiKeysViewController {
    UILabel *_notice, *_intro, *_current;
    UIImageView *_panel;
    UIView *_rowSeparator;
    UITextField *_idField, *_hashField;
    UIButton *_copyButton, *_saveButton, *_builtInButton;
}

@synthesize noticeText, prefillAPIID, mandatory, modal, doneHandler, cancelHandler;

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.title = NSLocalizedString(@"keys.title", nil);
    self.primaryItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"keys.save", nil)
                                                        style:UIBarButtonItemStyleDone target:self action:@selector(saveTapped)];
    if (self.modal && !self.mandatory) {
        self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
            style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
    }
    if (self.mandatory) self.navigationItem.hidesBackButton = YES;

    _notice = [TGLBaseViewController labelWithFont:[UIFont boldSystemFontOfSize:14] color:[TGLTheme destructiveColor]];
    _notice.text = self.noticeText;
    _intro = [TGLTheme explanationLabelWithFrame:CGRectZero];
    _intro.text = NSLocalizedString(@"keys.intro", nil);

    _panel = [TGLTheme fieldPanelWithFrame:CGRectMake(0, 0, 300, 2 * TGL_ROW_H + 1)];
    _rowSeparator = [TGLTheme separatorWithWidth:300];
    _idField = [TGLTheme fieldWithFrame:CGRectZero placeholder:NSLocalizedString(@"keys.id.placeholder", nil)];
    _idField.keyboardType = UIKeyboardTypeNumberPad;
    _idField.font = [UIFont systemFontOfSize:17];
    _idField.delegate = self;
    if (self.prefillAPIID > 0) _idField.text = [NSString stringWithFormat:@"%d", self.prefillAPIID];
    [_idField addTarget:self action:@selector(fieldChanged:) forControlEvents:UIControlEventEditingChanged];
    _hashField = [TGLTheme fieldWithFrame:CGRectZero placeholder:NSLocalizedString(@"keys.hash.placeholder", nil)];
    _hashField.keyboardType = UIKeyboardTypeASCIICapable;
    _hashField.autocapitalizationType = UITextAutocapitalizationTypeNone;     /* a hash is lower-case hex: no capitals, no "corrections" */
    _hashField.autocorrectionType = UITextAutocorrectionTypeNo;
    _hashField.spellCheckingType = UITextSpellCheckingTypeNo;
    _hashField.returnKeyType = UIReturnKeyDone;
    _hashField.font = [UIFont fontWithName:@"Courier" size:14] ? [UIFont fontWithName:@"Courier" size:14] : [UIFont systemFontOfSize:14];
    _hashField.delegate = self;
    [_hashField addTarget:self action:@selector(fieldChanged:) forControlEvents:UIControlEventEditingChanged];
    [_panel addSubview:_rowSeparator];
    [_panel addSubview:_idField];
    [_panel addSubview:_hashField];

    _current = [TGLTheme explanationLabelWithFrame:CGRectZero];
    _current.font = [UIFont systemFontOfSize:12];
    [self refreshCurrent];

    _copyButton = [TGLTheme buttonWithStyle:TGLButtonGrey title:NSLocalizedString(@"keys.copy", nil)];
    [_copyButton addTarget:self action:@selector(copyTapped) forControlEvents:UIControlEventTouchUpInside];
    _saveButton = [TGLTheme buttonWithStyle:TGLButtonBlue title:NSLocalizedString(@"keys.save", nil)];
    [_saveButton addTarget:self action:@selector(saveTapped) forControlEvents:UIControlEventTouchUpInside];
    if ([TGLApiKeys hasEmbedded] && [TGLApiKeys storedHashSuffix]) {          /* a way back to the built-in pair */
        _builtInButton = [TGLTheme buttonWithStyle:TGLButtonGrey title:NSLocalizedString(@"keys.usebuiltin", nil)];
        [_builtInButton addTarget:self action:@selector(builtInTapped) forControlEvents:UIControlEventTouchUpInside];
        [self.scrollView addSubview:_builtInButton];
    }
    for (UIButton *b in [NSArray arrayWithObjects:_copyButton, _saveButton, _builtInButton, nil]) {    /* long translations shrink instead of being cut */
        b.titleLabel.adjustsFontSizeToFitWidth = YES;
        b.titleLabel.minimumScaleFactor = 0.6;
    }
    for (UIView *v in [NSArray arrayWithObjects:_notice, _intro, _panel, _current, _copyButton, _saveButton, nil])
        [self.scrollView addSubview:v];
}

/* What is stored, without ever showing the hash: the api_id and the last 4 characters. */
- (void)refreshCurrent
{
    NSString *suffix = [TGLApiKeys storedHashSuffix];
    int stored = suffix ? [TGLApiKeys currentAPIID] : 0;
    if (stored > 0)
        _current.text = [NSString stringWithFormat:NSLocalizedString(@"keys.current", nil), stored, suffix];
    else if ([TGLApiKeys currentSource] == TGLApiKeySourceEmbedded)
        _current.text = NSLocalizedString(@"keys.current.builtin", nil);
    else
        _current.text = @"";
}

- (NSArray *)controlsToDisable
{
    return [NSArray arrayWithObjects:_idField, _hashField, _copyButton, _saveButton, _builtInButton, nil];
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    if (![_idField.text length]) [_idField becomeFirstResponder];
    else [_hashField becomeFirstResponder];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    _hashField.text = @"";                          /* nothing typed here stays in the view */
}

- (void)layoutContent
{
    CGRect col = [self columnFrame];
    CGFloat y = 12, x = col.origin.x + 10, w = col.size.width - 20;
    CGFloat px = 1.0 / [[UIScreen mainScreen] scale];
    if ([self.noticeText length]) {
        _notice.hidden = NO;
        y = [self placeLabel:_notice atY:y margin:20] + 10;
    } else {
        _notice.hidden = YES;
    }
    y = [self placeLabel:_intro atY:y margin:20] + 14;
    _panel.frame = CGRectMake(x, y, w, 2 * TGL_ROW_H + 1);
    _idField.frame = CGRectMake(4, 0, w - 8, TGL_ROW_H);
    _rowSeparator.frame = CGRectMake(0, TGL_ROW_H, w, px);
    _hashField.frame = CGRectMake(4, TGL_ROW_H + 1, w - 8, TGL_ROW_H);
    y = CGRectGetMaxY(_panel.frame) + 6;
    if ([_current.text length]) {
        _current.hidden = NO;
        y = [self placeLabel:_current atY:y margin:20] + 10;
    } else {
        _current.hidden = YES;
        y += 6;
    }
    _copyButton.frame = CGRectMake(x + 10, y, w - 20, 45);
    y = CGRectGetMaxY(_copyButton.frame) + 12;
    _saveButton.frame = CGRectMake(x + 10, y, w - 20, 45);
    y = CGRectGetMaxY(_saveButton.frame) + 12;
    if (_builtInButton) {
        _builtInButton.frame = CGRectMake(x + 10, y, w - 20, 45);
        y = CGRectGetMaxY(_builtInButton.frame) + 12;
    }
    [self setContentHeight:y + 20];
}

/* ---- input ---- */

/* A paste may bring spaces, line breaks or capitals: the field keeps only what can be part of the value. */
- (void)fieldChanged:(UITextField *)f
{
    NSString *clean = [TGLApiKeys cleanedText:f.text];
    if (f == _idField) {
        NSMutableString *d = [NSMutableString string];
        NSUInteger i;
        for (i = 0; i < [clean length]; i++) {
            unichar ch = [clean characterAtIndex:i];
            if (ch >= '0' && ch <= '9') [d appendFormat:@"%C", ch];
        }
        clean = d;
    }
    if (![clean isEqualToString:f.text]) f.text = clean;
}

- (BOOL)textFieldShouldReturn:(UITextField *)f
{
    if (f == _hashField) [self saveTapped];
    return NO;
}

/* ---- actions ---- */

- (void)copyTapped
{
    [UIPasteboard generalPasteboard].string = @"https://my.telegram.org";     /* only the address: the page is opened by the user, in their browser */
    [_copyButton setTitle:NSLocalizedString(@"keys.copied", nil) forState:UIControlStateNormal];
}

- (void)cancelTapped
{
    [self.view endEditing:YES];
    if (self.cancelHandler) self.cancelHandler();
}

- (void)saveTapped
{
    __weak TGLApiKeysViewController *weakSelf = self;
    int apiID = 0;
    NSString *bad;
    if (self.busy) return;
    bad = [TGLApiKeys validateIDText:_idField.text hashText:_hashField.text apiID:&apiID];
    if (bad) {
        [self presentMessage:bad];
        return;
    }
    [self setBusy:YES];
    [[TGLClient sharedClient] setAPIID:apiID hash:_hashField.text completion:^(NSError *error) {
        TGLApiKeysViewController *s = weakSelf;
        if (!s) return;
        [s setBusy:NO];
        if (error) {
            [s presentMessage:[TGLErrorText messageForError:error]];
            return;
        }
        s->_hashField.text = @"";
        if (s.doneHandler) s.doneHandler();
    }];
}

- (void)builtInTapped
{
    if (self.busy) return;
    [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"keys.usebuiltin.title", nil)
                                message:NSLocalizedString(@"keys.usebuiltin.message", nil) delegate:self
                      cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                      otherButtonTitles:NSLocalizedString(@"keys.usebuiltin.confirm", nil), nil] show];
}

- (void)alertView:(UIAlertView *)alert clickedButtonAtIndex:(NSInteger)index
{
    __weak TGLApiKeysViewController *weakSelf = self;
    if (index == [alert cancelButtonIndex]) return;
    [self setBusy:YES];
    [[TGLClient sharedClient] useBuiltInKeysWithCompletion:^(NSError *error) {
        TGLApiKeysViewController *s = weakSelf;
        if (!s) return;
        [s setBusy:NO];
        if (error) { [s presentMessage:[TGLErrorText messageForError:error]]; return; }
        if (s.doneHandler) s.doneHandler();
    }];
}

@end
