/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLContactsViewController.m */
#import "TGLContactsViewController.h"
#import "TGLBook.h"
#import "TGLBookViewController.h"
#import "TGLChatsExtras.h"
#import "TGLClient.h"
#import "TGLConversationViewController.h"
#import "TGLSplitViewController.h"
#import "TGLErrorText.h"
#import "TGLNewContactViewController.h"
#import "TGLProfileViewController.h"
#import "TGLStatusTitleView.h"
#import "TGLTheme.h"
#import "TGLImages.h"
#import "TGLEmojiText.h"

#define TGL_CONTACT_ROW 51.0
#define TGL_CONTACT_AVATAR 40.0

static NSString *const kContactCell = @"contact";
static NSString *const kPlainCell = @"plain";
enum { kSheetDelete = 1 };

/* ---- row content ---------------------------------------------------------------------------------------- */

@interface TGLContactContent : UIView
@property (nonatomic, strong) TGLContact *contact;
@property (nonatomic, copy) NSString *savedTitle;         /* set instead of contact for the Saved Messages row */
@property (nonatomic) int64_t savedID;
@property (nonatomic) BOOL highlightedRow;
@end

/* "Saved Messages" -> "SM", as the chat list shows it. */
static NSString *TGLInitialsOf(NSString *title)
{
    NSMutableString *out = [NSMutableString string];
    for (NSString *w in [title componentsSeparatedByCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]) {
        if (![w length]) continue;
        [out appendString:[w substringWithRange:[w rangeOfComposedCharacterSequenceAtIndex:0]]];
        if ([out length] >= 2) break;
    }
    return [out uppercaseString];
}

@implementation TGLContactContent {
    TGLAvatarSource *_avatarSource;
}
@synthesize contact, savedTitle, savedID, highlightedRow;

- (id)initWithFrame:(CGRect)f
{
    self = [super initWithFrame:f];
    if (self) {
        self.backgroundColor = [UIColor clearColor];
        self.opaque = NO;
        self.contentMode = UIViewContentModeRedraw;
        self.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
        __weak TGLContactContent *weak = self;
        _avatarSource = [[TGLAvatarSource alloc] init];
        _avatarSource.changed = ^{ [weak setNeedsDisplay]; };       /* only this row redraws when its picture arrives */
    }
    return self;
}

- (void)setContact:(TGLContact *)c
{
    contact = c;
    if (c) [_avatarSource setPeerType:c.peer.type peerID:c.peer.peerID photoID:c.photoID points:TGL_CONTACT_AVATAR];
    else [_avatarSource reset];
    [self setNeedsDisplay];
}
- (void)setSavedTitle:(NSString *)t { savedTitle = [t copy]; [self setNeedsDisplay]; }
- (void)setHighlightedRow:(BOOL)h
{
    if (h == highlightedRow) return;
    highlightedRow = h;
    [self setNeedsDisplay];
}

- (void)drawRect:(CGRect)rect
{
    CGRect b = self.bounds;
    BOOL hi = highlightedRow;
    UIFont *regular = [UIFont systemFontOfSize:17], *bold = [UIFont boldSystemFontOfSize:17], *small = [UIFont systemFontOfSize:14];
    CGFloat x = 10 + TGL_CONTACT_AVATAR + 10, avail = b.size.width - x - 10;
    UIImage *avatar;
    if (savedTitle) {
        avatar = [TGLTheme avatarWithInitials:TGLInitialsOf(savedTitle) userID:savedID size:TGL_CONTACT_AVATAR];
        [avatar drawAtPoint:CGPointMake(10, floor((b.size.height - TGL_CONTACT_AVATAR) / 2))];
        [TGLEmojiText drawText:savedTitle inRect:CGRectMake(x, floor((b.size.height - 21) / 2), avail, 21) font:bold
                         color:(hi ? [UIColor whiteColor] : [UIColor blackColor]) maxLines:1];
        return;
    }
    if (!contact) return;
    avatar = _avatarSource.image ? _avatarSource.image : [TGLTheme avatarWithInitials:contact.initials userID:contact.peer.peerID size:TGL_CONTACT_AVATAR];
    [avatar drawAtPoint:CGPointMake(10, floor((b.size.height - TGL_CONTACT_AVATAR) / 2))];
    {
        NSString *first = contact.firstName, *last = contact.lastName, *status = contact.statusText;
        CGFloat y = [status length] ? 6 : floor((b.size.height - 21) / 2);
        UIColor *nameColor = hi ? [UIColor whiteColor] : [UIColor blackColor];
        if ([first length] || [last length]) {
            CGFloat cx = x;
            if ([first length]) {
                CGFloat fw = MIN(avail, [TGLEmojiText widthOfText:first font:regular]);
                [TGLEmojiText drawText:first inRect:CGRectMake(x, y, avail, 21) font:regular color:nameColor maxLines:1];
                cx += fw + ([last length] ? 5 : 0);
            }
            if ([last length] && cx < x + avail - 4)
                [TGLEmojiText drawText:last inRect:CGRectMake(cx, y, x + avail - cx, 21) font:bold color:nameColor maxLines:1];
        } else {
            [TGLEmojiText drawText:contact.displayName inRect:CGRectMake(x, y, avail, 21) font:bold color:nameColor maxLines:1];
        }
        if ([status length]) {
            [TGLEmojiText drawText:status inRect:CGRectMake(x, 28, avail, 18) font:small
                             color:(hi ? [UIColor whiteColor] : (contact.online ? [TGLTheme accentColor] : [UIColor colorWithWhite:0.5 alpha:1])) maxLines:1];
        }
    }
}
@end

@interface TGLContactCell : UITableViewCell
- (void)setContact:(TGLContact *)c;
- (void)setSavedTitle:(NSString *)title userID:(int64_t)uid;
@end

@implementation TGLContactCell {
    TGLContactContent *_content;
}

- (id)initWithStyle:(UITableViewCellStyle)style reuseIdentifier:(NSString *)rid
{
    self = [super initWithStyle:UITableViewCellStyleDefault reuseIdentifier:rid];
    if (self) {
        UIImageView *sel = [[UIImageView alloc] initWithImage:[TGLTheme stretchableImageNamed:@"TGLRowSelection" caps:UIEdgeInsetsZero]];
        self.backgroundColor = [UIColor whiteColor];
        _content = [[TGLContactContent alloc] initWithFrame:self.contentView.bounds];
        [self.contentView addSubview:_content];
        if (sel.image) self.selectedBackgroundView = sel;
        else {
            self.selectedBackgroundView = [[UIView alloc] init];
            self.selectedBackgroundView.backgroundColor = [TGLTheme accentColor];
        }
        self.isAccessibilityElement = YES;
        self.accessibilityTraits = UIAccessibilityTraitButton;
    }
    return self;
}

- (void)layoutSubviews
{
    [super layoutSubviews];
    _content.frame = self.contentView.bounds;
}

- (void)setSelected:(BOOL)s animated:(BOOL)a
{
    [super setSelected:s animated:a];
    _content.highlightedRow = s || self.highlighted;
}

- (void)setHighlighted:(BOOL)h animated:(BOOL)a
{
    [super setHighlighted:h animated:a];
    _content.highlightedRow = h || self.selected;
}

- (void)setContact:(TGLContact *)c
{
    NSString *status;
    _content.savedTitle = nil;
    _content.contact = c;
    status = c.statusText;
    self.accessibilityLabel = [status length] ? [NSString stringWithFormat:@"%@, %@", c.displayName, status] : c.displayName;
}

- (void)setSavedTitle:(NSString *)title userID:(int64_t)uid
{
    _content.contact = nil;
    _content.savedID = uid;
    _content.savedTitle = title;
    self.accessibilityLabel = title;
}
@end

/* ---- controller ---------------------------------------------------------------------------------------- */

@implementation TGLContactsViewController {
    void (^_pickHandler)(TGLPeer *);
    BOOL _picker;
    void (^_newChat)(BOOL);                              /* compose: "New group" / "New channel" rows on top */
    void (^_newSecret)(void);                            /* and "New Secret Chat" */
    UITableView *_table;
    UISearchBar *_searchBar;
    UISearchDisplayController *_searchController;
    TGLStatusTitleView *_titleView;
    UIActivityIndicatorView *_spinner;
    UILabel *_emptyLabel;
    UIButton *_bookButton;              /* discreet link to the address book screen, only in the empty list while sync is off */
    NSArray *_contacts;                 /* TGLContact, sorted */
    NSMutableArray *_sectionTitles;
    NSMutableArray *_sections;          /* arrays of TGLContact */
    NSArray *_filtered;                 /* TGLContact, then optionally one NSString (username to look up) */
    BOOL _loading, _loadFailed;
    NSString *_resolving;
    TGLContact *_pendingDelete;
    BOOL _deleting;
}

- (id)init
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        self.title = NSLocalizedString(@"tab.contacts", nil);
        _contacts = [NSArray array];
        _sectionTitles = [NSMutableArray array];
        _sections = [NSMutableArray array];
        [nc addObserver:self selector:@selector(contactsChanged) name:TGLChatsContactsDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(connectionChanged) name:TGLClientConnectionDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(updateChrome) name:TGLBookDidChangeNotification object:nil];
    }
    return self;
}

- (id)initPickerWithHandler:(void (^)(TGLPeer *))handler
{
    self = [self init];
    if (self) {
        _picker = YES;
        _pickHandler = [handler copy];
        self.title = NSLocalizedString(@"contacts.pick.title", nil);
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
    [super viewDidLoad];
    _table = [[UITableView alloc] initWithFrame:b style:UITableViewStylePlain];
    _table.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _table.dataSource = self;
    _table.delegate = self;
    _table.rowHeight = TGL_CONTACT_ROW;
    _table.backgroundColor = [UIColor whiteColor];
    _table.separatorColor = [UIColor colorWithWhite:0.82 alpha:1];
    [_table registerClass:[TGLContactCell class] forCellReuseIdentifier:kContactCell];
    [self.view addSubview:_table];

    _searchBar = [[UISearchBar alloc] initWithFrame:CGRectMake(0, 0, b.size.width, 44)];
    _searchBar.placeholder = NSLocalizedString(@"contacts.search", nil);
    _searchBar.tintColor = [UIColor colorWithRed:0.31 green:0.46 blue:0.63 alpha:1];
    _searchBar.autocorrectionType = UITextAutocorrectionTypeNo;
    _searchBar.autocapitalizationType = UITextAutocapitalizationTypeNone;
    _table.tableHeaderView = _searchBar;
    _searchController = [[UISearchDisplayController alloc] initWithSearchBar:_searchBar contentsController:self];
    _searchController.delegate = self;
    _searchController.searchResultsDataSource = self;
    _searchController.searchResultsDelegate = self;

    _spinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    _spinner.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
                                UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    [self.view addSubview:_spinner];

    _emptyLabel = [[UILabel alloc] init];
    _emptyLabel.backgroundColor = [UIColor clearColor];
    _emptyLabel.textColor = [UIColor colorWithWhite:0.55 alpha:1];
    _emptyLabel.font = [UIFont systemFontOfSize:17];
    _emptyLabel.textAlignment = NSTextAlignmentCenter;
    _emptyLabel.numberOfLines = 0;
    _emptyLabel.hidden = YES;
    _emptyLabel.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    [self.view addSubview:_emptyLabel];

    /* No popup, no nagging: a plain text link, shown only when there is nothing else to look at. It reads nothing. */
    _bookButton = [UIButton buttonWithType:UIButtonTypeCustom];
    _bookButton.titleLabel.font = [UIFont systemFontOfSize:15];
    [_bookButton setTitle:NSLocalizedString(@"book.contacts.hint", nil) forState:UIControlStateNormal];
    [_bookButton setTitleColor:[TGLTheme accentColor] forState:UIControlStateNormal];
    _bookButton.hidden = YES;
    _bookButton.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    [_bookButton addTarget:self action:@selector(bookTapped) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_bookButton];

    if (_picker) {
        self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                    style:UIBarButtonItemStyleBordered target:self action:@selector(cancelTapped)];
    } else {
        _titleView = [[TGLStatusTitleView alloc] initWithFrame:CGRectMake(0, 0, 220, 44)];
        self.navigationItem.titleView = _titleView;
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemAdd
                                                    target:self action:@selector(addTapped)];
        self.navigationItem.rightBarButtonItem.accessibilityLabel = NSLocalizedString(@"a11y.contact.add", nil);
    }
    _contacts = [[TGLChats sharedChats] contacts];
    [self updateTitle];
    [self rebuild];
    [_table reloadData];
    [self updateChrome];
}

- (void)viewDidUnload
{
    _table = nil; _searchBar = nil; _searchController = nil; _titleView = nil; _spinner = nil; _emptyLabel = nil; _bookButton = nil;
    _filtered = nil;
    [super viewDidUnload];
}

- (void)viewWillAppear:(BOOL)animated
{
    NSIndexPath *sel = [_table indexPathForSelectedRow];
    [super viewWillAppear:animated];
    if (sel) [_table deselectRowAtIndexPath:sel animated:animated];
    [self updateTitle];
    [self loadIfNeeded];
}

- (void)viewDidLayoutSubviews
{
    CGRect b = self.view.bounds;
    [super viewDidLayoutSubviews];
    _spinner.center = CGPointMake(floor(b.size.width / 2), floor(b.size.height / 2) - 30);
    _emptyLabel.frame = CGRectMake(30, floor(b.size.height / 2) - 80, b.size.width - 60, 110);
    _bookButton.frame = CGRectMake(30, CGRectGetMaxY(_emptyLabel.frame) + 4, b.size.width - 60, 40);
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

/* ---- loading and state ---- */

- (void)loadIfNeeded
{
    __weak TGLContactsViewController *weakSelf = self;
    TGLChats *c = [TGLChats sharedChats];
    if (c.contactsLoaded || _loading) return;
    _loading = YES;
    _loadFailed = NO;
    [c loadContactsWithCompletion:^(NSError *error) {
        TGLContactsViewController *s = weakSelf;
        if (!s) return;
        s->_loading = NO;
        s->_loadFailed = error != nil;
        [s updateChrome];
    }];
    [self updateChrome];
}

- (void)updateTitle
{
    if (_titleView) [_titleView showConnectionStateWithTitle:NSLocalizedString(@"tab.contacts", nil)];
}

- (void)connectionChanged
{
    [self updateTitle];
    if ([[TGLClient sharedClient] connectionState] == TGLConnectionStateConnected) {
        _loadFailed = NO;
        [self loadIfNeeded];
    }
    [self updateChrome];
}

/* Spinner only while the list can still arrive; offline, an explanation; loaded and empty, a short help. */
- (void)updateChrome
{
    TGLChats *c = [TGLChats sharedChats];
    BOOL none = [_contacts count] == 0;
    BOOL pending = none && !c.contactsLoaded;
    BOOL offline = pending && (![[TGLClient sharedClient] networkPossible] || _loadFailed);
    if (![self isViewLoaded]) return;
    if (pending && !offline) [_spinner startAnimating]; else [_spinner stopAnimating];
    if (offline) _emptyLabel.text = NSLocalizedString(@"contacts.offline", nil);
    else _emptyLabel.text = NSLocalizedString(@"contacts.empty", nil);
    _emptyLabel.hidden = !(offline || (none && c.contactsLoaded));
    if (_picker && none) _emptyLabel.hidden = YES;          /* Saved Messages is still listed */
    _bookButton.hidden = _picker || !none || !c.contactsLoaded || offline || ![TGLBook sharedBook].info.ready ||
                         [TGLBook sharedBook].enabled || [TGLBook sharedBook].working;
}

- (void)bookTapped
{
    if (self.navigationController.topViewController != self) return;
    [self.navigationController pushViewController:[[TGLBookViewController alloc] init] animated:YES];
}

- (void)contactsChanged
{
    NSArray *fresh = [[TGLChats sharedChats] contacts];
    BOOL sameStructure = [fresh count] == [_contacts count];
    NSUInteger i;
    if (sameStructure) {
        for (i = 0; i < [fresh count]; i++) {
            TGLContact *a = [fresh objectAtIndex:i], *b = [_contacts objectAtIndex:i];
            if (a != b && (![a.peer isEqual:b.peer] || ![a.displayName isEqualToString:b.displayName])) { sameStructure = NO; break; }
        }
    }
    _contacts = fresh;
    if (![self isViewLoaded]) return;
    [self rebuild];
    if (sameStructure) {
        /* Presence only: no reload, just new text in the visible rows. */
        NSArray *tables = _searchController.active ? [NSArray arrayWithObjects:_table, _searchController.searchResultsTableView, nil]
                                                   : [NSArray arrayWithObject:_table];
        if (_searchController.active) [self filterForString:_searchBar.text];
        for (UITableView *tv in tables)
            for (NSIndexPath *ip in [tv indexPathsForVisibleRows]) {
                id item = [self itemAtIndexPath:ip inTable:tv];
                UITableViewCell *cell = [tv cellForRowAtIndexPath:ip];
                if ([item isKindOfClass:[TGLContact class]] && [cell isKindOfClass:[TGLContactCell class]])
                    [(TGLContactCell *)cell setContact:item];
            }
    } else {
        [_table reloadData];
        if (_searchController.active) {
            [self filterForString:_searchBar.text];
            [_searchController.searchResultsTableView reloadData];
        }
    }
    [self updateChrome];
}

/* ---- sections ---- */

static NSString *TGLLetterFor(NSString *name)
{
    NSString *f;
    unichar ch;
    if (![name length]) return @"#";
    f = [[name stringByFoldingWithOptions:NSDiacriticInsensitiveSearch locale:nil] uppercaseString];
    if (![f length]) return @"#";
    ch = [f characterAtIndex:0];
    if (![[NSCharacterSet letterCharacterSet] characterIsMember:ch]) return @"#";
    return [f substringWithRange:[f rangeOfComposedCharacterSequenceAtIndex:0]];
}

- (void)rebuild
{
    NSMutableArray *titles = [NSMutableArray array], *groups = [NSMutableArray array], *others = nil;
    NSString *last = nil;
    NSMutableArray *cur = nil;
    for (TGLContact *c in _contacts) {
        NSString *l = TGLLetterFor(c.displayName);
        if ([l isEqualToString:@"#"]) {
            if (!others) others = [NSMutableArray array];
            [others addObject:c];
            continue;
        }
        if (![l isEqualToString:last]) {
            cur = [NSMutableArray array];
            [groups addObject:cur];
            [titles addObject:l];
            last = l;
        }
        [cur addObject:c];
    }
    if (others) { [groups addObject:others]; [titles addObject:@"#"]; }
    _sectionTitles = titles;
    _sections = groups;
}

- (NSInteger)topRows { return _picker ? 1 : 0; }

- (void)setNewChatHandler:(void (^)(BOOL channel))handler { _newChat = [handler copy]; }
- (void)setNewSecretHandler:(void (^)(void))handler { _newSecret = [handler copy]; }

/* A TGLContact, or the NSString @"" for the Saved Messages row. */
- (id)itemAtIndexPath:(NSIndexPath *)ip inTable:(UITableView *)tv
{
    if (tv != _table) return (NSUInteger)ip.row < [_filtered count] ? [_filtered objectAtIndex:ip.row] : nil;
    if ([self topRows] && ip.section == 0) return @"";
    {
        NSInteger s = ip.section - [self topRows];
        NSArray *g = (NSUInteger)s < [_sections count] ? [_sections objectAtIndex:s] : nil;
        return (NSUInteger)ip.row < [g count] ? [g objectAtIndex:ip.row] : nil;
    }
}

- (NSInteger)numberOfSectionsInTableView:(UITableView *)tv
{
    return tv != _table ? 1 : (NSInteger)[_sections count] + [self topRows];
}

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s
{
    if (tv != _table) return [_filtered count];
    if ([self topRows] && s == 0) return _newChat ? (_newSecret ? 4 : 3) : 1;
    return [[_sections objectAtIndex:s - [self topRows]] count];
}

- (NSString *)tableView:(UITableView *)tv titleForHeaderInSection:(NSInteger)s
{
    if (tv != _table || ([self topRows] && s == 0)) return nil;
    return [_sectionTitles objectAtIndex:s - [self topRows]];
}

- (NSArray *)sectionIndexTitlesForTableView:(UITableView *)tv { return tv != _table ? nil : _sectionTitles; }

- (NSInteger)tableView:(UITableView *)tv sectionForSectionIndexTitle:(NSString *)title atIndex:(NSInteger)index
{
    return index + [self topRows];
}

- (CGFloat)tableView:(UITableView *)tv heightForRowAtIndexPath:(NSIndexPath *)ip { return TGL_CONTACT_ROW; }

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    id item;
    if (_newChat && tv == _table && ip.section == 0 && ip.row > 0) {
        UITableViewCell *cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:nil];
        cell.textLabel.text = (ip.row == 1 ? NSLocalizedString(@"groups.new.group", nil)
                               : ip.row == 2 ? NSLocalizedString(@"groups.new.channel", nil) : NSLocalizedString(@"secret.new", nil));
        cell.textLabel.textColor = [TGLTheme accentColor];
        cell.textLabel.font = [UIFont boldSystemFontOfSize:17];
        return cell;
    }
    item = [self itemAtIndexPath:ip inTable:tv];
    if ([item isKindOfClass:[NSString class]] && [(NSString *)item length]) {          /* "Search on Telegram" */
        UITableViewCell *cell = [tv dequeueReusableCellWithIdentifier:kPlainCell];
        if (!cell) cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kPlainCell];
        cell.textLabel.text = [NSString stringWithFormat:NSLocalizedString(@"contacts.search.telegram", nil), item];
        cell.textLabel.textColor = [TGLTheme accentColor];
        cell.textLabel.font = [UIFont systemFontOfSize:17];
        if ([_resolving isEqualToString:item]) {
            UIActivityIndicatorView *sp = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
            [sp startAnimating];
            cell.accessoryView = sp;
        } else {
            cell.accessoryView = nil;
        }
        return cell;
    }
    {
        TGLContactCell *cell = [tv dequeueReusableCellWithIdentifier:kContactCell];
        if (!cell) cell = [[TGLContactCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kContactCell];
        cell.accessoryType = (!_picker && [item isKindOfClass:[TGLContact class]]) ? UITableViewCellAccessoryDetailDisclosureButton
                                                                                    : UITableViewCellAccessoryNone;
        if ([item isKindOfClass:[TGLContact class]]) [cell setContact:item];
        else [cell setSavedTitle:NSLocalizedString(@"chat.saved", nil) userID:[[[TGLClient sharedClient] loginInfo] userID]];
        return cell;
    }
}

- (UITableViewCellEditingStyle)tableView:(UITableView *)tv editingStyleForRowAtIndexPath:(NSIndexPath *)ip
{
    if (_picker || tv != _table) return UITableViewCellEditingStyleNone;
    return UITableViewCellEditingStyleDelete;
}

/* ---- actions ---- */

- (void)cancelTapped { [self dismissViewControllerAnimated:YES completion:nil]; }

- (void)addTapped
{
    [self.navigationController pushViewController:[[TGLNewContactViewController alloc] init] animated:YES];
}

- (void)openPeer:(TGLPeer *)peer
{
    if (!peer) return;
    if (_pickHandler) {
        _pickHandler(peer);
        return;
    }
    if ([TGLSplitViewController showPeer:peer]) return;
    if (self.navigationController.topViewController != self) return;
    [self.navigationController pushViewController:[[TGLConversationViewController alloc] initWithPeer:peer] animated:YES];
}

/* The (i) of a contact opens the profile; the row itself still opens the chat. */
- (void)tableView:(UITableView *)tv accessoryButtonTappedForRowAtIndexPath:(NSIndexPath *)ip
{
    id item = [self itemAtIndexPath:ip inTable:tv];
    if (![item isKindOfClass:[TGLContact class]] || self.navigationController.topViewController != self) return;
    [self.navigationController pushViewController:[[TGLProfileViewController alloc] initWithPeer:[(TGLContact *)item peer]] animated:YES];
}

- (void)tableView:(UITableView *)tv didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    id item;
    if (_newChat && tv == _table && ip.section == 0 && ip.row > 0) {
        [tv deselectRowAtIndexPath:ip animated:YES];
        if (ip.row == 3) _newSecret(); else _newChat(ip.row == 2);
        return;
    }
    item = [self itemAtIndexPath:ip inTable:tv];
    [tv deselectRowAtIndexPath:ip animated:YES];
    if ([item isKindOfClass:[TGLContact class]]) {
        [self openPeer:[(TGLContact *)item peer]];
    } else if ([item isKindOfClass:[NSString class]]) {
        if ([(NSString *)item length]) [self resolveUsername:item];
        else {
            int64_t me = [[[TGLClient sharedClient] loginInfo] userID];
            if (me > 0) [self openPeer:[TGLPeer peerWithType:TGLPeerTypeUser peerID:me]];
        }
    }
}

- (void)resolveUsername:(NSString *)name
{
    __weak TGLContactsViewController *weakSelf = self;
    if (_resolving) return;
    _resolving = [name copy];
    [_searchController.searchResultsTableView reloadData];
    [[TGLChats sharedChats] resolveUsername:name completion:^(TGLPeer *peer, NSError *error) {
        TGLContactsViewController *s = weakSelf;
        UIAlertView *a;
        NSString *msg = nil;
        if (!s) return;
        s->_resolving = nil;
        [s->_searchController.searchResultsTableView reloadData];
        if (peer) { [s openPeer:peer]; return; }
        if (error) {
            if ([TGLErrorText isHandledGlobally:error]) return;
            msg = [TGLErrorText messageForError:error];
        } else {
            msg = [NSString stringWithFormat:NSLocalizedString(@"contacts.notfound", nil), name];
        }
        a = [[UIAlertView alloc] initWithTitle:nil message:msg delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil)
                             otherButtonTitles:nil];
        [a show];
    }];
}

/* ---- delete with confirmation ---- */

- (void)tableView:(UITableView *)tv commitEditingStyle:(UITableViewCellEditingStyle)style forRowAtIndexPath:(NSIndexPath *)ip
{
    id item = [self itemAtIndexPath:ip inTable:tv];
    UIActionSheet *sheet;
    if (style != UITableViewCellEditingStyleDelete || ![item isKindOfClass:[TGLContact class]] || _deleting) return;
    _pendingDelete = item;
    sheet = [[UIActionSheet alloc] initWithTitle:[NSString stringWithFormat:NSLocalizedString(@"contacts.delete.confirm", nil),
                                                  [(TGLContact *)item displayName]]
                                        delegate:self cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                          destructiveButtonTitle:NSLocalizedString(@"contacts.delete", nil) otherButtonTitles:nil];
    sheet.tag = kSheetDelete;
    if (TGLIsPad()) [sheet showFromRect:[tv rectForRowAtIndexPath:ip] inView:tv animated:YES];
    else [sheet showFromTabBar:self.tabBarController.tabBar];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    __weak TGLContactsViewController *weakSelf = self;
    TGLContact *c = _pendingDelete;
    _pendingDelete = nil;
    [_table setEditing:NO animated:YES];                       /* closes the swipe state */
    if (sheet.tag != kSheetDelete || index != [sheet destructiveButtonIndex] || !c) return;
    _deleting = YES;
    [[TGLChats sharedChats] deleteContact:c completion:^(NSError *error) {
        TGLContactsViewController *s = weakSelf;
        if (!s) return;
        s->_deleting = NO;
        if (error && ![TGLErrorText isHandledGlobally:error]) {
            UIAlertView *a = [[UIAlertView alloc] initWithTitle:nil message:[TGLErrorText messageForError:error] delegate:nil
                                              cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
            [a show];
        }
    }];
}

/* ---- search ---- */

static NSString *TGLFoldSearch(NSString *s)
{
    return [s stringByFoldingWithOptions:NSDiacriticInsensitiveSearch | NSCaseInsensitiveSearch locale:nil];
}

/* "name" or "@name": 5 to 32 letters, digits or underscores, starting with a letter. */
static NSString *TGLUsernameFrom(NSString *q)
{
    NSUInteger i;
    NSString *n = [q hasPrefix:@"@"] ? [q substringFromIndex:1] : q;
    if ([n length] < 5 || [n length] > 32) return nil;
    for (i = 0; i < [n length]; i++) {
        unichar ch = [n characterAtIndex:i];
        BOOL letter = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
        BOOL digit = ch >= '0' && ch <= '9';
        if (!(letter || digit || ch == '_') || (i == 0 && !letter)) return nil;
    }
    return n;
}

- (void)filterForString:(NSString *)raw
{
    NSString *q = [raw stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    NSMutableArray *r = [NSMutableArray array];
    NSString *name;
    if ([q length]) {
        NSString *f = TGLFoldSearch([q hasPrefix:@"@"] ? [q substringFromIndex:1] : q);
        NSMutableString *digits = [NSMutableString string];
        NSUInteger i;
        for (i = 0; i < [q length]; i++) {
            unichar ch = [q characterAtIndex:i];
            if (ch >= '0' && ch <= '9') [digits appendFormat:@"%C", ch];
        }
        for (TGLContact *c in _contacts) {
            BOOL hit = [f length] && ([TGLFoldSearch(c.displayName) rangeOfString:f].location != NSNotFound ||
                                      [TGLFoldSearch(c.username) rangeOfString:f].location != NSNotFound);
            if (!hit && [digits length] >= 3 && [c.phone rangeOfString:digits].location != NSNotFound) hit = YES;
            if (hit) [r addObject:c];
        }
        name = TGLUsernameFrom(q);
        if (name) [r addObject:name];
    }
    _filtered = r;
}

- (BOOL)searchDisplayController:(UISearchDisplayController *)c shouldReloadTableForSearchString:(NSString *)s
{
    [self filterForString:s];
    return YES;
}

- (void)searchDisplayController:(UISearchDisplayController *)c didLoadSearchResultsTableView:(UITableView *)tv
{
    tv.rowHeight = TGL_CONTACT_ROW;
    tv.separatorColor = _table.separatorColor;
    [tv registerClass:[TGLContactCell class] forCellReuseIdentifier:kContactCell];
}

- (void)searchDisplayControllerDidEndSearch:(UISearchDisplayController *)c { _filtered = nil; }

@end
