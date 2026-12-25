/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLProfileViewController.m */
#import "TGLPlural.h"
#import "TGLEmojiText.h"
#import "TGLProfileViewController.h"
#import "TGLManageViewController.h"
#import "TGLGroups.h"
#import "TGLClient.h"
#import "TGLConversationViewController.h"
#import "TGLSplitViewController.h"
#import "TGLCountries.h"
#import "TGLErrorText.h"
#import "TGLShared.h"
#import "TGLImages.h"
#import "TGLPhotoViewerController.h"
#import "TGLTheme.h"
#import "TGLCalls.h"
#import "TGLSharedViewController.h"
#import <QuartzCore/QuartzCore.h>
#import "TGLSecretViews.h"

enum { kSheetPhone = 1, kSheetMute, kSheetDelete };
enum { kAlertPlain = 0, kAlertNeedsNet };

typedef NS_ENUM(NSInteger, TGLProfileRowKind) {
    TGLRowPhone, TGLRowUsername, TGLRowAbout, TGLRowInvite, TGLRowMembers, TGLRowOnline, TGLRowCommon,
    TGLRowSend, TGLRowMute, TGLRowAdd, TGLRowDelete, TGLRowCall, TGLRowStrip, TGLRowShared, TGLRowSearch, TGLRowManage, TGLRowSecret
};

/* A cell with a small blue caption and a value below it that may wrap over many lines (a bio). */
@interface TGLProfileInfoCell : UITableViewCell
@property (nonatomic, readonly) UILabel *captionLabel;
@property (nonatomic, readonly) TGLEmojiLabel *valueLabel;
+ (CGFloat)heightForValue:(NSString *)value width:(CGFloat)width;
@end

@implementation TGLProfileInfoCell {
    UILabel *_caption;
    TGLEmojiLabel *_value;
}
@synthesize captionLabel = _caption, valueLabel = _value;

+ (CGFloat)heightForValue:(NSString *)value width:(CGFloat)width
{
    CGSize s = [TGLEmojiText sizeOfText:value font:[UIFont systemFontOfSize:16] constrainedToWidth:MAX(width - 60, 100)];
    return MAX(52, ceil(s.height) + 34);
}

- (id)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)rid
{
    self = [super initWithStyle:UITableViewCellStyleDefault reuseIdentifier:rid];
    if (self) {
        _caption = [[UILabel alloc] initWithFrame:CGRectZero];
        _caption.backgroundColor = [UIColor clearColor];
        _caption.font = [UIFont boldSystemFontOfSize:13];
        _caption.textColor = [TGLTheme accentColor];
        _value = [[TGLEmojiLabel alloc] initWithFrame:CGRectZero];
        _value.font = [UIFont systemFontOfSize:16];
        _value.numberOfLines = 0;
        [self.contentView addSubview:_caption];
        [self.contentView addSubview:_value];
    }
    return self;
}

- (void)layoutSubviews
{
    CGRect b;
    [super layoutSubviews];
    b = self.contentView.bounds;
    _caption.frame = CGRectMake(15, 8, b.size.width - 30, 16);
    _value.frame = CGRectMake(15, 25, b.size.width - 30, MAX(b.size.height - 33, 20));
}
@end

@implementation TGLProfileViewController {
    TGLPeer *_peer;
    TGLProfile *_profile;
    NSArray *_rows;                              /* NSDictionary: kind, caption, value */
    BOOL _loading, _loadedOnce, _dead, _openingViewer;
    NSError *_loadError;
    UIView *_header;
    UIButton *_avatarButton;
    TGLEmojiLabel *_nameLabel;
    UILabel *_statusLabel;
    TGLAvatarSource *_avatarSource;
    CGRect _sheetRect;
    NSString *_copyValue;
    NSArray *_muteSeconds;
    UILabel *_toast;
    TGLSharedSession *_shared;
    TGLSharedStripCell *_strip;
    BOOL _manageable;                            /* a group or channel we are in */
}

- (id)initWithPeer:(TGLPeer *)peer
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        __weak TGLProfileViewController *weak = self;
        _peer = peer;
        self.title = NSLocalizedString(@"profile.title", nil);
        _rows = [NSArray array];
        _avatarSource = [[TGLAvatarSource alloc] init];
        _avatarSource.changed = ^{ [weak updateAvatar]; };
        [nc addObserver:self selector:@selector(storeChanged) name:TGLChatsDialogsDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(storeChanged) name:TGLChatsContactsDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(storeChanged) name:TGLChatsSelfPhotoDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(connectionChanged) name:TGLClientConnectionDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(sessionEnded) name:TGLClientLoggedOutNotification object:nil];
        _shared = [[TGLSharedSession alloc] initWithPeer:peer];
        [nc addObserver:self selector:@selector(storeChanged) name:TGLSharedSessionDidChangeNotification object:_shared];
    }
    return self;
}

- (void)dealloc
{
    _dead = YES;
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (BOOL)isMe
{
    return _peer.type == TGLPeerTypeUser && _peer.peerID == [[[TGLClient sharedClient] loginInfo] userID];
}

/* ---- view ---- */

- (void)viewDidLoad
{
    CGFloat w = self.view.bounds.size.width;
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
    _header = [[UIView alloc] initWithFrame:CGRectMake(0, 0, w, 110)];
    _header.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    _avatarButton = [UIButton buttonWithType:UIButtonTypeCustom];
    _avatarButton.frame = CGRectMake(15, 15, 80, 80);
    _avatarButton.accessibilityLabel = NSLocalizedString(@"a11y.profile.photo", nil);
    [_avatarButton addTarget:self action:@selector(avatarTapped) forControlEvents:UIControlEventTouchUpInside];
    [_header addSubview:_avatarButton];
    _nameLabel = [[TGLEmojiLabel alloc] initWithFrame:CGRectMake(108, 22, w - 123, 52)];
    _nameLabel.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    _nameLabel.font = [UIFont boldSystemFontOfSize:20];
    _nameLabel.numberOfLines = 2;
    _nameLabel.shadowColor = [UIColor whiteColor];
    _nameLabel.shadowOffset = CGSizeMake(0, 1);
    [_header addSubview:_nameLabel];
    _statusLabel = [[UILabel alloc] initWithFrame:CGRectMake(108, 70, w - 123, 20)];
    _statusLabel.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    _statusLabel.backgroundColor = [UIColor clearColor];
    _statusLabel.font = [UIFont systemFontOfSize:14];
    _statusLabel.textColor = [TGLTheme secondaryTextColor];
    _statusLabel.shadowColor = [UIColor whiteColor];
    _statusLabel.shadowOffset = CGSizeMake(0, 1);
    [_header addSubview:_statusLabel];
    self.tableView.tableHeaderView = _header;

    _toast = [[UILabel alloc] initWithFrame:CGRectZero];
    _toast.backgroundColor = [UIColor colorWithWhite:0 alpha:0.75];
    _toast.textColor = [UIColor whiteColor];
    _toast.textAlignment = NSTextAlignmentCenter;
    _toast.font = [UIFont boldSystemFontOfSize:15];
    _toast.alpha = 0;
    _toast.layer.cornerRadius = 8;
    [self.view addSubview:_toast];
    [self refreshFromStore];
}

- (void)viewDidUnload
{
    _header = nil; _avatarButton = nil; _nameLabel = nil; _statusLabel = nil; _toast = nil; _strip = nil;
    [super viewDidUnload];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    if (!_loadedOnce) {
        _loadedOnce = YES;
        [self loadRemote];
    }
    [_shared refresh];                       /* after the profile's own requests: it does not wait for this */
}

/* ---- data ---- */

- (void)sessionEnded
{
    _dead = YES;
    if (self.navigationController) [self.navigationController popToRootViewControllerAnimated:NO];
}

- (void)storeChanged { if ([self isViewLoaded]) [self refreshFromStore]; }

- (void)connectionChanged
{
    if (![self isViewLoaded]) return;
    if ([[TGLClient sharedClient] connectionState] == TGLConnectionStateConnected && !_loading && !_profile.loaded) [self loadRemote];
    if ([[TGLClient sharedClient] connectionState] == TGLConnectionStateConnected && _shared.error) [_shared refresh];
}

/* What the store knows now, without the network. */
- (void)refreshFromStore
{
    __weak TGLProfileViewController *weak = self;
    [[TGLChats sharedChats] profileForPeer:_peer completion:^(TGLProfile *p, NSError *e) {
        TGLProfileViewController *s = weak;
        if (!s || s->_dead || !p) return;
        s->_profile = p;
        [s rebuild];
    }];
    if (_peer.type == TGLPeerTypeUser) return;
    [TGLGroups run:TGLGroupOpRights peer:_peer args:nil completion:^(TGLGroupResult *r, NSError *e) {
        TGLProfileViewController *s = weak;
        BOOL m;
        if (!s || s->_dead || !r.known) return;
        m = r.rights.member != 0;
        if (m == s->_manageable) return;
        s->_manageable = m;
        [s rebuild];
    }];
}

- (void)loadRemote
{
    __weak TGLProfileViewController *weak = self;
    TGLChats *chats = [TGLChats sharedChats];
    _loading = YES;
    _loadError = nil;
    [self updateBusy];
    [chats loadProfileForPeer:_peer completion:^(TGLProfile *p, NSError *e) {
        TGLProfileViewController *s = weak;
        if (!s || s->_dead) return;
        if (p) s->_profile = p;
        s->_loadError = e;
        if (e && [e code] == TGLClientErrorInterrupted) { s->_loading = NO; [s updateBusy]; return; }
        [[TGLChats sharedChats] loadProfilePhotosForPeer:s->_peer more:NO completion:^(TGLProfile *p2, NSError *e2) {
            TGLProfileViewController *s2 = weak;
            if (!s2 || s2->_dead) return;
            if (p2) s2->_profile = p2;
            s2->_loading = NO;
            [s2 updateBusy];
            [s2 rebuild];
        }];
        [s rebuild];
    }];
}

- (void)updateBusy
{
    if (_loading) {
        UIActivityIndicatorView *sp = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
        [sp startAnimating];
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithCustomView:sp];
    } else {
        self.navigationItem.rightBarButtonItem = nil;
    }
}

/* ---- header ---- */

- (NSString *)displayName
{
    TGLLoginInfo *li = [[TGLClient sharedClient] loginInfo];
    if ([self isMe]) {
        NSString *n = [[NSString stringWithFormat:@"%@ %@", li.firstName ? li.firstName : @"", li.lastName ? li.lastName : @""]
                       stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
        return [n length] ? n : NSLocalizedString(@"settings.noname", nil);
    }
    return _profile.info ? _profile.info.title : @"";
}

- (NSString *)statusText
{
    TGLDialog *d = _profile.info;
    if ([self isMe]) return NSLocalizedString(@"profile.you", nil);
    if (!d) return @"";
    if (d.peer.type == TGLPeerTypeUser) return d.statusText ? d.statusText : @"";
    {
        NSInteger n = MAX(d.members, _profile.members);
        if (d.broadcast) {
            if (n <= 0) return NSLocalizedString(@"chat.channel", nil);
            return [TGLPlural stringForKey:@"chat.subscribers.count" count:n];
        }
        if (n <= 0) return @"";
        return [TGLPlural stringForKey:@"chat.members.count" count:n];
    }
}

- (int64_t)currentPhotoID
{
    return [self isMe] ? [[TGLChats sharedChats] selfPhotoID] : _profile.info.photoID;
}

- (void)updateAvatar
{
    NSString *initials = _profile.info.initials ? _profile.info.initials : @"";
    UIImage *img;
    if ([self isMe]) {
        NSString *n = [self displayName];
        initials = [n length] ? [n substringToIndex:1] : @"";
    }
    [_avatarSource setPeerType:_peer.type peerID:_peer.peerID photoID:[self currentPhotoID] points:80];
    img = _avatarSource.image ? _avatarSource.image : [TGLTheme avatarWithInitials:initials userID:_peer.peerID size:80];
    [_avatarButton setImage:img forState:UIControlStateNormal];
}

- (void)updateHeader
{
    _nameLabel.text = [self displayName];
    _statusLabel.text = [self statusText];
    [self updateAvatar];
}

/* ---- rows ---- */

- (NSDictionary *)rowKind:(TGLProfileRowKind)k caption:(NSString *)c value:(NSString *)v
{
    return [NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithInteger:k], @"k", c ? c : @"", @"c", v ? v : @"", @"v", nil];
}

/* Recent thumbnails, then one row per kind of which there is something. */
- (NSArray *)sharedRows
{
    NSMutableArray *rows = [NSMutableArray array];
    NSInteger c;
    if ([_shared totalForCategory:TGLSharedMedia] > 0) {
        if (![_shared loadedCategory:TGLSharedMedia] && !_shared.error) [_shared loadCategory:TGLSharedMedia more:NO done:nil];
        if ([[_shared itemsForCategory:TGLSharedMedia] count])
            [rows addObject:[self rowKind:TGLRowStrip caption:nil value:nil]];
    }
    for (c = 0; c < TGLSharedCategoryCount; c++) {
        NSInteger n = [_shared totalForCategory:(TGLSharedCategory)c];
        if (n > 0) [rows addObject:[self rowKind:TGLRowShared caption:TGLSharedTitle((TGLSharedCategory)c)
                                           value:[NSString stringWithFormat:@"%ld", (long)n]]];
    }
    return rows;
}

- (void)rebuild
{
    NSMutableArray *info = [NSMutableArray array], *actions = [NSMutableArray array];
    TGLProfile *p = _profile;
    TGLLoginInfo *li = [[TGLClient sharedClient] loginInfo];
    BOOL me = [self isMe], user = _peer.type == TGLPeerTypeUser;
    NSString *phone = me ? li.userPhone : p.phone, *uname = me ? li.username : p.username;
    if (user && [phone length])
        [info addObject:[self rowKind:TGLRowPhone caption:NSLocalizedString(@"profile.phone", nil) value:[TGLCountries displayPhone:phone]]];
    if ([uname length])
        [info addObject:[self rowKind:TGLRowUsername caption:NSLocalizedString(@"profile.username", nil) value:[@"@" stringByAppendingString:uname]]];
    if ([p.about length])
        [info addObject:[self rowKind:TGLRowAbout caption:user ? NSLocalizedString(@"profile.bio", nil) : NSLocalizedString(@"profile.description", nil)
                              value:p.about]];
    if (!user && [p.inviteLink length])
        [info addObject:[self rowKind:TGLRowInvite caption:NSLocalizedString(@"profile.invite", nil) value:p.inviteLink]];
    if (!user && p.members > 0)
        [info addObject:[self rowKind:TGLRowMembers caption:NSLocalizedString(@"profile.members", nil)
                              value:[NSString stringWithFormat:@"%ld", (long)p.members]]];
    if (!user && p.online > 0)
        [info addObject:[self rowKind:TGLRowOnline caption:NSLocalizedString(@"profile.online", nil)
                              value:[NSString stringWithFormat:@"%ld", (long)p.online]]];
    if (user && !me && p.commonChats > 0)
        [info addObject:[self rowKind:TGLRowCommon caption:NSLocalizedString(@"profile.common", nil)
                              value:[NSString stringWithFormat:@"%ld", (long)p.commonChats]]];
    if (!user && _manageable)
        [actions addObject:[self rowKind:TGLRowManage caption:NSLocalizedString(@"groups.manage", nil) value:nil]];
    if (!me && p.info.canWrite) [actions addObject:[self rowKind:TGLRowSend caption:NSLocalizedString(@"profile.send", nil) value:nil]];
    if (p.info) [actions addObject:[self rowKind:TGLRowSearch caption:NSLocalizedString(@"profile.search", nil) value:nil]];
    if (user && !me && !p.isBot && !p.isDeleted && [[TGLCalls shared] canCallPeer:_peer])
        [actions addObject:[self rowKind:TGLRowCall caption:NSLocalizedString(@"profile.voicecall", nil) value:nil]];
    if (user && !me && p.info && !p.isBot && !p.isDeleted)
        [actions addObject:[self rowKind:TGLRowSecret caption:NSLocalizedString(@"secret.start", nil) value:nil]];
    if (!me && p.info) [actions addObject:[self rowKind:TGLRowMute caption:NSLocalizedString(@"profile.notifications", nil)
                                                  value:p.info.muted ? NSLocalizedString(@"profile.muted", nil) : NSLocalizedString(@"profile.unmuted", nil)]];
    if (user && !me && !p.isBot && !p.isDeleted) {
        if (p.isContact) [actions addObject:[self rowKind:TGLRowDelete caption:NSLocalizedString(@"profile.delete", nil) value:nil]];
        else if ([p.phone length]) [actions addObject:[self rowKind:TGLRowAdd caption:NSLocalizedString(@"profile.add", nil) value:nil]];
    }
    {
        NSMutableArray *sections = [NSMutableArray array];
        NSArray *shared = [self sharedRows];
        if ([info count]) [sections addObject:info];
        if ([shared count]) [sections addObject:shared];
        if ([actions count]) [sections addObject:actions];
        _rows = sections;
    }
    [self updateHeader];
    [self updateFooter];
    [self.tableView reloadData];
}

- (NSDictionary *)rowAtIndexPath:(NSIndexPath *)ip
{
    NSArray *sec = (NSUInteger)ip.section < [_rows count] ? [_rows objectAtIndex:ip.section] : nil;
    return (NSUInteger)ip.row < [sec count] ? [sec objectAtIndex:ip.row] : nil;
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return (NSInteger)[_rows count]; }
- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[[_rows objectAtIndex:s] count]; }

- (BOOL)isInfoRow:(NSDictionary *)r
{
    NSInteger k = [[r objectForKey:@"k"] integerValue];
    return k <= TGLRowCommon && k != TGLRowMembers && k != TGLRowOnline && k != TGLRowCommon;
}

- (CGFloat)tableView:(UITableView *)tv heightForRowAtIndexPath:(NSIndexPath *)ip
{
    NSDictionary *r = [self rowAtIndexPath:ip];
    if ([[r objectForKey:@"k"] integerValue] == TGLRowStrip && r) return TGL_SHARED_STRIP_HEIGHT;
    if (r && [self isInfoRow:r]) return [TGLProfileInfoCell heightForValue:[r objectForKey:@"v"] width:tv.bounds.size.width];
    return 44;
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    NSDictionary *r = [self rowAtIndexPath:ip];
    NSInteger k = [[r objectForKey:@"k"] integerValue];
    UITableViewCell *cell;
    if (!r) return [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    if ([self isInfoRow:r]) {
        TGLProfileInfoCell *ic = (TGLProfileInfoCell *)[tv dequeueReusableCellWithIdentifier:@"info"];
        if (!ic) ic = [[TGLProfileInfoCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"info"];
        ic.captionLabel.text = [r objectForKey:@"c"];
        ic.valueLabel.text = [r objectForKey:@"v"];
        ic.selectionStyle = (k == TGLRowAbout) ? UITableViewCellSelectionStyleNone : UITableViewCellSelectionStyleBlue;
        return ic;
    }
    if (k == TGLRowStrip) {
        if (!_strip) _strip = [[TGLSharedStripCell alloc] initWithSession:_shared screen:self];
        [_strip reload];
        return _strip;
    }
    if (k == TGLRowMembers || k == TGLRowOnline || k == TGLRowCommon || k == TGLRowMute || k == TGLRowShared) {
        cell = [tv dequeueReusableCellWithIdentifier:@"value"];
        if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:@"value"];
        cell.textLabel.text = [r objectForKey:@"c"];
        cell.detailTextLabel.text = [r objectForKey:@"v"];
        cell.textLabel.textAlignment = NSTextAlignmentLeft;
        cell.textLabel.textColor = [UIColor blackColor];
        cell.accessoryType = k == TGLRowMute || k == TGLRowShared ? UITableViewCellAccessoryDisclosureIndicator : UITableViewCellAccessoryNone;
        cell.selectionStyle = k == TGLRowMute || k == TGLRowShared ? UITableViewCellSelectionStyleBlue : UITableViewCellSelectionStyleNone;
        return cell;
    }
    cell = [tv dequeueReusableCellWithIdentifier:@"button"];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"button"];
    cell.textLabel.text = [r objectForKey:@"c"];
    cell.textLabel.textAlignment = NSTextAlignmentCenter;
    cell.textLabel.textColor = k == TGLRowDelete ? [TGLTheme destructiveColor] : [TGLTheme accentColor];
    cell.accessoryType = UITableViewCellAccessoryNone;
    cell.selectionStyle = UITableViewCellSelectionStyleBlue;
    return cell;
}

/* The explanation when the rest could not be had (offline, private, ...): what is shown is what is known. */
- (NSString *)footerText
{
    if (_loading || _profile.loaded || !_loadError) return nil;
    switch ([_loadError code]) {
    case -4: case -5: case -9: case TGLClientErrorOffline:
        return NSLocalizedString(@"profile.offline", nil);
    case TGLClientErrorInterrupted:
        return nil;
    default:
        return [TGLErrorText messageForError:_loadError];
    }
}

- (void)updateFooter
{
    NSString *t = [self footerText];
    if (!t && _shared.error && [_shared totalForCategory:TGLSharedMedia] < 0 && _profile.loaded)
        t = NSLocalizedString(@"shared.offline", nil);
    CGFloat w = self.tableView.bounds.size.width;
    UIView *v;
    UILabel *l;
    if (!t) {
        self.tableView.tableFooterView = nil;
        return;
    }
    v = [[UIView alloc] initWithFrame:CGRectMake(0, 0, w, 70)];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    l = [TGLTheme explanationLabelWithFrame:CGRectMake(20, 12, w - 40, 50)];
    l.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    l.text = t;
    [v addSubview:l];
    self.tableView.tableFooterView = v;
}

/* ---- taps ---- */

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    NSDictionary *r = [self rowAtIndexPath:ip];
    NSInteger k = [[r objectForKey:@"k"] integerValue];
    _sheetRect = [tv rectForRowAtIndexPath:ip];
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (!r) return;
    switch (k) {
    case TGLRowPhone:    [self phoneTapped]; break;
    case TGLRowUsername: [self copyValue:[r objectForKey:@"v"]]; break;
    case TGLRowInvite:   [self copyValue:[r objectForKey:@"v"]]; break;
    case TGLRowSend:     [self sendTapped]; break;
    case TGLRowSearch:   [self searchTapped]; break;
    case TGLRowManage:   [self.navigationController pushViewController:[[TGLManageViewController alloc] initWithPeer:_peer] animated:YES]; break;
    case TGLRowCall:     [[TGLCalls shared] startCallToPeer:_peer]; break;
    case TGLRowSecret:   TGLSecretStart(_peer.peerID, self.navigationController); break;
    case TGLRowMute:     [self muteTapped]; break;
    case TGLRowAdd:      [self addTapped]; break;
    case TGLRowDelete:   [self deleteTapped]; break;
    case TGLRowShared:   [self sharedTapped:[r objectForKey:@"c"]]; break;
    default: break;
    }
}

- (void)sharedTapped:(NSString *)title
{
    NSInteger c;
    for (c = 0; c < TGLSharedCategoryCount; c++)
        if ([TGLSharedTitle((TGLSharedCategory)c) isEqualToString:title]) {
            [self.navigationController pushViewController:TGLSharedScreen(_shared, (TGLSharedCategory)c) animated:YES];
            return;
        }
}

- (void)showToast:(NSString *)text
{
    CGRect b = self.view.bounds;
    CGSize s = [text sizeWithFont:_toast.font];
    _toast.text = text;
    _toast.frame = CGRectMake(floor((b.size.width - s.width - 32) / 2), floor(self.tableView.contentOffset.y + b.size.height / 2),
                              ceil(s.width) + 32, 40);
    _toast.alpha = 1;
    [UIView animateWithDuration:0.4 delay:1.0 options:0 animations:^{ _toast.alpha = 0; } completion:nil];
}

/* Copies only on the user's tap, only that value. */
- (void)copyValue:(NSString *)v
{
    if (![v length]) return;
    [UIPasteboard generalPasteboard].string = v;
    [self showToast:NSLocalizedString(@"profile.copied", nil)];
}

/* iPad: anchored to the row that was tapped (it is still selected, or just was: _sheetRect). */
- (void)showSheet:(UIActionSheet *)s
{
    if (TGLIsPad()) [s showFromRect:_sheetRect inView:self.tableView animated:YES];
    else [s showInView:self.view];
}

- (void)phoneTapped
{
    NSString *digits = [self isMe] ? [[[TGLClient sharedClient] loginInfo] userPhone] : _profile.phone;
    UIActionSheet *s;
    BOOL canCall = [digits length] && [[UIApplication sharedApplication] canOpenURL:[NSURL URLWithString:@"tel://1"]];
    if (![digits length]) return;
    _copyValue = [@"+" stringByAppendingString:digits];
    s = canCall ? [[UIActionSheet alloc] initWithTitle:[TGLCountries displayPhone:digits] delegate:self
                                     cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil) destructiveButtonTitle:nil
                                     otherButtonTitles:NSLocalizedString(@"profile.call", nil), NSLocalizedString(@"profile.copy", nil), nil]
                : [[UIActionSheet alloc] initWithTitle:[TGLCountries displayPhone:digits] delegate:self
                                     cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil) destructiveButtonTitle:nil
                                     otherButtonTitles:NSLocalizedString(@"profile.copy", nil), nil];
    s.tag = kSheetPhone;
    [self showSheet:s];
}

- (void)sendTapped
{
    UINavigationController *nav = self.navigationController;
    UIViewController *vc;
    for (vc in nav.viewControllers) {                      /* came from this very chat: go back to it */
        if ([vc isKindOfClass:[TGLConversationViewController class]] && [(TGLConversationViewController *)vc showsChatOfPeer:_peer]) {
            [nav popToViewController:vc animated:YES];
            return;
        }
    }
    if ([TGLSplitViewController showPeer:_peer]) return;
    [nav pushViewController:[[TGLConversationViewController alloc] initWithPeer:_peer] animated:YES];
}

/* To the chat, then into its search. */
- (void)searchTapped
{
    TGLPeer *peer = _peer;
    [self sendTapped];
    dispatch_async(dispatch_get_main_queue(), ^{
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLSearchInChatNotification object:nil
                                                          userInfo:[NSDictionary dictionaryWithObject:peer forKey:@"peer"]];
    });
}

- (void)muteTapped
{
    UIActionSheet *s;
    if (_profile.info.muted) {
        s = [[UIActionSheet alloc] initWithTitle:nil delegate:self cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                          destructiveButtonTitle:nil otherButtonTitles:NSLocalizedString(@"profile.unmute", nil), nil];
        _muteSeconds = [NSArray arrayWithObject:[NSNumber numberWithInt:0]];
    } else {
        s = [[UIActionSheet alloc] initWithTitle:nil delegate:self cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                          destructiveButtonTitle:nil
                               otherButtonTitles:NSLocalizedString(@"profile.mute.1h", nil), NSLocalizedString(@"profile.mute.8h", nil),
                                                 NSLocalizedString(@"profile.mute.2d", nil), NSLocalizedString(@"profile.mute.forever", nil), nil];
        _muteSeconds = [NSArray arrayWithObjects:[NSNumber numberWithInt:3600], [NSNumber numberWithInt:8 * 3600],
                        [NSNumber numberWithInt:2 * 86400], [NSNumber numberWithInt:-1], nil];
    }
    s.tag = kSheetMute;
    [self showSheet:s];
}

- (void)alertText:(NSString *)text
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:text delegate:nil
                                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
    [a show];
}

- (void)addTapped
{
    __weak TGLProfileViewController *weak = self;
    NSString *phone = _profile.phone, *name = _profile.info.title;
    if (![phone length]) return;
    [[TGLChats sharedChats] addContactWithPhone:phone firstName:([name length] ? name : @"-") lastName:@""
                                     completion:^(TGLPeer *peer, NSError *error) {
        TGLProfileViewController *s = weak;
        if (!s || s->_dead) return;
        if (error && ![TGLErrorText isHandledGlobally:error]) [s alertText:[TGLErrorText messageForError:error]];
        else [s refreshFromStore];
    }];
}

- (void)deleteTapped
{
    UIActionSheet *s = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"profile.delete.confirm", nil) delegate:self
                                          cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                                     destructiveButtonTitle:NSLocalizedString(@"profile.delete", nil) otherButtonTitles:nil];
    s.tag = kSheetDelete;
    [self showSheet:s];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    __weak TGLProfileViewController *weak = self;
    if (index < 0 || index == [sheet cancelButtonIndex]) return;          /* -1: an iPad popover closed by a tap outside */
    if (sheet.tag == kSheetPhone) {
        BOOL hasCall = [sheet numberOfButtons] == 3;
        if (hasCall && index == 0) {
            NSURL *u = [NSURL URLWithString:[@"tel://" stringByAppendingString:[_copyValue substringFromIndex:1]]];
            if (u) [[UIApplication sharedApplication] openURL:u];
        } else {
            [self copyValue:_copyValue];
        }
    } else if (sheet.tag == kSheetMute) {
        NSInteger sec;
        if ((NSUInteger)index >= [_muteSeconds count]) return;
        sec = [[_muteSeconds objectAtIndex:index] integerValue];
        [[TGLChats sharedChats] setMuteForPeer:_peer seconds:sec completion:^(NSError *error) {
            TGLProfileViewController *s = weak;
            if (!s || s->_dead) return;
            if (error && ![TGLErrorText isHandledGlobally:error]) [s alertText:[TGLErrorText messageForError:error]];
            [s refreshFromStore];
        }];
    } else if (sheet.tag == kSheetDelete) {
        TGLContact *target = nil;
        for (TGLContact *c in [TGLChats sharedChats].contacts) if ([c.peer isEqual:_peer]) { target = c; break; }
        if (!target) return;
        [[TGLChats sharedChats] deleteContact:target completion:^(NSError *error) {
            TGLProfileViewController *s = weak;
            if (!s || s->_dead) return;
            if (error && ![TGLErrorText isHandledGlobally:error]) [s alertText:[TGLErrorText messageForError:error]];
            else [s refreshFromStore];
        }];
    }
}

/* ---- the pictures ---- */

- (void)avatarTapped
{
    __weak TGLProfileViewController *weak = self;
    TGLChats *chats = [TGLChats sharedChats];
    if (_openingViewer) return;
    if ([_profile.photos count] > 0) { [self openViewer]; return; }
    if ([self currentPhotoID] == 0) return;
    /* The list is not there yet (offline, or still loading): ask once, then open or say why not. */
    _openingViewer = YES;
    [chats loadProfilePhotosForPeer:_peer more:NO completion:^(TGLProfile *p, NSError *e) {
        TGLProfileViewController *s = weak;
        if (!s || s->_dead) return;
        s->_openingViewer = NO;
        if (p) { s->_profile = p; [s rebuild]; }
        if ([p.photos count] > 0) [s openViewer];
        else if (e && ![TGLErrorText isHandledGlobally:e]) [s alertText:[TGLErrorText messageForError:e]];
    }];
}

- (void)openViewer
{
    __weak TGLProfileViewController *weak = self;
    TGLPeer *peer = _peer;
    TGLPhotoViewerController *v = [[TGLPhotoViewerController alloc] initWithProfilePhotos:_profile.photos index:0 peer:peer
                                                                                     total:_profile.photoTotal
                                                                                  loadMore:^(void (^done)(NSArray *, NSInteger)) {
        [[TGLChats sharedChats] loadProfilePhotosForPeer:peer more:YES completion:^(TGLProfile *p, NSError *e) {
            TGLProfileViewController *s = weak;
            if (s && p && !s->_dead) s->_profile = p;
            done(p ? p.photos : nil, p ? p.photoTotal : -1);
        }];
    }];
    [self presentViewController:v animated:YES completion:nil];
}

@end
