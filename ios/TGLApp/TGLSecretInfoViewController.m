/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLSecretInfoViewController.h. */
#import "TGLSecretInfoViewController.h"
#import "TGLSecretViews.h"
#import "TGLSplitViewController.h"
#import "TGLTheme.h"
#include "tgl_e2e.h"
#include "tgl_e2e_ui.h"

/* ---- the key screen -------------------------------------------------------------------------------------- */

@interface TGLKeyPicture : UIView
@property (nonatomic, strong) NSData *vis;
@end

@implementation TGLKeyPicture
@synthesize vis;
- (void)drawRect:(CGRect)rect
{
    CGContextRef ctx = UIGraphicsGetCurrentContext();
    CGFloat cell = self.bounds.size.width / TGL_KEY_SIDE;
    int i;
    if ([self.vis length] < 36) return;
    for (i = 0; i < TGL_KEY_SIDE * TGL_KEY_SIDE; i++) {
        uint32_t c = tgl_key_color(tgl_key_cell([self.vis bytes], i));
        CGContextSetRGBFillColor(ctx, ((c >> 16) & 255) / 255.0, ((c >> 8) & 255) / 255.0, (c & 255) / 255.0, 1);
        CGContextFillRect(ctx, CGRectMake(cell * (i % TGL_KEY_SIDE), cell * (i / TGL_KEY_SIDE), cell, cell));
    }
}
@end

@interface TGLKeyViewController : UIViewController
- (id)initWithVis:(NSData *)vis name:(NSString *)name;
@end

@implementation TGLKeyViewController {
    NSData *_vis;
    NSString *_name;
    UIScrollView *_scroll;
    TGLKeyPicture *_picture;
    UILabel *_hex, *_explain;
}

- (id)initWithVis:(NSData *)vis name:(NSString *)name
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _vis = vis;
        _name = [name copy];
        self.title = NSLocalizedString(@"secret.key.title", nil);
    }
    return self;
}

- (void)viewDidLoad
{
    char hex[TGL_KEY_HEX];
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor whiteColor];
    _scroll = [[UIScrollView alloc] initWithFrame:self.view.bounds];
    _scroll.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:_scroll];
    _picture = [[TGLKeyPicture alloc] initWithFrame:CGRectZero];
    _picture.vis = _vis;
    _picture.isAccessibilityElement = YES;
    _picture.accessibilityLabel = NSLocalizedString(@"secret.key.a11y", nil);
    [_scroll addSubview:_picture];
    tgl_key_hex([_vis bytes], hex);
    _hex = [[UILabel alloc] initWithFrame:CGRectZero];
    _hex.font = [UIFont fontWithName:@"Courier-Bold" size:15];
    _hex.numberOfLines = 4;
    _hex.textAlignment = NSTextAlignmentCenter;
    _hex.text = [NSString stringWithUTF8String:hex];
    _hex.backgroundColor = [UIColor clearColor];
    [_scroll addSubview:_hex];
    _explain = [TGLTheme explanationLabelWithFrame:CGRectZero];
    _explain.numberOfLines = 0;
    _explain.text = [NSString stringWithFormat:NSLocalizedString(@"secret.key.explain", nil), _name, _name];
    [_scroll addSubview:_explain];
}

- (void)viewWillLayoutSubviews
{
    CGFloat w = self.view.bounds.size.width, side, y;
    CGSize s;
    [super viewWillLayoutSubviews];
    side = floor(MIN(MIN(w, self.view.bounds.size.height), 300.0f) * 0.8f / TGL_KEY_SIDE) * TGL_KEY_SIDE;
    _picture.frame = CGRectMake(floor((w - side) / 2), 16, side, side);
    [_picture setNeedsDisplay];
    y = 16 + side + 12;
    _hex.frame = CGRectMake(8, y, w - 16, 76);
    y += 84;
    s = [_explain sizeThatFits:CGSizeMake(w - 32, 1000)];
    _explain.frame = CGRectMake(16, y, w - 32, s.height);
    _scroll.contentSize = CGSizeMake(w, y + s.height + 20);
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o { return TGLIsPad() || o != UIInterfaceOrientationPortraitUpsideDown; }
@end

/* ---- the person ------------------------------------------------------------------------------------------ */

@interface TGLSecretInfoViewController () <UIActionSheetDelegate>
@end

@implementation TGLSecretInfoViewController {
    int32_t _chatID;
}

- (id)initWithChat:(int32_t)chatID
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) {
        _chatID = chatID;
        self.title = NSLocalizedString(@"secret.info.title", nil);
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(changed)
                                                     name:TGLSecretChatsDidChangeNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (TGLSecretChat *)chat { return [[TGLSecretChats shared] chatWithID:_chatID]; }

- (void)changed { if ([self isViewLoaded]) [self.tableView reloadData]; }

- (BOOL)hasKey { TGLSecretChat *c = [self chat]; return c.state == TGL_E2E_READY || c.state == TGL_E2E_ENDED; }

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return [self chat] ? 3 : 0; }

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return s == 1 ? [self hasKey] : 1; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLSecretChat *c = [self chat];
    UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:nil];
    if (ip.section == 0) {
        cell.imageView.image = [TGLTheme avatarWithInitials:c.initials userID:c.peerID size:44];
        cell.textLabel.text = c.name;
        cell.detailTextLabel.text = c.ttl > 0 ? [NSString stringWithFormat:NSLocalizedString(@"secret.info.timer", nil),
                                                 TGLSecretDuration(c.ttl)] : [c stateText];
        cell.selectionStyle = UITableViewCellSelectionStyleNone;
    } else if (ip.section == 1) {
        cell.textLabel.text = NSLocalizedString(@"secret.key.title", nil);
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
    } else {
        cell.textLabel.text = NSLocalizedString(@"secret.end", nil);
        cell.textLabel.textColor = [TGLTheme destructiveColor];
        cell.textLabel.textAlignment = NSTextAlignmentCenter;
    }
    return cell;
}

- (CGFloat)tableView:(UITableView *)tv heightForRowAtIndexPath:(NSIndexPath *)ip { return ip.section == 0 ? 60 : 44; }

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (ip.section == 1) {
        __weak TGLSecretInfoViewController *weak = self;
        NSString *name = [self chat].name;
        [[TGLSecretChats shared] keyOfChat:_chatID completion:^(NSData *vis) {
            TGLSecretInfoViewController *s = weak;
            if (s && vis && s.navigationController.topViewController == s)
                [s.navigationController pushViewController:[[TGLKeyViewController alloc] initWithVis:vis name:name] animated:YES];
        }];
    } else if (ip.section == 2) {
        UIActionSheet *sheet = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"secret.end.explain", nil) delegate:self
                                                  cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                                             destructiveButtonTitle:NSLocalizedString(@"secret.end", nil) otherButtonTitles:nil];
        if (TGLIsPad()) [sheet showFromRect:[tv rectForRowAtIndexPath:ip] inView:tv animated:YES];
        else [sheet showInView:self.view];
    }
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    if (index < 0 || index == [sheet cancelButtonIndex]) return;
    [[TGLSecretChats shared] discard:_chatID history:NO completion:nil];
    if ([TGLSplitViewController current]) [[TGLSplitViewController current] closeChat];
    else [self.navigationController popToRootViewControllerAnimated:YES];
}

@end
