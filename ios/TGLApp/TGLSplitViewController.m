/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSplitViewController.m */
#import "TGLSplitViewController.h"
#import "TGLConversationViewController.h"
#import "TGLSecretChatViewController.h"
#import "TGLSecretChats.h"
#import "TGLTheme.h"
#import "TGLWallpaper.h"
#include "tgl_layout.h"

NSString *const TGLSplitSelectionDidChangeNotification = @"TGLSplitSelectionDidChange";

static __weak TGLSplitViewController *sCurrent;

/* ---- nothing open --------------------------------------------------------------------------------------- */

@interface TGLPlaceholderViewController : UIViewController
@end

@implementation TGLPlaceholderViewController {
    UIImageView *_emblem;
    UILabel *_label;
}

- (void)viewDidLoad
{
    TGLWallpaperView *wall;
    [super viewDidLoad];
    wall = [[TGLWallpaperView alloc] initWithFrame:self.view.bounds wallpaperID:nil];
    wall.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:wall];
    _emblem = [[UIImageView alloc] initWithImage:[TGLTheme emblem]];
    _emblem.contentMode = UIViewContentModeScaleAspectFit;
    _emblem.alpha = 0.6;
    [self.view addSubview:_emblem];
    _label = [[TGLBackdropLabel alloc] initWithFrame:CGRectZero];
    _label.text = NSLocalizedString(@"split.placeholder", nil);
    [self.view addSubview:_label];
}

- (void)viewDidLayoutSubviews
{
    CGRect b = self.view.bounds;
    [super viewDidLayoutSubviews];
    _emblem.frame = CGRectMake(floor((b.size.width - 96) / 2), floor(b.size.height / 2) - 100, 96, 96);
    _label.frame = CGRectMake(30, CGRectGetMaxY(_emblem.frame) + 16, b.size.width - 60, 60);
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o { return YES; }

@end

/* ---- form sheet ----------------------------------------------------------------------------------------- */

@implementation TGLSheetNavigationController

+ (void)presentScreen:(UIViewController *)screen from:(UIViewController *)presenter
{
    TGLSheetNavigationController *nav = [[TGLSheetNavigationController alloc] initWithRootViewController:screen];
    nav.modalPresentationStyle = UIModalPresentationFormSheet;
    if (!screen.navigationItem.leftBarButtonItem)
        screen.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemDone
                                                                                              target:nav action:@selector(doneTapped)];
    [presenter presentViewController:nav animated:YES completion:nil];
}

- (void)doneTapped { [self.presentingViewController dismissViewControllerAnimated:YES completion:nil]; }

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o { return YES; }

@end

/* ---- the two columns ------------------------------------------------------------------------------------ */

@implementation TGLSplitViewController {
    UIViewController *_master;
    UINavigationController *_detail;
    TGLConversationViewController *_chat;
    TGLPlaceholderViewController *_placeholder;
    UIView *_divider;
    TGLPeer *_shownPeer;
    TGLSecretChatViewController *_secret;       /* instead of _chat */
    BOOL _hadRow;                 /* the chat on the right had a row in the list: losing it means it was deleted or left */
}

@synthesize shownPeer = _shownPeer;

- (id)initWithMaster:(UIViewController *)master
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _master = master;
        _placeholder = [[TGLPlaceholderViewController alloc] init];
        _detail = [[UINavigationController alloc] initWithRootViewController:_placeholder];
        [self addChildViewController:_master];
        [_master didMoveToParentViewController:self];
        [self addChildViewController:_detail];
        [_detail didMoveToParentViewController:self];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(dialogsChanged)
                                                     name:TGLChatsDialogsDidChangeNotification object:nil];
        sCurrent = self;
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

+ (TGLSplitViewController *)current { return sCurrent; }

+ (BOOL)showPeer:(TGLPeer *)peer
{
    TGLSplitViewController *s = sCurrent;
    if (!s || !peer) return NO;
    [s showPeer:peer];
    return YES;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor blackColor];
    _divider = [[UIView alloc] initWithFrame:CGRectZero];
    _divider.backgroundColor = [UIColor blackColor];
    [self.view addSubview:_master.view];
    [self.view addSubview:_detail.view];
    [self.view addSubview:_divider];
    [self layoutColumns];
}

- (void)layoutColumns
{
    CGRect b = self.view.bounds;
    tgl_split s = tgl_layout_split((int)b.size.width);
    _master.view.frame = CGRectMake(0, 0, s.master_w, b.size.height);
    _divider.frame = CGRectMake(s.divider_x, 0, s.divider_w, b.size.height);
    _detail.view.frame = CGRectMake(s.detail_x, 0, s.detail_w, b.size.height);
}

- (void)viewWillLayoutSubviews
{
    [super viewWillLayoutSubviews];
    [self layoutColumns];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o { return YES; }

/* Only our own form sheets: a call or a viewer on screen stays. */
- (void)dismissSheet
{
    UIViewController *m = self.presentedViewController;
    if ([m isKindOfClass:[TGLSheetNavigationController class]] && ![m isBeingDismissed])
        [self dismissViewControllerAnimated:YES completion:nil];
}

- (void)showPeer:(TGLPeer *)peer
{
    if (!peer) return;
    [_master.view endEditing:YES];                              /* a search field on the left */
    if (_chat && [peer isEqual:_shownPeer]) {                   /* already there: only what covers it goes */
        [self dismissSheet];
        if (_detail.topViewController != _chat) [_detail popToViewController:_chat animated:NO];
        return;
    }
    [self closeScreens];                                        /* before the new one opens its chat */
    [self dismissSheet];
    _shownPeer = peer;
    _hadRow = [[TGLChats sharedChats] dialogForPeer:peer] != nil;
    _chat = [[TGLConversationViewController alloc] initWithPeer:peer];
    [_detail setViewControllers:[NSArray arrayWithObject:_chat] animated:NO];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLSplitSelectionDidChangeNotification object:self];
}

/* The chat and any discussion pushed over it. */
- (void)closeScreens
{
    for (UIViewController *vc in [_detail.viewControllers reverseObjectEnumerator]) {
        if ([vc isKindOfClass:[TGLConversationViewController class]]) [(TGLConversationViewController *)vc closeChat];
        if ([vc isKindOfClass:[TGLSecretChatViewController class]]) [(TGLSecretChatViewController *)vc closeChat];
    }
    _secret = nil;
}

- (void)closeChat
{
    if (!_chat && !_secret) return;
    [self closeScreens];
    [self dismissSheet];
    _chat = nil;
    _shownPeer = nil;
    _hadRow = NO;
    [_detail setViewControllers:[NSArray arrayWithObject:_placeholder] animated:NO];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLSplitSelectionDidChangeNotification object:self];
}

/* Deleted here or elsewhere, left, or migrated: the row is gone from both lists (archived chats keep theirs). A contact never
 * written to has no row at all and stays. */
- (int32_t)shownSecretID { return _secret.chatID; }

- (void)showSecretChat:(int32_t)chatID
{
    [_master.view endEditing:YES];
    if (_secret && _secret.chatID == chatID) {
        [self dismissSheet];
        if (_detail.topViewController != _secret) [_detail popToViewController:_secret animated:NO];
        return;
    }
    [self closeScreens];
    [self dismissSheet];
    _chat = nil;
    _shownPeer = nil;
    _hadRow = NO;
    _secret = [[TGLSecretChatViewController alloc] initWithChat:chatID];
    [_detail setViewControllers:[NSArray arrayWithObject:_secret] animated:NO];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLSplitSelectionDidChangeNotification object:self];
}

- (void)dialogsChanged
{
    TGLChats *chats = [TGLChats sharedChats];
    if (_secret && ![[TGLSecretChats shared] chatWithID:_secret.chatID]) { [self closeChat]; return; }
    if (!_shownPeer || !chats.dialogsLoaded) return;
    if ([chats dialogForPeer:_shownPeer]) _hadRow = YES;
    else if (_hadRow) [self closeChat];
}

@end
