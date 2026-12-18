/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLForwardPickerViewController.m */
#import "TGLForwardPickerViewController.h"
#import "TGLChats.h"
#import "TGLClient.h"
#import "TGLTheme.h"
#import "TGLEmojiText.h"

/* One row of the picker: where the message would go. */
@interface TGLPickRow : NSObject
@property (nonatomic, strong) TGLPeer *peer;
@property (nonatomic, copy) NSString *title, *subtitle, *initials, *search;
@end
@implementation TGLPickRow
@synthesize peer, title, subtitle, initials, search;
@end

/* A subtitle cell whose two labels can show emoji pictures. A UILabel cannot draw them, so when a text needs pictures the real
 * label keeps the text (it still decides the layout) but is made invisible, and a TGLEmojiLabel is drawn over it. */
@interface TGLPickCell : UITableViewCell
- (void)setTitle:(NSString *)title subtitle:(NSString *)subtitle;
@end

@implementation TGLPickCell {
    TGLEmojiLabel *_t, *_s;
}

- (void)setTitle:(NSString *)title subtitle:(NSString *)subtitle
{
    BOOL pt = [TGLEmojiText textNeedsImages:title], ps = [TGLEmojiText textNeedsImages:subtitle];
    self.textLabel.text = title;
    self.detailTextLabel.text = subtitle;
    self.textLabel.textColor = pt ? [UIColor clearColor] : [UIColor blackColor];
    self.detailTextLabel.textColor = ps ? [UIColor clearColor] : [UIColor grayColor];
    if ((pt || ps) && !_t) {
        _t = [[TGLEmojiLabel alloc] initWithFrame:CGRectZero];
        _s = [[TGLEmojiLabel alloc] initWithFrame:CGRectZero];
        [self.contentView addSubview:_t];
        [self.contentView addSubview:_s];
    }
    _t.hidden = !pt; _s.hidden = !ps;
    if (pt) { _t.text = title; _t.font = self.textLabel.font; _t.textColor = [UIColor blackColor]; }
    if (ps) { _s.text = subtitle; _s.font = self.detailTextLabel.font; _s.textColor = [UIColor grayColor]; }
    [self setNeedsLayout];
}

- (void)layoutSubviews
{
    CGFloat w;
    [super layoutSubviews];
    w = self.contentView.bounds.size.width;
    if (!_t.hidden) _t.frame = CGRectMake(self.textLabel.frame.origin.x, self.textLabel.frame.origin.y, w - self.textLabel.frame.origin.x - 8, self.textLabel.frame.size.height);
    if (!_s.hidden) _s.frame = CGRectMake(self.detailTextLabel.frame.origin.x, self.detailTextLabel.frame.origin.y, w - self.detailTextLabel.frame.origin.x - 8, self.detailTextLabel.frame.size.height);
}
@end

@implementation TGLForwardPickerViewController {
    void (^_handler)(TGLPeer *);
    void (^_cancel)(void);
    UITableView *_table;
    UISearchBar *_searchBar;
    NSArray *_saved, *_recent, *_contacts;          /* TGLPickRow, the full lists */
    NSArray *_shownSaved, *_shownRecent, *_shownContacts;
    NSString *_query;
}

- (id)initWithHandler:(void (^)(TGLPeer *))handler cancel:(void (^)(void))cancel
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _handler = [handler copy];
        _cancel = [cancel copy];
        _query = @"";
        self.title = NSLocalizedString(@"forward.title", nil);
        [nc addObserver:self selector:@selector(dataChanged) name:TGLChatsDialogsDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(dataChanged) name:TGLChatsContactsDidChangeNotification object:nil];
    }
    return self;
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[[UIScreen mainScreen] applicationFrame]];
    v.backgroundColor = [UIColor whiteColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.view = v;
}

- (void)viewDidLoad
{
    CGRect b = self.view.bounds;
    TGLChats *chats = [TGLChats sharedChats];
    [super viewDidLoad];
    _table = [[UITableView alloc] initWithFrame:b style:UITableViewStylePlain];
    _table.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _table.dataSource = self;
    _table.delegate = self;
    _table.rowHeight = 56;
    [self.view addSubview:_table];
    _searchBar = [[UISearchBar alloc] initWithFrame:CGRectMake(0, 0, b.size.width, 44)];
    _searchBar.delegate = self;
    _searchBar.placeholder = NSLocalizedString(@"contacts.search", nil);
    _searchBar.tintColor = [UIColor colorWithRed:0.31 green:0.46 blue:0.63 alpha:1];
    _searchBar.autocorrectionType = UITextAutocorrectionTypeNo;
    _searchBar.autocapitalizationType = UITextAutocapitalizationTypeNone;
    _table.tableHeaderView = _searchBar;
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
    if (!chats.contactsLoaded) [chats loadContactsWithCompletion:nil];
    [self rebuild];
}

- (void)viewDidUnload
{
    _table = nil;
    _searchBar = nil;
    [super viewDidUnload];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)cancelTapped { if (_cancel) _cancel(); }

- (void)dataChanged { if ([self isViewLoaded]) [self rebuild]; }

static NSString *TGLFold(NSString *s) { return [s stringByFoldingWithOptions:NSCaseInsensitiveSearch | NSDiacriticInsensitiveSearch locale:[NSLocale currentLocale]]; }

/* The lists are made again from TGLChats; what is shown is chosen by peer, never by position in an older list. */
- (void)rebuild
{
    TGLChats *chats = [TGLChats sharedChats];
    int64_t me = [[[TGLClient sharedClient] loginInfo] userID];
    NSMutableArray *recent = [NSMutableArray array], *contacts = [NSMutableArray array];
    NSMutableSet *have = [NSMutableSet set];
    TGLPickRow *saved = nil;
    if (me > 0) {
        saved = [[TGLPickRow alloc] init];
        saved.peer = [TGLPeer peerWithType:TGLPeerTypeUser peerID:me];
        saved.title = NSLocalizedString(@"chat.saved", nil);
        saved.initials = @"";
        saved.subtitle = @"";
        saved.search = TGLFold(saved.title);
        [have addObject:saved.peer];
    }
    for (TGLDialog *d in chats.dialogs) {
        TGLPickRow *r;
        if (d.isSelf || !d.canWrite || [have containsObject:d.peer]) continue;      /* only chats where we can write */
        r = [[TGLPickRow alloc] init];
        r.peer = d.peer;
        r.title = d.title;
        r.initials = d.initials;
        r.subtitle = d.peer.type == TGLPeerTypeUser ? d.statusText : @"";
        r.search = TGLFold(d.title);
        [recent addObject:r];
        [have addObject:d.peer];
    }
    for (TGLContact *c in chats.contacts) {
        TGLPickRow *r;
        if (c.deleted || [have containsObject:c.peer] || c.peer.peerID == me) continue;
        r = [[TGLPickRow alloc] init];
        r.peer = c.peer;
        r.title = c.displayName;
        r.initials = c.initials;
        r.subtitle = c.statusText;
        r.search = TGLFold([NSString stringWithFormat:@"%@ %@", c.displayName, c.username ? c.username : @""]);
        [contacts addObject:r];
    }
    _saved = saved ? [NSArray arrayWithObject:saved] : [NSArray array];
    _recent = recent;
    _contacts = contacts;
    [self applyFilter];
}

- (NSArray *)filtered:(NSArray *)rows
{
    NSString *q = TGLFold([_query stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]]);
    NSMutableArray *out;
    if ([q length] == 0) return rows;
    out = [NSMutableArray array];
    for (TGLPickRow *r in rows) if ([r.search rangeOfString:q].location != NSNotFound) [out addObject:r];
    return out;
}

- (void)applyFilter
{
    _shownSaved = [self filtered:_saved];
    _shownRecent = [self filtered:_recent];
    _shownContacts = [self filtered:_contacts];
    [_table reloadData];
}

- (void)searchBar:(UISearchBar *)sb textDidChange:(NSString *)text
{
    _query = text ? [text copy] : @"";
    [self applyFilter];
}

- (void)searchBarSearchButtonClicked:(UISearchBar *)sb { [sb resignFirstResponder]; }

/* ---- table ---- */

- (NSArray *)rowsInSection:(NSInteger)s { return s == 0 ? _shownSaved : (s == 1 ? _shownRecent : _shownContacts); }

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv { return 3; }
- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[[self rowsInSection:s] count]; }

- (NSString *)tableView:(UITableView *)tv titleForHeaderInSection:(NSInteger)s
{
    if ([[self rowsInSection:s] count] == 0 || s == 0) return nil;
    return s == 1 ? NSLocalizedString(@"forward.recent", nil) : NSLocalizedString(@"forward.contacts", nil);
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    NSArray *rows = [self rowsInSection:ip.section];
    TGLPickCell *cell = (TGLPickCell *)[tv dequeueReusableCellWithIdentifier:@"pick"];
    TGLPickRow *r;
    if (!cell) cell = [[TGLPickCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"pick"];
    if ((NSUInteger)ip.row >= [rows count]) return cell;
    r = [rows objectAtIndex:ip.row];
    [cell setTitle:r.title subtitle:r.subtitle];
    cell.imageView.image = [TGLTheme avatarWithInitials:r.initials userID:r.peer.peerID size:40];
    return cell;
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    NSArray *rows = [self rowsInSection:ip.section];
    [tv deselectRowAtIndexPath:ip animated:YES];
    [_searchBar resignFirstResponder];
    if ((NSUInteger)ip.row >= [rows count]) return;
    if (_handler) _handler([(TGLPickRow *)[rows objectAtIndex:ip.row] peer]);
}

- (void)scrollViewWillBeginDragging:(UIScrollView *)sv { [_searchBar resignFirstResponder]; }

@end
