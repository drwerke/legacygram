/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLServerViewController.m */
#import "TGLServerViewController.h"
#import "TGLClient.h"
#import "TGLTheme.h"

@implementation TGLServerViewController {
    BOOL _pendingTest;
}

@synthesize confirmsSwitch;

+ (NSString *)nameForTest:(BOOL)test
{
    return test ? NSLocalizedString(@"server.name.test", nil) : NSLocalizedString(@"server.name.public", nil);
}

- (id)init
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) self.title = NSLocalizedString(@"server.title", nil);
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return 1; }
- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return 2; }

- (NSString *)tableView:(UITableView *)tv titleForFooterInSection:(NSInteger)s
{
    return NSLocalizedString(@"server.explain", nil);
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"server"];
    BOOL test = ip.row == 1;
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"server"];
    cell.textLabel.text = [TGLServerViewController nameForTest:test];
    cell.accessoryType = test == [[TGLClient sharedClient] testServer] ? UITableViewCellAccessoryCheckmark : UITableViewCellAccessoryNone;
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    BOOL test = ip.row == 1;
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (test == [[TGLClient sharedClient] testServer]) return;
    if (!self.confirmsSwitch) {
        [[TGLClient sharedClient] switchToTestServer:test];
        return;
    }
    _pendingTest = test;
    [[[UIAlertView alloc] initWithTitle:[NSString stringWithFormat:NSLocalizedString(@"server.switch.title", nil), [TGLServerViewController nameForTest:test]]
                                message:NSLocalizedString(@"server.switch.message", nil) delegate:self
                      cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                      otherButtonTitles:NSLocalizedString(@"server.switch.confirm", nil), nil] show];
}

- (void)alertView:(UIAlertView *)alert clickedButtonAtIndex:(NSInteger)index
{
    if (index == [alert cancelButtonIndex]) return;
    [[TGLClient sharedClient] switchToTestServer:_pendingTest];     /* the root screen starts again for the other server */
}

@end
