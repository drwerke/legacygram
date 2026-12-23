/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLAdminRightsViewController.m */
#import "TGLAdminRightsViewController.h"
#import "TGLTheme.h"
#include "tgl_groups.h"

@implementation TGLAdminRightsViewController {
    NSArray *_bits;                      /* NSNumber TGL_ADM_* */
    NSUInteger _rights, _allowed;
    void (^_handler)(NSUInteger);
}

- (id)initWithBroadcast:(BOOL)broadcast rights:(NSUInteger)rights allowed:(NSUInteger)allowed handler:(void (^)(NSUInteger))handler
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) {
        const NSUInteger chat[] = { TGL_ADM_CHANGE_INFO, TGL_ADM_DELETE_MSGS, TGL_ADM_BAN, TGL_ADM_INVITE, TGL_ADM_PIN, TGL_ADM_ADD_ADMINS };
        const NSUInteger chan[] = { TGL_ADM_CHANGE_INFO, TGL_ADM_POST, TGL_ADM_EDIT_MSGS, TGL_ADM_DELETE_MSGS, TGL_ADM_INVITE,
                                    TGL_ADM_ADD_ADMINS };
        NSMutableArray *a = [NSMutableArray array];
        NSUInteger i;
        for (i = 0; i < 6; i++) [a addObject:[NSNumber numberWithUnsignedInteger:broadcast ? chan[i] : chat[i]]];
        _bits = a;
        _allowed = allowed;
        _rights = rights == (NSUInteger)-1 ? allowed & ~(NSUInteger)TGL_ADM_ADD_ADMINS : rights;
        _handler = [handler copy];
        self.title = NSLocalizedString(@"groups.member.rights", nil);
    }
    return self;
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"chat.edit.save", nil)
                                                style:UIBarButtonItemStyleDone target:self action:@selector(save)];
}

- (void)save { if (_handler) _handler(_rights); }

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[_bits count]; }

static NSString *TGLRightName(NSUInteger bit)
{
    switch (bit) {
    case TGL_ADM_CHANGE_INFO: return NSLocalizedString(@"groups.right.info", nil);
    case TGL_ADM_POST:        return NSLocalizedString(@"groups.right.post", nil);
    case TGL_ADM_EDIT_MSGS:   return NSLocalizedString(@"groups.right.edit", nil);
    case TGL_ADM_DELETE_MSGS: return NSLocalizedString(@"groups.right.delete", nil);
    case TGL_ADM_BAN:         return NSLocalizedString(@"groups.right.ban", nil);
    case TGL_ADM_INVITE:      return NSLocalizedString(@"groups.right.invite", nil);
    case TGL_ADM_PIN:         return NSLocalizedString(@"groups.right.pin", nil);
    default:                  return NSLocalizedString(@"groups.right.admins", nil);
    }
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
    NSUInteger bit = [[_bits objectAtIndex:ip.row] unsignedIntegerValue];
    UISwitch *sw = [[UISwitch alloc] init];
    sw.tag = ip.row;
    sw.on = (_rights & bit) != 0;
    sw.enabled = (_allowed & bit) != 0;
    [sw addTarget:self action:@selector(toggled:) forControlEvents:UIControlEventValueChanged];
    cell.textLabel.text = TGLRightName(bit);
    cell.textLabel.font = [UIFont systemFontOfSize:15];
    cell.textLabel.adjustsFontSizeToFitWidth = YES;
    cell.accessoryView = sw;
    cell.selectionStyle = UITableViewCellSelectionStyleNone;
    return cell;
}

- (void)toggled:(UISwitch *)sw
{
    NSUInteger bit = [[_bits objectAtIndex:sw.tag] unsignedIntegerValue];
    if (sw.on) _rights |= bit;
    else _rights &= ~bit;
}

@end
