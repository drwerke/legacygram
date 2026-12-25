/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLNewChatViewController.m */
#import "TGLNewChatViewController.h"
#import "TGLGroups.h"
#import "TGLPhotoChooser.h"
#import "TGLTheme.h"
#import "TGLContactsViewController.h"
#import "TGLMemberPickerViewController.h"
#import "TGLSplitViewController.h"
#import "TGLConversationViewController.h"
#import "TGLSecretViews.h"
#import "TGLClient.h"

@implementation TGLNewChatFlow

+ (void (^)(BOOL))handlerFrom:(UIViewController *)list picker:(TGLContactsViewController *)picker
{
    __weak UIViewController *from = list;
    __weak TGLContactsViewController *first = picker;
    void (^finished)(TGLPeer *) = ^(TGLPeer *peer) {
        UIViewController *s = from;
        if (!s) return;
        [s dismissViewControllerAnimated:YES completion:nil];
        if (peer && ![TGLSplitViewController showPeer:peer])
            [s.navigationController pushViewController:[[TGLConversationViewController alloc] initWithPeer:peer] animated:NO];
    };
    [picker setNewSecretHandler:^{
        TGLContactsViewController *who = [[TGLContactsViewController alloc] initPickerWithHandler:^(TGLPeer *peer) {
            UIViewController *s = from;
            if (!s || peer.type != TGLPeerTypeUser || peer.peerID == [[[TGLClient sharedClient] loginInfo] userID]) return;
            [s dismissViewControllerAnimated:YES completion:^{ TGLSecretStart(peer.peerID, from.navigationController); }];
        }];
        who.title = NSLocalizedString(@"secret.new", nil);
        [first.navigationController pushViewController:who animated:YES];
    }];
    return [^(BOOL channel) {
        UINavigationController *nav = first.navigationController;
        if (channel) {
            [nav pushViewController:[[TGLNewChatViewController alloc] initChannelWithFinished:finished] animated:YES];
            return;
        }
        __weak UINavigationController *weakNav = nav;
        [nav pushViewController:[[TGLMemberPickerViewController alloc] initWithAction:NSLocalizedString(@"groups.next", nil) allowsNone:YES
                handler:^(NSArray *ids) {
            [weakNav pushViewController:[[TGLNewChatViewController alloc] initGroupWithMembers:ids finished:finished] animated:YES];
        }] animated:YES];
    } copy];
}

@end

@implementation TGLNewChatViewController {
    BOOL _channel, _public, _busy;
    NSArray *_members;
    void (^_finished)(TGLPeer *);
    UITextField *_name, *_about, *_user;
    NSData *_photo;
    TGLPhotoChooser *_chooser;
    /* after the creation */
    TGLPeer *_created;
    NSString *_link;
    NSArray *_missing;
}

- (id)initGroupWithMembers:(NSArray *)userIDs finished:(void (^)(TGLPeer *))finished
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) {
        _members = [userIDs copy];
        _finished = [finished copy];
        self.title = NSLocalizedString(@"groups.new.group", nil);
    }
    return self;
}

- (id)initChannelWithFinished:(void (^)(TGLPeer *))finished
{
    self = [self initGroupWithMembers:nil finished:finished];
    if (self) {
        _channel = YES;
        self.title = NSLocalizedString(@"groups.new.channel", nil);
    }
    return self;
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (UITextField *)field:(NSString *)placeholder
{
    UITextField *f = [[UITextField alloc] initWithFrame:CGRectZero];
    f.placeholder = placeholder;
    f.contentVerticalAlignment = UIControlContentVerticalAlignmentCenter;
    f.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    f.clearButtonMode = UITextFieldViewModeWhileEditing;
    f.returnKeyType = UIReturnKeyDone;
    f.delegate = self;
    [f addTarget:self action:@selector(changed) forControlEvents:UIControlEventEditingChanged];
    return f;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
    if (!_name) {                                          /* fields survive a view unload */
        _name = [self field:(_channel ? NSLocalizedString(@"groups.name.channel", nil) : NSLocalizedString(@"groups.name.group", nil))];
        _about = [self field:NSLocalizedString(@"profile.description", nil)];
        _user = [self field:NSLocalizedString(@"groups.username", nil)];
        _user.autocapitalizationType = UITextAutocapitalizationTypeNone;
        _user.autocorrectionType = UITextAutocorrectionTypeNo;
    }
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"groups.create", nil)
                                                style:UIBarButtonItemStyleDone target:self action:@selector(create)];
    [self changed];
}

- (NSString *)trimmed:(UITextField *)f
{
    return [f.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
}

- (void)changed
{
    self.navigationItem.rightBarButtonItem.enabled = !_busy && [[self trimmed:_name] length] > 0 &&
                                                     (!_public || [[self trimmed:_user] length] > 0);
}

- (BOOL)textFieldShouldReturn:(UITextField *)f { [f resignFirstResponder]; return NO; }

/* ---- table ---- */

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return _channel ? 2 : 1; }

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s
{
    if (s == 0) return _channel ? 3 : 2;                   /* name, (description), picture */
    return _public ? 2 : 1;
}

- (NSString *)tableView:(UITableView *)tv titleForFooterInSection:(NSInteger)s
{
    return s == 1 ? (_public ? NSLocalizedString(@"groups.public.hint", nil) : NSLocalizedString(@"groups.private.hint", nil)) : nil;
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:nil];
    UITextField *f = nil;
    cell.selectionStyle = UITableViewCellSelectionStyleNone;
    if (ip.section == 0) {
        if (ip.row == 0) f = _name;
        else if (ip.row == 1 && _channel) f = _about;
        else {
            cell.textLabel.text = NSLocalizedString(@"groups.photo", nil);
            cell.detailTextLabel.text = _photo ? NSLocalizedString(@"groups.photo.chosen", nil) : @"";
            cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
            cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        }
    } else if (ip.row == 0) {
        UISwitch *sw = [[UISwitch alloc] init];
        sw.on = _public;
        [sw addTarget:self action:@selector(publicChanged:) forControlEvents:UIControlEventValueChanged];
        cell.textLabel.text = NSLocalizedString(@"groups.public", nil);
        cell.accessoryView = sw;
    } else {
        f = _user;
    }
    if (f) {
        f.frame = CGRectInset(cell.contentView.bounds, 12, 0);
        [cell.contentView addSubview:f];
    }
    return cell;
}

- (void)publicChanged:(UISwitch *)sw
{
    _public = sw.on;
    [self.tableView reloadSections:[NSIndexSet indexSetWithIndex:1] withRowAnimation:UITableViewRowAnimationFade];
    [self changed];
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    __weak TGLNewChatViewController *weak = self;
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (ip.section != 0 || ip.row != (_channel ? 2 : 1) || _busy) return;
    [self.view endEditing:YES];
    if (!_chooser) _chooser = [[TGLPhotoChooser alloc] init];
    [_chooser chooseFrom:self rect:[tv rectForRowAtIndexPath:ip] inView:tv completion:^(NSData *jpeg) {
        TGLNewChatViewController *s = weak;
        if (!s) return;
        s->_photo = jpeg;
        [s.tableView reloadData];
    }];
}

/* ---- creation: name check, create, picture, public name, then who was left out ---- */

- (void)setBusy:(BOOL)b
{
    _busy = b;
    self.navigationItem.hidesBackButton = b;
    self.tableView.userInteractionEnabled = !b;
    [self changed];
}

- (void)create
{
    __weak TGLNewChatViewController *weak = self;
    [self.view endEditing:YES];
    if (_busy) return;
    [self setBusy:YES];
    if (_channel && _public) {                             /* before creating: a bad name must not leave a half made channel */
        [TGLGroups run:TGLGroupOpCheckName peer:[TGLPeer peerWithType:TGLPeerTypeNone peerID:0]
                  args:[NSDictionary dictionaryWithObject:[self trimmed:_user] forKey:@"text"]
            completion:^(TGLGroupResult *r, NSError *e) {
            TGLNewChatViewController *s = weak;
            if (!s) return;
            if (e || !r.available) {
                [s setBusy:NO];
                if (e) [TGLGroups alertError:e];
                else [TGLGroups alert:NSLocalizedString(@"groups.error.name_taken", nil)];
                return;
            }
            [s createNow];
        }];
    } else {
        [self createNow];
    }
}

- (void)createNow
{
    __weak TGLNewChatViewController *weak = self;
    NSMutableDictionary *a = [NSMutableDictionary dictionaryWithObject:[self trimmed:_name] forKey:@"text"];
    if (_channel) [a setObject:[self trimmed:_about] forKey:@"about"];
    else [a setObject:_members forKey:@"users"];
    [TGLGroups run:_channel ? TGLGroupOpCreateChannel : TGLGroupOpCreate peer:[TGLPeer peerWithType:TGLPeerTypeNone peerID:0] args:a
        completion:^(TGLGroupResult *r, NSError *e) {
        TGLNewChatViewController *s = weak;
        if (!s) return;
        if (e || !r.peer) {
            [s setBusy:NO];
            [TGLGroups alertError:e];
            return;
        }
        s->_created = r.peer;
        s->_missing = r.missing;
        [s setPhotoThenName];
    }];
}

- (void)setPhotoThenName
{
    __weak TGLNewChatViewController *weak = self;
    NSData *p = _photo;
    _photo = nil;
    if (p) {
        [TGLGroups run:TGLGroupOpSetPhoto peer:_created args:[NSDictionary dictionaryWithObject:p forKey:@"jpeg"]
            completion:^(TGLGroupResult *r, NSError *e) {
            [TGLGroups alertError:e];                      /* the chat exists: the picture can be set later */
            [weak setPhotoThenName];
        }];
        return;
    }
    if (_channel && _public) {
        _public = NO;
        [TGLGroups run:TGLGroupOpSetName peer:_created args:[NSDictionary dictionaryWithObject:[self trimmed:_user] forKey:@"text"]
            completion:^(TGLGroupResult *r, NSError *e) {
            [TGLGroups alertError:e];
            [weak setPhotoThenName];
        }];
        return;
    }
    if ([_missing count]) {
        [TGLGroups run:TGLGroupOpLink peer:_created args:nil completion:^(TGLGroupResult *r, NSError *e) {
            TGLNewChatViewController *s = weak;
            if (s) [s reportMissing:r.link];
        }];
        return;
    }
    [self finish];
}

- (void)reportMissing:(NSString *)link
{
    NSString *names = [_missing componentsJoinedByString:@", "];
    NSString *msg = [NSString stringWithFormat:NSLocalizedString(@"groups.missing", nil), names];
    UIAlertView *a;
    _link = [link copy];
    if ([_link length]) msg = [msg stringByAppendingFormat:@"\n\n%@\n%@", NSLocalizedString(@"groups.missing.link", nil), _link];
    a = [[UIAlertView alloc] initWithTitle:nil message:msg delegate:self cancelButtonTitle:NSLocalizedString(@"alert.ok", nil)
                        otherButtonTitles:[_link length] ? NSLocalizedString(@"groups.link.copy", nil) : nil, nil];
    [a show];
}

- (void)alertView:(UIAlertView *)a didDismissWithButtonIndex:(NSInteger)i
{
    if (i != [a cancelButtonIndex] && [_link length]) [UIPasteboard generalPasteboard].string = _link;
    [self finish];
}

- (void)finish
{
    void (^f)(TGLPeer *) = _finished;
    _finished = nil;
    if (f) f(_created);
}

@end
