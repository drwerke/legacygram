/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLWelcomeViewController.m */
#import "TGLWelcomeViewController.h"
#import "TGLTheme.h"
#import "TGLClient.h"
#import "TGLServerViewController.h"

@implementation TGLWelcomeViewController {
    UIImageView *_emblem;
    UILabel *_title, *_desc, *_note;
    UIButton *_start, *_server, *_keys;
}

@synthesize startHandler, serverHandler, keysHandler;

- (void)viewDidLoad
{
    [super viewDidLoad];
    _emblem = [[UIImageView alloc] initWithImage:[TGLTheme emblem]];
    _emblem.contentMode = UIViewContentModeScaleAspectFit;
    _title = [TGLBaseViewController labelWithFont:[UIFont boldSystemFontOfSize:32] color:[TGLTheme primaryTextColor]];
    _title.text = NSLocalizedString(@"app.name", nil);
    _desc = [TGLBaseViewController labelWithFont:[UIFont systemFontOfSize:16] color:[TGLTheme primaryTextColor]];
    _desc.text = NSLocalizedString(@"welcome.description", nil);
    _note = [TGLBaseViewController labelWithFont:[UIFont systemFontOfSize:13] color:[TGLTheme secondaryTextColor]];
    _note.text = NSLocalizedString(@"welcome.unofficial", nil);
    _start = [TGLTheme buttonWithStyle:TGLButtonBlue title:NSLocalizedString(@"welcome.start", nil)];
    [_start addTarget:self action:@selector(startTapped) forControlEvents:UIControlEventTouchUpInside];
    _server = [UIButton buttonWithType:UIButtonTypeCustom];
    _server.titleLabel.font = [UIFont systemFontOfSize:13];
    [_server setTitleColor:[TGLTheme accentColor] forState:UIControlStateNormal];
    [_server addTarget:self action:@selector(serverTapped) forControlEvents:UIControlEventTouchUpInside];
    _keys = [UIButton buttonWithType:UIButtonTypeCustom];
    _keys.titleLabel.font = [UIFont systemFontOfSize:13];
    [_keys setTitleColor:[TGLTheme accentColor] forState:UIControlStateNormal];
    [_keys setTitle:NSLocalizedString(@"welcome.keys", nil) forState:UIControlStateNormal];
    [_keys addTarget:self action:@selector(keysTapped) forControlEvents:UIControlEventTouchUpInside];
    for (UIView *v in [NSArray arrayWithObjects:_emblem, _title, _desc, _note, _start, _server, _keys, nil])
        [self.scrollView addSubview:v];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [_server setTitle:[NSString stringWithFormat:NSLocalizedString(@"server.link", nil),
                       [TGLServerViewController nameForTest:[[TGLClient sharedClient] testServer]]] forState:UIControlStateNormal];
    [self.navigationController setNavigationBarHidden:YES animated:animated];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [self.navigationController setNavigationBarHidden:NO animated:animated];
}

- (void)serverTapped
{
    if (self.serverHandler) self.serverHandler();
}

- (void)keysTapped
{
    if (self.keysHandler) self.keysHandler();
}

- (void)startTapped
{
    if (self.startHandler) self.startHandler();
}

- (void)layoutContent
{
    CGRect col = [self columnFrame];
    CGFloat h = self.scrollView.bounds.size.height;
    CGFloat side = h < 500 ? 96 : 128;
    CGFloat total = side + 18 + 40 + 10 + 24 + 14 + 36 + 34 + 45 + 40;
    CGFloat y = (h - total) / 2 - 10;
    CGFloat btnW = col.size.width - 2 * 30;
    if (y < 16) y = 16;
    _emblem.frame = CGRectMake(col.origin.x + floor((col.size.width - side) / 2), y, side, side);
    y = CGRectGetMaxY(_emblem.frame) + 18;
    _title.frame = CGRectMake(col.origin.x, y, col.size.width, 40);
    y = [self placeLabel:_desc atY:CGRectGetMaxY(_title.frame) + 6 margin:24];
    y = [self placeLabel:_note atY:y + 10 margin:30];
    _start.frame = CGRectMake(col.origin.x + 30, y + 34, btnW, 45);
    /* Side by side, both small and discreet: the server line and the API keys link. */
    _server.frame = CGRectMake(col.origin.x, CGRectGetMaxY(_start.frame) + 6, floor(col.size.width * 0.6), 34);
    _keys.frame = CGRectMake(CGRectGetMaxX(_server.frame), _server.frame.origin.y, col.size.width - _server.frame.size.width, 34);
    [self setContentHeight:CGRectGetMaxY(_server.frame) + 14];
}

@end
