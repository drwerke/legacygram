/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLSettingsViewController.m */
#import "TGLSettingsViewController.h"
#import "TGLBook.h"
#import "TGLBookViewController.h"
#import "TGLApiKeys.h"
#import "TGLApiKeysViewController.h"
#import "TGLClient.h"
#import "TGLConversationViewController.h"
#import "TGLSplitViewController.h"
#import "TGLCountries.h"
#import "TGLErrorText.h"
#import "TGLGifPlayer.h"
#import "TGLTheme.h"
#import "TGLChats.h"
#import "TGLImages.h"
#import "TGLServerViewController.h"
#import "TGLStorage.h"
#import "TGLStorageViewController.h"
#import "TGLLanguageViewController.h"
#import "TGLLicensesViewController.h"
#import "TGLNotificationsViewController.h"
#import "TGLProfileViewController.h"
#import "TGLWallpaperViewController.h"

enum { kSectionProfile = 0, kSectionSaved, kSectionNotifications, kSectionWallpaper, kSectionStorage, kSectionBook, kSectionConnection, kSectionLanguage, kSectionAbout, kSectionCount };

@implementation TGLSettingsViewController {
    UIButton *_logoutButton;
    UIView *_footer;
    BOOL _busy;
    TGLAvatarSource *_avatarSource;
    NSString *_storageTotal;           /* nil until measured */
}

- (id)init
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) self.title = NSLocalizedString(@"settings.title", nil);
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
    _footer = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 320, 75)];
    _footer.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    _logoutButton = [TGLTheme buttonWithStyle:TGLButtonRed title:NSLocalizedString(@"settings.logout", nil)];
    _logoutButton.frame = CGRectMake(10, 14, 300, 45);
    _logoutButton.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    [_logoutButton addTarget:self action:@selector(logoutTapped) forControlEvents:UIControlEventTouchUpInside];
    [_footer addSubview:_logoutButton];
    self.tableView.tableFooterView = _footer;
    _avatarSource = [[TGLAvatarSource alloc] init];
    {
        __weak TGLSettingsViewController *weak = self;
        _avatarSource.changed = ^{ [weak refresh]; };       /* the picture arrived: redraw the profile row */
    }
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refresh)
                                                 name:TGLClientLoginDidChangeNotification object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refresh)
                                                 name:TGLClientConnectionDidChangeNotification object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refresh)
                                                 name:TGLBookDidChangeNotification object:nil];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refresh)
                                                 name:TGLChatsSelfPhotoDidChangeNotification object:nil];
    [self.tableView reloadData];
    {
        __weak TGLSettingsViewController *weak = self;
        [TGLStorage measure:^(TGLStorageUsage usage) {
            TGLSettingsViewController *s = weak;
            if (!s) return;
            s->_storageTotal = [TGLStorage stringForBytes:usage.total];
            [s refresh];
        }];
    }
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (void)refresh { [self.tableView reloadData]; }

/* ---- data ---- */

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return kSectionCount; }

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s
{
    return s == kSectionConnection ? 4 : s == kSectionAbout || s == kSectionWallpaper ? 2 : 1;
}

- (CGFloat)tableView:(UITableView *)tv heightForRowAtIndexPath:(NSIndexPath *)ip
{
    return ip.section == kSectionProfile ? 84 : 44;
}

- (NSString *)tableView:(UITableView *)tv titleForFooterInSection:(NSInteger)s
{
    return s == kSectionAbout ? [NSString stringWithFormat:@"%@\n\n%@", NSLocalizedString(@"settings.unofficial", nil), NSLocalizedString(@"settings.credits", nil)] : nil;
}

- (NSString *)connectionText
{
    switch ([[TGLClient sharedClient] connectionState]) {
    case TGLConnectionStateConnected: return NSLocalizedString(@"settings.conn.connected", nil);
    case TGLConnectionStateWaiting:   return NSLocalizedString(@"settings.conn.waiting", nil);
    case TGLConnectionStateSuspended: return NSLocalizedString(@"settings.conn.paused", nil);
    case TGLConnectionStateBlocked:   return NSLocalizedString(@"settings.conn.blocked", nil);
    default:                          return NSLocalizedString(@"settings.conn.connecting", nil);
    }
}

- (UITableViewCell *)cellWithStyle:(UITableViewCellStyle)style tableView:(UITableView *)tv
{
    NSString *ident = [NSString stringWithFormat:@"c%d", (int)style];
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:ident];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:style reuseIdentifier:ident];
    cell.selectionStyle = UITableViewCellSelectionStyleNone;
    cell.imageView.image = nil;
    cell.accessoryType = UITableViewCellAccessoryNone;
    cell.accessoryView = nil;
    cell.textLabel.adjustsFontSizeToFitWidth = NO;
    return cell;
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLClient *client = [TGLClient sharedClient];
    TGLLoginInfo *info = client.loginInfo;
    UITableViewCell *cell;

    if (ip.section == kSectionProfile) {
        NSString *first = info.firstName ? info.firstName : @"", *last = info.lastName ? info.lastName : @"";
        NSString *name = [[NSString stringWithFormat:@"%@ %@", first, last] stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
        NSString *initials = [NSString stringWithFormat:@"%@%@", [first length] ? [first substringToIndex:1] : @"",
                              [last length] ? [last substringToIndex:1] : @""];
        NSMutableArray *lines = [NSMutableArray array];
        cell = [self cellWithStyle:UITableViewCellStyleSubtitle tableView:tv];
        [_avatarSource setPeerType:TGLPeerTypeUser peerID:info.userID photoID:[[TGLChats sharedChats] selfPhotoID] points:60];
        cell.imageView.image = _avatarSource.image ? _avatarSource.image : [TGLTheme avatarWithInitials:initials userID:info.userID size:60];
        cell.textLabel.text = [name length] ? name : NSLocalizedString(@"settings.noname", nil);
        cell.textLabel.font = [UIFont boldSystemFontOfSize:18];
        if ([info.userPhone length]) [lines addObject:[TGLCountries displayPhone:info.userPhone]];
        if ([info.username length]) [lines addObject:[@"@" stringByAppendingString:info.username]];
        cell.detailTextLabel.numberOfLines = 2;
        cell.detailTextLabel.text = [lines componentsJoinedByString:@"\n"];
        cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        return cell;
    }
    cell = [self cellWithStyle:UITableViewCellStyleValue1 tableView:tv];
    if (ip.section == kSectionBook) {
        cell.textLabel.text = NSLocalizedString(@"settings.book", nil);
        cell.detailTextLabel.text = [[TGLBook sharedBook] summaryText];
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        return cell;
    }
    if (ip.section == kSectionWallpaper && ip.row == 1) {
        UISwitch *sw = [[UISwitch alloc] initWithFrame:CGRectZero];
        sw.on = [TGLGifPlayer autoplay];
        [sw addTarget:self action:@selector(gifSwitched:) forControlEvents:UIControlEventValueChanged];
        cell.textLabel.text = NSLocalizedString(@"settings.gif.autoplay", nil);
        cell.textLabel.adjustsFontSizeToFitWidth = YES;
        cell.detailTextLabel.text = nil;
        cell.accessoryView = sw;
        return cell;
    }
    if (ip.section == kSectionWallpaper) {
        cell.textLabel.text = NSLocalizedString(@"wallpaper.title", nil);
        cell.detailTextLabel.text = nil;
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        return cell;
    }
    if (ip.section == kSectionStorage) {
        cell.textLabel.text = NSLocalizedString(@"storage.title", nil);
        cell.detailTextLabel.text = _storageTotal ? _storageTotal : NSLocalizedString(@"storage.calculating", nil);
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        return cell;
    }
    if (ip.section == kSectionNotifications) {
        cell.textLabel.text = NSLocalizedString(@"notifications.title", nil);
        cell.detailTextLabel.text = [TGLNotificationsViewController summaryText];
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        return cell;
    }
    if (ip.section == kSectionLanguage) {
        cell.textLabel.text = NSLocalizedString(@"settings.language", nil);
        cell.detailTextLabel.text = [TGLLanguageViewController summaryText];
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        return cell;
    }
    if (ip.section == kSectionSaved) {
        cell.textLabel.text = NSLocalizedString(@"chat.saved", nil);
        cell.detailTextLabel.text = nil;
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        return cell;
    }
    if (ip.section == kSectionConnection) {
        if (ip.row == 0) {
            cell.textLabel.text = NSLocalizedString(@"settings.status", nil);
            cell.detailTextLabel.text = [self connectionText];
        } else if (ip.row == 3) {
            TGLApiKeySource src = [TGLApiKeys currentSource];
            cell.textLabel.text = NSLocalizedString(@"settings.keys", nil);
            cell.detailTextLabel.text = src == TGLApiKeySourceStored ? NSLocalizedString(@"settings.keys.own", nil)
                                      : src == TGLApiKeySourceEmbedded ? NSLocalizedString(@"settings.keys.builtin", nil) : @"-";
            cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
            cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        } else if (ip.row == 2) {
            cell.textLabel.text = NSLocalizedString(@"settings.server", nil);
            cell.detailTextLabel.text = [TGLServerViewController nameForTest:client.testServer];
            cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
            cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        } else {
            cell.textLabel.text = NSLocalizedString(@"settings.dc", nil);
            if (client.dc > 0)
                cell.detailTextLabel.text = client.testServer
                    ? [NSString stringWithFormat:NSLocalizedString(@"settings.dc.test", nil), (long)client.dc]
                    : [NSString stringWithFormat:@"DC %ld", (long)client.dc];
            else cell.detailTextLabel.text = @"-";
        }
    } else if (ip.row == 1) {
        cell.textLabel.text = NSLocalizedString(@"licenses.title", nil);
        cell.detailTextLabel.text = nil;
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        cell.selectionStyle = UITableViewCellSelectionStyleBlue;
    } else {
        NSDictionary *d = [[NSBundle mainBundle] infoDictionary];
        cell.textLabel.text = NSLocalizedString(@"settings.version", nil);
        cell.detailTextLabel.text = [NSString stringWithFormat:@"%@ (%@)", [d objectForKey:@"CFBundleShortVersionString"],
                                     [d objectForKey:@"CFBundleVersion"]];
    }
    return cell;
}

- (void)gifSwitched:(UISwitch *)sw { [TGLGifPlayer setAutoplay:sw.on]; }

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    int64_t me = [[[TGLClient sharedClient] loginInfo] userID];
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (ip.section == kSectionProfile && me > 0 && self.navigationController.topViewController == self) {       /* the own profile */
        [self.navigationController pushViewController:[[TGLProfileViewController alloc]
            initWithPeer:[TGLPeer peerWithType:TGLPeerTypeUser peerID:me]] animated:YES];
        return;
    }
    if (ip.section == kSectionNotifications && self.navigationController.topViewController == self) {
        [self.navigationController pushViewController:[[TGLNotificationsViewController alloc] init] animated:YES];
        return;
    }
    if (ip.section == kSectionWallpaper && ip.row == 0 && self.navigationController.topViewController == self) {
        [self.navigationController pushViewController:[[TGLWallpaperViewController alloc] init] animated:YES];
        return;
    }
    if (ip.section == kSectionStorage && self.navigationController.topViewController == self) {
        [self.navigationController pushViewController:[[TGLStorageViewController alloc] init] animated:YES];
        return;
    }
    if (ip.section == kSectionBook && self.navigationController.topViewController == self) {
        [self.navigationController pushViewController:[[TGLBookViewController alloc] init] animated:YES];
        return;
    }
    if (ip.section == kSectionAbout && ip.row == 1 && self.navigationController.topViewController == self) {
        [self.navigationController pushViewController:[[TGLLicensesViewController alloc] init] animated:YES];
        return;
    }
    if (ip.section == kSectionLanguage && self.navigationController.topViewController == self) {
        [self.navigationController pushViewController:[[TGLLanguageViewController alloc] init] animated:YES];
        return;
    }
    if (ip.section == kSectionConnection && ip.row == 2 && self.navigationController.topViewController == self) {
        TGLServerViewController *sv = [[TGLServerViewController alloc] init];
        sv.confirmsSwitch = YES;
        [self.navigationController pushViewController:sv animated:YES];
        return;
    }
    if (ip.section == kSectionConnection && ip.row == 3 && self.navigationController.topViewController == self) {
        __weak TGLSettingsViewController *weak = self;
        TGLApiKeysViewController *kv = [[TGLApiKeysViewController alloc] init];
        kv.prefillAPIID = [TGLApiKeys storedHashSuffix] ? [TGLApiKeys currentAPIID] : 0;   /* the built-in id is not shown */
        kv.doneHandler = ^{ [weak.navigationController popToViewController:weak animated:YES]; };
        [self.navigationController pushViewController:kv animated:YES];
        return;
    }
    if (ip.section != kSectionSaved || me <= 0 || self.navigationController.topViewController != self) return;
    if ([TGLSplitViewController showPeer:[TGLPeer peerWithType:TGLPeerTypeUser peerID:me]]) return;
    [self.navigationController pushViewController:[[TGLConversationViewController alloc]
        initWithPeer:[TGLPeer peerWithType:TGLPeerTypeUser peerID:me]] animated:YES];
}

/* ---- log out ---- */

- (void)logoutTapped
{
    UIActionSheet *sheet;
    if (_busy) return;
    sheet = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"settings.logout.confirm", nil) delegate:self
                               cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                          destructiveButtonTitle:NSLocalizedString(@"settings.logout", nil) otherButtonTitles:nil];
    if (TGLIsPad()) [sheet showFromRect:_logoutButton.bounds inView:_logoutButton animated:YES];
    else [sheet showFromTabBar:self.tabBarController.tabBar];
}

- (void)setBusy:(BOOL)busy
{
    UIActivityIndicatorView *sp;
    _busy = busy;
    _logoutButton.enabled = !busy;
    if (busy) {
        sp = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
        [sp startAnimating];
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithCustomView:sp];
    } else {
        self.navigationItem.rightBarButtonItem = nil;
    }
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    __weak TGLSettingsViewController *weakSelf = self;
    if (index != [sheet destructiveButtonIndex] || _busy) return;
    [self setBusy:YES];
    [[TGLClient sharedClient] logOutWithCompletion:^(TGLLoginInfo *info, NSError *error) {
        TGLSettingsViewController *s = weakSelf;
        [s setBusy:NO];
        if (error && ![TGLErrorText isHandledGlobally:error]) {
            UIAlertView *a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil)
                                                        message:[TGLErrorText messageForError:error] delegate:nil
                                              cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
            [a show];
        }
    }];
}

@end
