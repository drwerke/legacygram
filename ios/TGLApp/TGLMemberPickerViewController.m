/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLMemberPickerViewController.m */
#import "TGLMemberPickerViewController.h"
#import "TGLChats.h"
#include "tgl_groups.h"

@implementation TGLMemberPickerViewController {
    NSString *_action;
    BOOL _allowsNone;
    void (^_handler)(NSArray *);
    NSArray *_all, *_shown;                 /* TGLContact */
    NSMutableArray *_chosen;                /* NSNumber, in the order of choosing */
}

- (id)initWithAction:(NSString *)action allowsNone:(BOOL)allowsNone handler:(void (^)(NSArray *))handler
{
    self = [super initWithStyle:UITableViewStylePlain];
    if (self) {
        _action = [action copy];
        _allowsNone = allowsNone;
        _handler = [handler copy];
        _chosen = [NSMutableArray array];
        self.title = NSLocalizedString(@"groups.members.choose", nil);
        [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(reload) name:TGLChatsContactsDidChangeNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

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
    bar.delegate = self;
    self.tableView.tableHeaderView = bar;
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:_action style:UIBarButtonItemStyleDone
                                                                              target:self action:@selector(done)];
    [self reload];
}

- (void)reload
{
    NSMutableArray *a = [NSMutableArray array];
    UISearchBar *bar = (UISearchBar *)self.tableView.tableHeaderView;
    NSString *q = bar.text;
    for (TGLContact *c in [[TGLChats sharedChats] contacts]) {
        if (c.deleted) continue;
        if (![q length] || [c.displayName rangeOfString:q options:NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch].location != NSNotFound)
            [a addObject:c];
    }
    _all = a;
    _shown = a;
    self.navigationItem.rightBarButtonItem.enabled = _allowsNone || [_chosen count] > 0;
    [self.tableView reloadData];
}

- (void)searchBar:(UISearchBar *)bar textDidChange:(NSString *)t { [self reload]; }
- (void)searchBarSearchButtonClicked:(UISearchBar *)bar { [bar resignFirstResponder]; }

- (void)done
{
    [self.view endEditing:YES];
    if (_handler) _handler([_chosen copy]);
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[_shown count]; }

- (NSString *)tableView:(UITableView *)tv titleForFooterInSection:(NSInteger)s
{
    return [_all count] ? nil : NSLocalizedString(@"groups.members.nocontacts", nil);
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:@"c"];
    TGLContact *c = [_shown objectAtIndex:ip.row];
    if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"c"];
    cell.textLabel.text = c.displayName;
    cell.detailTextLabel.text = c.statusText;
    cell.accessoryType = [_chosen containsObject:[NSNumber numberWithLongLong:c.peer.peerID]] ? UITableViewCellAccessoryCheckmark
                                                                                               : UITableViewCellAccessoryNone;
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    TGLContact *c = [_shown objectAtIndex:ip.row];
    NSNumber *n = [NSNumber numberWithLongLong:c.peer.peerID];
    [tv deselectRowAtIndexPath:ip animated:YES];
    if ([_chosen containsObject:n]) [_chosen removeObject:n];
    else if ([_chosen count] < TGL_GROUPS_MAX_PICK) [_chosen addObject:n];
    [tv reloadRowsAtIndexPaths:[NSArray arrayWithObject:ip] withRowAnimation:UITableViewRowAnimationNone];
    self.navigationItem.rightBarButtonItem.enabled = _allowsNone || [_chosen count] > 0;
}

@end
