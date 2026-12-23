/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLWallpaperViewController.h"
#import "TGLWallpaperPreviewViewController.h"
#import "TGLWallpaper.h"
#import "TGLPhotoPrep.h"
#import "TGLClient.h"
#import "TGLSplitViewController.h"
#import "TGLTheme.h"
#include "tgl_wallpaper.h"

#define TGL_THUMB_W 92.0
#define TGL_THUMB_H 120.0

@interface TGLWallpaperViewController () <UIImagePickerControllerDelegate, UINavigationControllerDelegate, UIPopoverControllerDelegate>
@end

/* The tick of the chosen thumbnail: a blue disc with a white check, our own drawing. */
static UIImage *TGLTickImage(void)
{
    static UIImage *img;
    CGContextRef c;
    if (img) return img;
    UIGraphicsBeginImageContextWithOptions(CGSizeMake(26, 26), NO, 0);
    c = UIGraphicsGetCurrentContext();
    [[UIColor whiteColor] setFill];
    CGContextFillEllipseInRect(c, CGRectMake(0, 0, 26, 26));
    [[TGLTheme accentColor] setFill];
    CGContextFillEllipseInRect(c, CGRectMake(2, 2, 22, 22));
    [[UIColor whiteColor] setStroke];
    CGContextSetLineWidth(c, 2.5);
    CGContextSetLineCap(c, kCGLineCapRound);
    CGContextSetLineJoin(c, kCGLineJoinRound);
    CGContextMoveToPoint(c, 7.5, 13.5); CGContextAddLineToPoint(c, 11.5, 17.5); CGContextAddLineToPoint(c, 19, 9);
    CGContextStrokePath(c);
    img = UIGraphicsGetImageFromCurrentImageContext();
    UIGraphicsEndImageContext();
    return img;
}

@implementation TGLWallpaperViewController {
    UIScrollView *_scroll;
    UIButton *_library;
    UIActivityIndicatorView *_spinner;
    NSMutableArray *_thumbs;                      /* UIButton, in the order of _ids */
    NSMutableArray *_ids;
    UIImagePickerController *_picker;
    UIPopoverController *_popover;                /* iPad */
    NSUInteger _token;                            /* a preparation that was abandoned is dropped */
}

- (id)init
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        self.title = NSLocalizedString(@"wallpaper.title", nil);
        [nc addObserver:self selector:@selector(rebuild) name:TGLWallpaperDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(abort) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(abort) name:TGLClientEnvironmentDidChangeNotification object:nil];
    }
    return self;
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [_popover setDelegate:nil];
    [_popover dismissPopoverAnimated:NO];
    _picker.delegate = nil;
}

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[[UIScreen mainScreen] applicationFrame]];
    v.backgroundColor = [TGLTheme backgroundColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _scroll = [[UIScrollView alloc] initWithFrame:v.bounds];
    _scroll.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _scroll.alwaysBounceVertical = YES;
    [v addSubview:_scroll];
    _library = [TGLTheme buttonWithStyle:TGLButtonGrey title:NSLocalizedString(@"wallpaper.library", nil)];
    [_library addTarget:self action:@selector(libraryTapped) forControlEvents:UIControlEventTouchUpInside];
    _library.hidden = ![UIImagePickerController isSourceTypeAvailable:UIImagePickerControllerSourceTypePhotoLibrary];
    [_scroll addSubview:_library];
    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    [_scroll addSubview:_spinner];
    self.view = v;
    [self rebuild];
}

- (void)viewDidUnload
{
    _scroll = nil; _library = nil; _spinner = nil; _thumbs = nil; _ids = nil;
    [super viewDidUnload];
}

/* The thumbnails: the built-in ones, then the user's picture if there is one. */
- (void)rebuild
{
    NSString *current = [TGLWallpaper currentID];
    int i;
    if (!_scroll) return;
    [_thumbs makeObjectsPerformSelector:@selector(removeFromSuperview)];
    _thumbs = [NSMutableArray array];
    _ids = [NSMutableArray array];
    for (i = 0; i < tgl_wallpaper_count(); i++) [_ids addObject:[NSString stringWithUTF8String:tgl_wallpaper_at(i)->id]];
    if ([TGLWallpaper hasPhoto]) [_ids addObject:@TGL_WALLPAPER_PHOTO];
    for (NSString *wid in _ids) {
        UIButton *b = [UIButton buttonWithType:UIButtonTypeCustom];
        TGLWallpaperView *w = [[TGLWallpaperView alloc] initWithFrame:CGRectMake(0, 0, TGL_THUMB_W, TGL_THUMB_H) wallpaperID:wid];
        b.frame = w.frame;
        w.thumbnail = YES;
        w.layer.borderWidth = 1;
        w.layer.borderColor = [UIColor colorWithWhite:0.45 alpha:1].CGColor;
        [b addSubview:w];
        if ([wid isEqualToString:current]) {
            UIImageView *tick = [[UIImageView alloc] initWithImage:TGLTickImage()];
            tick.frame = CGRectMake(TGL_THUMB_W - 30, TGL_THUMB_H - 30, 26, 26);
            [b addSubview:tick];
            b.accessibilityTraits = UIAccessibilityTraitButton | UIAccessibilityTraitSelected;
        }
        b.accessibilityLabel = [NSString stringWithFormat:NSLocalizedString(@"wallpaper.item", nil), (long)[_thumbs count] + 1];
        [b addTarget:self action:@selector(thumbTapped:) forControlEvents:UIControlEventTouchUpInside];
        [_thumbs addObject:b];
        [_scroll addSubview:b];
    }
    [self.view setNeedsLayout];
}

- (void)viewDidLayoutSubviews
{
    CGFloat width = _scroll.bounds.size.width, gap, x0, y;
    NSInteger cols, i = 0;
    [super viewDidLayoutSubviews];
    _library.frame = CGRectMake(10, 12, width - 20, 45);
    _spinner.center = CGPointMake(width - 34, 34);
    cols = MAX(1, (NSInteger)((width - 11) / (TGL_THUMB_W + 11)));
    gap = floor((width - cols * TGL_THUMB_W) / (cols + 1));
    x0 = floor((width - cols * TGL_THUMB_W - (cols - 1) * gap) / 2);
    y = _library.hidden ? 11 : 70;
    for (UIButton *b in _thumbs) {
        b.frame = CGRectMake(x0 + (i % cols) * (TGL_THUMB_W + gap), y + (i / cols) * (TGL_THUMB_H + 11), TGL_THUMB_W, TGL_THUMB_H);
        i++;
    }
    _scroll.contentSize = CGSizeMake(width, y + ((i + cols - 1) / cols) * (TGL_THUMB_H + 11));
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return TGLIsPad() ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)presentPreview:(TGLWallpaperPreviewViewController *)preview
{
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:preview];
    if (self.presentedViewController) return;
    nav.modalPresentationStyle = UIModalPresentationFullScreen;
    [self presentViewController:nav animated:YES completion:nil];
}

- (void)thumbTapped:(UIButton *)b
{
    NSUInteger i = [_thumbs indexOfObject:b];
    if (i == NSNotFound) return;
    [self presentPreview:[[TGLWallpaperPreviewViewController alloc] initWithWallpaperID:[_ids objectAtIndex:i]]];
}

/* ---- the library ---- */

- (void)alert:(NSString *)text
{
    [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:text delegate:nil
                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
}

- (void)showPopover
{
    [_popover presentPopoverFromRect:_library.frame inView:_scroll permittedArrowDirections:UIPopoverArrowDirectionAny animated:YES];
}

- (void)libraryTapped
{
    if (_picker || [_spinner isAnimating]) return;
    if (![TGLPhotoPrep libraryAllowed]) { [self alert:NSLocalizedString(@"chat.photo.denied.library", nil)]; return; }
    _picker = [[UIImagePickerController alloc] init];
    _picker.sourceType = UIImagePickerControllerSourceTypePhotoLibrary;
    _picker.mediaTypes = [NSArray arrayWithObject:@"public.image"];
    _picker.delegate = self;
    if (TGLIsPad()) {
        _popover = [[UIPopoverController alloc] initWithContentViewController:_picker];
        _popover.delegate = self;
        [self showPopover];
    } else {
        [self presentViewController:_picker animated:YES completion:nil];
    }
}

/* then: runs once the picker is gone. */
- (void)closePickerAnimated:(BOOL)animated then:(void (^)(void))then
{
    UIImagePickerController *p = _picker;
    p.delegate = nil;
    _picker = nil;
    if (_popover) {
        [_popover setDelegate:nil];
        [_popover dismissPopoverAnimated:animated];
        _popover = nil;
    } else if (p && self.presentedViewController == p) {
        [self dismissViewControllerAnimated:animated completion:then];
        return;
    }
    if (then) then();
}

- (void)imagePickerControllerDidCancel:(UIImagePickerController *)picker { [self closePickerAnimated:YES then:nil]; }

- (void)popoverControllerDidDismissPopover:(UIPopoverController *)pc
{
    _popover = nil;
    _picker.delegate = nil;
    _picker = nil;
}

- (void)imagePickerController:(UIImagePickerController *)picker didFinishPickingMediaWithInfo:(NSDictionary *)info
{
    NSURL *url = [info objectForKey:UIImagePickerControllerReferenceURL];
    NSUInteger token = ++_token;
    __weak TGLWallpaperViewController *weak = self;
    [_spinner startAnimating];
    [self closePickerAnimated:YES then:^{
        [TGLWallpaper preparePhotoAtAssetURL:url completion:^(UIImage *photo) {
            TGLWallpaperViewController *s = weak;
            if (!s || s->_token != token) return;
            [s->_spinner stopAnimating];
            if (!s.view.window || s.navigationController.topViewController != s) return;       /* the user went elsewhere */
            if (!photo) [s alert:NSLocalizedString(@"chat.photo.unreadable", nil)];
            else [s presentPreview:[[TGLWallpaperPreviewViewController alloc] initWithPhoto:photo]];
        }];
    }];
}

/* Logout or another server: nothing of the flow stays. */
- (void)abort
{
    _token++;
    [_spinner stopAnimating];
    [self closePickerAnimated:NO then:nil];
    if (self.presentedViewController) [self dismissViewControllerAnimated:NO completion:nil];
}

- (void)willRotateToInterfaceOrientation:(UIInterfaceOrientation)o duration:(NSTimeInterval)d
{
    [super willRotateToInterfaceOrientation:o duration:d];
    [_popover dismissPopoverAnimated:NO];
}

- (void)didRotateFromInterfaceOrientation:(UIInterfaceOrientation)from
{
    [super didRotateFromInterfaceOrientation:from];
    if (_popover) [self showPopover];
}

@end
