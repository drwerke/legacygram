/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLWallpaperPreviewViewController.h"
#import "TGLWallpaper.h"
#import "TGLTheme.h"
#include "tgl_wallpaper.h"

@implementation TGLWallpaperPreviewViewController {
    NSString *_wallpaperID;
    UIImage *_photo;
    UIView *_area;                                /* as large as a conversation: on iPad narrower than the screen */
    UIView *_date, *_incoming, *_outgoing;
}

- (id)initWithWallpaperID:(NSString *)wallpaperID photo:(UIImage *)photo
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _wallpaperID = [wallpaperID copy];
        _photo = photo;
        self.title = NSLocalizedString(@"wallpaper.preview", nil);
        self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                                                 style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"wallpaper.set", nil)
                                                                                  style:UIBarButtonItemStyleDone target:self action:@selector(setTapped)];
    }
    return self;
}

- (id)initWithWallpaperID:(NSString *)wallpaperID { return [self initWithWallpaperID:wallpaperID photo:nil]; }
- (id)initWithPhoto:(UIImage *)photo { return [self initWithWallpaperID:nil photo:photo]; }

- (UIView *)bubble:(BOOL)out text:(NSString *)text
{
    UIImageView *v = [[UIImageView alloc] initWithImage:
        [TGLTheme stretchableImageNamed:out ? @"TGLBubbleOut" : @"TGLBubbleIn"
                                   caps:out ? UIEdgeInsetsMake(17, 16, 17, 23) : UIEdgeInsetsMake(17, 23, 17, 16)]];
    UILabel *l = [[UILabel alloc] initWithFrame:CGRectZero];
    UIFont *font = [UIFont systemFontOfSize:16];
    CGSize ts = [text sizeWithFont:font constrainedToSize:CGSizeMake(210, 200) lineBreakMode:NSLineBreakByWordWrapping];
    l.backgroundColor = [UIColor clearColor];
    l.font = font;
    l.numberOfLines = 0;
    l.textColor = [UIColor blackColor];
    l.text = text;
    l.frame = CGRectMake(out ? 10 : 17, 8, ceil(ts.width), ceil(ts.height));
    v.frame = CGRectMake(0, 0, ceil(ts.width) + 27, MAX(35, ceil(ts.height) + 16));
    [v addSubview:l];
    return v;
}

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[[UIScreen mainScreen] applicationFrame]];
    UIView *back;
    TGLBackdropLabel *date;
    v.backgroundColor = [UIColor blackColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _area = [[UIView alloc] initWithFrame:v.bounds];
    _area.clipsToBounds = YES;
    back = _photo ? [[TGLWallpaperView alloc] initWithFrame:_area.bounds photo:_photo]
                  : [[TGLWallpaperView alloc] initWithFrame:_area.bounds wallpaperID:_wallpaperID];
    back.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [_area addSubview:back];
    date = [[TGLBackdropLabel alloc] initWithFrame:CGRectMake(0, 0, 200, 32)];
    date.font = [UIFont boldSystemFontOfSize:12];
    date.text = NSLocalizedString(@"wallpaper.sample.date", nil);
    date.wallpaperID = _photo ? @TGL_WALLPAPER_PHOTO : _wallpaperID;
    _date = date;
    _incoming = [self bubble:NO text:NSLocalizedString(@"wallpaper.sample.in", nil)];
    _outgoing = [self bubble:YES text:NSLocalizedString(@"wallpaper.sample.out", nil)];
    [_area addSubview:_date];
    [_area addSubview:_incoming];
    [_area addSubview:_outgoing];
    [v addSubview:_area];
    self.view = v;
}

- (void)viewDidLayoutSubviews
{
    CGRect b = self.view.bounds, r;
    CGSize s = [TGLWallpaper conversationSizeForOrientation:self.interfaceOrientation];
    [super viewDidLayoutSubviews];
    s = CGSizeMake(MIN(s.width, b.size.width), MIN(s.height, b.size.height));
    _area.frame = CGRectMake(floor((b.size.width - s.width) / 2), floor((b.size.height - s.height) / 2), s.width, s.height);
    r = _date.bounds;
    _date.frame = CGRectMake(floor((s.width - r.size.width) / 2), 8, r.size.width, r.size.height);
    r = _incoming.bounds;
    _incoming.frame = CGRectMake(4, 48, r.size.width, r.size.height);
    r = _outgoing.bounds;
    _outgoing.frame = CGRectMake(s.width - 4 - r.size.width, CGRectGetMaxY(_incoming.frame) + 6, r.size.width, r.size.height);
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)cancelTapped { [self.presentingViewController dismissViewControllerAnimated:YES completion:nil]; }

- (void)setTapped
{
    __weak TGLWallpaperPreviewViewController *weak = self;
    if (!_photo) {
        [TGLWallpaper choose:_wallpaperID];
        [self cancelTapped];
        return;
    }
    self.navigationItem.rightBarButtonItem.enabled = NO;
    [TGLWallpaper savePhoto:_photo completion:^(BOOL ok) {
        TGLWallpaperPreviewViewController *s = weak;
        if (!s) return;
        if (ok) { [s cancelTapped]; return; }
        s.navigationItem.rightBarButtonItem.enabled = YES;
        [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:NSLocalizedString(@"chat.photo.unreadable", nil)
                                   delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
    }];
}

@end
