/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLInviteLinks.m */
#import "TGLInviteLinks.h"
#import "TGLGroups.h"
#import "TGLLinks.h"
#import "TGLImages.h"
#import "TGLPlural.h"
#import "TGLTheme.h"
#import "TGLSplitViewController.h"
#import "TGLConversationViewController.h"

@interface TGLInvitePreviewViewController : UIViewController
- (id)initWithHash:(NSString *)hash info:(tgl_invite_info)info opener:(void (^)(TGLPeer *))opener;
@end

@implementation TGLInvitePreviewViewController {
    NSString *_hash;
    tgl_invite_info _info;
    void (^_opener)(TGLPeer *);
    UIImageView *_avatar;
    UILabel *_name, *_count;
    UIButton *_join;
    TGLImageToken *_token;
}

- (id)initWithHash:(NSString *)hash info:(tgl_invite_info)info opener:(void (^)(TGLPeer *))opener
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _hash = [hash copy];
        _info = info;
        _opener = [opener copy];
        self.title = NSLocalizedString(@"groups.invite.title", nil);
    }
    return self;
}

- (void)dealloc { if (_token) [[TGLImages sharedImages] cancel:_token]; }

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (UILabel *)label:(CGRect)f font:(UIFont *)font
{
    UILabel *l = [[UILabel alloc] initWithFrame:f];
    l.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    l.backgroundColor = [UIColor clearColor];
    l.textAlignment = NSTextAlignmentCenter;
    l.font = font;
    [self.view addSubview:l];
    return l;
}

- (void)viewDidLoad
{
    CGFloat w;
    NSString *title = [NSString stringWithUTF8String:_info.title];
    __weak TGLInvitePreviewViewController *weak = self;
    [super viewDidLoad];
    w = self.view.bounds.size.width;
    self.view.backgroundColor = [TGLTheme backgroundColor];
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                style:UIBarButtonItemStyleBordered target:self action:@selector(cancel)];
    _avatar = [[UIImageView alloc] initWithFrame:CGRectMake(floor((w - 80) / 2), 24, 80, 80)];
    _avatar.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin;
    _avatar.image = [TGLTheme avatarWithInitials:[title length] ? [title substringWithRange:[title rangeOfComposedCharacterSequenceAtIndex:0]] : @""
                                          userID:_info.peer.id size:80];
    [self.view addSubview:_avatar];
    _name = [self label:CGRectMake(20, 116, w - 40, 26) font:[UIFont boldSystemFontOfSize:20]];
    _name.text = title;
    _count = [self label:CGRectMake(20, 144, w - 40, 20) font:[UIFont systemFontOfSize:14]];
    _count.textColor = [TGLTheme secondaryTextColor];
    _count.text = _info.request_needed ? NSLocalizedString(@"groups.invite.approval", nil)
                : [TGLPlural stringForKey:_info.broadcast ? @"chat.subscribers.count" : @"chat.members.count" count:_info.members];
    _join = [TGLTheme buttonWithStyle:TGLButtonBlue
                                title:_info.already ? NSLocalizedString(@"groups.invite.open", nil)
                                     : _info.request_needed ? NSLocalizedString(@"groups.invite.request", nil)
                                     : NSLocalizedString(@"groups.join", nil)];
    _join.frame = CGRectMake(20, 184, w - 40, _join.frame.size.height);
    _join.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    [_join addTarget:self action:@selector(confirm) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_join];
    if (_info.photo_id) {
        TGLImageSpec *spec = [[TGLImageSpec alloc] init];
        CGFloat px = 80 * [[UIScreen mainScreen] scale];
        spec.kind = TGLImageKindProfile;
        spec.peerType = TGLPeerTypeChannel;
        spec.peerID = INT64_MAX;                        /* the preview slot of the core: we are not in the chat */
        spec.photoID = _info.photo_id;
        spec.pixels = CGSizeMake(px, px);
        spec.corner = 6 * [[UIScreen mainScreen] scale];
        _token = [[TGLImages sharedImages] requestSpec:spec force:NO completion:^(UIImage *image, TGLImageState state) {
            TGLInvitePreviewViewController *s = weak;
            if (s && image) s->_avatar.image = image;
        }];
    }
}

- (void)cancel { [self dismissViewControllerAnimated:YES completion:nil]; }

- (void)open:(TGLPeer *)peer
{
    void (^opener)(TGLPeer *) = _opener;
    [self dismissViewControllerAnimated:YES completion:^{ if (opener && peer) opener(peer); }];
}

- (void)confirm
{
    __weak TGLInvitePreviewViewController *weak = self;
    if (_info.already && _info.peer.type != TGL_PEER_NONE) {
        [self open:[TGLPeer peerWithType:(TGLPeerType)_info.peer.type peerID:_info.peer.id]];
        return;
    }
    _join.enabled = NO;
    [TGLGroups run:TGLGroupOpImportInvite peer:[TGLPeer peerWithType:TGLPeerTypeNone peerID:0]
              args:[NSDictionary dictionaryWithObject:_hash forKey:@"text"] completion:^(TGLGroupResult *r, NSError *e) {
        TGLInvitePreviewViewController *s = weak;
        if (!s) return;
        s->_join.enabled = YES;
        if (e) {
            [TGLGroups alertError:e];
            if ([e code] == TGL_GROUPS_REQUESTED) [s cancel];
            return;
        }
        [s open:r.peer];
    }];
}

@end

@implementation TGLInviteLinks

+ (BOOL)openURL:(NSString *)url fromViewController:(UIViewController *)presenter
{
    char hash[80];
    NSString *h;
    __weak UIViewController *from = presenter;
    if (![url UTF8String] || !tgl_groups_parse_invite([url UTF8String], hash, sizeof hash)) return NO;
    h = [NSString stringWithUTF8String:hash];
    [TGLGroups run:TGLGroupOpCheckInvite peer:[TGLPeer peerWithType:TGLPeerTypeNone peerID:0]
              args:[NSDictionary dictionaryWithObject:h forKey:@"text"] completion:^(TGLGroupResult *r, NSError *e) {
        UIViewController *p = from;
        TGLInvitePreviewViewController *preview;
        UINavigationController *nav;
        if (!p || !p.view.window) return;                /* the person went elsewhere */
        if (e) { [TGLGroups alertError:e]; return; }
        preview = [[TGLInvitePreviewViewController alloc] initWithHash:h info:r.invite opener:^(TGLPeer *peer) {
            UIViewController *s = from;
            if (s) TGLLinksShowPeer(peer, s);
        }];
        nav = [[UINavigationController alloc] initWithRootViewController:preview];
        nav.modalPresentationStyle = UIModalPresentationFormSheet;
        [p presentViewController:nav animated:YES completion:nil];
    }];
    return YES;
}

@end
