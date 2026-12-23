/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLMembersViewController.m */
#import "TGLMembersViewController.h"
#import "TGLAdminRightsViewController.h"
#import "TGLProfileViewController.h"
#import "TGLGroups.h"
#import "TGLTheme.h"

static NSString *TGLActionTitle(NSString *k)
{
    if ([k isEqualToString:@"groups.member.profile"]) return NSLocalizedString(@"groups.member.profile", nil);
    if ([k isEqualToString:@"groups.member.rights"]) return NSLocalizedString(@"groups.member.rights", nil);
    if ([k isEqualToString:@"groups.member.promote"]) return NSLocalizedString(@"groups.member.promote", nil);
    if ([k isEqualToString:@"groups.member.demote"]) return NSLocalizedString(@"groups.member.demote", nil);
    return NSLocalizedString(@"groups.member.remove", nil);
}

@implementation TGLMembersViewController {
    TGLPeer *_peer;
    tgl_group_rights _rights;
    NSString *_chatTitle, *_query;
    NSMutableArray *_members;            /* TGLMember */
    NSInteger _next;
    BOOL _more, _loading;
    NSUInteger _generation;
    TGLMember *_chosen;
    NSMutableArray *_actions;            /* of the sheet, in button order */
}

- (id)initWithPeer:(TGLPeer *)peer rights:(tgl_group_rights)rights title:(NSString *)chatTitle
{
    self = [super initWithStyle:UITableViewStylePlain];
    if (self) {
        _peer = peer;
        _rights = rights;
        _chatTitle = [chatTitle copy];
        _query = @"";
        _members = [NSMutableArray array];
        self.title = NSLocalizedString(@"profile.members", nil);
    }
    return self;
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)viewDidLoad
{
    UISearchBar *bar;
    [super viewDidLoad];
    bar = [[UISearchBar alloc] initWithFrame:CGRectMake(0, 0, self.view.bounds.size.width, 44)];
    bar.placeholder = NSLocalizedString(@"contacts.search", nil);
    bar.autocorrectionType = UITextAutocorrectionTypeNo;
    bar.text = _query;
    bar.delegate = self;
    self.tableView.tableHeaderView = bar;
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [self reload];                       /* also after the admin rights screen */
}

- (void)reload
{
    _generation++;
    _loading = NO;
    _next = 0;
    _more = NO;
    [self loadPage:YES];
}

- (void)loadPage:(BOOL)first
{
    __weak TGLMembersViewController *weak = self;
    NSUInteger gen = _generation;
    if (_loading) return;
    _loading = YES;
    [self updateFooter];
    [TGLGroups run:TGLGroupOpMembers peer:_peer
              args:[NSDictionary dictionaryWithObjectsAndKeys:_query, @"text", [NSNumber numberWithInteger:first ? 0 : _next], @"offset", nil]
        completion:^(TGLGroupResult *r, NSError *e) {
        TGLMembersViewController *s = weak;
        if (!s || s->_generation != gen) return;            /* a newer search is on its way */
        s->_loading = NO;
        if (e) {
            s->_more = NO;
            [TGLGroups alertError:e];
        } else {
            if (first) [s->_members removeAllObjects];
            [s->_members addObjectsFromArray:r.members];
            s->_next = r.next;
            s->_more = r.more;
        }
        [s updateFooter];
        [s.tableView reloadData];
    }];
}

- (void)updateFooter
{
    UIActivityIndicatorView *sp;
    if (!_loading) { self.tableView.tableFooterView = [[UIView alloc] init]; return; }
    sp = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    sp.frame = CGRectMake(0, 0, 44, 44);
    [sp startAnimating];
    self.tableView.tableFooterView = sp;
}

- (void)searchBar:(UISearchBar *)bar textDidChange:(NSString *)t
{
    _query = [t copy];
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(reload) object:nil];
    [self performSelector:@selector(reload) withObject:nil afterDelay:0.5];      /* one request per pause, not per letter */
}

- (void)searchBarSearchButtonClicked:(UISearchBar *)bar { [bar resignFirstResponder]; }

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[_members count]; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"m"];
    TGLMember *m = [_members objectAtIndex:ip.row];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:@"m"];
    cell.textLabel.text = m.name;
    cell.detailTextLabel.text = m.role == TGL_MEMBER_CREATOR ? NSLocalizedString(@"groups.role.owner", nil)
                              : m.role == TGL_MEMBER_ADMIN ? NSLocalizedString(@"groups.role.admin", nil) : @"";
    return cell;
}

- (void)tableView:(UITableView *)tv willDisplayCell:(UITableViewCell *)cell forRowAtIndexPath:(NSIndexPath *)ip
{
    if (_more && !_loading && ip.row + 5 >= (NSInteger)[_members count]) [self loadPage:NO];
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    TGLMember *m = [_members objectAtIndex:ip.row];
    UIActionSheet *sheet;
    BOOL mayTouch = !m.isSelf && m.role != TGL_MEMBER_CREATOR && (m.role != TGL_MEMBER_ADMIN || m.canEdit || _rights.creator);
    [tv deselectRowAtIndexPath:ip animated:YES];
    [self.view endEditing:YES];
    _chosen = m;
    _actions = [NSMutableArray arrayWithObject:@"groups.member.profile"];
    if (mayTouch && _rights.can_promote) {
        [_actions addObject:m.role == TGL_MEMBER_ADMIN ? @"groups.member.rights" : @"groups.member.promote"];
        if (m.role == TGL_MEMBER_ADMIN) [_actions addObject:@"groups.member.demote"];
    }
    if (mayTouch && _rights.can_remove) [_actions addObject:@"groups.member.remove"];
    sheet = [[UIActionSheet alloc] initWithTitle:m.name delegate:self cancelButtonTitle:nil destructiveButtonTitle:nil otherButtonTitles:nil];
    for (NSString *k in _actions) [sheet addButtonWithTitle:TGLActionTitle(k)];
    if ([[_actions lastObject] isEqualToString:@"groups.member.remove"]) sheet.destructiveButtonIndex = (NSInteger)[_actions count] - 1;
    sheet.cancelButtonIndex = [sheet addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    if (UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad) [sheet showFromRect:[tv rectForRowAtIndexPath:ip] inView:tv animated:YES];
    else [sheet showInView:self.view];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)i
{
    NSString *k;
    TGLMember *m = _chosen;
    UIAlertView *a;
    if (!m || i < 0 || (NSUInteger)i >= [_actions count]) return;
    k = [_actions objectAtIndex:i];
    if ([k isEqualToString:@"groups.member.profile"]) {
        [self.navigationController pushViewController:[[TGLProfileViewController alloc]
            initWithPeer:[TGLPeer peerWithType:TGLPeerTypeUser peerID:m.userID]] animated:YES];
    } else if ([k isEqualToString:@"groups.member.demote"]) {
        [self apply:TGLGroupOpSetAdmin member:m rights:0];
    } else if ([k isEqualToString:@"groups.member.remove"]) {
        a = [[UIAlertView alloc] initWithTitle:nil
                                       message:[NSString stringWithFormat:NSLocalizedString(@"groups.member.remove.confirm", nil), m.name, _chatTitle]
                                      delegate:self cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                             otherButtonTitles:NSLocalizedString(@"groups.member.remove", nil), nil];
        [a show];
    } else if (_peer.type == TGLPeerTypeGroup) {            /* a basic group has administrators without separate rights */
        [self apply:TGLGroupOpSetAdmin member:m rights:TGL_ADM_CHANGE_INFO];
    } else {
        __weak TGLMembersViewController *weak = self;
        [self.navigationController pushViewController:[[TGLAdminRightsViewController alloc] initWithBroadcast:_rights.broadcast != 0
                rights:m.role == TGL_MEMBER_ADMIN ? m.rights : (NSUInteger)-1 allowed:_rights.creator ? (NSUInteger)-1 : _rights.adm
                handler:^(NSUInteger chosen) {
            [weak apply:TGLGroupOpSetAdmin member:m rights:chosen];
            [weak.navigationController popToViewController:weak animated:YES];
        }] animated:YES];
    }
}

- (void)alertView:(UIAlertView *)a didDismissWithButtonIndex:(NSInteger)i
{
    if (i != [a cancelButtonIndex] && _chosen) [self apply:TGLGroupOpRemove member:_chosen rights:0];
}

- (void)apply:(TGLGroupOp)op member:(TGLMember *)m rights:(NSUInteger)adm
{
    __weak TGLMembersViewController *weak = self;
    [TGLGroups run:op peer:_peer args:[NSDictionary dictionaryWithObjectsAndKeys:[NSNumber numberWithLongLong:m.userID], @"user",
                                       [NSNumber numberWithUnsignedInteger:adm], @"rights", nil]
        completion:^(TGLGroupResult *r, NSError *e) {
        [TGLGroups alertError:e];
        [weak reload];
    }];
}

@end
