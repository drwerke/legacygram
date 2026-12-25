/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLPhotoPreviewViewController.h"
#import "TGLPhotoPrep.h"
#import "TGLOnceButton.h"
#import "TGLTheme.h"

#define TGL_CAPTION_MAX 1024                      /* UTF-16 units: Telegram's limit for a media caption */
#define TGL_CAPTION_BAR_H 48.0

@implementation TGLPhotoPreviewViewController {
    NSMutableData *_jpeg;
    NSString *_caption;
    UIImage *_image;                              /* decoded for the screen only; dropped on a memory warning */
    UIImageView *_imageView;
    UIView *_bar;
    UITextField *_field;
    UILabel *_counter;
    CGFloat _kbHeight;
    BOOL _done, _decoding;
    TGLOnceButton *_once;
    NSInteger _ttl;                               /* kept while the view is unloaded */
}
@synthesize delegate, allowsOnce;

- (id)initWithJPEG:(NSMutableData *)jpeg
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _jpeg = jpeg;
        _caption = @"";
        self.title = NSLocalizedString(@"photo.preview.title", nil);
        self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                                                 style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"chat.send", nil)
                                                                                  style:UIBarButtonItemStyleDone target:self action:@selector(sendTapped)];
    }
    return self;
}

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[[UIScreen mainScreen] applicationFrame]];
    v.backgroundColor = [UIColor blackColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _imageView = [[UIImageView alloc] initWithFrame:CGRectZero];
    _imageView.contentMode = UIViewContentModeScaleAspectFit;
    _imageView.isAccessibilityElement = YES;
    _imageView.accessibilityLabel = NSLocalizedString(@"photo.preview.a11y", nil);
    [v addSubview:_imageView];
    _bar = [[UIView alloc] initWithFrame:CGRectZero];
    _bar.backgroundColor = [UIColor colorWithWhite:0.1 alpha:0.92];
    _field = [[UITextField alloc] initWithFrame:CGRectZero];
    _field.borderStyle = UITextBorderStyleRoundedRect;
    _field.font = [UIFont systemFontOfSize:16];
    _field.placeholder = NSLocalizedString(@"photo.preview.caption", nil);
    _field.returnKeyType = UIReturnKeyDone;
    _field.autocorrectionType = UITextAutocorrectionTypeDefault;
    _field.clearButtonMode = UITextFieldViewModeWhileEditing;
    _field.delegate = self;
    _field.text = _caption;
    _field.accessibilityLabel = NSLocalizedString(@"photo.preview.caption", nil);
    [_bar addSubview:_field];
    _counter = [[UILabel alloc] initWithFrame:CGRectZero];
    _counter.backgroundColor = [UIColor clearColor];
    _counter.textColor = [UIColor colorWithWhite:0.75 alpha:1];
    _counter.font = [UIFont systemFontOfSize:11];
    _counter.textAlignment = NSTextAlignmentRight;
    _counter.hidden = YES;
    _counter.isAccessibilityElement = NO;
    [_bar addSubview:_counter];
    if (allowsOnce) {
        _once = [[TGLOnceButton alloc] initWithFrame:CGRectZero];
        _once.ttl = _ttl;
        [_bar addSubview:_once];
    }
    [v addSubview:_bar];
    self.view = v;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    [self decodeIfNeeded];
}

- (void)viewDidUnload
{
    if (_once) _ttl = _once.ttl;
    [_once dismissChoices];
    _once = nil;
    _imageView = nil; _bar = nil; _field = nil; _counter = nil;       /* the JPEG and the caption stay in the instance variables */
    [super viewDidUnload];
}

- (void)didReceiveMemoryWarning
{
    [super didReceiveMemoryWarning];
    _image = nil;                                                      /* the decoded copy only; it is made again when needed */
    _imageView.image = nil;
    [self decodeIfNeeded];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)viewWillAppear:(BOOL)animated
{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [super viewWillAppear:animated];
    [nc addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillShowNotification object:nil];
    [nc addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillHideNotification object:nil];
    [self decodeIfNeeded];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [_field resignFirstResponder];
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self discard];
}

/* The picture for the screen is decoded at screen size on the worker queue, never on the main thread. */
- (void)decodeIfNeeded
{
    CGFloat px;
    NSData *d = _jpeg;
    __weak TGLPhotoPreviewViewController *weak = self;
    if (_image) { _imageView.image = _image; return; }
    if (_decoding || ![d length]) return;
    _decoding = YES;
    px = MAX(self.view.bounds.size.width, self.view.bounds.size.height) * [UIScreen mainScreen].scale;
    [TGLPhotoPrep previewForJPEG:d maxPixel:MIN(px, 1280) completion:^(UIImage *img) {
        TGLPhotoPreviewViewController *s = weak;
        if (!s) return;
        s->_decoding = NO;
        s->_image = img;
        s->_imageView.image = img;
    }];
}

- (void)viewDidLayoutSubviews
{
    CGRect b = self.view.bounds;
    CGFloat barH = TGL_CAPTION_BAR_H, bottom = b.size.height - _kbHeight;
    [super viewDidLayoutSubviews];
    _bar.frame = CGRectMake(0, bottom - barH, b.size.width, barH);
    _field.frame = CGRectMake(8, 8, b.size.width - 16 - (_once ? TGL_ONCE_SIDE + 8 : 0), 32);
    _once.frame = CGRectMake(b.size.width - 8 - TGL_ONCE_SIDE, 8, TGL_ONCE_SIDE, TGL_ONCE_SIDE);
    _counter.frame = CGRectMake(b.size.width - 70, 0, 62, 10);
    _imageView.frame = CGRectMake(0, 0, b.size.width, bottom - barH);
}

- (void)keyboardChanged:(NSNotification *)n
{
    CGRect kb = [[[n userInfo] objectForKey:UIKeyboardFrameEndUserInfoKey] CGRectValue];
    NSTimeInterval d = [[[n userInfo] objectForKey:UIKeyboardAnimationDurationUserInfoKey] doubleValue];
    CGRect inView = [self.view convertRect:[self.view.window convertRect:kb fromWindow:nil] fromView:nil];
    BOOL show = [[n name] isEqualToString:UIKeyboardWillShowNotification];
    _kbHeight = show ? MAX(0, self.view.bounds.size.height - inView.origin.y) : 0;
    [UIView animateWithDuration:d animations:^{ [self.view setNeedsLayout]; [self.view layoutIfNeeded]; }];
}

- (BOOL)textFieldShouldReturn:(UITextField *)tf { [tf resignFirstResponder]; return NO; }

- (BOOL)textField:(UITextField *)tf shouldChangeCharactersInRange:(NSRange)range replacementString:(NSString *)s
{
    NSUInteger n = [tf.text length] - range.length + [s length];
    if (n > TGL_CAPTION_MAX) return NO;
    _caption = [[tf.text stringByReplacingCharactersInRange:range withString:s] copy];
    _counter.hidden = n < TGL_CAPTION_MAX - 100;
    _counter.text = [NSString stringWithFormat:@"%lu", (unsigned long)(TGL_CAPTION_MAX - n)];
    return YES;
}

- (BOOL)textFieldShouldClear:(UITextField *)tf { _caption = @""; _counter.hidden = YES; return YES; }

- (void)discard
{
    [_once dismissChoices];
    if ([_jpeg length]) memset([_jpeg mutableBytes], 0, [_jpeg length]);
    _jpeg = nil;
    _caption = @"";
    _image = nil;
    _imageView.image = nil;
    _done = YES;
}

- (void)cancelTapped
{
    if (_done) return;
    [self discard];
    [delegate photoPreviewDidCancel:self];
}

- (void)sendTapped
{
    NSMutableData *j = _jpeg;
    NSString *c;
    if (_done || ![j length]) return;                                   /* a second tap while the screen is leaving */
    if (_once) _ttl = _once.ttl;
    [_once dismissChoices];
    [_field resignFirstResponder];                                      /* accepts a pending autocorrection, which changes the text */
    if (_field && [_field.text length] <= TGL_CAPTION_MAX) _caption = [_field.text copy];
    c = [(_caption ? _caption : @"") stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    _done = YES;
    _jpeg = nil;                                                        /* from here the delegate owns it */
    _image = nil;
    [delegate photoPreview:self didConfirmJPEG:j caption:c ttl:_ttl];
}
@end
