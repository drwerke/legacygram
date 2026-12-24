/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLNotificationsViewController.m */
#import "TGLNotificationsViewController.h"
#import "TGLDiagnosticsViewController.h"
#import "TGLNotifier.h"
#import "TGLNotifySettings.h"
#import "TGLTheme.h"

enum { kSecMain = 0, kSecBackground, kSecDisplay, kSecTools, kSecCount };

@implementation TGLNotificationsViewController

+ (NSString *)summaryText
{
    return [TGLNotifySettings enabled] ? NSLocalizedString(@"notifications.on", nil) : NSLocalizedString(@"notifications.off", nil);
}

- (id)init
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) self.title = NSLocalizedString(@"notifications.title", nil);
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return kSecCount; }
- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return s == kSecDisplay ? 3 : s == kSecTools ? 2 : 1; }

- (NSString *)tableView:(UITableView *)tv titleForFooterInSection:(NSInteger)s
{
    switch (s) {
    case kSecMain:       return NSLocalizedString(@"notifications.footer.main", nil);
    case kSecBackground: return NSLocalizedString(@"notifications.footer.background", nil);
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
    else if (ip.row == 0)                  { title = NSLocalizedString(@"notifications.preview", nil); on = [TGLNotifySettings preview]; sw.tag = 3; }
    else if (ip.row == 1)                  { title = NSLocalizedString(@"notifications.sound", nil); on = [TGLNotifySettings sound]; sw.tag = 4; }
    else                                   { title = NSLocalizedString(@"notifications.reactions", nil); on = [TGLNotifySettings reactions]; sw.tag = 5; }
    cell.textLabel.text = title;
    sw.on = on;
    sw.enabled = ip.section == kSecMain ? YES : enabled;           /* the others do nothing while notifications are off */
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    [tv deselectRowAtIndexPath:ip animated:YES];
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
