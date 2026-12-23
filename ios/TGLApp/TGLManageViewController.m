/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLManageViewController.m */
#import "TGLManageViewController.h"
#import "TGLMembersViewController.h"
#import "TGLMemberPickerViewController.h"
#import "TGLForwardPickerViewController.h"
#import "TGLPhotoChooser.h"
#import "TGLSplitViewController.h"
#import "TGLGroups.h"
#import "TGLTheme.h"

typedef NS_ENUM(NSInteger, TGLManageRow) {
    TGLManageName, TGLManageAbout, TGLManagePhoto, TGLManagePublic,
    TGLManageLink, TGLManageCopy, TGLManageShare, TGLManageRevoke,
    TGLManageMembers, TGLManageAdd, TGLManageLeave, TGLManageDelete
};
enum { kAskName = 1, kAskAbout, kAskPublic, kAskRevoke, kAskLeave, kAskDelete };

@implementation TGLManageViewController {
    TGLPeer *_peer;
    tgl_group_rights _rights;
    TGLProfile *_profile;
    NSString *_link;
    NSArray *_sections;                  /* NSArray of NSNumber (TGLManageRow) */
    TGLPhotoChooser *_chooser;
    BOOL _busy, _askedLink, _known, _querying;
}

- (id)initWithPeer:(TGLPeer *)peer
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) {
        _peer = peer;
        _sections = [NSArray array];
        self.title = NSLocalizedString(@"groups.manage", nil);
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(refresh) name:TGLChatsDialogsDidChangeNotification object:nil];
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(loggedOut) name:TGLClientLoggedOutNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (void)loggedOut { [self.navigationController popToRootViewControllerAnimated:NO]; }

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [self load];
}

/* From the server once per appearance: the full chat (description, link, our rights). */
- (void)load
{
    __weak TGLManageViewController *weak = self;
    [[TGLChats sharedChats] loadProfileForPeer:_peer completion:^(TGLProfile *p, NSError *e) {
        TGLManageViewController *s = weak;
        if (!s) return;
        if (p) s->_profile = p;
        [s refresh];
    }];
    [self refresh];
}

- (void)refresh
{
    __weak TGLManageViewController *weak = self;
    if (_querying) return;
    _querying = YES;
    [TGLGroups run:TGLGroupOpRights peer:_peer args:nil completion:^(TGLGroupResult *r, NSError *e) {
        TGLManageViewController *s = weak;
        if (!s) return;
        s->_querying = NO;
        if (!r.known) return;
        if (r.rights.migrated.type != TGL_PEER_NONE) {                                   /* the group became a supergroup: stay on it */
            s->_peer = [TGLPeer peerWithType:TGLPeerTypeChannel peerID:r.rights.migrated.id];
            s->_profile = nil;
            s->_link = nil;
            s->_askedLink = NO;
            [s load];
            return;
        }
        s->_rights = r.rights;
        s->_known = YES;
        [[TGLChats sharedChats] profileForPeer:s->_peer completion:^(TGLProfile *p, NSError *e2) {
            TGLManageViewController *s2 = weak;
            if (!s2) return;
            if (p) s2->_profile = p;
            [s2 rebuild];
        }];
        [s askLink];
    }];
}

- (void)askLink
{
    __weak TGLManageViewController *weak = self;
    if (_askedLink || !_rights.can_invite) return;
    _askedLink = YES;
    [TGLGroups run:TGLGroupOpLink peer:_peer args:nil completion:^(TGLGroupResult *r, NSError *e) {
        TGLManageViewController *s = weak;
        if (!s) return;
        s->_link = [r.link copy];
        [s rebuild];
    }];
}

static NSNumber *TGLRow(TGLManageRow r) { return [NSNumber numberWithInteger:r]; }

- (void)rebuild
{
    NSMutableArray *all = [NSMutableArray array], *a = [NSMutableArray array];
    if (!_known || !_rights.member) { _sections = all; [self.tableView reloadData]; return; }
    if (_rights.can_edit_info) {
        [a addObject:TGLRow(TGLManageName)];
        [a addObject:TGLRow(TGLManageAbout)];
        [a addObject:TGLRow(TGLManagePhoto)];
    }
    if (_rights.creator && _peer.type == TGLPeerTypeChannel) [a addObject:TGLRow(TGLManagePublic)];
    if ([a count]) [all addObject:a];
    if (_rights.can_invite && [_link length])
        [all addObject:[NSArray arrayWithObjects:TGLRow(TGLManageLink), TGLRow(TGLManageCopy), TGLRow(TGLManageShare),
                        TGLRow(TGLManageRevoke), nil]];
    a = [NSMutableArray array];
    if (_rights.can_list) [a addObject:TGLRow(TGLManageMembers)];
    if (_rights.can_add) [a addObject:TGLRow(TGLManageAdd)];
    if ([a count]) [all addObject:a];
    a = [NSMutableArray array];
    if (_rights.can_leave) [a addObject:TGLRow(TGLManageLeave)];
    if (_rights.can_delete) [a addObject:TGLRow(TGLManageDelete)];
    if ([a count]) [all addObject:a];
    _sections = all;
    [self.tableView reloadData];
}

- (NSString *)title1 { return _profile.info.title ? _profile.info.title : @""; }

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return (NSInteger)[_sections count]; }
- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[[_sections objectAtIndex:s] count]; }

- (TGLManageRow)rowAt:(NSIndexPath *)ip
{
    return (TGLManageRow)[[[_sections objectAtIndex:ip.section] objectAtIndex:ip.row] integerValue];
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    NSArray *titles = [NSArray arrayWithObjects:  /* in the order of TGLManageRow */
        NSLocalizedString(@"groups.edit.name", nil), NSLocalizedString(@"profile.description", nil), NSLocalizedString(@"groups.photo", nil),
        NSLocalizedString(@"groups.username", nil), @"", NSLocalizedString(@"groups.link.copy", nil),
        NSLocalizedString(@"groups.link.share", nil), NSLocalizedString(@"groups.link.revoke", nil),
        NSLocalizedString(@"profile.members", nil), NSLocalizedString(@"groups.add", nil), NSLocalizedString(@"groups.leave", nil),
        NSLocalizedString(@"groups.delete", nil), nil];
    TGLManageRow k = [self rowAt:ip];
    UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:nil];
    NSString *value = nil;
    if (k == TGLManageLink) {
        cell.textLabel.text = _link;
        cell.textLabel.font = [UIFont systemFontOfSize:14];
        cell.textLabel.adjustsFontSizeToFitWidth = YES;
        cell.selectionStyle = UITableViewCellSelectionStyleNone;
        return cell;
    }
    cell.textLabel.text = [titles objectAtIndex:k];
    if (k == TGLManageName) value = [self title1];
    else if (k == TGLManageAbout) value = _profile.about;
    else if (k == TGLManagePublic) value = [_profile.username length] ? [@"@" stringByAppendingString:_profile.username] : @"";
    else if (k == TGLManageMembers && _profile.members > 0) value = [NSString stringWithFormat:@"%ld", (long)_profile.members];
    cell.detailTextLabel.text = value;
    if (k == TGLManageMembers || k <= TGLManagePublic) cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
    else if (k != TGLManageLink) {
        cell.textLabel.textColor = k == TGLManageRevoke || k == TGLManageLeave || k == TGLManageDelete ? [TGLTheme destructiveColor]
                                                                                                     : [TGLTheme accentColor];
    }
    return cell;
}

/* One question in an alert; `field` (not nil) adds a text field with that content. */
- (void)ask:(NSInteger)tag message:(NSString *)msg button:(NSString *)button field:(NSString *)field
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:nil message:msg delegate:self
                                      cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil) otherButtonTitles:button, nil];
    a.tag = tag;
    if (field) {
        a.alertViewStyle = UIAlertViewStylePlainTextInput;
        [a textFieldAtIndex:0].text = field;
        [a textFieldAtIndex:0].clearButtonMode = UITextFieldViewModeWhileEditing;
        if (tag == kAskPublic) {
            [a textFieldAtIndex:0].autocapitalizationType = UITextAutocapitalizationTypeNone;
            [a textFieldAtIndex:0].autocorrectionType = UITextAutocorrectionTypeNo;
        }
    }
    [a show];
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    TGLManageRow k = [self rowAt:ip];
    CGRect rect = [tv rectForRowAtIndexPath:ip];
    __weak TGLManageViewController *weak = self;
    NSString *name = [self title1];
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (_busy) return;
    switch (k) {
    case TGLManageName:
        [self ask:kAskName message:NSLocalizedString(@"groups.edit.name", nil) button:NSLocalizedString(@"chat.edit.save", nil) field:name];
        break;
    case TGLManageAbout:
        [self ask:kAskAbout message:NSLocalizedString(@"profile.description", nil) button:NSLocalizedString(@"chat.edit.save", nil)
            field:_profile.about ? _profile.about : @""];
        break;
    case TGLManagePublic:
        [self ask:kAskPublic message:NSLocalizedString(@"groups.username.ask", nil) button:NSLocalizedString(@"chat.edit.save", nil)
            field:_profile.username ? _profile.username : @""];
        break;
    case TGLManagePhoto: {
        if (!_chooser) _chooser = [[TGLPhotoChooser alloc] init];
        [_chooser chooseFrom:self rect:rect inView:tv completion:^(NSData *jpeg) {
            [weak run:TGLGroupOpSetPhoto args:[NSDictionary dictionaryWithObject:jpeg forKey:@"jpeg"]];
        }];
        break;
    }
    case TGLManageCopy:
        [UIPasteboard generalPasteboard].string = _link;
        [TGLGroups alert:NSLocalizedString(@"profile.copied", nil)];
        break;
    case TGLManageShare:
        [self shareLink];
        break;
    case TGLManageRevoke:
        [self ask:kAskRevoke message:[NSString stringWithFormat:NSLocalizedString(@"groups.link.revoke.confirm", nil), name]
           button:NSLocalizedString(@"groups.link.revoke", nil) field:nil];
        break;
    case TGLManageMembers:
        [self.navigationController pushViewController:[[TGLMembersViewController alloc] initWithPeer:_peer rights:_rights title:name]
                                             animated:YES];
        break;
    case TGLManageAdd: {
        TGLMemberPickerViewController *p = [[TGLMemberPickerViewController alloc] initWithAction:NSLocalizedString(@"groups.add.button", nil)
                                                                                      allowsNone:NO handler:^(NSArray *ids) {
            TGLManageViewController *s = weak;
            if (!s) return;
            [s.navigationController popToViewController:s animated:YES];
            [s run:TGLGroupOpAdd args:[NSDictionary dictionaryWithObject:ids forKey:@"users"]];
        }];
        [self.navigationController pushViewController:p animated:YES];
        break;
    }
    case TGLManageLeave:
        [self ask:kAskLeave message:[NSString stringWithFormat:NSLocalizedString(@"groups.leave.confirm", nil), name]
           button:NSLocalizedString(@"groups.leave", nil) field:nil];
        break;
    case TGLManageDelete:
        [self ask:kAskDelete message:[NSString stringWithFormat:NSLocalizedString(@"groups.delete.confirm", nil), name]
           button:NSLocalizedString(@"groups.delete", nil) field:nil];
        break;
    default:
        break;
    }
}

- (void)shareLink
{
    __weak TGLManageViewController *weak = self;
    NSString *link = _link;
    TGLForwardPickerViewController *p = [[TGLForwardPickerViewController alloc] initWithHandler:^(TGLPeer *peer) {
        [weak dismissViewControllerAnimated:YES completion:nil];
        [TGLGroups run:TGLGroupOpSendText peer:peer args:[NSDictionary dictionaryWithObject:link forKey:@"text"]
            completion:^(TGLGroupResult *r, NSError *e) {
            if (e) [TGLGroups alertError:e];
            else [TGLGroups alert:NSLocalizedString(@"groups.link.sent", nil)];
        }];
    } cancel:^{
        [weak dismissViewControllerAnimated:YES completion:nil];
    }];
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:p];
    nav.modalPresentationStyle = UIModalPresentationFormSheet;
    [self presentViewController:nav animated:YES completion:nil];
}

- (void)alertView:(UIAlertView *)a didDismissWithButtonIndex:(NSInteger)i
{
    NSString *text = nil;
    if (i == [a cancelButtonIndex]) return;
    if (a.alertViewStyle == UIAlertViewStylePlainTextInput)
        text = [[a textFieldAtIndex:0].text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    switch (a.tag) {
    case kAskName:
        if ([text length]) [self run:TGLGroupOpSetTitle args:[NSDictionary dictionaryWithObject:text forKey:@"text"]];
        break;
    case kAskAbout:
        [self run:TGLGroupOpSetAbout args:[NSDictionary dictionaryWithObject:text forKey:@"text"]];
        break;
    case kAskPublic:
        if ([text hasPrefix:@"@"]) text = [text substringFromIndex:1];
        if (![text isEqualToString:_profile.username ? _profile.username : @""])
            [self run:TGLGroupOpSetName args:[NSDictionary dictionaryWithObject:text forKey:@"text"]];
        break;
    case kAskRevoke:
        [self run:TGLGroupOpRevoke args:[NSDictionary dictionaryWithObject:_link forKey:@"text"]];
        break;
    case kAskLeave:  [self run:TGLGroupOpLeave args:nil]; break;
    case kAskDelete: [self run:TGLGroupOpDelete args:nil]; break;
    }
}

- (void)run:(TGLGroupOp)op args:(NSDictionary *)args
{
    __weak TGLManageViewController *weak = self;
    UIActivityIndicatorView *sp = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
    if (_busy) return;
    _busy = YES;
    [sp startAnimating];
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithCustomView:sp];
    [TGLGroups run:op peer:_peer args:args completion:^(TGLGroupResult *r, NSError *e) {
        TGLManageViewController *s = weak;
        if (!s) return;
        s->_busy = NO;
        s.navigationItem.rightBarButtonItem = nil;
        if (e) {
            [TGLGroups alertError:e];
        } else if (op == TGLGroupOpLeave || op == TGLGroupOpDelete) {
            if (UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad) [s.presentingViewController dismissViewControllerAnimated:YES completion:nil];
            [s.navigationController popToRootViewControllerAnimated:YES];
            return;
        } else if (op == TGLGroupOpRevoke) {
            s->_link = [r.link copy];
        } else if ([r.missing count]) {
            [TGLGroups alert:[NSString stringWithFormat:NSLocalizedString(@"groups.missing", nil), [r.missing componentsJoinedByString:@", "]]];
        }
        [s load];
    }];
}

@end
