/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLLanguageViewController.m */
#import "TGLLanguageViewController.h"
#import "TGLLanguage.h"
#import "TGLTheme.h"

@implementation TGLLanguageViewController {
    NSArray *_codes;
}

+ (NSString *)summaryText
{
    NSString *c = [TGLLanguage overrideCode];
    return c ? [TGLLanguage nativeNameForCode:c] : NSLocalizedString(@"language.system", nil);
}

- (id)init
{
    self = [super initWithStyle:UITableViewStyleGrouped];
    if (self) {
        self.title = NSLocalizedString(@"language.title", nil);
        _codes = [TGLLanguage availableCodes];
    }
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.backgroundView = nil;
    self.tableView.backgroundColor = [TGLTheme backgroundColor];
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return 1; }
- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[_codes count] + 1; }
- (NSString *)tableView:(UITableView *)tv titleForFooterInSection:(NSInteger)s { return NSLocalizedString(@"language.explain", nil); }

- (NSString *)codeForRow:(NSInteger)row { return row == 0 ? nil : [_codes objectAtIndex:(NSUInteger)row - 1]; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"lang"];
    NSString *code = [self codeForRow:ip.row], *saved = [TGLLanguage overrideCode];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:@"lang"];
    cell.textLabel.text = code ? [TGLLanguage nativeNameForCode:code] : NSLocalizedString(@"language.system", nil);
    cell.accessoryType = (code == saved || [code isEqualToString:saved]) ? UITableViewCellAccessoryCheckmark : UITableViewCellAccessoryNone;
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    NSString *code = [self codeForRow:ip.row], *saved = [TGLLanguage overrideCode];
    [tv deselectRowAtIndexPath:ip animated:YES];
    if (code == saved || [code isEqualToString:saved]) return;
    [TGLLanguage setOverrideCode:code];
    [tv reloadData];
    [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"language.restart.title", nil)
                                message:NSLocalizedString(@"language.restart.message", nil) delegate:nil
                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
}

@end
