/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLBookViewController.m */
#import "TGLBookViewController.h"
#import "TGLSplitViewController.h"
#import "TGLBook.h"
#import "TGLBookConsentViewController.h"
#import "TGLClient.h"
#import "TGLTheme.h"

enum { kRowSwitch = 0, kRowProgress, kRowLast, kRowUploaded, kRowFound, kRowSyncNow, kRowResumeDelete, kRowDelete };
enum { kTagSwitchOff = 1, kTagDelete, kTagEraseAll };

@implementation TGLBookViewController {
    UISwitch *_switch;
    NSArray *_sections;                       /* NSArray of NSArray of NSNumber (row ids), rebuilt at every reload */
    NSArray *_footers;                        /* NSString or NSNull per section */
    NSDateFormatter *_dates;
    BOOL _pendingDelete;                      /* the user chose "stop and delete": show the delete sheet once the first one is gone */
}

- (id)init
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) self.title = NSLocalizedString(@"book.title", nil);
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
    _switch = [[UISwitch alloc] initWithFrame:CGRectZero];
    [_switch addTarget:self action:@selector(switchChanged:) forControlEvents:UIControlEventValueChanged];
    _dates = [[NSDateFormatter alloc] init];
    [_dates setDateStyle:NSDateFormatterMediumStyle];
    [_dates setTimeStyle:NSDateFormatterShortStyle];
}

- (void)viewWillAppear:(BOOL)animated
{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [super viewWillAppear:animated];
    [nc addObserver:self selector:@selector(refresh) name:TGLBookDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(refresh) name:TGLClientConnectionDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(refresh) name:UIApplicationDidBecomeActiveNotification object:nil];
    [self refresh];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

/* ---- model ---- */

- (void)rebuild
{
    TGLBook *book = [TGLBook sharedBook];
    TGLBookInfo *info = book.info;
    TGLBookAccess access = [book access];
    BOOL on = book.enabled, working = book.working, lost;
    NSMutableArray *secs = [NSMutableArray array], *foots = [NSMutableArray array], *rows;
    NSString *f;

    /* The switch, and what it means right now. */
    if (on && access != TGLBookAccessAuthorized && access != TGLBookAccessNotDetermined)
        f = [TGLBook accessDeniedText:access];                         /* revoked later: stopped quietly, said here */
    else if (on) f = NSLocalizedString(@"book.footer.on", nil);
    else if (info.uploaded > 0 || book.lastSync) f = NSLocalizedString(@"book.footer.off_uploaded", nil);
    else f = NSLocalizedString(@"book.footer.off", nil);
    [secs addObject:[NSArray arrayWithObject:[NSNumber numberWithInt:kRowSwitch]]];
    [foots addObject:f];

    /* Status and counts. */
    lost = !working && book.lastSync && info.ready && info.uploaded == 0 && !info.active;
    if (on || info.uploaded > 0 || info.active || book.lastSync) {
        rows = [NSMutableArray array];
        if (working || info.failed) [rows addObject:[NSNumber numberWithInt:kRowProgress]];
        [rows addObject:[NSNumber numberWithInt:kRowLast]];
        [rows addObject:[NSNumber numberWithInt:kRowUploaded]];
        [rows addObject:[NSNumber numberWithInt:kRowFound]];
        [secs addObject:rows];
        /* A lost file must not read as "nothing was uploaded": it only says that this phone has no record. */
        [foots addObject:lost ? (id)NSLocalizedString(@"book.footer.lost", nil) : (id)[NSNull null]];
    }

    /* Actions. */
    rows = [NSMutableArray array];
    if (on && !working && !info.deletePending && access == TGLBookAccessAuthorized) [rows addObject:[NSNumber numberWithInt:kRowSyncNow]];
    if (info.deletePending && !info.active) [rows addObject:[NSNumber numberWithInt:kRowResumeDelete]];
    else if ((info.uploaded > 0 || lost) && !working)     /* lost record: the saved numbers can still be erased */
        [rows addObject:[NSNumber numberWithInt:kRowDelete]];
    if ([rows count]) {
        [secs addObject:rows];
        [foots addObject:[rows containsObject:[NSNumber numberWithInt:kRowDelete]] || info.deletePending
                         ? (id)NSLocalizedString(@"book.footer.delete", nil) : (id)[NSNull null]];
    }
    _sections = secs;
    _footers = foots;
}

- (void)refresh
{
    [self rebuild];
    [self.tableView reloadData];
}

- (int)rowIDAtIndexPath:(NSIndexPath *)ip
{
    return [[[_sections objectAtIndex:ip.section] objectAtIndex:ip.row] intValue];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return [_sections count]; }
- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return [[_sections objectAtIndex:s] count]; }

- (NSString *)tableView:(UITableView *)tv titleForFooterInSection:(NSInteger)s
{
    id f = [_footers objectAtIndex:s];
    return [f isKindOfClass:[NSString class]] ? f : nil;
}

- (NSString *)progressText
{
    TGLBook *book = [TGLBook sharedBook];
    TGLBookInfo *i = book.info;
    if (book.reading) return NSLocalizedString(@"book.progress.reading", nil);
    if (i.retrying || (i.active && ![[TGLClient sharedClient] networkPossible])) return NSLocalizedString(@"book.progress.net", nil);
    if (i.waiting) return NSLocalizedString(@"book.progress.wait", nil);
    if (i.active)
        return [NSString stringWithFormat:i.deleting ? NSLocalizedString(@"book.progress.deleting", nil)
                                                     : NSLocalizedString(@"book.progress.sync", nil), (long)i.sent, (long)i.total];
    if ([i.errorText length]) return [NSString stringWithFormat:NSLocalizedString(@"book.progress.failed", nil), i.errorText];
    return NSLocalizedString(@"book.progress.failed2", nil);
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLBook *book = [TGLBook sharedBook];
    TGLBookInfo *info = book.info;
    int row = [self rowIDAtIndexPath:ip];
    BOOL value = row == kRowLast || row == kRowUploaded || row == kRowFound;
    NSString *ident = value ? @"v" : @"p";
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:ident];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:value ? UITableViewCellStyleValue1 : UITableViewCellStyleDefault
                                              reuseIdentifier:ident];
    cell.accessoryView = nil;
    cell.accessoryType = UITableViewCellAccessoryNone;
    cell.selectionStyle = UITableViewCellSelectionStyleNone;
    cell.textLabel.textAlignment = NSTextAlignmentLeft;
    cell.textLabel.textColor = [UIColor blackColor];
    cell.textLabel.numberOfLines = 1;
    cell.textLabel.font = [UIFont boldSystemFontOfSize:17];
    cell.detailTextLabel.text = nil;
    switch (row) {
    case kRowSwitch:
        cell.textLabel.text = NSLocalizedString(@"book.switch", nil);
        _switch.on = book.enabled;
        _switch.enabled = !book.reading && !info.deleting;      /* usable during an upload: switching off stops it */
        cell.accessoryView = _switch;
        break;
    case kRowProgress: {
        BOOL spin = book.working;
        cell.textLabel.text = [self progressText];
        cell.textLabel.numberOfLines = 0;
        cell.textLabel.font = [UIFont systemFontOfSize:15];
        if (spin) {
            UIActivityIndicatorView *sp = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
            [sp startAnimating];
            cell.accessoryView = sp;
        }
        break;
    }
    case kRowLast:
        cell.textLabel.text = NSLocalizedString(@"book.last", nil);
        cell.detailTextLabel.text = book.lastSync ? [_dates stringFromDate:book.lastSync] : NSLocalizedString(@"book.never", nil);
        break;
    case kRowUploaded:
        cell.textLabel.text = NSLocalizedString(@"book.uploaded", nil);
        cell.detailTextLabel.text = [NSString stringWithFormat:@"%ld", (long)info.uploaded];
        break;
    case kRowFound:
        cell.textLabel.text = NSLocalizedString(@"book.found", nil);
        cell.detailTextLabel.text = [NSString stringWithFormat:@"%ld", (long)info.uploadedMatched];
        break;
    default:
        cell.textLabel.textAlignment = NSTextAlignmentCenter;
        cell.selectionStyle = UITableViewCellSelectionStyleBlue;
        if (row == kRowSyncNow) {
            cell.textLabel.text = NSLocalizedString(@"book.syncnow", nil);
            cell.textLabel.textColor = [TGLTheme accentColor];
        } else {
            cell.textLabel.text = row == kRowDelete ? NSLocalizedString(@"book.delete", nil) : NSLocalizedString(@"book.delete.continue", nil);
            cell.textLabel.textColor = [TGLTheme destructiveColor];
        }
        break;
    }
    return cell;
}

- (CGFloat)tableView:(UITableView *)tv heightForRowAtIndexPath:(NSIndexPath *)ip
{
    if ([self rowIDAtIndexPath:ip] == kRowProgress) {
        CGFloat w = tv.bounds.size.width - 100;
        CGSize s = [[self progressText] sizeWithFont:[UIFont systemFontOfSize:15] constrainedToSize:CGSizeMake(w, 200)
                                       lineBreakMode:NSLineBreakByWordWrapping];
        return s.height + 24 > 44 ? s.height + 24 : 44;
    }
    return 44;
}

/* ---- actions ---- */

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    int row = [self rowIDAtIndexPath:ip];
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (row == kRowSyncNow) [self syncNow];
    else if (row == kRowDelete) [self showDeleteSheet];
    else if (row == kRowResumeDelete) [self continueDelete];
}

- (void)alertMessage:(NSString *)message
{
    UIAlertView *a;
    if (!message) return;
    a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:message delegate:nil
                         cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
    [a show];
}

- (void)switchChanged:(UISwitch *)sw
{
    TGLBook *book = [TGLBook sharedBook];
    if (sw.on && !book.enabled) {
        /* Never read here: our explanation first. The switch returns to off until the user accepts there. */
        UINavigationController *nc = [[UINavigationController alloc] initWithRootViewController:[[TGLBookConsentViewController alloc] init]];
        nc.modalPresentationStyle = UIModalPresentationFormSheet;
        sw.on = NO;
        [self presentViewController:nc animated:YES completion:nil];
    } else if (!sw.on && book.enabled) {
        UIActionSheet *sheet = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"book.off.title", nil) delegate:self
                                   cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                              destructiveButtonTitle:NSLocalizedString(@"book.off.delete", nil)
                                   otherButtonTitles:NSLocalizedString(@"book.off.keep", nil), nil];
        sheet.tag = kTagSwitchOff;
        [self showSheet:sheet];
        [self refresh];                                       /* the switch stays on until the user decides */
    }
}

- (void)showSheet:(UIActionSheet *)sheet
{
    if (TGLIsPad()) [sheet showFromRect:CGRectMake(CGRectGetMidX(self.view.bounds), CGRectGetMidY(self.view.bounds), 1, 1)
                                inView:self.view animated:YES];
    else if (self.tabBarController) [sheet showFromTabBar:self.tabBarController.tabBar];
    else [sheet showInView:self.view];
}

- (void)syncNow
{
    [[TGLBook sharedBook] startSyncWithCompletion:^(NSString *message) { [self alertMessage:message]; }];
}

- (void)showDeleteSheet
{
    UIActionSheet *sheet = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"book.delete.title", nil) delegate:self
                               cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                          destructiveButtonTitle:NSLocalizedString(@"book.delete.matched", nil)
                               otherButtonTitles:NSLocalizedString(@"book.delete.all", nil), nil];
    sheet.tag = kTagDelete;
    [self showSheet:sheet];
}

- (void)continueDelete
{
    [[TGLBook sharedBook] deleteUploadedAlsoUnmatched:NO completion:^(NSString *message) { [self alertMessage:message]; }];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    if (index < 0 || index == [sheet cancelButtonIndex]) return;
    if (sheet.tag == kTagSwitchOff) {
        [[TGLBook sharedBook] stopSyncing];
        _pendingDelete = index == [sheet destructiveButtonIndex];          /* the second sheet comes after this one is gone */
    } else if (sheet.tag == kTagDelete) {
        if (index == [sheet destructiveButtonIndex]) {
            [[TGLBook sharedBook] deleteUploadedAlsoUnmatched:NO completion:^(NSString *message) { [self alertMessage:message]; }];
        } else {
            UIAlertView *a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"book.erase.title", nil)
                                                        message:NSLocalizedString(@"book.erase.body", nil) delegate:self
                                              cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                                              otherButtonTitles:NSLocalizedString(@"book.erase.confirm", nil), nil];
            a.tag = kTagEraseAll;
            [a show];
        }
    }
}

- (void)actionSheet:(UIActionSheet *)sheet didDismissWithButtonIndex:(NSInteger)index
{
    if (sheet.tag == kTagSwitchOff && _pendingDelete) {
        _pendingDelete = NO;
        [self showDeleteSheet];
    }
    [self refresh];
}

- (void)alertView:(UIAlertView *)alert clickedButtonAtIndex:(NSInteger)index
{
    if (alert.tag == kTagEraseAll && index != [alert cancelButtonIndex])
        [[TGLBook sharedBook] deleteUploadedAlsoUnmatched:YES completion:^(NSString *message) { [self alertMessage:message]; }];
}

@end
