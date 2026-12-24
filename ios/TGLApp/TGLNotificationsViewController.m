/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLNotificationsViewController.m */
#import "TGLNotificationsViewController.h"
#import "TGLDiagnosticsViewController.h"
#import "TGLNotifier.h"
#import "TGLNotifySettings.h"
#import "TGLTheme.h"
#import "TGLClient.h"
#import "TGLErrorText.h"
#import "TGLSplitViewController.h"
#include "tgl_chats.h"

enum { kSecMain = 0, kSecBackground, kSecDisplay, kSecReactions, kSecTools, kSecCount };

/* The choice of the ACCOUNT, in the order of tgl_chats_reactn_from(). */
static NSString *TGLReactFromName(int from)
{
    switch (from) {
    case 0:  return NSLocalizedString(@"notifications.reactions.nobody", nil);
    case 1:  return NSLocalizedString(@"notifications.reactions.contacts", nil);
    case 2:  return NSLocalizedString(@"notifications.reactions.everybody", nil);
    default: return @"\u2026";
    }
}

@interface TGLNotificationsViewController () <UIActionSheetDelegate>
@end

@implementation TGLNotificationsViewController {
    int _from;                 /* -1: not known (yet) */
    BOOL _asking;
    UIActionSheet *_sheet;
}

+ (NSString *)summaryText
{
    return [TGLNotifySettings enabled] ? NSLocalizedString(@"notifications.on", nil) : NSLocalizedString(@"notifications.off", nil);
}

- (id)init
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) {
        self.title = NSLocalizedString(@"notifications.title", nil);
        _from = -1;
    }
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
}

- (void)dealloc { _sheet.delegate = nil; }

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [self askFrom:-1];                                             /* it may have been changed on another device */
}

/* wanted -1: only read it. */
- (void)askFrom:(int)wanted
{
    __weak TGLNotificationsViewController *weakSelf = self;
    __block int from = -1;
    if (_asking) return;
    _asking = YES;
    [[TGLClient sharedClient] storeLocal:NO work:^int(struct tgl_chats *s) {
        int rc = wanted < 0 ? tgl_chats_reactn_load(s) : tgl_chats_reactn_set_from(s, wanted);
        from = tgl_chats_reactn_from(s);
        return rc;
    } completion:^(NSError *error) {
        TGLNotificationsViewController *me = weakSelf;
        if (!me) return;
        me->_asking = NO;
        me->_from = from;
        [me.tableView reloadData];
        if (wanted >= 0 && error && ![TGLErrorText isHandledGlobally:error])
            [[[UIAlertView alloc] initWithTitle:nil message:[TGLErrorText messageForError:error] delegate:nil
                              cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
    }];
}

- (void)chooseFromCell:(UITableViewCell *)cell
{
    if (_sheet || _asking) return;
    if (_from < 0) { [self askFrom:-1]; return; }
    _sheet = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"notifications.reactions.from", nil) delegate:self
                                cancelButtonTitle:nil destructiveButtonTitle:nil otherButtonTitles:nil];
    for (int i = 2; i >= 0; i--) [_sheet addButtonWithTitle:TGLReactFromName(i)];
    _sheet.cancelButtonIndex = [_sheet addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    if (TGLIsPad()) [_sheet showFromRect:cell.bounds inView:cell animated:YES];
    else [_sheet showInView:self.view.window];
}

- (void)actionSheet:(UIActionSheet *)sheet didDismissWithButtonIndex:(NSInteger)index
{
    _sheet = nil;
    if (index >= 0 && index <= 2 && 2 - (int)index != _from) [self askFrom:2 - (int)index];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return kSecCount; }
- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return s == kSecDisplay || s == kSecReactions || s == kSecTools ? 2 : 1; }

- (NSString *)tableView:(UITableView *)tv titleForFooterInSection:(NSInteger)s
{
    switch (s) {
    case kSecMain:       return NSLocalizedString(@"notifications.footer.main", nil);
    case kSecBackground: return NSLocalizedString(@"notifications.footer.background", nil);
    case kSecReactions:  return NSLocalizedString(@"notifications.footer.reactions", nil);
    case kSecTools:      return NSLocalizedString(@"notifications.footer.tools", nil);
    default:             return NSLocalizedString(@"notifications.footer.preview", nil);
    }
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell;
    if (ip.section == kSecTools) {                                  /* two plain rows: a button and a disclosure */
        cell = [tv dequeueReusableCellWithIdentifier:@"tool"];
        if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"tool"];
        cell.textLabel.text = ip.row == 0 ? NSLocalizedString(@"notifications.test", nil) : NSLocalizedString(@"notifications.diagnostics", nil);
        cell.accessoryType = ip.row == 0 ? UITableViewCellAccessoryNone : UITableViewCellAccessoryDisclosureIndicator;
        return cell;
    }
    if (ip.section == kSecReactions && ip.row == 1) {
        cell = [tv dequeueReusableCellWithIdentifier:@"from"];
        if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:@"from"];
        cell.textLabel.text = NSLocalizedString(@"notifications.reactions.from", nil);
        cell.textLabel.adjustsFontSizeToFitWidth = YES;
        cell.detailTextLabel.text = TGLReactFromName(_from);
        cell.accessoryType = UITableViewCellAccessoryDisclosureIndicator;
        return cell;
    }
    cell = [tv dequeueReusableCellWithIdentifier:@"sw"];
    UISwitch *sw;
    NSString *title;
    BOOL on, enabled = [TGLNotifySettings enabled];
    if (!cell) {
        cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"sw"];
        cell.selectionStyle = UITableViewCellSelectionStyleNone;
        sw = [[UISwitch alloc] initWithFrame:CGRectZero];
        [sw addTarget:self action:@selector(switched:) forControlEvents:UIControlEventValueChanged];
        cell.accessoryView = sw;
    }
    sw = (UISwitch *)cell.accessoryView;
    if (ip.section == kSecMain)            { title = NSLocalizedString(@"notifications.enable", nil); on = enabled; sw.tag = 1; }
    else if (ip.section == kSecBackground) { title = NSLocalizedString(@"notifications.background", nil); on = [TGLNotifySettings stayConnected]; sw.tag = 2; }
    else if (ip.section == kSecReactions)  { title = NSLocalizedString(@"notifications.reactions", nil); on = [TGLNotifySettings reactions]; sw.tag = 5; }
    else if (ip.row == 0)                  { title = NSLocalizedString(@"notifications.preview", nil); on = [TGLNotifySettings preview]; sw.tag = 3; }
    else                                   { title = NSLocalizedString(@"notifications.sound", nil); on = [TGLNotifySettings sound]; sw.tag = 4; }
    cell.textLabel.text = title;
    sw.on = on;
    sw.enabled = ip.section == kSecMain ? YES : enabled;           /* the others do nothing while notifications are off */
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (ip.section == kSecReactions && ip.row == 1) { [self chooseFromCell:[tv cellForRowAtIndexPath:ip]]; return; }
    if (ip.section != kSecTools) return;
    if (ip.row == 0) [[TGLNotifier sharedNotifier] scheduleTestNotification];
    else [self.navigationController pushViewController:[[TGLDiagnosticsViewController alloc] init] animated:YES];
}

- (void)switched:(UISwitch *)sw
{
    switch (sw.tag) {
    case 1: [TGLNotifySettings setEnabled:sw.on]; [self.tableView reloadData]; break;
    case 2: [TGLNotifySettings setStayConnected:sw.on]; break;
    case 3: [TGLNotifySettings setPreview:sw.on]; break;
    case 4: [TGLNotifySettings setSound:sw.on]; break;
    case 5: [TGLNotifySettings setReactions:sw.on]; break;
    }
}

@end
