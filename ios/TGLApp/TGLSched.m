/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLSched.h. */
#import "TGLSched.h"
#import "TGLChatViews.h"
#import "TGLClient.h"
#import "TGLErrorText.h"
#import "TGLLanguage.h"
#import "TGLSplitViewController.h"
#import "TGLTheme.h"
#include "tgl_sched.h"

enum { kSheetSend = 1, kSheetItem };

@interface TGLSchedItem : NSObject
@property (nonatomic) int messageID, date, kind;
@property (nonatomic, copy) NSString *text, *media;
@end
@implementation TGLSchedItem
@synthesize messageID, date, kind, text, media;
@end

/* What the store knows about one chat, copied out on the client thread. */
@interface TGLSchedState : NSObject
@property (nonatomic, strong) NSMutableArray *items;
@property (nonatomic) BOOL needsLoad, canOnline;
@property (nonatomic) NSTimeInterval skew;                /* server clock minus device clock */
@end
@implementation TGLSchedState
@synthesize items, needsLoad, canOnline, skew;
@end

static tgl_peer TGLSchedPeer(TGLPeer *p)
{
    tgl_peer k;
    k.type = (tgl_peer_type)p.type;
    k.id = p.peerID;
    return k;
}

static BOOL TGLSchedIsSelf(TGLPeer *p)
{
    return p.type == TGLPeerTypeUser && p.peerID == [[[TGLClient sharedClient] loginInfo] userID];
}

static void TGLSchedRead(TGLPeer *peer, void (^completion)(TGLSchedState *state))
{
    TGLSchedState *st = [[TGLSchedState alloc] init];
    st.items = [NSMutableArray array];
    [[TGLClient sharedClient] storeLocal:YES work:^int(struct tgl_chats *s) {
        tgl_peer p = TGLSchedPeer(peer);
        size_t i, n = tgl_sched_count(s, p);
        for (i = 0; i < n; i++) {
            const tgl_sched_item *m = tgl_sched_at(s, p, i);
            TGLSchedItem *x = [[TGLSchedItem alloc] init];
            x.messageID = m->id;
            x.date = m->date;
            x.kind = m->kind;
            x.text = m->text ? [NSString stringWithUTF8String:m->text] : nil;
            x.media = m->media ? [NSString stringWithUTF8String:m->media] : nil;
            [st.items addObject:x];
        }
        st.needsLoad = tgl_sched_needs_load(s, p) != 0;
        st.canOnline = tgl_sched_can_when_online(s, p) != 0;
        st.skew = (NSTimeInterval)tgl_sched_now(s) - floor([[NSDate date] timeIntervalSince1970]);
        return TGL_OK;
    } completion:^(NSError *error) {
        if (!error) completion(st);
    }];
}

/* A request: tried once, on the client thread; the outcome comes back on the main one. */
static void TGLSchedRun(int (^work)(struct tgl_chats *s), void (^completion)(NSError *error))
{
    [[TGLClient sharedClient] storeLocal:NO work:work completion:completion];
}

static void TGLSchedAlert(NSError *error)
{
    NSString *rpc = [[error userInfo] objectForKey:TGLClientRPCMessageKey], *text = nil;
    if ([TGLErrorText isHandledGlobally:error]) return;
    if (error.code == TGL_SCHED_ERR_TIME || [rpc isEqualToString:@"SCHEDULE_DATE_TOO_LATE"]) text = NSLocalizedString(@"sched.error.time", nil);
    else if (error.code == TGL_SCHED_ERR_FULL || [rpc isEqualToString:@"SCHEDULE_TOO_MUCH"]) text = NSLocalizedString(@"sched.error.full", nil);
    else if (error.code == TGL_SCHED_ERR_GONE) text = NSLocalizedString(@"sched.error.gone", nil);
    else if ([rpc isEqualToString:@"SCHEDULE_STATUS_PRIVATE"]) text = NSLocalizedString(@"sched.error.online", nil);
    else text = [TGLErrorText messageForError:error];
    [[[UIAlertView alloc] initWithTitle:nil message:text delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil)
                      otherButtonTitles:nil] show];
}

/* "today at 18:30" in the words of one use: the picker's button (send or reminder) and the list. */
enum { kWhenSend, kWhenRemind, kWhenList };

/* The four strings of each use: today, tomorrow, another day (date, time). */
static NSString *TGLSchedWords(int use, NSInteger days)
{
    if (days == 0)
        return use == kWhenSend ? NSLocalizedString(@"sched.send.today", nil) : use == kWhenRemind ? NSLocalizedString(@"sched.remind.today", nil)
                                                                                                  : NSLocalizedString(@"sched.when.today", nil);
    if (days == 1)
        return use == kWhenSend ? NSLocalizedString(@"sched.send.tomorrow", nil) : use == kWhenRemind ? NSLocalizedString(@"sched.remind.tomorrow", nil)
                                                                                                     : NSLocalizedString(@"sched.when.tomorrow", nil);
    return use == kWhenSend ? NSLocalizedString(@"sched.send.on", nil) : use == kWhenRemind ? NSLocalizedString(@"sched.remind.on", nil)
                                                                                            : NSLocalizedString(@"sched.when.on", nil);
}

/* "Today" is the server's day; the time of day is shown in the device's time zone. */
static NSString *TGLSchedWhen(int use, NSDate *date, NSTimeInterval skew)
{
    NSCalendar *cal = [NSCalendar currentCalendar];
    NSUInteger units = NSYearCalendarUnit | NSMonthCalendarUnit | NSDayCalendarUnit;
    NSDate *now = [NSDate dateWithTimeIntervalSinceNow:skew], *d0, *d1;
    NSDateFormatter *f = [[NSDateFormatter alloc] init];
    NSString *time, *day;
    NSInteger days;
    f.locale = [NSLocale currentLocale];
    f.dateStyle = NSDateFormatterNoStyle;
    f.timeStyle = NSDateFormatterShortStyle;
    time = [f stringFromDate:date];
    d0 = [cal dateFromComponents:[cal components:units fromDate:now]];
    d1 = [cal dateFromComponents:[cal components:units fromDate:date]];
    days = [[cal components:NSDayCalendarUnit fromDate:d0 toDate:d1 options:0] day];
    if (days == 0 || days == 1)
        return [NSString stringWithFormat:TGLSchedWords(use, days), time];
    f.timeStyle = NSDateFormatterNoStyle;
    f.dateStyle = NSDateFormatterMediumStyle;
    day = [f stringFromDate:date];
    return [NSString stringWithFormat:TGLSchedWords(use, days), day, time];
}

/* ---- the date picker ---- */

@interface TGLSchedPicker : UIViewController
@property (nonatomic, copy) void (^picked)(int date);
@property (nonatomic, copy) void (^cancelled)(void);
@end

@implementation TGLSchedPicker {
    UIDatePicker *_picker;
    UIButton *_done;
    NSTimeInterval _skew;
    NSDate *_initial;
    BOOL _remind;
}
@synthesize picked, cancelled;

- (id)initWithSkew:(NSTimeInterval)skew initial:(int)date reminder:(BOOL)remind
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _skew = skew;
        _remind = remind;
        if (date > 0 && date != TGL_SCHED_ONLINE) _initial = [NSDate dateWithTimeIntervalSince1970:date];
        self.title = remind ? NSLocalizedString(@"sched.reminder.set", nil) : NSLocalizedString(@"sched.schedule", nil);
        self.contentSizeForViewInPopover = CGSizeMake(320, 292);
    }
    return self;
}

- (void)viewDidLoad
{
    NSTimeInterval now = floor([[NSDate date] timeIntervalSince1970] + _skew);
    UIImage *n = [TGLTheme stretchableImageNamed:@"TGLSendButton" caps:UIEdgeInsetsMake(0, 10, 0, 10)];
    UIImage *p = [TGLTheme stretchableImageNamed:@"TGLSendButtonPressed" caps:UIEdgeInsetsMake(0, 10, 0, 10)];
    [super viewDidLoad];
    self.view.backgroundColor = [UIColor colorWithRed:0.82 green:0.85 blue:0.90 alpha:1];
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemCancel
                                                                                          target:self action:@selector(cancelTapped)];
    _picker = [[UIDatePicker alloc] initWithFrame:CGRectMake(0, 0, 320, 216)];
    _picker.datePickerMode = UIDatePickerModeDateAndTime;
    _picker.minimumDate = [NSDate dateWithTimeIntervalSince1970:ceil(now / 60 + 1) * 60];
    _picker.maximumDate = [NSDate dateWithTimeIntervalSince1970:floor((now + TGL_SCHED_MAX_AHEAD) / 60 - 1) * 60];
    _picker.date = _initial ? _initial : [NSDate dateWithTimeIntervalSince1970:ceil((now + 3600) / 300) * 300];
    [_picker addTarget:self action:@selector(changed) forControlEvents:UIControlEventValueChanged];
    [self.view addSubview:_picker];
    _done = [UIButton buttonWithType:n ? UIButtonTypeCustom : UIButtonTypeRoundedRect];
    if (n) {
        [_done setBackgroundImage:n forState:UIControlStateNormal];
        if (p) [_done setBackgroundImage:p forState:UIControlStateHighlighted];
        [_done setTitleColor:[UIColor whiteColor] forState:UIControlStateNormal];
    }
    _done.titleLabel.font = [UIFont boldSystemFontOfSize:16];
    _done.titleLabel.adjustsFontSizeToFitWidth = YES;
    _done.titleEdgeInsets = UIEdgeInsetsMake(0, 8, 0, 8);
    [_done addTarget:self action:@selector(doneTapped) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_done];
    [self changed];
}

- (void)viewWillLayoutSubviews
{
    CGRect b = self.view.bounds;
    CGFloat h = b.size.height < 280 ? 162 : 216;              /* the two heights a picker takes: portrait and landscape */
    [super viewWillLayoutSubviews];
    _picker.frame = CGRectMake(0, 0, b.size.width, h);
    _done.frame = CGRectMake(12, h + 16, b.size.width - 24, 44);
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return TGLIsPad() || o != UIInterfaceOrientationPortraitUpsideDown;
}

- (void)changed
{
    [_done setTitle:TGLSchedWhen(_remind ? kWhenRemind : kWhenSend, _picker.date, _skew) forState:UIControlStateNormal];
}

- (void)doneTapped
{
    void (^done)(int) = self.picked;
    self.picked = nil;                                    /* once, however fast the finger */
    if (done) done((int)floor([_picker.date timeIntervalSince1970] / 60) * 60);
}

- (void)cancelTapped { if (self.cancelled) self.cancelled(); }
@end

/* The picker over `controller`: a form on the phone, a popover at `rect` on the iPad. Returns what takes it down. */
static void (^TGLSchedPresentPicker(UIViewController *controller, CGRect rect, TGLSchedPicker *picker, void (^picked)(int)))(void)
{
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:picker];
    UIPopoverController *pop = nil;
    __weak UIViewController *weakController = controller;
    nav.navigationBar.barStyle = controller.navigationController.navigationBar.barStyle;
    nav.navigationBar.tintColor = controller.navigationController.navigationBar.tintColor;
    if (TGLIsPad()) {
        picker.contentSizeForViewInPopover = CGSizeMake(320, 292);
        pop = [[UIPopoverController alloc] initWithContentViewController:nav];
        [pop presentPopoverFromRect:rect inView:controller.view permittedArrowDirections:UIPopoverArrowDirectionAny animated:YES];
    } else {
        [controller presentViewController:nav animated:YES completion:nil];
    }
    __weak UINavigationController *weakNav = nav;
    void (^dismiss)(void) = [^{
        if (pop) [pop dismissPopoverAnimated:YES];
        else if (weakNav && weakController.presentedViewController == weakNav) [weakController dismissViewControllerAnimated:YES completion:nil];
    } copy];
    __weak void (^weakDismiss)(void) = dismiss;           /* the picker must not hold what holds the picker: the caller does */
    picker.cancelled = ^{ void (^d)(void) = weakDismiss; if (d) d(); };
    picker.picked = ^(int date) { void (^d)(void) = weakDismiss; if (d) d(); picked(date); };
    return dismiss;
}

/* ---- the text of one scheduled message ---- */

@interface TGLSchedEditor : UIViewController
@property (nonatomic, copy) void (^save)(NSString *text);
@end

@implementation TGLSchedEditor {
    UITextView *_text;
    NSString *_initial;
}
@synthesize save;

- (id)initWithText:(NSString *)text
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        _initial = [text copy];
        self.title = NSLocalizedString(@"chat.edit.title", nil);
        self.modalPresentationStyle = UIModalPresentationFormSheet;
    }
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    _text = [[UITextView alloc] initWithFrame:self.view.bounds];
    _text.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _text.font = [UIFont systemFontOfSize:16];
    _text.text = _initial;
    _text.accessibilityLabel = NSLocalizedString(@"chat.input.a11y", nil);
    [self.view addSubview:_text];
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemCancel
                                                                                          target:self action:@selector(cancelTapped)];
    self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemSave
                                                                                           target:self action:@selector(saveTapped)];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(keyboard:) name:UIKeyboardWillShowNotification object:nil];
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

- (void)viewDidUnload
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _initial = [_text.text copy];
    _text = nil;
    [super viewDidUnload];
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    [_text becomeFirstResponder];
}

- (void)keyboard:(NSNotification *)n
{
    CGRect k = [self.view convertRect:[[[n userInfo] objectForKey:UIKeyboardFrameEndUserInfoKey] CGRectValue] fromView:nil];
    CGFloat covered = MAX(0, CGRectGetMaxY(self.view.bounds) - CGRectGetMinY(k));
    CGRect f = self.view.bounds;
    f.size.height -= covered;
    _text.frame = f;
}

- (void)cancelTapped { [self dismissViewControllerAnimated:YES completion:nil]; }

- (void)saveTapped
{
    NSString *t = _text.text;
    void (^done)(NSString *) = self.save;
    if (done) done(t);
    [self dismissViewControllerAnimated:YES completion:nil];
}
@end

/* ---- the list ---- */

@interface TGLScheduledViewController : UITableViewController <UIActionSheetDelegate>
- (id)initWithPeer:(TGLPeer *)peer;
@end

@implementation TGLScheduledViewController {
    TGLPeer *_peer;
    TGLSchedState *_state;
    TGLSchedItem *_chosen;                  /* the row an open sheet or picker is about, by id: the list may change under it */
    UIActionSheet *_sheet;
    NSArray *_actions;                      /* the selector of each button of the sheet */
    UILabel *_empty;
    CGRect _anchor;
    void (^_dismissPicker)(void);
    BOOL _busy, _loading, _failed;
}

- (id)initWithPeer:(TGLPeer *)peer
{
    self = [super initWithStyle:UITableViewStylePlain];
    if (self) {
        _peer = peer;
        self.title = TGLSchedIsSelf(peer) ? NSLocalizedString(@"sched.title.reminders", nil) : NSLocalizedString(@"sched.title", nil);
    }
    return self;
}

- (void)viewDidLoad
{
    [super viewDidLoad];
    self.tableView.rowHeight = 56;
    self.tableView.tableFooterView = [[UIView alloc] initWithFrame:CGRectZero];
    _empty = [[UILabel alloc] initWithFrame:CGRectMake(20, 40, self.tableView.bounds.size.width - 40, 44)];
    _empty.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    _empty.backgroundColor = [UIColor clearColor];
    _empty.textColor = [TGLTheme secondaryTextColor];
    _empty.textAlignment = NSTextAlignmentCenter;
    _empty.numberOfLines = 2;
    _empty.hidden = YES;
    [self.tableView addSubview:_empty];
}

- (void)viewWillAppear:(BOOL)animated
{
    [super viewWillAppear:animated];
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(reload) name:TGLChatsMessagesDidChangeNotification object:nil];
    [self load];
}

- (void)viewWillDisappear:(BOOL)animated
{
    [super viewWillDisappear:animated];
    [[NSNotificationCenter defaultCenter] removeObserver:self name:TGLChatsMessagesDidChangeNotification object:nil];
    [_sheet dismissWithClickedButtonIndex:[_sheet cancelButtonIndex] animated:NO];
}

- (void)dealloc
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    _sheet.delegate = nil;
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return TGLIsPad() || o != UIInterfaceOrientationPortraitUpsideDown;
}

- (void)load
{
    TGLPeer *peer = _peer;
    __weak TGLScheduledViewController *weakSelf = self;
    _loading = YES;
    [self reload];
    TGLSchedRun(^int(struct tgl_chats *s) { return tgl_sched_load(s, TGLSchedPeer(peer)); }, ^(NSError *error) {
        TGLScheduledViewController *me = weakSelf;
        if (!me) return;
        me->_loading = NO;
        me->_failed = error != nil;
        [me reload];
    });
}

- (void)reload
{
    __weak TGLScheduledViewController *weakSelf = self;
    TGLSchedRead(_peer, ^(TGLSchedState *st) {
        TGLScheduledViewController *me = weakSelf;
        if (!me) return;
        me->_state = st;
        [me.tableView reloadData];
        me->_empty.hidden = [st.items count] > 0;
        me->_empty.text = me->_loading ? NSLocalizedString(@"sched.loading", nil)
                                       : me->_failed ? NSLocalizedString(@"sched.offline", nil) : NSLocalizedString(@"sched.empty", nil);
        if (st.needsLoad && !me->_loading && !me->_failed) [me load];         /* the server changed it: read again */
    });
}

- (NSString *)labelOfItem:(TGLSchedItem *)m
{
    static NSString *const keys[] = { nil, @"msg.photo", @"msg.video", @"msg.voice", @"msg.audio", @"msg.sticker", @"msg.gif",
                                      @"msg.round", @"msg.file", @"msg.contact", @"msg.location", @"msg.poll" };
    NSString *label;
    if (m.kind == TGL_MSG_TEXT) return m.text ? m.text : @"";
    label = NSLocalizedString(m.kind > 0 && m.kind < (int)(sizeof keys / sizeof keys[0]) ? keys[m.kind] : @"msg.unsupported", nil);
    return [m.text length] ? [NSString stringWithFormat:@"%@ %@", label, m.text] : label;
}

- (NSInteger)tableView:(UITableView *)t numberOfRowsInSection:(NSInteger)section { return (NSInteger)[_state.items count]; }

- (UITableViewCell *)tableView:(UITableView *)t cellForRowAtIndexPath:(NSIndexPath *)ip
{
    UITableViewCell *cell = [t dequeueReusableCellWithIdentifier:@"sched"];
    TGLSchedItem *m = [_state.items objectAtIndex:ip.row];
    if (!cell) {
        cell = [[UITableViewCell alloc] initWithStyle:UITableViewCellStyleSubtitle reuseIdentifier:@"sched"];
        cell.textLabel.font = [UIFont systemFontOfSize:16];
        cell.detailTextLabel.font = [UIFont systemFontOfSize:13];
    }
    cell.textLabel.text = [[self labelOfItem:m] stringByReplacingOccurrencesOfString:@"\n" withString:@" "];
    cell.detailTextLabel.text = m.date == TGL_SCHED_ONLINE
        ? NSLocalizedString(@"sched.when.online", nil)
        : TGLSchedWhen(kWhenList, [NSDate dateWithTimeIntervalSince1970:m.date], _state.skew);
    return cell;
}

- (void)tableView:(UITableView *)t didSelectRowAtIndexPath:(NSIndexPath *)ip
{
    UIActionSheet *sheet;
    NSMutableArray *titles = [NSMutableArray array], *actions = [NSMutableArray array];
    NSUInteger i;
    BOOL hasText;
    [t deselectRowAtIndexPath:ip animated:YES];
    if (_busy || _sheet || ip.row >= (NSInteger)[_state.items count]) return;
    _chosen = [_state.items objectAtIndex:ip.row];
    _anchor = [t convertRect:[t rectForRowAtIndexPath:ip] toView:self.view];
    hasText = _chosen.kind == TGL_MSG_TEXT || [_chosen.text length] > 0;
    [titles addObject:NSLocalizedString(@"sched.send_now", nil)]; [actions addObject:@"sendNow"];
    if (_chosen.kind == TGL_MSG_TEXT || _chosen.kind == TGL_MSG_PHOTO || _chosen.kind == TGL_MSG_VIDEO || _chosen.kind == TGL_MSG_FILE ||
        _chosen.kind == TGL_MSG_AUDIO || _chosen.kind == TGL_MSG_GIF) {
        [titles addObject:NSLocalizedString(@"chat.menu.edit", nil)]; [actions addObject:@"edit"];
    }
    [titles addObject:NSLocalizedString(@"sched.reschedule", nil)]; [actions addObject:@"reschedule"];
    if (hasText) { [titles addObject:NSLocalizedString(@"sched.copy", nil)]; [actions addObject:@"copyText"]; }
    [titles addObject:NSLocalizedString(@"chat.menu.delete", nil)]; [actions addObject:@"remove"];
    sheet = [[UIActionSheet alloc] initWithTitle:nil delegate:self cancelButtonTitle:nil destructiveButtonTitle:nil otherButtonTitles:nil];
    for (i = 0; i < [titles count]; i++) [sheet addButtonWithTitle:[titles objectAtIndex:i]];
    sheet.destructiveButtonIndex = (NSInteger)[titles count] - 1;
    sheet.cancelButtonIndex = [sheet addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    _actions = actions;
    _sheet = sheet;
    if (TGLIsPad()) [sheet showFromRect:_anchor inView:self.view animated:YES];
    else [sheet showInView:self.view];
}

- (void)actionSheet:(UIActionSheet *)sheet didDismissWithButtonIndex:(NSInteger)index
{
    NSString *what;
    _sheet = nil;
    if (index < 0 || index >= (NSInteger)[_actions count] || index == sheet.cancelButtonIndex) return;
    what = [_actions objectAtIndex:index];
    if ([what isEqualToString:@"sendNow"]) [self sendNow];
    else if ([what isEqualToString:@"edit"]) [self edit];
    else if ([what isEqualToString:@"reschedule"]) [self reschedule];
    else if ([what isEqualToString:@"copyText"]) [UIPasteboard generalPasteboard].string = _chosen.text ? _chosen.text : @"";
    else [self remove];
}

- (void)run:(int (^)(struct tgl_chats *s))work
{
    __weak TGLScheduledViewController *weakSelf = self;
    if (_busy) return;
    _busy = YES;
    TGLSchedRun(work, ^(NSError *error) {
        TGLScheduledViewController *me = weakSelf;
        if (error) TGLSchedAlert(error);
        if (!me) return;
        me->_busy = NO;
        [me reload];
    });
}

- (void)sendNow
{
    TGLPeer *peer = _peer;
    int mid = _chosen.messageID;
    [self run:^int(struct tgl_chats *s) { return tgl_sched_send_now(s, TGLSchedPeer(peer), mid); }];
}

- (void)remove
{
    TGLPeer *peer = _peer;
    int mid = _chosen.messageID;
    [self run:^int(struct tgl_chats *s) { return tgl_sched_delete(s, TGLSchedPeer(peer), mid); }];
}

- (void)edit
{
    TGLSchedEditor *e = [[TGLSchedEditor alloc] initWithText:_chosen.text ? _chosen.text : @""];
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:e];
    __weak TGLScheduledViewController *weakSelf = self;
    TGLPeer *peer = _peer;
    int mid = _chosen.messageID;
    NSString *old = _chosen.text ? _chosen.text : @"";
    e.save = ^(NSString *text) {
        NSString *t = [text copy];
        if ([t isEqualToString:old]) return;
        [weakSelf run:^int(struct tgl_chats *s) { return tgl_sched_edit(s, TGLSchedPeer(peer), mid, [t UTF8String], 0); }];
    };
    nav.modalPresentationStyle = UIModalPresentationFormSheet;
    nav.navigationBar.barStyle = self.navigationController.navigationBar.barStyle;
    nav.navigationBar.tintColor = self.navigationController.navigationBar.tintColor;
    [self presentViewController:nav animated:YES completion:nil];
}

- (void)reschedule
{
    TGLSchedPicker *picker = [[TGLSchedPicker alloc] initWithSkew:_state.skew initial:_chosen.date reminder:TGLSchedIsSelf(_peer)];
    __weak TGLScheduledViewController *weakSelf = self;
    TGLPeer *peer = _peer;
    int mid = _chosen.messageID;
    _dismissPicker = TGLSchedPresentPicker(self, _anchor, picker, ^(int date) {
        [weakSelf run:^int(struct tgl_chats *s) { return tgl_sched_edit(s, TGLSchedPeer(peer), mid, NULL, date); }];
    });
}
@end

/* ---- the chat screen ---- */

@interface TGLSchedFlow () <UIActionSheetDelegate>
@end

@implementation TGLSchedFlow {
    __weak UIViewController<TGLSchedHost> *_controller;
    TGLPeer *_peer;
    TGLInputBar *_bar;
    TGLSchedState *_state;
    UIActionSheet *_sheet;
    NSArray *_actions;
    UILongPressGestureRecognizer *_press;
    void (^_dismissPicker)(void);
    NSTimeInterval _failedAt;
    BOOL _loading, _sending, _closed;
}

- (id)initWithController:(UIViewController<TGLSchedHost> *)controller peer:(TGLPeer *)peer bar:(TGLInputBar *)bar
{
    self = [super init];
    if (self) {
        _controller = controller;
        _peer = peer;
        _bar = bar;
        _press = [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(longPressed:)];
        [bar.sendButton addGestureRecognizer:_press];
        [bar.scheduledButton addTarget:self action:@selector(listTapped) forControlEvents:UIControlEventTouchUpInside];
        bar.sendButton.accessibilityHint = NSLocalizedString(@"sched.send.hint", nil);
    }
    return self;
}

- (void)dealloc
{
    _sheet.delegate = nil;
    [_bar.sendButton removeGestureRecognizer:_press];
    [_bar.scheduledButton removeTarget:self action:NULL forControlEvents:UIControlEventTouchUpInside];
}

- (void)close
{
    _closed = YES;
    _sheet.delegate = nil;
    [_sheet dismissWithClickedButtonIndex:[_sheet cancelButtonIndex] animated:NO];
    _sheet = nil;
    if (_dismissPicker) _dismissPicker();
    _dismissPicker = nil;
}

- (void)refresh
{
    __weak TGLSchedFlow *weakSelf = self;
    _closed = NO;
    TGLSchedRead(_peer, ^(TGLSchedState *st) { [weakSelf apply:st]; });
}

- (void)apply:(TGLSchedState *)st
{
    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    TGLPeer *peer = _peer;
    __weak TGLSchedFlow *weakSelf = self;
    _state = st;
    if (_bar.hasScheduled != ([st.items count] > 0)) _bar.hasScheduled = [st.items count] > 0;
    /* one cheap request per chat (with the hash of what is held); after a failure not before a while */
    if (!st.needsLoad || _loading || now - _failedAt < 30 || ![TGLClient sharedClient].networkPossible) return;
    _loading = YES;
    TGLSchedRun(^int(struct tgl_chats *s) { return tgl_sched_load(s, TGLSchedPeer(peer)); }, ^(NSError *error) {
        TGLSchedFlow *me = weakSelf;
        if (!me) return;
        me->_loading = NO;
        if (error) me->_failedAt = [NSDate timeIntervalSinceReferenceDate];
        else [me refresh];
    });
}

- (void)listTapped
{
    [_bar.textView resignFirstResponder];
    [_controller.navigationController pushViewController:[[TGLScheduledViewController alloc] initWithPeer:_peer] animated:YES];
}

- (void)longPressed:(UILongPressGestureRecognizer *)g
{
    UIActionSheet *sheet;
    NSMutableArray *actions = [NSMutableArray array];
    BOOL me = TGLSchedIsSelf(_peer);
    NSString *typed = [_bar.textView.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (g.state != UIGestureRecognizerStateBegan || _sheet || _sending || _bar.editText || !_bar.sendButton.enabled || ![typed length]) return;
    [_bar.textView resignFirstResponder];                 /* the keyboard would cover the sheet */
    sheet = [[UIActionSheet alloc] initWithTitle:nil delegate:self cancelButtonTitle:nil destructiveButtonTitle:nil otherButtonTitles:nil];
    if (!me) {
        [sheet addButtonWithTitle:NSLocalizedString(@"sched.silent", nil)];
        [actions addObject:@"silent"];
    }
    [sheet addButtonWithTitle:me ? NSLocalizedString(@"sched.reminder.set", nil) : NSLocalizedString(@"sched.schedule", nil)];
    [actions addObject:@"schedule"];
    if (_state.canOnline) {
        [sheet addButtonWithTitle:NSLocalizedString(@"sched.online", nil)];
        [actions addObject:@"online"];
    }
    sheet.cancelButtonIndex = [sheet addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    sheet.tag = kSheetSend;
    _actions = actions;
    _sheet = sheet;
    if (TGLIsPad()) [sheet showFromRect:[self anchor] inView:_controller.view animated:YES];
    else [sheet showInView:_controller.view];
}

- (CGRect)anchor { return [_controller.view convertRect:_bar.sendButton.bounds fromView:_bar.sendButton]; }

- (void)actionSheet:(UIActionSheet *)sheet didDismissWithButtonIndex:(NSInteger)index
{
    NSString *what;
    _sheet = nil;
    if (_closed || index < 0 || index >= (NSInteger)[_actions count] || index == sheet.cancelButtonIndex) return;
    what = [_actions objectAtIndex:index];
    if ([what isEqualToString:@"silent"]) [_controller schedSendSilently];
    else if ([what isEqualToString:@"online"]) [self scheduleAt:TGL_SCHED_ONLINE];
    else {
        TGLSchedPicker *picker = [[TGLSchedPicker alloc] initWithSkew:_state.skew initial:0 reminder:TGLSchedIsSelf(_peer)];
        __weak TGLSchedFlow *weakSelf = self;
        _dismissPicker = TGLSchedPresentPicker(_controller, [self anchor], picker, ^(int date) { [weakSelf scheduleAt:date]; });
    }
}

- (void)scheduleAt:(int)date
{
    NSString *text = [_bar.textView.text copy];
    TGLPeer *peer = _peer;
    int reply = [_controller schedReplyID];
    __weak TGLSchedFlow *weakSelf = self;
    if (_sending || _closed || ![text length]) return;
    _sending = YES;
    _bar.textView.editable = NO;                          /* the text stays until the server has it */
    _bar.sendButton.enabled = NO;
    TGLSchedRun(^int(struct tgl_chats *s) { return tgl_sched_send(s, TGLSchedPeer(peer), [text UTF8String], date, reply); }, ^(NSError *error) {
        TGLSchedFlow *me = weakSelf;
        if (error) TGLSchedAlert(error);
        if (!me) return;
        me->_sending = NO;
        me->_bar.textView.editable = YES;
        [me->_bar textChanged];
        if (!error) [me->_controller schedDidSchedule:text];
        [me refresh];
    });
}
@end
