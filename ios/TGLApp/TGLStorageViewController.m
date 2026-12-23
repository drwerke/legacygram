/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLStorageViewController.m */
#import "TGLStorageViewController.h"
#import "TGLSplitViewController.h"
#import "TGLStorage.h"
#import "TGLTheme.h"
#include "tgl_diskuse.h"

enum { kSectionUsed = 0, kSectionFree, kSectionLimit, kSectionCount };
enum { kRowMedia = 0, kRowOther, kRowChats, kRowTemporary, kRowTotal };

@interface TGLStorageViewController () <UIActionSheetDelegate>
@end

@implementation TGLStorageViewController {
    TGLStorageUsage _usage;
    BOOL _known, _clearing;
    NSUInteger _gen;                 /* only the newest measurement is shown */
    UIButton *_clear;
}

- (id)init
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) self.title = NSLocalizedString(@"storage.title", nil);
    return self;
}

- (void)viewDidLoad
{
    UIView *footer;
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
    footer = [[UIView alloc] initWithFrame:CGRectMake(0, 0, 320, 75)];
    footer.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    _clear = [TGLTheme buttonWithStyle:TGLButtonRed title:NSLocalizedString(@"storage.clear", nil)];
    _clear.frame = CGRectMake(10, 14, 300, 45);
    _clear.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    [_clear addTarget:self action:@selector(clearTapped) forControlEvents:UIControlEventTouchUpInside];
    [footer addSubview:_clear];
    self.tableView.tableFooterView = footer;
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [self measure];
}

- (void)measure
{
    __weak TGLStorageViewController *weak = self;
    NSUInteger gen = ++_gen;
    _known = NO;
    [self.tableView reloadData];
    [TGLStorage measure:^(TGLStorageUsage usage) {
        TGLStorageViewController *s = weak;
        if (!s || s->_gen != gen) return;
        s->_usage = usage;
        s->_known = YES;
        [s.tableView reloadData];
    }];
}

/* The other server's row is there only when it holds something. */
- (NSInteger)usedRowAt:(NSInteger)row
{
    return (row >= kRowOther && !(_known && _usage.otherMedia)) ? row + 1 : row;
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return kSectionCount; }

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s
{
    if (s == kSectionUsed) return _known && _usage.otherMedia ? 5 : 4;
    return s == kSectionLimit ? TGL_DU_CHOICES : 1;
}

- (NSString *)tableView:(UITableView *)tv titleForHeaderInSection:(NSInteger)s
{
    return s == kSectionLimit ? NSLocalizedString(@"storage.limit", nil) : nil;
}

- (NSString *)tableView:(UITableView *)tv titleForFooterInSection:(NSInteger)s
{
    return s == kSectionLimit ? NSLocalizedString(@"storage.limit.note", nil) : nil;
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"s"];
    unsigned long long v = 0;
    NSString *name = nil;
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleValue1 reuseIdentifier:@"s"];
    cell.accessoryType = UITableViewCellAccessoryNone;
    cell.selectionStyle = UITableViewCellSelectionStyleNone;
    cell.textLabel.adjustsFontSizeToFitWidth = YES;
    cell.accessibilityTraits = UIAccessibilityTraitNone;
    if (ip.section == kSectionLimit) {
        unsigned mb = tgl_du_choices_mb[ip.row];
        cell.textLabel.text = [TGLStorage stringForBytes:(unsigned long long)mb << 20];
        cell.detailTextLabel.text = nil;
        cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        if (mb == [TGLStorage limitMB]) {
            cell.accessoryType = UITableViewCellAccessoryCheckmark;
            cell.accessibilityTraits = UIAccessibilityTraitSelected;
        }
        cell.accessibilityLabel = [NSString stringWithFormat:@"%@, %@", NSLocalizedString(@"storage.limit", nil), cell.textLabel.text];
        return cell;
    }
    if (ip.section == kSectionFree) {
        name = NSLocalizedString(@"storage.free", nil);
        v = _usage.free;
    } else {
        switch ([self usedRowAt:ip.row]) {
        case kRowMedia:     name = NSLocalizedString(@"storage.media", nil); v = _usage.media; break;
        case kRowOther:     name = NSLocalizedString(@"storage.other", nil); v = _usage.otherMedia; break;
        case kRowChats:     name = NSLocalizedString(@"storage.chats", nil); v = _usage.chats; break;
        case kRowTemporary: name = NSLocalizedString(@"storage.temporary", nil); v = _usage.temporary; break;
        default:            name = NSLocalizedString(@"storage.total", nil); v = _usage.total; break;
        }
    }
    cell.textLabel.text = name;
    cell.detailTextLabel.text = _known ? [TGLStorage stringForBytes:v] : NSLocalizedString(@"storage.calculating", nil);
    cell.accessibilityLabel = [NSString stringWithFormat:@"%@, %@", name, cell.detailTextLabel.text];
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    __weak TGLStorageViewController *weak = self;
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (ip.section != kSectionLimit || _clearing) return;
    [TGLStorage setLimitMB:tgl_du_choices_mb[ip.row] completion:^{ [weak measure]; }];
    [self.tableView reloadData];
}

- (void)clearTapped
{
    UIActionSheet *sheet;
    if (_clearing) return;
    sheet = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"storage.clear.confirm", nil) delegate:self
                               cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                          destructiveButtonTitle:NSLocalizedString(@"storage.clear", nil) otherButtonTitles:nil];
    if (TGLIsPad()) [sheet showFromRect:_clear.bounds inView:_clear animated:YES];
    else [sheet showFromTabBar:self.tabBarController.tabBar];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    __weak TGLStorageViewController *weak = self;
    if (index != [sheet destructiveButtonIndex] || _clearing) return;
    _clearing = YES;
    _clear.enabled = NO;
    [TGLStorage clearCache:^{
        TGLStorageViewController *s = weak;
        if (!s) return;
        s->_clearing = NO;
        s->_clear.enabled = YES;
        [s measure];
    }];
}

@end
