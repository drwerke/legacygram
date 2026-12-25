/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLSecretChatViewController.h. Nothing of a secret chat is written anywhere from here: the draft lives in memory. */
#import "TGLSecretChatViewController.h"
#import "TGLSecretViews.h"
#import "TGLSecretInfoViewController.h"
#import "TGLChatViews.h"
#import "TGLFormat.h"
#import "TGLTheme.h"
#import "TGLWallpaper.h"
#import "TGLLinks.h"
#import "TGLSplitViewController.h"
#import "TGLErrorText.h"
#include "tgl_e2e.h"
#include "tgl_layout.h"

static NSString *const kSecretCell = @"secret";
enum { kSheetDelete = 1, kSheetLink };

static void TGLSecretDropDrafts(void);

static NSMutableDictionary *TGLSecretDrafts(void)
{
    static NSMutableDictionary *d;
    if (!d) {
        d = [[NSMutableDictionary alloc] init];
        [[NSNotificationCenter defaultCenter] addObserverForName:TGLSecretChatsDidChangeNotification object:nil queue:nil
                                                      usingBlock:^(NSNotification *n) { TGLSecretDropDrafts(); }];
    }
    return d;
}

/* What was typed for a chat that is gone (ended here, logout) goes too. */
static void TGLSecretDropDrafts(void)
{
    for (NSNumber *k in [TGLSecretDrafts() allKeys])
        if (![[TGLSecretChats shared] chatWithID:[k intValue]]) [TGLSecretDrafts() removeObjectForKey:k];
}

@interface TGLSecretChatViewController () <UITableViewDataSource, UITableViewDelegate, UITextViewDelegate, TGLChatCellMenuTarget,
                                       UIActionSheetDelegate>
@end

@implementation TGLSecretChatViewController {
    UIView *_cover;                                   /* over the texts while iOS takes its picture of the app */
    int32_t _chatID;
    UITableView *_table;
    TGLInputBar *_bar;
    UIView *_request;                                 /* Accept / Decline */
    UILabel *_requestText, *_titleName, *_titleSub;
    UIButton *_accept, *_decline, *_title;
    UIImageView *_titleLock;
    NSArray *_rows;
    NSMutableDictionary *_cache;                      /* row key -> [signature, row] */
    CGFloat _kbOverlap;
    BOOL _visible, _busy, _typing, _closed;
    int32_t _typingStamp;
    int64_t _replyRandom, _deleteRandom;
    NSURL *_sheetURL;
    NSMutableSet *_revealed;
}
@synthesize chatID = _chatID;

- (id)initWithChat:(int32_t)chatID
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        TGLSecretChat *c;
        _chatID = chatID;
        _cache = [[NSMutableDictionary alloc] init];
        self.hidesBottomBarWhenPushed = YES;
        c = [self chat];
        _typingStamp = c.typingStamp;
    }
    return self;
}

- (TGLSecretChat *)chat { return [[TGLSecretChats shared] chatWithID:_chatID]; }

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _table.delegate = nil;
    _table.dataSource = nil;
}

- (void)viewDidLoad
{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    CGRect b = self.view.bounds;
    TGLWallpaperView *wall;
    UIView *footer;
    [super viewDidLoad];
    wall = [[TGLWallpaperView alloc] initWithFrame:b wallpaperID:nil];
    wall.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [self.view addSubview:wall];
    _table = [[UITableView alloc] initWithFrame:b style:UITableViewStylePlain];
    _table.backgroundColor = [UIColor clearColor];
    _table.backgroundView = nil;
    _table.separatorStyle = UITableViewCellSeparatorStyleNone;
    _table.allowsSelection = NO;
    _table.dataSource = self;
    _table.delegate = self;
    footer = [[UIView alloc] initWithFrame:CGRectMake(0, 0, b.size.width, 6)];
    _table.tableFooterView = footer;
    [_table registerClass:[TGLChatCell class] forCellReuseIdentifier:kSecretCell];
    [self.view addSubview:_table];
    {
        UITapGestureRecognizer *tap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(tableTapped:)];
        tap.cancelsTouchesInView = NO;
        [_table addGestureRecognizer:tap];
        [_table addGestureRecognizer:[[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(longPressed:)]];
    }
    _bar = [[TGLInputBar alloc] initWithFrame:CGRectMake(0, b.size.height - 44, b.size.width, 44)];
    _bar.textOnly = YES;
    _bar.textView.delegate = self;
    _bar.textView.text = [TGLSecretDrafts() objectForKey:[NSNumber numberWithInt:_chatID]];
    [_bar.sendButton addTarget:self action:@selector(sendTapped) forControlEvents:UIControlEventTouchUpInside];
    [_bar.cancelReplyButton addTarget:self action:@selector(cancelReply) forControlEvents:UIControlEventTouchUpInside];
    [_bar textChanged];
    [self.view addSubview:_bar];
    [self buildRequestPanel];
    [self buildTitle];
    [nc addObserver:self selector:@selector(changed) name:TGLSecretChatsDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillShowNotification object:nil];
    [nc addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillHideNotification object:nil];
    [nc addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillChangeFrameNotification object:nil];
    [nc addObserver:self selector:@selector(updateShown) name:UIApplicationDidBecomeActiveNotification object:nil];
    [nc addObserver:self selector:@selector(resigning) name:UIApplicationWillResignActiveNotification object:nil];
    [nc addObserver:self selector:@selector(coverTexts) name:UIApplicationDidEnterBackgroundNotification object:nil];
    [nc addObserver:self selector:@selector(uncoverTexts) name:UIApplicationWillEnterForegroundNotification object:nil];
    [self changed];
}

- (void)viewDidUnload
{
    _table.delegate = nil;
    _table.dataSource = nil;
    _table = nil; _bar = nil; _request = nil; _requestText = _titleName = _titleSub = nil; _accept = _decline = _title = nil;
    _titleLock = nil;
    _cover = nil;
    _rows = nil;
    [_cache removeAllObjects];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [super viewDidUnload];
}

- (void)buildRequestPanel
{
    _request = [[UIView alloc] initWithFrame:CGRectZero];
    _request.backgroundColor = [TGLTheme backgroundColor];
    _request.hidden = YES;
    _requestText = [TGLTheme explanationLabelWithFrame:CGRectZero];
    _accept = [TGLTheme buttonWithStyle:TGLButtonGreen title:NSLocalizedString(@"secret.accept", nil)];
    _decline = [TGLTheme buttonWithStyle:TGLButtonRed title:NSLocalizedString(@"secret.decline", nil)];
    [_accept addTarget:self action:@selector(acceptTapped) forControlEvents:UIControlEventTouchUpInside];
    [_decline addTarget:self action:@selector(declineTapped) forControlEvents:UIControlEventTouchUpInside];
    [_request addSubview:_requestText];
    [_request addSubview:_accept];
    [_request addSubview:_decline];
    [self.view addSubview:_request];
}

- (void)buildTitle
{
    _title = [UIButton buttonWithType:UIButtonTypeCustom];
    _title.frame = CGRectMake(0, 0, 200, 40);
    _title.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    [_title addTarget:self action:@selector(titleTapped) forControlEvents:UIControlEventTouchUpInside];
    _titleName = [[UILabel alloc] initWithFrame:CGRectZero];
    _titleSub = [[UILabel alloc] initWithFrame:CGRectZero];
    for (UILabel *l in [NSArray arrayWithObjects:_titleName, _titleSub, nil]) {
        l.backgroundColor = [UIColor clearColor];
        l.textColor = [UIColor whiteColor];
        l.textAlignment = NSTextAlignmentCenter;
        l.shadowColor = [UIColor colorWithWhite:0 alpha:0.4];
        l.shadowOffset = CGSizeMake(0, -1);
        l.isAccessibilityElement = NO;
        [_title addSubview:l];
    }
    _titleName.font = [UIFont boldSystemFontOfSize:16];
    _titleSub.font = [UIFont systemFontOfSize:11];
    _titleLock = [[UIImageView alloc] initWithImage:TGLSecretLockImage([UIColor colorWithRed:0.55 green:0.95 blue:0.55 alpha:1], 13)];
    [_title addSubview:_titleLock];
    self.navigationItem.titleView = _title;
}

- (void)layoutTitle
{
    CGRect b = _title.bounds;
    CGFloat lockW = _titleLock.image.size.width;
    CGFloat w = MIN([_titleName.text sizeWithFont:_titleName.font].width, b.size.width - lockW - 6);
    CGFloat x = floor((b.size.width - w - lockW - 5) / 2);
    _titleLock.frame = CGRectMake(x, 5, lockW, _titleLock.image.size.height);
    _titleName.frame = CGRectMake(x + lockW + 5, 2, w, 20);
    _titleSub.frame = CGRectMake(0, 22, b.size.width, 14);
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    _closed = NO;
    TGLSecretDropDrafts();
    [[TGLSecretChats shared] openChat:_chatID];
    [self changed];
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    _visible = YES;
    [self updateShown];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    _visible = NO;
    [self rememberDraft];
    [_bar.textView resignFirstResponder];
    [[TGLSecretChats shared] setShown:NO chat:_chatID];
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(tickMarks) object:nil];
    if ([self isMovingFromParentViewController]) [self closeChat];
}

- (void)closeChat
{
    if (_closed) return;
    _closed = YES;
    _visible = NO;
    [self rememberDraft];
    [NSObject cancelPreviousPerformRequestsWithTarget:self];
    [[TGLSecretChats shared] closeChat:_chatID];
}

- (void)rememberDraft
{
    NSNumber *k = [NSNumber numberWithInt:_chatID];
    if (!_bar) return;
    if (![self chat]) { TGLSecretDropDrafts(); return; }
    if ([_bar.textView.text length]) [TGLSecretDrafts() setObject:[_bar.textView.text copy] forKey:k];
    else [TGLSecretDrafts() removeObjectForKey:k];
}

/* On screen with the app in use: received timers start and nothing is notified. */
- (void)updateShown
{
    if (_visible && [[UIApplication sharedApplication] applicationState] == UIApplicationStateActive && !self.presentedViewController) {
        [[TGLSecretChats shared] setShown:YES chat:_chatID];
        [self tickMarks];
    }
}

- (void)resigning
{
    [self rememberDraft];
    [[TGLSecretChats shared] setShown:NO chat:_chatID];
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(tickMarks) object:nil];
}

/* iOS writes a picture of the screen to the disk when the app leaves it: no secret text may be in it. */
- (void)coverTexts
{
    if (_cover || !_table) return;
    [[UIMenuController sharedMenuController] setMenuVisible:NO animated:NO];
    _cover = [[UIView alloc] initWithFrame:self.view.bounds];
    _cover.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _cover.backgroundColor = [TGLTheme backgroundColor];
    [self.view addSubview:_cover];
}

- (void)uncoverTexts
{
    [_cover removeFromSuperview];
    _cover = nil;
}

/* ---- layout ---------------------------------------------------------------------------------------------- */

- (void)viewWillLayoutSubviews
{
    [super viewWillLayoutSubviews];
    [self layoutViews];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o { return TGLIsPad() || o != UIInterfaceOrientationPortraitUpsideDown; }

- (void)didRotateFromInterfaceOrientation:(UIInterfaceOrientation)o
{
    [super didRotateFromInterfaceOrientation:o];
    [_table reloadData];                              /* rows lay out again for the new width */
}

- (void)layoutViews
{
    CGRect b = self.view.bounds;
    CGFloat w = b.size.width, barH, panel = 150, bottom;
    CGRect old = _table.frame;
    BOOL atEnd = [self atEnd];
    [self layoutTitle];
    if (!_request.hidden) {
        _request.frame = CGRectMake(0, b.size.height - panel, w, panel);
        _requestText.frame = CGRectMake(12, 6, w - 24, 40);
        _accept.frame = CGRectMake(20, 50, w - 40, 44);
        _decline.frame = CGRectMake(20, 100, w - 40, 44);
        _table.frame = CGRectMake(0, 0, w, b.size.height - panel);
        return;
    }
    barH = [_bar heightForWidth:w];
    bottom = MAX(b.size.height - _kbOverlap, barH);
    _bar.frame = CGRectMake(0, bottom - barH, w, barH);
    [_bar setNeedsLayout];
    _table.frame = CGRectMake(0, 0, w, bottom - barH);
    if (atEnd && !CGRectEqualToRect(old, _table.frame)) [self scrollToEnd:NO];
}

- (void)keyboardChanged:(NSNotification *)n
{
    NSDictionary *u = [n userInfo];
    CGRect inView;
    CGFloat overlap;
    if (!self.view.window || !_table) return;
    inView = [self.view convertRect:[[u objectForKey:UIKeyboardFrameEndUserInfoKey] CGRectValue] fromView:nil];
    overlap = [[n name] isEqualToString:UIKeyboardWillHideNotification] ? 0 : CGRectGetMaxY(self.view.bounds) - CGRectGetMinY(inView);
    _kbOverlap = MIN(MAX(overlap, 0), self.view.bounds.size.height);
    if (TGLIsPad() && ![[n name] isEqualToString:UIKeyboardWillHideNotification])      /* a floating keyboard moves nothing */
        _kbOverlap = tgl_layout_keyboard_overlap((int)self.view.bounds.size.height, (int)CGRectGetMinY(inView), (int)CGRectGetMaxY(inView));
    [UIView animateWithDuration:[[u objectForKey:UIKeyboardAnimationDurationUserInfoKey] doubleValue] animations:^{ [self layoutViews]; }];
}

- (BOOL)atEnd { return _table.contentOffset.y >= _table.contentSize.height - _table.bounds.size.height - 20; }

- (void)scrollToEnd:(BOOL)animated
{
    CGFloat y = MAX(0, _table.contentSize.height - _table.bounds.size.height);
    [_table setContentOffset:CGPointMake(0, y) animated:animated];
}

/* ---- the state ------------------------------------------------------------------------------------------- */

- (void)changed
{
    TGLSecretChat *c = [self chat];
    NSString *blocked = nil;
    BOOL request;
    if (!_table || _closed) return;
    if (!c) {                                         /* ended and removed, or logged out */
        _bar.textView.text = @"";
        TGLSecretDropDrafts();
        if ([TGLSplitViewController current]) [[TGLSplitViewController current] closeChat];
        else if (self.navigationController.topViewController == self) [self.navigationController popViewControllerAnimated:YES];
        return;
    }
    if (c.typingStamp != _typingStamp) {
        _typingStamp = c.typingStamp;
        if (c.typingStamp) {
            _typing = YES;
            [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(typingOver) object:nil];
            [self performSelector:@selector(typingOver) withObject:nil afterDelay:6];
        }
    }
    request = c.state == TGL_E2E_REQUESTED;
    if (c.state == TGL_E2E_WAITING || c.state == TGL_E2E_ACCEPTING) blocked = [c stateText];
    else if (c.state == TGL_E2E_ENDED) blocked = NSLocalizedString(@"secret.state.ended", nil);
    _bar.blockedText = blocked;
    _bar.hidden = request;
    _request.hidden = !request;
    _requestText.text = [NSString stringWithFormat:NSLocalizedString(@"secret.state.requested", nil), c.name];
    _accept.enabled = _decline.enabled = !_busy;
    [self updateTitle:c];
    [self reload];
    [self layoutViews];
    if (_visible && c.unread > 0 && !request) [self updateShown];          /* new texts, read at once */
    else if (_visible) [self tickMarks];
}

- (void)updateTitle:(TGLSecretChat *)c
{
    _titleName.text = c.name;
    _titleSub.text = _typing ? NSLocalizedString(@"secret.typing", nil) : NSLocalizedString(@"secret.title.sub", nil);
    _title.accessibilityLabel = [NSString stringWithFormat:@"%@, %@, %@", NSLocalizedString(@"secret.a11y.chat", nil), c.name,
                                 _titleSub.text];
    [self layoutTitle];
}

- (void)typingOver
{
    TGLSecretChat *c = [self chat];
    _typing = NO;
    if (c && _table) [self updateTitle:c];
}

- (void)reload
{
    TGLSecretChats *s = [TGLSecretChats shared];
    NSArray *messages = s.messagesChatID == _chatID ? s.messages : nil;
    NSMutableArray *rows = [NSMutableArray arrayWithCapacity:[messages count] + 4];
    NSMutableDictionary *fresh = [NSMutableDictionary dictionaryWithCapacity:[messages count] + 4];
    NSInteger day = -1;
    BOOL atEnd = !_rows || [self atEnd], grew;
    for (TGLMessage *m in messages) {
        NSInteger d = [TGLFormat dayNumber:[m.date timeIntervalSince1970]];
        NSString *mark = [self markFor:m], *sig;
        NSArray *old;
        TGLChatRow *row;
        if (d != day) {
            NSString *key = [NSString stringWithFormat:@"day%ld", (long)d];
            day = d;
            old = [_cache objectForKey:key];
            row = old ? [old objectAtIndex:1]
                      : [TGLChatRow pillRowWithText:[TGLFormat dayTitle:[m.date timeIntervalSince1970]] key:key message:nil day:d];
            [rows addObject:row];
            [fresh setObject:[NSArray arrayWithObjects:key, row, nil] forKey:key];
        }
        sig = [NSString stringWithFormat:@"%d%d%d%ld%@%@", (int)m.sendState, (int)m.read, (int)m.replyState, (long)m.expireAt,
               mark ? mark : @"", m.replyName ? m.replyName : @""];
        old = [_cache objectForKey:m.stableKey];
        if (old && [[old objectAtIndex:0] isEqualToString:sig]) {
            row = [old objectAtIndex:1];
        } else {
            m.timeMark = mark;
            row = m.service ? [TGLChatRow pillRowWithText:m.displayText key:m.stableKey message:m day:d]
                            : [TGLChatRow messageRow:m showSender:NO day:d];
            row.spoilersRevealed = [_revealed containsObject:m.stableKey];
        }
        [rows addObject:row];
        [fresh setObject:[NSArray arrayWithObjects:sig, row, nil] forKey:m.stableKey];
    }
    grew = [rows count] > [_rows count];
    _cache = fresh;
    if ([rows isEqualToArray:_rows]) return;
    _rows = rows;
    [_table reloadData];
    if (atEnd) [self scrollToEnd:grew && _visible];
}

/* The time a text with a timer has left; the whole duration until it starts. */
- (NSString *)markFor:(TGLMessage *)m
{
    int64_t left;
    if (m.service || m.timerSeconds <= 0) return nil;
    left = m.expireAt ? m.expireAt - ((int64_t)[[NSDate date] timeIntervalSince1970] + [TGLSecretChats shared].serverOffset)
                      : m.timerSeconds;
    return [NSString stringWithFormat:@"\u231B %@", TGLSecretDuration(left)];
}

/* Runs only while a timer is counting on screen: each second in the last minute, else every 15. */
- (void)tickMarks
{
    int64_t least = INT64_MAX, now = (int64_t)[[NSDate date] timeIntervalSince1970] + [TGLSecretChats shared].serverOffset;
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(tickMarks) object:nil];
    if (!_visible) return;
    for (TGLMessage *m in [TGLSecretChats shared].messages)
        if (!m.service && m.expireAt && m.expireAt - now < least) least = m.expireAt - now;
    if (least == INT64_MAX) return;
    [self reload];
    [self performSelector:@selector(tickMarks) withObject:nil afterDelay:least <= 60 ? 1 : 15];
}

/* ---- table ----------------------------------------------------------------------------------------------- */

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[_rows count]; }

- (CGFloat)tableView:(UITableView *)tv heightForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLChatRow *r = [_rows objectAtIndex:ip.row];
    [r layoutForWidth:tv.bounds.size.width];
    return r.height;
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLChatCell *cell = [tv dequeueReusableCellWithIdentifier:kSecretCell forIndexPath:ip];
    [cell setRow:[_rows objectAtIndex:ip.row] width:tv.bounds.size.width];
    return cell;
}

- (TGLChatRow *)rowAtPoint:(CGPoint)p cell:(TGLChatCell **)cell
{
    NSIndexPath *ip = [_table indexPathForRowAtPoint:p];
    if (!ip || (NSUInteger)ip.row >= [_rows count]) return nil;
    *cell = (TGLChatCell *)[_table cellForRowAtIndexPath:ip];
    return [_rows objectAtIndex:ip.row];
}

- (void)tableTapped:(UITapGestureRecognizer *)g
{
    TGLChatCell *cell = nil;
    TGLChatRow *row = [self rowAtPoint:[g locationInView:_table] cell:&cell];
    CGPoint p;
    TGLTextHit *hit;
    if (row && cell && row.kind == TGLRowMessage) {
        p = [g locationInView:cell.chatView];
        if (!CGRectIsEmpty(row.quoteRect) && CGRectContainsPoint(row.quoteRect, p)) {
            [self jumpTo:row.message.replyToID];
            return;
        }
        if ((hit = [row hitAtPoint:p])) {
            [self openHit:hit row:row cell:cell];
            return;
        }
    }
    [_bar.textView resignFirstResponder];
}

- (void)openHit:(TGLTextHit *)hit row:(TGLChatRow *)row cell:(TGLChatCell *)cell
{
    switch (hit.kind) {
    case TGLHitSpoiler:
        if (!_revealed) _revealed = [[NSMutableSet alloc] init];
        [_revealed addObject:row.message.stableKey];
        row.spoilersRevealed = YES;
        [cell.chatView setNeedsDisplay];
        break;
    case TGLHitCode:
        [UIPasteboard generalPasteboard].string = hit.string;
        break;
    case TGLHitMention:
        [_bar.textView resignFirstResponder];
        TGLLinksOpenUsername(hit.string, self);
        break;
    case TGLHitUser:
        break;
    case TGLHitLink:
        [_bar.textView resignFirstResponder];
        if (hit.confirm) [self showLinkSheet:hit.url];       /* what is shown is not where it goes: the address first */
        else TGLLinksOpen(hit.url, self);
        break;
    }
}

- (void)showSheet:(UIActionSheet *)s
{
    if (TGLIsPad()) [s showFromRect:_bar.frame inView:self.view animated:YES];
    else [s showInView:self.view];
}

- (void)showLinkSheet:(NSURL *)url
{
    NSString *a = [url absoluteString];
    UIActionSheet *s = [[UIActionSheet alloc] initWithTitle:[a length] > 1000 ? [[a substringToIndex:1000] stringByAppendingString:@"\u2026"] : a
                                                   delegate:self cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                                     destructiveButtonTitle:nil otherButtonTitles:NSLocalizedString(@"chat.link.open", nil), nil];
    _sheetURL = url;
    s.tag = kSheetLink;
    [self showSheet:s];
}

- (void)jumpTo:(int32_t)messageID
{
    NSUInteger i;
    for (i = 0; i < [_rows count]; i++) {
        TGLChatRow *r = [_rows objectAtIndex:i];
        NSIndexPath *ip = [NSIndexPath indexPathForRow:(NSInteger)i inSection:0];
        if (r.kind != TGLRowMessage || r.message.messageID != messageID) continue;
        [_table scrollToRowAtIndexPath:ip atScrollPosition:UITableViewScrollPositionMiddle animated:YES];
        return;
    }
}

- (TGLMessage *)messageWithID:(int32_t)messageID
{
    for (TGLMessage *m in [TGLSecretChats shared].messages)
        if (m.messageID == messageID) return m;
    return nil;
}

- (void)longPressed:(UILongPressGestureRecognizer *)g
{
    TGLChatCell *cell = nil;
    TGLChatRow *row;
    TGLMessage *m;
    UIMenuController *mc = [UIMenuController sharedMenuController];
    unsigned mask = 0;
    TGLSecretChat *c = [self chat];
    if (g.state != UIGestureRecognizerStateBegan) return;
    row = [self rowAtPoint:[g locationInView:_table] cell:&cell];
    if (!row || !cell || row.kind != TGLRowMessage) return;
    if (!CGRectContainsPoint(row.bubbleRect, [g locationInView:cell.chatView])) return;
    m = row.message;
    if (m.canCopy) mask |= TGLMenuCopy;
    if (m.canReply && c.state == TGL_E2E_READY) mask |= TGLMenuReply;
    if (m.canDeleteForAll) mask |= TGLMenuDelete;
    if (!mask) return;
    /* The ordinary conversation installs a longer list of which this is a part: only fill an empty one. */
    if ([mc.menuItems count] < 2)
        mc.menuItems = [NSArray arrayWithObjects:
            [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.reply", nil) action:@selector(tglReply:)],
            [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.delete", nil) action:@selector(tglDelete:)], nil];
    cell.chatView.menuText = m.canCopy ? m.displayText : nil;
    cell.chatView.menuMask = mask;
    cell.chatView.menuMessageID = m.messageID;
    cell.chatView.menuTarget = self;
    [cell.chatView becomeFirstResponder];
    [mc setTargetRect:row.bubbleRect inView:cell.chatView];
    [mc setMenuVisible:YES animated:YES];
}

- (void)chatCellView:(TGLChatCellView *)view menuAction:(TGLChatMenuAction)action messageID:(int32_t)messageID
{
    TGLMessage *m = [self messageWithID:messageID];
    TGLSecretChat *c = [self chat];
    if (!m) return;
    if (action == TGLChatMenuReply) {
        _replyRandom = m.localID;
        [_bar setReplyName:m.outgoing ? NSLocalizedString(@"chat.you", nil) : c.name text:m.maskedText];
        [_bar.textView becomeFirstResponder];
        [self layoutViews];
    } else if (action == TGLChatMenuDelete) {
        UIActionSheet *s = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"secret.delete.explain", nil) delegate:self
                                              cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                                         destructiveButtonTitle:NSLocalizedString(@"secret.delete.both", nil) otherButtonTitles:nil];
        _deleteRandom = m.localID;
        s.tag = kSheetDelete;
        [self showSheet:s];
    }
}

- (void)threadTappedInMessage:(TGLMessage *)message {}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    if (index < 0 || index == [sheet cancelButtonIndex]) return;
    if (sheet.tag == kSheetDelete) [[TGLSecretChats shared] deleteMessage:_deleteRandom chat:_chatID];
    else if (sheet.tag == kSheetLink) TGLLinksOpen(_sheetURL, self);
}

/* ---- actions --------------------------------------------------------------------------------------------- */

- (void)textViewDidChange:(UITextView *)tv
{
    [_bar textChanged];
    [self layoutViews];
}

- (void)cancelReply
{
    _replyRandom = 0;
    [_bar setReplyName:nil text:nil];
    [self layoutViews];
}

- (void)sendTapped
{
    NSString *typed = [_bar.textView.text copy];
    NSString *text = [typed stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    int64_t reply = _replyRandom;
    __weak TGLSecretChatViewController *weak = self;
    if (![text length]) return;
    _bar.textView.text = @"";
    [_bar textChanged];
    [self cancelReply];
    [self scrollToEnd:NO];
    [[TGLSecretChats shared] send:text chat:_chatID replyTo:reply completion:^(NSError *error) {
        if (error) [weak sendFailed:error text:typed];
    }];
}

/* Nothing typed is lost: it goes back into the field. */
- (void)sendFailed:(NSError *)error text:(NSString *)text
{
    if (![_bar.textView.text length]) {
        _bar.textView.text = text;
        [_bar textChanged];
        [self layoutViews];
    }
    [self showError:error];
}

- (void)showError:(NSError *)error
{
    if ([TGLErrorText isHandledGlobally:error]) return;
    [[[UIAlertView alloc] initWithTitle:nil message:[TGLErrorText messageForError:error] delegate:nil
                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
}

- (void)acceptTapped
{
    __weak TGLSecretChatViewController *weak = self;
    _busy = YES;
    _accept.enabled = _decline.enabled = NO;
    [[TGLSecretChats shared] accept:_chatID completion:^(NSError *error) {
        TGLSecretChatViewController *s = weak;
        if (!s) return;
        s->_busy = NO;
        [s changed];
        if (error) [s showError:error];
    }];
}

- (void)declineTapped
{
    [[TGLSecretChats shared] discard:_chatID history:NO completion:nil];
}

- (void)titleTapped
{
    if (![self chat]) return;
    [_bar.textView resignFirstResponder];
    [self.navigationController pushViewController:[[TGLSecretInfoViewController alloc] initWithChat:_chatID] animated:YES];
}

@end
