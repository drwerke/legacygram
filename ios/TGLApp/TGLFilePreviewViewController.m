/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLFilePreviewViewController.m */
#import "TGLFilePreviewViewController.h"
#import "TGLFileOpener.h"
#include "tgl_chats.h"

@implementation TGLFilePreviewViewController {
    NSString *_name, *_destination;
    long long _bytes;
    UIImage *_thumb;
    BOOL _offers;
    UITextField *_field;
    UISwitch *_switch;
    UIActivityIndicatorView *_spinner;
}
@synthesize onSend = _onSend, onCancel = _onCancel;

- (id)initWithName:(NSString *)name bytes:(long long)bytes destination:(NSString *)destination thumbnail:(UIImage *)thumbnail
      offersPlace:(BOOL)offersPlace
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _name = [name copy];
        _bytes = bytes;
        _destination = [destination copy];
        _thumb = thumbnail;
        _offers = offersPlace;
        self.title = NSLocalizedString(@"filesend.title", nil);
    }
    return self;
}

- (UILabel *)label:(NSString *)text frame:(CGRect)f size:(CGFloat)size lines:(NSInteger)lines
{
    UILabel *l = [[UILabel alloc] initWithFrame:f];
    l.text = text;
    l.backgroundColor = [UIColor clearColor];
    l.font = [UIFont systemFontOfSize:size];
    l.numberOfLines = lines;
    l.lineBreakMode = lines == 1 ? NSLineBreakByTruncatingMiddle : NSLineBreakByWordWrapping;
    l.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    [self.view addSubview:l];
    return l;
}

- (void)loadView
{
    UIScrollView *v = [[UIScrollView alloc] initWithFrame:[[UIScreen mainScreen] applicationFrame]];
    v.backgroundColor = [UIColor whiteColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    v.alwaysBounceVertical = YES;
    self.view = v;
}

- (void)viewDidLoad
{
    CGFloat W = self.view.bounds.size.width;
    UIImageView *icon;
    UILabel *badge, *size;
    [super viewDidLoad];
    icon = [[UIImageView alloc] initWithFrame:CGRectMake(12, 12, 64, 64)];
    icon.contentMode = UIViewContentModeScaleAspectFill;
    icon.clipsToBounds = YES;
    icon.image = _thumb;
    [self.view addSubview:icon];
    if (!_thumb) {
        icon.backgroundColor = [TGLFileOpener badgeColorForName:_name mime:nil];
        badge = [self label:[TGLFileOpener badgeForName:_name mime:nil] frame:icon.frame size:15 lines:1];
        badge.autoresizingMask = UIViewAutoresizingNone;
        badge.textColor = [UIColor whiteColor];
        badge.textAlignment = NSTextAlignmentCenter;
    }
    [self label:_name frame:CGRectMake(86, 20, W - 98, 22) size:16 lines:1];
    size = [self label:[NSByteCountFormatter stringFromByteCount:_bytes countStyle:NSByteCountFormatterCountStyleFile]
                 frame:CGRectMake(86, 46, W - 98, 20) size:14 lines:1];
    size.textColor = [UIColor grayColor];
    [self label:[NSString stringWithFormat:NSLocalizedString(@"filesend.to", nil), _destination]
          frame:CGRectMake(12, 84, W - 24, 20) size:14 lines:1];
    _field = [[UITextField alloc] initWithFrame:CGRectMake(12, 110, W - 24, 31)];
    _field.borderStyle = UITextBorderStyleRoundedRect;
    _field.placeholder = NSLocalizedString(@"photo.preview.caption", nil);
    _field.returnKeyType = UIReturnKeyDone;
    _field.delegate = self;
    _field.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    [self.view addSubview:_field];
    if (_offers) {
        [self label:NSLocalizedString(@"filesend.remove_place", nil) frame:CGRectMake(12, 154, W - 110, 40) size:15 lines:2];
        _switch = [[UISwitch alloc] initWithFrame:CGRectZero];
        _switch.center = CGPointMake(W - 52, 174);
        _switch.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin;
        _switch.on = YES;
        [self.view addSubview:_switch];
        [self label:NSLocalizedString(@"filesend.place_note", nil) frame:CGRectMake(12, 200, W - 24, 80) size:13 lines:0].textColor =
            [UIColor grayColor];
    }
    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    _spinner.center = CGPointMake(W / 2, 300);
    _spinner.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin;
    [self.view addSubview:_spinner];
    ((UIScrollView *)self.view).contentSize = CGSizeMake(0, 320);
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"chat.send", nil)
                                                 style:UIBarButtonItemStyleDone target:self action:@selector(sendTapped)];
    if ([self.navigationController.viewControllers objectAtIndex:0] == self)
        self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                    style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (BOOL)textFieldShouldReturn:(UITextField *)f { [f resignFirstResponder]; return YES; }

- (BOOL)textField:(UITextField *)f shouldChangeCharactersInRange:(NSRange)r replacementString:(NSString *)s
{
    return [f.text length] - r.length + [s length] <= TGL_CHATS_MAX_CAPTION;
}

- (void)setBusy:(BOOL)busy
{
    self.navigationItem.rightBarButtonItem.enabled = !busy;
    self.navigationItem.hidesBackButton = busy;
    _switch.enabled = !busy;
    _field.enabled = !busy;
    if (busy) [_spinner startAnimating]; else [_spinner stopAnimating];
}

- (void)sendTapped
{
    [_field resignFirstResponder];
    if (_onSend) _onSend(_field.text ? _field.text : @"", _switch ? _switch.on : NO);
}

- (void)cancelTapped { if (_onCancel) _onCancel(); }

@end
