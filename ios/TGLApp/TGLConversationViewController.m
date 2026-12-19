/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLConversationViewController.m
 *
 * Scroll rules (the table is a plain UITableView, oldest row first):
 *   - a snapshot arrives while the user is near the bottom (or just sent something): stay at the bottom;
 *   - otherwise the first visible row is the anchor: after the reload it is put back at the same screen position, so
 *     loading older messages or an incoming message never moves what the user is reading;
 *   - the table shrinks above the input bar and the keyboard; the content shifts by the height difference, so the
 *     visible bottom stays where it was.
 * Row heights are computed once per width inside TGLChatRow; nothing is measured while scrolling. */
#import "TGLPlural.h"
#import "TGLConversationViewController.h"
#import "TGLChatViews.h"
#import "TGLChatsExtras.h"
#import "TGLClient.h"
#import "TGLFormat.h"
#import "TGLImages.h"
#import "TGLPhotoPrep.h"
#import "TGLPhotoPreviewViewController.h"
#import "TGLErrorText.h"
#import "TGLForwardPickerViewController.h"
#import "TGLPhotoViewerController.h"
#import "TGLProfileViewController.h"
#import "TGLRootViewController.h"
#import "TGLTheme.h"
#import "TGLVoicePlayer.h"
#import "TGLVideoPlayer.h"
#import "TGLVoiceRecorder.h"
#import "TGLCalls.h"

/* Message actions: the menu on a long press (Copy, Forward, Edit, Delete, More...), editing in the composer, delete and forward,
 * and the selection mode. Every action names its messages by server id and chat, never by row, and checks them again against the
 * live list when it runs: the list may have changed under an open menu, sheet or picker. */
@interface TGLConversationViewController () <TGLChatCellMenuTarget, UIAlertViewDelegate, TGLMicButtonDelegate, TGLVoiceRecorderDelegate,
                                              UIImagePickerControllerDelegate, UINavigationControllerDelegate, UIPopoverControllerDelegate,
                                              TGLPhotoPreviewDelegate>
@end

enum { kSheetFailed = 1, kSheetLink = 2, kSheetDelete = 3, kSheetAttach = 4 };
enum { kAlertFormatting = 1, kAlertForward = 2, kAlertInfo = 3 };
#define TGL_SELECT_MAX 100
static NSString *const kChatCell = @"chat";

@implementation TGLConversationViewController {
    TGLPeer *_peer;
    UITableView *_table;
    TGLInputBar *_bar;
    UIActivityIndicatorView *_centerSpinner, *_headerSpinner;
    UILabel *_emptyLabel;
    UIView *_headerView, *_footerView;
    NSArray *_rows;
    CGFloat _layoutWidth, _kbOverlap;
    BOOL _laidOut, _needsApply, _visible, _loadingOlder, _loadFailed, _forceBottom, _rotNearBottom;
    int32_t _readMark;
    TGLMessage *_sheetMessage;
    NSURL *_sheetURL;
    NSString *_lastTitle, *_lastSubtitle;
    BOOL _hadTitle, _closed, _spinnerArmed;
    UIBarButtonItem *_avatarItem;            /* title bar, right: the picture (opens the profile) */
    UIBarButtonItem *_callItem;              /* and the call button next to it, only where a call is possible */
    BOOL _callShown;
    NSTimer *_statusTimer;
    UIImageView *_avatarView;
    TGLAvatarSource *_avatarSource;
    /* message actions */
    int32_t _editMessageID, _pendingEditID;
    NSString *_savedDraft, *_editOriginal;
    BOOL _editBusy, _actionBusy, _selecting;
    NSMutableArray *_selected;                    /* NSNumber server ids, in the order they were picked */
    UIToolbar *_selToolbar;
    UIBarButtonItem *_selDelete, *_selForward;
    NSArray *_pendingIDs, *_deleteChoices;        /* ids an open sheet or picker refers to; NSNumber BOOL: for everyone */
    TGLPeer *_pendingTarget;
    UIViewController *_picker;
    /* replies: the message the next message answers (0 = none) and what the panel shows; the jump from a tapped quote to its original */
    int32_t _replyToID, _jumpID;
    NSString *_replyName, *_replyText, *_flashKey;
    NSInteger _jumpPages;
    /* voice recording */
    NSTimer *_recTimer;
    BOOL _micDown, _recStarted, _recQuiet;       /* _recQuiet: the end of this recording needs no hint (slide, system, leaving) */
    UILabel *_hintLabel;
    /* sending a photo: state that must survive the view being unloaded (nothing here is a view of the bar or the table) */
    BOOL _photoBusy;                              /* a sheet, picker, preparation or preview is up: no second one, no recording */
    NSArray *_attachChoices;                      /* UIImagePickerControllerSourceType of the buttons of the attach sheet */
    NSInteger _pendingSource;                     /* chosen in the sheet, presented when the sheet is gone (-1 = none) */
    UIImagePickerController *_photoPicker;
    UIPopoverController *_popover;                /* iPad: the library picker */
    UINavigationController *_photoNav;            /* the preview screen */
    TGLPhotoPreviewViewController *_preview;
    NSUInteger _photoToken;                       /* a preparation that finishes after the flow was abandoned is dropped */
}

- (id)initWithPeer:(TGLPeer *)peer
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        __weak TGLConversationViewController *weakSelf = self;
        _peer = peer;
        _avatarSource = [[TGLAvatarSource alloc] init];
        _avatarSource.changed = ^{
            TGLConversationViewController *s = weakSelf;
            if (s && s->_avatarSource.image) s->_avatarView.image = s->_avatarSource.image;
        };
        _rows = [NSArray array];
        _pendingSource = -1;
        _needsApply = YES;
        _loadingOlder = YES;                                   /* the first page */
        [nc addObserver:self selector:@selector(abortPhotoFlowNotification:) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(abortPhotoFlowNotification:) name:TGLClientEnvironmentDidChangeNotification object:nil];
        self.hidesBottomBarWhenPushed = YES;
        [nc addObserver:self selector:@selector(messagesChanged) name:TGLChatsMessagesDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(dialogsChanged) name:TGLChatsDialogsDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(dialogsChanged) name:TGLChatsOpenInfoDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(connectionChanged) name:TGLClientConnectionDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(appBecameActive) name:UIApplicationDidBecomeActiveNotification object:nil];
        [nc addObserver:self selector:@selector(voiceFailed:) name:TGLVoicePlayerFailedNotification object:nil];
        [nc addObserver:self selector:@selector(voiceFailed:) name:TGLVideoPlayerFailedNotification object:nil];
        [[TGLChats sharedChats] openPeer:peer completion:^(NSError *error) {
            TGLConversationViewController *s = weakSelf;
            if (!s) return;
            s->_loadingOlder = NO;
            s->_loadFailed = (error != nil && [error code] != TGLClientErrorInterrupted);
            [s updateSpinners];
        }];
    }
    return self;
}

- (void)dealloc
{
    TGLChats *c = [TGLChats sharedChats];
    [NSObject cancelPreviousPerformRequestsWithTarget:self];
    [_statusTimer invalidate];
    [_recTimer invalidate];
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    [self abandonRecording];
    [[TGLVoicePlayer sharedPlayer] stopForPeer:_peer];
    [[TGLVideoPlayer sharedPlayer] stopForPeer:_peer];
    [_popover setDelegate:nil];
    [_popover dismissPopoverAnimated:NO];
    [_preview discard];
    if (!_closed && c.openPeer == _peer) [c closePeer];
}

/* ---- view ---- */

- (void)loadView
{
    UIView *v = [[UIView alloc] initWithFrame:[[UIScreen mainScreen] applicationFrame]];
    UIImage *wall = [UIImage imageNamed:@"TGLWallpaper"];
    v.backgroundColor = wall ? [UIColor colorWithPatternImage:wall] : [TGLTheme backgroundColor];
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    self.view = v;
}

- (void)viewDidLoad
{
    CGRect b = self.view.bounds;
    UITapGestureRecognizer *tap;
    UILongPressGestureRecognizer *press;
    [super viewDidLoad];

    _table = [[UITableView alloc] initWithFrame:b style:UITableViewStylePlain];
    _table.autoresizingMask = 0;                                     /* frames are set by layoutBarAndTable */
    _table.backgroundColor = [UIColor clearColor];
    _table.backgroundView = nil;
    _table.separatorStyle = UITableViewCellSeparatorStyleNone;
    _table.allowsSelection = NO;
    _table.dataSource = self;
    _table.delegate = self;
    _table.alwaysBounceVertical = YES;
    [_table registerClass:[TGLChatCell class] forCellReuseIdentifier:kChatCell];
    [self.view addSubview:_table];
    tap = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(tableTapped:)];
    tap.cancelsTouchesInView = NO;
    [_table addGestureRecognizer:tap];
    press = [[UILongPressGestureRecognizer alloc] initWithTarget:self action:@selector(longPressed:)];
    [_table addGestureRecognizer:press];

    _footerView = [[UIView alloc] initWithFrame:CGRectMake(0, 0, b.size.width, 6)];
    _table.tableFooterView = _footerView;
    _headerView = [[UIView alloc] initWithFrame:CGRectMake(0, 0, b.size.width, 40)];
    _headerSpinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    _headerSpinner.center = CGPointMake(b.size.width / 2, 20);
    _headerSpinner.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin;
    [_headerView addSubview:_headerSpinner];

    _bar = [[TGLInputBar alloc] initWithFrame:CGRectMake(0, b.size.height - 44, b.size.width, 44)];
    _bar.textView.delegate = self;
    [_bar.sendButton addTarget:self action:@selector(sendTapped) forControlEvents:UIControlEventTouchUpInside];
    _bar.micButton.micDelegate = self;
    [_bar.attachButton addTarget:self action:@selector(attachTapped) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_bar];
    [self updateAttach];
    [_bar.cancelEditButton addTarget:self action:@selector(cancelEditTapped) forControlEvents:UIControlEventTouchUpInside];
    [_bar.cancelReplyButton addTarget:self action:@selector(cancelReplyTapped) forControlEvents:UIControlEventTouchUpInside];
    if (_replyToID) [_bar setReplyName:_replyName text:_replyText];          /* the view was unloaded and is back: the reply is still pending */
    _selToolbar = [[UIToolbar alloc] initWithFrame:CGRectMake(0, b.size.height - 44, b.size.width, 44)];
    _selToolbar.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleTopMargin;
    _selToolbar.barStyle = UIBarStyleBlack;
    _selToolbar.hidden = YES;
    _selDelete = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.delete", nil) style:UIBarButtonItemStyleBordered
                                                 target:self action:@selector(selectionDeleteTapped)];
    _selForward = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.forward", nil) style:UIBarButtonItemStyleBordered
                                                  target:self action:@selector(selectionForwardTapped)];
    [_selToolbar setItems:[NSArray arrayWithObjects:_selDelete, [[UIBarButtonItem alloc] initWithBarButtonSystemItem:UIBarButtonSystemItemFlexibleSpace
                                                                                                             target:nil action:NULL], _selForward, nil]];
    [self.view addSubview:_selToolbar];
    [UIMenuController sharedMenuController].menuItems = [NSArray arrayWithObjects:
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.reply", nil) action:@selector(tglReply:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.forward", nil) action:@selector(tglForward:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.edit", nil) action:@selector(tglEdit:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.delete", nil) action:@selector(tglDelete:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.more", nil) action:@selector(tglMore:)], nil];

    _centerSpinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    _centerSpinner.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
                                      UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    [self.view addSubview:_centerSpinner];
    _emptyLabel = [TGLTheme explanationLabelWithFrame:CGRectZero];
    _emptyLabel.text = NSLocalizedString(@"chat.empty", nil);
    _emptyLabel.hidden = YES;
    [self.view addSubview:_emptyLabel];

    _hadTitle = NO;
    [self updateHeader];
    [self updateSpinners];
    /* A remembered chat appears within a few milliseconds without any network: the spinner must not flash before it. */
    if (!_spinnerArmed) [self performSelector:@selector(armSpinner) withObject:nil afterDelay:0.4];
}

- (void)armSpinner
{
    _spinnerArmed = YES;
    [self updateSpinners];
}

- (void)viewDidUnload
{
    _avatarView = nil;
    _selToolbar = nil; _selDelete = nil; _selForward = nil;
    _table = nil; _bar = nil; _centerSpinner = nil; _headerSpinner = nil; _emptyLabel = nil; _headerView = nil; _footerView = nil;
    _laidOut = NO;
    _needsApply = YES;
    _hadTitle = NO;
    _rows = [NSArray array];
    [super viewDidUnload];
}

- (void)didReceiveMemoryWarning
{
    [super didReceiveMemoryWarning];
    for (TGLChatRow *r in _rows) [r discardLayout];
}

- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

- (void)viewWillAppear:(BOOL)animated
{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [super viewWillAppear:animated];
    [nc addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillShowNotification object:nil];
    [nc addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillHideNotification object:nil];
    [nc addObserver:self selector:@selector(keyboardChanged:) name:UIKeyboardWillChangeFrameNotification object:nil];
    [self updateHeader];
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    _visible = YES;
    [self maybeMarkRead];
    /* "last seen 5 minutes ago" ages: refresh the subtitle once a minute while the chat is on screen. */
    [_statusTimer invalidate];
    _statusTimer = [NSTimer scheduledTimerWithTimeInterval:60 target:self selector:@selector(statusTick) userInfo:nil repeats:YES];
}

- (void)statusTick { [self updateHeader]; }

- (void)viewWillDisappear:(BOOL)animated
{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [super viewWillDisappear:animated];
    _visible = NO;
    [self abandonRecording];                                  /* never record while another screen is in front */
    [_statusTimer invalidate];
    _statusTimer = nil;
    [[UIMenuController sharedMenuController] setMenuVisible:NO animated:NO];
    [nc removeObserver:self name:UIKeyboardWillShowNotification object:nil];
    [nc removeObserver:self name:UIKeyboardWillHideNotification object:nil];
    [nc removeObserver:self name:UIKeyboardWillChangeFrameNotification object:nil];
}

- (void)viewDidDisappear:(BOOL)animated
{
    TGLChats *c = [TGLChats sharedChats];
    [super viewDidDisappear:animated];
    if (![self isMovingFromParentViewController]) return;
    [[TGLVoicePlayer sharedPlayer] stopForPeer:_peer];
    [[TGLVideoPlayer sharedPlayer] stopForPeer:_peer];       /* leaving the chat stops the voice message (simplest and safest) */
    if (!_closed && c.openPeer == _peer) [c closePeer];
    _closed = YES;                              /* the same chat may be open again when this object is released */
}

/* ---- layout ---- */

- (BOOL)nearBottom
{
    CGFloat below = _table.contentSize.height - (_table.contentOffset.y + _table.bounds.size.height);
    return below < 80 || _table.contentSize.height <= _table.bounds.size.height;
}

- (void)scrollToBottomAnimated:(BOOL)animated
{
    CGFloat y = MAX(0, _table.contentSize.height - _table.bounds.size.height);
    [_table setContentOffset:CGPointMake(0, y) animated:animated];
}

/* Bar above the keyboard, table above the bar. The content moves by the change of the table's height. */
- (void)layoutBarAndTable
{
    CGRect b = self.view.bounds;
    CGFloat barH = _selecting ? 44 : [_bar heightForWidth:b.size.width];
    CGFloat bottom = MAX(b.size.height - _kbOverlap, barH);
    CGRect barFrame = CGRectMake(0, bottom - barH, b.size.width, barH);
    CGRect tableFrame = CGRectMake(0, 0, b.size.width, bottom - barH);
    CGFloat oldH = _table.frame.size.height;
    if (CGRectEqualToRect(barFrame, _bar.frame) && CGRectEqualToRect(tableFrame, _table.frame)) return;
    _bar.frame = barFrame;
    _selToolbar.frame = barFrame;
    _table.frame = tableFrame;
    if (oldH > 0 && oldH != tableFrame.size.height && [_rows count] > 0) {
        CGPoint o = _table.contentOffset;
        CGFloat maxY = MAX(0, _table.contentSize.height - tableFrame.size.height);
        o.y += oldH - tableFrame.size.height;
        o.y = MIN(MAX(o.y, 0), maxY);
        _table.contentOffset = o;
    }
}

- (void)willRotateToInterfaceOrientation:(UIInterfaceOrientation)o duration:(NSTimeInterval)d
{
    [super willRotateToInterfaceOrientation:o duration:d];
    _rotNearBottom = [self nearBottom];
    [[UIMenuController sharedMenuController] setMenuVisible:NO animated:NO];
    if (_popover) [_popover dismissPopoverAnimated:NO];              /* shown again at the new place after the rotation */
}

- (void)viewDidLayoutSubviews
{
    CGRect b = self.view.bounds;
    [super viewDidLayoutSubviews];
    [self layoutBarAndTable];
    _centerSpinner.center = CGPointMake(floor(b.size.width / 2), floor((_table.frame.size.height) / 2));
    _emptyLabel.frame = CGRectMake(30, floor(_table.frame.size.height / 2) - 40, b.size.width - 60, 80);
    if (!_laidOut) {
        _laidOut = YES;
        _layoutWidth = _table.bounds.size.width;
        if (_needsApply) [self applyMessages];
    } else if (fabs(_table.bounds.size.width - _layoutWidth) > 0.5) {     /* rotation (iPad) */
        _layoutWidth = _table.bounds.size.width;
        [_table reloadData];
        if (_rotNearBottom) [self scrollToBottomAnimated:NO];
    }
}

/* ---- keyboard ---- */

- (void)keyboardChanged:(NSNotification *)n
{
    NSDictionary *u = [n userInfo];
    CGRect end, inView;
    CGFloat overlap;
    NSTimeInterval dur = [[u objectForKey:UIKeyboardAnimationDurationUserInfoKey] doubleValue];
    NSInteger curve = [[u objectForKey:UIKeyboardAnimationCurveUserInfoKey] integerValue];
    if (!self.view.window || !_table) return;
    end = [[u objectForKey:UIKeyboardFrameEndUserInfoKey] CGRectValue];
    inView = [self.view convertRect:end fromView:nil];                 /* the notification frame is in window coordinates */
    overlap = [[n name] isEqualToString:UIKeyboardWillHideNotification] ? 0 : CGRectGetMaxY(self.view.bounds) - CGRectGetMinY(inView);
    _kbOverlap = MIN(MAX(overlap, 0), self.view.bounds.size.height);
    [UIView animateWithDuration:dur delay:0 options:((UIViewAnimationOptions)curve << 16) | UIViewAnimationOptionBeginFromCurrentState
                     animations:^{ [self layoutBarAndTable]; } completion:nil];
}

- (void)relayoutBarAnimated
{
    [UIView animateWithDuration:0.15 delay:0 options:UIViewAnimationOptionBeginFromCurrentState | UIViewAnimationOptionAllowUserInteraction
                     animations:^{ [_bar setNeedsLayout]; [self layoutBarAndTable]; [_bar layoutIfNeeded]; } completion:nil];
}

/* ---- input ---- */

- (void)textViewDidChange:(UITextView *)tv
{
    [_bar textChanged];
    [self relayoutBarAnimated];
}

- (BOOL)textView:(UITextView *)tv shouldChangeTextInRange:(NSRange)range replacementText:(NSString *)text
{
    return [tv.text length] - range.length + [text length] <= 4096;
}

- (void)sendTapped
{
    NSString *text = _bar.textView.text;
    if (_editMessageID) { [self confirmEdit]; return; }
    if ([[text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] length] == 0) return;
    _forceBottom = YES;
    [[TGLChats sharedChats] sendText:text replyTo:_replyToID];
    [self endReply];
    _bar.textView.text = @"";
    [_bar textChanged];
    [self relayoutBarAnimated];
}

/* ---- voice messages: recording ---- */

- (void)showHint:(NSString *)text
{
    CGRect b = self.view.bounds;
    CGSize sz;
    if (!_hintLabel) {
        _hintLabel = [[UILabel alloc] initWithFrame:CGRectZero];
        _hintLabel.backgroundColor = [UIColor colorWithWhite:0 alpha:0.75];
        _hintLabel.textColor = [UIColor whiteColor];
        _hintLabel.font = [UIFont systemFontOfSize:13];
        _hintLabel.textAlignment = NSTextAlignmentCenter;
        _hintLabel.numberOfLines = 0;
        _hintLabel.layer.cornerRadius = 8;
        _hintLabel.isAccessibilityElement = NO;
        _hintLabel.userInteractionEnabled = NO;
    }
    _hintLabel.text = text;
    sz = [text sizeWithFont:_hintLabel.font constrainedToSize:CGSizeMake(b.size.width - 80, 200) lineBreakMode:NSLineBreakByWordWrapping];
    _hintLabel.frame = CGRectMake(floor((b.size.width - sz.width - 24) / 2), CGRectGetMinY(_bar.frame) - sz.height - 28, sz.width + 24, sz.height + 14);
    _hintLabel.alpha = 1;
    [self.view addSubview:_hintLabel];
    UIAccessibilityPostNotification(UIAccessibilityAnnouncementNotification, text);
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(hideHint) object:nil];
    [self performSelector:@selector(hideHint) withObject:nil afterDelay:2.8];
}

- (void)hideHint
{
    UILabel *l = _hintLabel;
    [UIView animateWithDuration:0.25 animations:^{ l.alpha = 0; } completion:^(BOOL f) { if (l.alpha == 0) [l removeFromSuperview]; }];
}

- (void)endRecordingUI
{
    [_recTimer invalidate];
    _recTimer = nil;
    _recStarted = NO;
    [_bar setRecording:NO];
}

/* The screen goes away or is replaced: nothing may keep recording. */
- (void)abandonRecording
{
    TGLVoiceRecorder *r = [TGLVoiceRecorder sharedRecorder];
    _micDown = NO;
    if (r.delegate == self && r.busy) {
        _recQuiet = YES;
        [r cancelWithReason:TGLVoiceEndCancelled];
    }
    [self endRecordingUI];
}

- (void)micButtonDidBegin:(TGLMicButton *)button
{
    TGLVoiceRecorder *r = [TGLVoiceRecorder sharedRecorder];
    if (!_visible || _editMessageID || _selecting || _photoBusy || r.busy || [TGLChats sharedChats].openPeer != _peer) return;
    _micDown = YES;
    _recQuiet = NO;
    [[TGLVoicePlayer sharedPlayer] stop];                      /* the speaker and the microphone are not used together */
    r.delegate = self;
    if (![r start]) _micDown = NO;
}

- (void)micButton:(TGLMicButton *)button didMoveBy:(CGFloat)dx
{
    TGLVoiceRecorder *r = [TGLVoiceRecorder sharedRecorder];
    if (!_micDown || r.delegate != self) return;
    [_bar setSlideOffset:dx];
    if (dx < -100 && r.busy) {                                 /* slid far enough: cancelled, even before the finger is lifted */
        _micDown = NO;
        _recQuiet = YES;
        [r cancelWithReason:TGLVoiceEndCancelled];
    }
}

- (void)micButtonDidEnd:(TGLMicButton *)button systemCancelled:(BOOL)cancelled
{
    TGLVoiceRecorder *r = [TGLVoiceRecorder sharedRecorder];
    if (!_micDown) return;
    _micDown = NO;
    if (r.delegate != self || !r.busy) return;
    if (cancelled) {                                           /* the system took the touch (an alert, a call): no recording */
        _recQuiet = YES;
        [r cancelWithReason:TGLVoiceEndCancelled];
    } else {
        [r finish];
    }
}

- (void)recTick
{
    TGLVoiceRecorder *r = [TGLVoiceRecorder sharedRecorder];
    if (r.delegate != self || !_recStarted) return;
    [_bar setRecordingElapsedMs:r.elapsedMs];
    if (r.limitReached) {                                      /* the 10 minutes are over: it is sent as it is */
        _micDown = NO;
        [r finish];
    }
}

- (void)voiceRecorderDidStart:(TGLVoiceRecorder *)recorder
{
    _recStarted = YES;
    [_bar setRecording:YES];
    [_recTimer invalidate];
    _recTimer = [NSTimer scheduledTimerWithTimeInterval:0.1 target:self selector:@selector(recTick) userInfo:nil repeats:YES];
}

- (void)voiceRecorder:(TGLVoiceRecorder *)recorder didFinishWithData:(NSMutableData *)ogg durationMs:(NSInteger)ms waveform:(NSData *)wave
{
    TGLChats *c = [TGLChats sharedChats];
    [self endRecordingUI];
    if (c.openPeer == _peer) {
        _forceBottom = YES;
        [c sendVoiceData:ogg durationMs:ms waveform:wave replyTo:_replyToID];     /* wiped there */
        [self endReply];
    } else if ([ogg length]) {
        memset([ogg mutableBytes], 0, [ogg length]);
    }
}

- (void)voiceRecorder:(TGLVoiceRecorder *)recorder didEndWithReason:(TGLVoiceRecorderEnd)reason
{
    BOOL wasStarted = _recStarted, quiet = _recQuiet;
    [self endRecordingUI];
    _recQuiet = NO;
    if (!_visible) return;
    switch (reason) {
    case TGLVoiceEndTooShort:
        [self showHint:NSLocalizedString(@"chat.voice.hint", nil)];
        break;
    case TGLVoiceEndCancelled:
        if (!quiet && !wasStarted) [self showHint:NSLocalizedString(@"chat.voice.hint", nil)];   /* a tap, not a hold */
        break;
    case TGLVoiceEndInterrupted:
        [self showHint:NSLocalizedString(@"chat.voice.cancelled", nil)];
        break;
    case TGLVoiceEndDenied:      [self alertText:NSLocalizedString(@"chat.voice.denied", nil)]; break;
    case TGLVoiceEndNoMicrophone: [self alertText:NSLocalizedString(@"chat.voice.nomic", nil)]; break;
    case TGLVoiceEndFailed:      [self alertText:NSLocalizedString(@"chat.voice.fail", nil)]; break;
    case TGLVoiceEndInCall:      [self showHint:NSLocalizedString(@"chat.voice.incall", nil)]; break;
    default: break;
    }
}

- (void)voiceFailed:(NSNotification *)n
{
    NSString *t = [[n userInfo] objectForKey:@"text"];
    if (_visible && [t length] && [TGLChats sharedChats].openPeer == _peer) [self alertText:t];
}

/* ---- header: title, subtitle, avatar, writable state ---- */

/* The header's source: openInfo (also for a contact never written to), else the dialog row. */
- (TGLDialog *)dialog
{
    TGLChats *c = [TGLChats sharedChats];
    TGLDialog *info = c.openPeer == _peer ? c.openInfo : nil;
    return info ? info : [c dialogForPeer:_peer];
}

- (NSString *)subtitleForDialog:(TGLDialog *)d
{
    switch ([[TGLClient sharedClient] connectionState]) {
    case TGLConnectionStateConnecting: return NSLocalizedString(@"settings.conn.connecting", nil);
    case TGLConnectionStateWaiting:    return NSLocalizedString(@"settings.conn.waiting", nil);
    default: break;
    }
    if (!d || d.isSelf) return nil;
    if (d.peer.type == TGLPeerTypeUser) {
        NSString *t = d.statusText;                              /* "online", "last seen ...", "bot"; computed now */
        return [t length] ? t : nil;
    }
    if (d.broadcast) {
        if (d.members <= 0) return NSLocalizedString(@"chat.channel", nil);
        return [TGLPlural stringForKey:@"chat.subscribers.count" count:d.members];
    }
    if (d.members <= 0) return nil;
    return [TGLPlural stringForKey:@"chat.members.count" count:d.members];
}

- (void)updateHeader
{
    TGLDialog *d = [self dialog];
    BOOL me = _peer.type == TGLPeerTypeUser && _peer.peerID == [[[TGLClient sharedClient] loginInfo] userID];
    NSString *title = d ? d.title : (me ? NSLocalizedString(@"chat.saved", nil) : @""), *sub = [self subtitleForDialog:d];
    NSString *blocked = nil;
    if (!_table || _selecting) return;                         /* the selection mode owns the navigation bar */
    if (!_hadTitle || ![title isEqualToString:_lastTitle] || (sub != _lastSubtitle && ![sub isEqualToString:_lastSubtitle])) {
        UIImageView *av = nil;
        _hadTitle = YES;
        _lastTitle = [title copy];
        _lastSubtitle = [sub copy];
        self.title = title;                                     /* for the back button of pushed screens */
        self.navigationItem.titleView = [TGLTheme titleViewWithTitle:title subtitle:sub];
        [self makeTappable:self.navigationItem.titleView];
        if (d) {
            av = [[UIImageView alloc] initWithImage:[TGLTheme avatarWithInitials:d.initials userID:d.peer.peerID size:30]];
            av.frame = CGRectMake(0, 0, 30, 30);
            av.isAccessibilityElement = NO;
            _avatarView = av;
            [self makeTappable:av];
            _avatarItem = [[UIBarButtonItem alloc] initWithCustomView:av];
            _callShown = NO;
            self.navigationItem.rightBarButtonItem = _avatarItem;
        }
    }
    [self updateCallButton];
    if (d && _avatarView) {                                     /* the real picture when there is one, else the initials */
        [_avatarSource setPeerType:d.peer.type peerID:d.peer.peerID photoID:d.photoID points:30];
        if (_avatarSource.image) _avatarView.image = _avatarSource.image;
    }
    if (d && !d.canWrite)
        blocked = d.broadcast ? NSLocalizedString(@"chat.readonly.channel", nil) : NSLocalizedString(@"chat.readonly", nil);
    if (blocked != _bar.blockedText && ![blocked isEqualToString:_bar.blockedText]) {
        _bar.blockedText = blocked;
        [self layoutBarAndTable];
    }
    [self updateAttach];
}

/* The call button: a private chat with a person who can be called. Next to the picture; rebuilt only when it appears or goes. */
- (void)updateCallButton
{
    BOOL want = _avatarItem && !_selecting && [[TGLCalls shared] canCallPeer:_peer];
    if (want == _callShown) return;
    _callShown = want;
    if (want) {
        UIButton *b = [UIButton buttonWithType:UIButtonTypeCustom];
        b.frame = CGRectMake(0, 0, 34, 30);
        [b setImage:[TGLCalls receiverGlyphWithSize:22 color:[UIColor whiteColor]] forState:UIControlStateNormal];
        b.accessibilityLabel = NSLocalizedString(@"a11y.chat.call", nil);
        [b addTarget:self action:@selector(callTapped) forControlEvents:UIControlEventTouchUpInside];
        _callItem = [[UIBarButtonItem alloc] initWithCustomView:b];
        self.navigationItem.rightBarButtonItems = [NSArray arrayWithObjects:_avatarItem, _callItem, nil];
    } else {
        _callItem = nil;
        self.navigationItem.rightBarButtonItems = _avatarItem ? [NSArray arrayWithObject:_avatarItem] : nil;
    }
}

- (void)callTapped { [[TGLCalls shared] startCallToPeer:_peer]; }

- (void)updateSpinners
{
    TGLChats *c = [TGLChats sharedChats];
    BOOL loaded = c.openPeer == _peer && c.historyLoaded;
    /* Nothing to show yet: a spinner while it can still arrive, an explanation when it cannot (offline, or the request failed). */
    BOOL offline = !loaded && (![[TGLClient sharedClient] networkPossible] || _loadFailed);
    if (![self isViewLoaded]) return;
    if (!loaded && !offline && _spinnerArmed) [_centerSpinner startAnimating]; else [_centerSpinner stopAnimating];
    if (_loadingOlder && loaded) [_headerSpinner startAnimating]; else [_headerSpinner stopAnimating];
    if (offline) _emptyLabel.text = NSLocalizedString(@"chat.offline", nil);
    else if (loaded && [_rows count] == 0) _emptyLabel.text = NSLocalizedString(@"chat.empty", nil);
    _emptyLabel.hidden = !(offline || (loaded && [_rows count] == 0));

}

/* ---- data ---- */

- (void)dialogsChanged
{
    if (![self isViewLoaded]) return;
    [self updateHeader];
    [self maybeMarkRead];
}

- (void)connectionChanged
{
    if (![self isViewLoaded]) return;
    [self updateHeader];
    [self updateSpinners];
    if ([[TGLClient sharedClient] connectionState] == TGLConnectionStateConnected) {
        _loadFailed = NO;
        _readMark = 0;                                          /* a request made while offline was lost: ask again */
        [self maybeMarkRead];
        [self loadOlderIfNeeded];
    }
}

- (void)appBecameActive { [self maybeMarkRead]; }

- (void)messagesChanged
{
    if ([TGLChats sharedChats].openPeer != _peer || ![self isViewLoaded]) return;
    [[UIMenuController sharedMenuController] setMenuVisible:NO animated:NO];    /* its message may be a different one now */
    [self revalidateActions];
    if (!_laidOut) { _needsApply = YES; return; }
    [self applyMessages];
}

- (NSArray *)rowsForMessages:(NSArray *)msgs
{
    NSMutableDictionary *old = [NSMutableDictionary dictionaryWithCapacity:[_rows count]];
    NSMutableArray *rows = [NSMutableArray arrayWithCapacity:[msgs count] + 8];
    TGLDialog *d = [self dialog];
    BOOL group = _peer.type != TGLPeerTypeUser && !(d && d.broadcast);
    NSInteger lastDay = NSIntegerMin;
    for (TGLChatRow *r in _rows) [old setObject:r forKey:r.key];
    for (TGLMessage *m in msgs) {
        TGLChatRow *r = [old objectForKey:m.stableKey];
        BOOL show = group && !m.outgoing && !m.service && [m.fromName length] > 0;
        if (!r || r.message != m || r.showSender != show) {            /* unchanged messages keep their row, and its measured layout */
            NSInteger day = [TGLFormat dayNumber:m.timestamp];
            r = m.service ? [TGLChatRow pillRowWithText:m.displayText key:m.stableKey message:m day:day]
                          : [TGLChatRow messageRow:m showSender:show day:day];
        }
        if (r.day != lastDay) {
            NSString *key = [NSString stringWithFormat:@"D%ld", (long)r.day];
            TGLChatRow *dr = [old objectForKey:key];
            if (!dr) dr = [TGLChatRow pillRowWithText:[TGLFormat dayTitle:m.timestamp] key:key message:nil day:r.day];
            [rows addObject:dr];
            lastDay = r.day;
        }
        [rows addObject:r];
    }
    return rows;
}

/* Takes the snapshot from TGLChats and updates the table without moving what the user is looking at. */
- (void)applyMessages
{
    TGLChats *c = [TGLChats sharedChats];
    BOOL hadRows = [_rows count] > 0;
    BOOL stick = !hadRows || _forceBottom || [self nearBottom];
    NSString *oldLast = hadRows ? [(TGLChatRow *)[_rows lastObject] key] : nil, *anchorKey = nil;
    CGFloat anchorY = 0;
    NSArray *newRows;
    _needsApply = NO;

    if (!stick) {
        NSArray *vis = [_table indexPathsForVisibleRows];
        if ([vis count] > 0) {
            NSIndexPath *ip = [vis objectAtIndex:0];
            if ((NSUInteger)ip.row < [_rows count]) {
                anchorKey = [(TGLChatRow *)[_rows objectAtIndex:ip.row] key];
                anchorY = [_table rectForRowAtIndexPath:ip].origin.y - _table.contentOffset.y;
            }
        }
    }
    newRows = [self rowsForMessages:c.messages];
    _rows = newRows;
    _table.tableHeaderView = (c.historyLoaded && !c.historyComplete) ? _headerView : [[UIView alloc] initWithFrame:CGRectMake(0, 0, 1, 8)];
    [_table reloadData];

    if (stick) {
        BOOL appended = hadRows && ![[(TGLChatRow *)[_rows lastObject] key] isEqualToString:oldLast];
        [self scrollToBottomAnimated:appended && _visible];
    } else if (anchorKey) {
        NSUInteger i;
        for (i = 0; i < [_rows count]; i++) {
            if ([[(TGLChatRow *)[_rows objectAtIndex:i] key] isEqualToString:anchorKey]) {
                CGFloat y = [_table rectForRowAtIndexPath:[NSIndexPath indexPathForRow:(NSInteger)i inSection:0]].origin.y - anchorY;
                y = MIN(MAX(y, 0), MAX(0, _table.contentSize.height - _table.bounds.size.height));
                _table.contentOffset = CGPointMake(0, y);
                break;
            }
        }
    }
    _forceBottom = NO;
    [self updateSpinners];
    [self maybeMarkRead];
    [self loadOlderIfNeeded];
    if (_jumpID) [self continueJump];
}

- (void)loadOlderIfNeeded
{
    TGLChats *c = [TGLChats sharedChats];
    __weak TGLConversationViewController *weakSelf = self;
    BOOL first;
    NSUInteger countBefore;
    if (c.openPeer != _peer || _loadingOlder || _loadFailed || !_laidOut) return;
    first = !c.historyLoaded;
    if (!first && (c.historyComplete || _table.contentOffset.y > 240)) return;
    _loadingOlder = YES;
    [self updateSpinners];
    countBefore = [c.messages count];
    [c loadOlderWithCompletion:^(NSError *error) {
        TGLConversationViewController *s = weakSelf;
        TGLChats *cc = [TGLChats sharedChats];
        if (!s) return;
        s->_loadingOlder = NO;
        s->_loadFailed = (error != nil && [error code] != TGLClientErrorInterrupted);
        /* a page that adds nothing without reaching the beginning: stop asking until the connection changes */
        if (!error && cc.openPeer == s->_peer && cc.historyLoaded && !cc.historyComplete && [cc.messages count] == countBefore)
            s->_loadFailed = YES;
        [s updateSpinners];
        if (!error) [s loadOlderIfNeeded];
    }];
}

/* Marks the chat read while it is on screen and the app is active. */
- (void)maybeMarkRead
{
    TGLChats *c = [TGLChats sharedChats];
    TGLDialog *d;
    int32_t newest = 0;
    NSInteger i;
    BOOL unread;
    if (!_visible || c.openPeer != _peer || !c.historyLoaded) return;
    if ([[UIApplication sharedApplication] applicationState] != UIApplicationStateActive) return;
    for (i = (NSInteger)[_rows count] - 1; i >= 0; i--) {
        TGLMessage *m = [(TGLChatRow *)[_rows objectAtIndex:i] message];
        if (m && !m.outgoing && m.messageID > 0) { newest = m.messageID; break; }
    }
    d = [self dialog];
    unread = (d && (d.unread > 0 || d.unreadMark)) || newest > _readMark;
    if (!unread) return;
    if (newest > _readMark) _readMark = newest;
    [c markRead];
}

/* ---- table ---- */

- (NSInteger)tableView:(UITableView *)tv numberOfRowsInSection:(NSInteger)s { return (NSInteger)[_rows count]; }

- (CGFloat)tableView:(UITableView *)tv heightForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLChatRow *r;
    if ((NSUInteger)ip.row >= [_rows count]) return 0;
    r = [_rows objectAtIndex:ip.row];
    [r layoutForWidth:[self rowWidthForTable:tv]];
    return r.height;
}

- (UITableViewCell *)tableView:(UITableView *)tv cellForRowAtIndexPath:(NSIndexPath *)ip
{
    TGLChatCell *cell = [tv dequeueReusableCellWithIdentifier:kChatCell];
    if (!cell) cell = [[TGLChatCell alloc] initWithStyle:UITableViewCellStyleDefault reuseIdentifier:kChatCell];
    if ((NSUInteger)ip.row < [_rows count]) {
        TGLChatRow *r = [_rows objectAtIndex:ip.row];
        [cell setRow:r width:[self rowWidthForTable:tv]];
        cell.chatView.flash = _flashKey != nil && [r.key isEqualToString:_flashKey];
        [cell setSelecting:_selecting && r.kind == TGLRowMessage && r.message.messageID > 0
                  selected:_selecting && r.message.messageID > 0 && [_selected containsObject:[NSNumber numberWithInt:r.message.messageID]]];
    }
    return cell;
}

- (void)scrollViewDidScroll:(UIScrollView *)sv { if (_laidOut) [self loadOlderIfNeeded]; }

- (void)scrollViewWillBeginDragging:(UIScrollView *)sv { [[UIMenuController sharedMenuController] setMenuVisible:NO animated:NO]; }

/* ---- gestures ---- */

- (TGLChatRow *)rowAtPoint:(CGPoint)p cell:(TGLChatCell **)cellOut
{
    NSIndexPath *ip = [_table indexPathForRowAtPoint:p];
    if (!ip || (NSUInteger)ip.row >= [_rows count]) return nil;
    if (cellOut) *cellOut = (TGLChatCell *)[_table cellForRowAtIndexPath:ip];
    return [_rows objectAtIndex:ip.row];
}

- (void)tableTapped:(UITapGestureRecognizer *)g
{
    TGLChatCell *cell = nil;
    TGLChatRow *row = [self rowAtPoint:[g locationInView:_table] cell:&cell];
    if (_selecting) {
        if (row && row.kind == TGLRowMessage && row.message.messageID > 0) [self toggleSelection:row.message.messageID];
        return;
    }
    if (row && cell && row.kind == TGLRowMessage) {
        CGPoint p = [g locationInView:cell.chatView];
        TGLMessage *m = row.message;
        if (row.showSender && m.fromID > 0 && CGRectContainsPoint(CGRectInset(row.nameRect, -4, -4), p)) {       /* a member's name */
            [_bar.textView resignFirstResponder];
            [self openProfileOfPeer:[TGLPeer peerWithType:TGLPeerTypeUser peerID:m.fromID]];
            return;
        }
        if (m.replyToID > 0 && !CGRectIsEmpty(row.quoteRect) && CGRectContainsPoint(CGRectInset(row.quoteRect, -4, -4), p)) {
            [self jumpToMessageID:m.replyToID state:m.replyState];            /* the quote: scroll to the original */
            return;
        }
        if (m.sendState == TGLSendStateFailed &&
            (CGRectContainsPoint(CGRectInset(row.bubbleRect, -8, -4), p) || CGRectContainsPoint(CGRectInset(row.failedRect, -10, -10), p))) {
            [self showFailedSheetForMessage:m];
            return;
        }
        if (row.hasVoice && CGRectContainsPoint(CGRectInset(row.voiceRect, -6, -4), p)) {
            if (m.sendState == TGLSendStatePending) [[TGLChats sharedChats] discardMessage:m];       /* the cross: cancel the upload */
            else [[TGLVoicePlayer sharedPlayer] toggleMessage:m peer:_peer];
            return;
        }
        if (row.hasSticker && CGRectContainsPoint(row.photoRect, p)) {
            /* A sticker only tells what it is: the emoji and, when the server named the set, the set. No set browsing, no picker (yet). */
            UIAlertView *a;
            NSString *title = [m.stickerAlt length] ? [NSString stringWithFormat:@"%@ %@", m.stickerAlt, NSLocalizedString(@"msg.sticker", nil)]
                                                    : NSLocalizedString(@"msg.sticker", nil);
            NSString *msg = [m.stickerSet length] ? [NSString stringWithFormat:NSLocalizedString(@"sticker.set", nil), m.stickerSet]
                                                  : NSLocalizedString(@"sticker.unknown_set", nil);
            [_bar.textView resignFirstResponder];
            a = [[UIAlertView alloc] initWithTitle:title message:msg delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
            [a show];
            return;
        }
        if (row.hasVideo && CGRectContainsPoint(row.photoRect, p)) {
            [_bar.textView resignFirstResponder];
            [[TGLVideoPlayer sharedPlayer] tapMessage:m peer:_peer presenter:self];
            return;
        }
        if (row.hasPhoto && CGRectContainsPoint(row.photoRect, p)) {
            if (m.photoPending) {                                 /* still going out: the cross on the picture cancels the upload */
                if (m.sendState == TGLSendStatePending) [[TGLChats sharedChats] discardMessage:m];
            } else if ([cell.chatView photoCanRetry]) {
                [cell.chatView retryPhoto];
            } else {
                [_bar.textView resignFirstResponder];
                [self presentViewController:[[TGLPhotoViewerController alloc] initWithMessage:m peer:_peer] animated:YES completion:nil];
            }
            return;
        }
        {
            NSURL *u = [row URLAtPoint:p];
            if (u && [[u absoluteString] length] <= 1000) { [self showLinkSheet:u]; return; }
        }
    }
    [_bar.textView resignFirstResponder];
}

- (void)longPressed:(UILongPressGestureRecognizer *)g
{
    TGLChatCell *cell = nil;
    TGLChatRow *row;
    TGLMessage *m;
    UIMenuController *mc = [UIMenuController sharedMenuController];
    CGPoint p;
    unsigned mask = 0;
    NSString *text;
    if (g.state != UIGestureRecognizerStateBegan || _selecting) return;
    row = [self rowAtPoint:[g locationInView:_table] cell:&cell];
    if (!row || !cell || row.kind != TGLRowMessage) return;
    p = [g locationInView:cell.chatView];
    if (!CGRectContainsPoint(row.bubbleRect, p)) return;
    m = row.message;
    text = (m.hasPhoto || m.hasVideo) ? m.caption : m.displayText;
    if (m.canCopy && [text length]) mask |= TGLMenuCopy;
    if (m.messageID > 0 && m.sendState == TGLSendStateNone && !m.service) {      /* actions need a message the server knows */
        if (m.canReply) mask |= TGLMenuReply;
        if (m.canForward) mask |= TGLMenuForward;
        if (m.canEdit) mask |= TGLMenuEdit;
        if (m.canDeleteForMe || m.canDeleteForAll) mask |= TGLMenuDelete;
        mask |= TGLMenuMore;
    }
    if (mask == 0) return;
    cell.chatView.menuText = (mask & TGLMenuCopy) ? text : nil;
    cell.chatView.menuMask = mask;
    cell.chatView.menuMessageID = m.messageID;
    cell.chatView.menuTarget = self;
    [cell.chatView becomeFirstResponder];
    [mc setTargetRect:row.bubbleRect inView:cell.chatView];
    [mc setMenuVisible:YES animated:YES];
}

- (CGFloat)rowWidthForTable:(UITableView *)tv
{
    return tv.bounds.size.width - (_selecting ? [TGLChatCell selectionGutter] : 0);
}

/* ---- actions: menu ---- */

- (void)chatCellView:(TGLChatCellView *)view menuAction:(TGLChatMenuAction)action messageID:(int32_t)messageID
{
    TGLMessage *m = [[TGLChats sharedChats] messageWithID:messageID];       /* by id: what the row shows now does not matter */
    NSArray *ids = [NSArray arrayWithObject:[NSNumber numberWithInt:messageID]];
    if (!m || [TGLChats sharedChats].openPeer != _peer) return;
    switch (action) {
    case TGLChatMenuReply:   [self beginReply:m]; break;
    case TGLChatMenuForward: [self beginForward:ids]; break;
    case TGLChatMenuEdit:    [self beginEdit:m]; break;
    case TGLChatMenuDelete:  [self askDelete:ids]; break;
    case TGLChatMenuMore:    [self enterSelectionWith:messageID]; break;
    }
}

- (void)alertText:(NSString *)text
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:text delegate:nil
                                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
    [a show];
}

- (void)alertError:(NSError *)error
{
    if (!error || [TGLErrorText isHandledGlobally:error] || [error code] == TGLClientErrorInterrupted) return;
    [self alertText:[TGLErrorText messageForError:error]];
}

/* The things that depend on a message being there and allowed: edit mode, the selection. */
- (void)revalidateActions
{
    TGLChats *c = [TGLChats sharedChats];
    if (c.openPeer != _peer) return;
    if (_replyToID && c.historyLoaded && ![c messageWithID:_replyToID]) [self endReply];     /* the original was deleted: a plain message then */
    if (_editMessageID && c.historyLoaded) {
        TGLMessage *m = [c messageWithID:_editMessageID];
        if (!m || !m.canEdit) {                                  /* deleted elsewhere, or the time ran out: leave quietly */
            [self endEdit];
            [self alertText:NSLocalizedString(@"chat.edit.gone", nil)];
        }
    }
    if (_selecting) {
        NSUInteger i = [_selected count];
        while (i-- > 0)
            if (![c messageWithID:[[_selected objectAtIndex:i] intValue]]) [_selected removeObjectAtIndex:i];
        [self updateSelectionUI];
    }
}

/* ---- actions: profile ---- */

- (void)makeTappable:(UIView *)v
{
    UITapGestureRecognizer *t = [[UITapGestureRecognizer alloc] initWithTarget:self action:@selector(titleTapped)];
    v.userInteractionEnabled = YES;
    [v addGestureRecognizer:t];
    v.accessibilityHint = NSLocalizedString(@"a11y.profile.open", nil);
}

- (void)titleTapped { [self openProfileOfPeer:_peer]; }

- (void)openProfileOfPeer:(TGLPeer *)peer
{
    if (_selecting || self.navigationController.topViewController != self || !peer) return;
    [_bar.textView resignFirstResponder];
    [self.navigationController pushViewController:[[TGLProfileViewController alloc] initWithPeer:peer] animated:YES];
}

/* ---- replies ---- */

#define TGL_JUMP_PAGES 8                                          /* older pages loaded at most for one jump (about 320 messages) */

/* The panel above the field: the sender and one line of the message the next message answers. The keyboard opens: the user types now. */
- (void)beginReply:(TGLMessage *)m
{
    NSString *name;
    if (!m.canReply || m.messageID <= 0 || _selecting || _editBusy) return;
    if (_editMessageID) [self endEdit];
    name = m.outgoing ? NSLocalizedString(@"chat.you", nil) : ([m.fromName length] ? m.fromName : NSLocalizedString(@"chat.someone", nil));
    _replyToID = m.messageID;
    _replyName = [name copy];
    _replyText = [m.displayText copy];                              /* "Photo" + caption, "Voice message", the text... */
    if ([_replyText length] > 200) _replyText = [_replyText substringToIndex:[_replyText rangeOfComposedCharacterSequencesForRange:NSMakeRange(0, 200)].length];
    [_bar setReplyName:_replyName text:_replyText];
    [_bar textChanged];
    [self relayoutBarAnimated];
    [_bar.textView becomeFirstResponder];
}

- (void)endReply
{
    if (!_replyToID) return;
    _replyToID = 0;
    _replyName = nil;
    _replyText = nil;
    [_bar setReplyName:nil text:nil];
    [self relayoutBarAnimated];
}

- (void)cancelReplyTapped { [self endReply]; }

/* A tap on a quote. The original is scrolled to the middle and highlighted for a moment; when it is older than what is loaded, older
 * pages are loaded (at most TGL_JUMP_PAGES), then the screen says it is too far back. A deleted original does nothing. */
- (void)jumpToMessageID:(int32_t)mid state:(NSInteger)state
{
    if (_selecting || state == 2) return;
    [_bar.textView resignFirstResponder];
    _jumpID = mid;
    _jumpPages = 0;
    [self continueJump];
}

- (void)continueJump
{
    TGLChats *c = [TGLChats sharedChats];
    NSUInteger i, n = [_rows count];
    __weak TGLConversationViewController *weakSelf = self;
    if (!_jumpID) return;
    if (c.openPeer != _peer || !_laidOut) { _jumpID = 0; return; }
    for (i = 0; i < n; i++)
        if ([(TGLChatRow *)[_rows objectAtIndex:i] message].messageID == _jumpID) break;
    if (i < n) {
        _jumpID = 0;
        _flashKey = [[(TGLChatRow *)[_rows objectAtIndex:i] key] copy];
        [_table scrollToRowAtIndexPath:[NSIndexPath indexPathForRow:(NSInteger)i inSection:0] atScrollPosition:UITableViewScrollPositionMiddle animated:YES];
        [self refreshFlash];
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(endFlash) object:nil];
        [self performSelector:@selector(endFlash) withObject:nil afterDelay:1.6];
        return;
    }
    if (_loadingOlder) return;                                      /* the page in flight calls this again when it arrives */
    if (!c.historyLoaded || c.historyComplete || _jumpPages >= TGL_JUMP_PAGES || _loadFailed) {
        _jumpID = 0;
        [self showHint:NSLocalizedString(@"chat.reply.far", nil)];
        return;
    }
    _jumpPages++;
    _loadingOlder = YES;
    [self updateSpinners];
    [c loadOlderWithCompletion:^(NSError *error) {
        TGLConversationViewController *s = weakSelf;
        if (!s) return;
        s->_loadingOlder = NO;
        s->_loadFailed = (error != nil && [error code] != TGLClientErrorInterrupted);
        [s updateSpinners];
        if (error) s->_jumpID = 0;
        else [s continueJump];
    }];
}

- (void)refreshFlash
{
    for (UITableViewCell *cell in [_table visibleCells])
        if ([cell isKindOfClass:[TGLChatCell class]]) {
            TGLChatCellView *v = [(TGLChatCell *)cell chatView];
            v.flash = _flashKey != nil && [v.row.key isEqualToString:_flashKey];
        }
}

- (void)endFlash
{
    _flashKey = nil;
    [self refreshFlash];
}

/* ---- actions: edit ---- */

- (void)beginEdit:(TGLMessage *)m
{
    if (!m.canEdit || _selecting) return;
    if (m.hasEntities) {                                          /* the store keeps no formatting: say so before dropping it */
        UIAlertView *a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"chat.edit.format.title", nil)
                                                    message:NSLocalizedString(@"chat.edit.format.body", nil) delegate:self
                                          cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                                          otherButtonTitles:NSLocalizedString(@"chat.menu.edit", nil), nil];
        a.tag = kAlertFormatting;
        _pendingEditID = m.messageID;
        [a show];
        return;
    }
    [self startEdit:m];
}

- (void)startEdit:(TGLMessage *)m
{
    NSString *orig = (m.hasPhoto || m.hasVideo) ? m.caption : m.displayText;
    if (!orig) orig = @"";
    [self endReply];                                                      /* one panel above the field: an edit replaces a reply */
    if (_editMessageID == 0) _savedDraft = [_bar.textView.text copy];     /* what was being typed comes back afterwards */
    _editMessageID = m.messageID;
    _editOriginal = [orig copy];
    _bar.textView.text = orig;
    _bar.editText = [[orig stringByReplacingOccurrencesOfString:@"\n" withString:@" "] copy];
    [_bar textChanged];
    [self relayoutBarAnimated];
    [_bar.textView becomeFirstResponder];
}

- (void)endEdit
{
    if (!_editMessageID) return;
    _editMessageID = 0;
    _editOriginal = nil;
    _editBusy = NO;
    _bar.editText = nil;
    _bar.textView.text = _savedDraft ? _savedDraft : @"";
    _savedDraft = nil;
    [_bar textChanged];
    [self relayoutBarAnimated];
}

- (void)cancelEditTapped { if (!_editBusy) [self endEdit]; }

- (void)confirmEdit
{
    TGLChats *c = [TGLChats sharedChats];
    NSString *t = [_bar.textView.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    TGLMessage *m;
    int32_t mid = _editMessageID;
    __weak TGLConversationViewController *weak = self;
    if (_editBusy || [t length] == 0) return;
    m = [c messageWithID:mid];
    if (!m || !m.canEdit || c.openPeer != _peer) {
        [self endEdit];
        [self alertText:NSLocalizedString(@"chat.edit.gone", nil)];
        return;
    }
    if ([t isEqualToString:[_editOriginal stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]]) {
        [self endEdit];                                           /* nothing changed: nothing to send */
        return;
    }
    _editBusy = YES;
    _bar.sendButton.enabled = NO;
    [c editMessageID:mid inPeer:_peer text:t completion:^(NSError *error) {
        TGLConversationViewController *s = weak;
        if (!s) return;
        s->_editBusy = NO;
        if (error) {
            [s->_bar textChanged];
            [s alertError:error];                                 /* the text stays in the composer: the user can fix or cancel */
        } else if (s->_editMessageID == mid) {
            [s endEdit];
        }
    }];
}

/* ---- actions: delete ---- */

- (NSArray *)liveMessagesForIDs:(NSArray *)ids
{
    NSMutableArray *out = [NSMutableArray arrayWithCapacity:[ids count]];
    for (NSNumber *n in ids) {
        TGLMessage *m = [[TGLChats sharedChats] messageWithID:[n intValue]];
        if (!m) return nil;                                       /* one is gone: the request would be about a different set */
        [out addObject:m];
    }
    return out;
}

- (void)askDelete:(NSArray *)ids
{
    NSArray *msgs = [self liveMessagesForIDs:ids];
    BOOL allMe = YES, allAll = YES, allOnly = YES;
    NSMutableArray *choices = [NSMutableArray array];
    UIActionSheet *sheet;
    if ([msgs count] == 0 || _actionBusy) return;
    for (TGLMessage *m in msgs) {
        allMe = allMe && m.canDeleteForMe;
        allAll = allAll && m.canDeleteForAll;
        allOnly = allOnly && m.deleteForAllOnly;
    }
    if (allOnly) { if (allAll) [choices addObject:[NSNumber numberWithBool:YES]]; }     /* channel or supergroup: one choice */
    else {
        if (allAll) [choices addObject:[NSNumber numberWithBool:YES]];
        if (allMe) [choices addObject:[NSNumber numberWithBool:NO]];
    }
    if ([choices count] == 0) {
        [self alertText:NSLocalizedString(@"error.delete_forbidden", nil)];
        return;
    }
    _pendingIDs = [ids copy];
    _deleteChoices = choices;
    sheet = [[UIActionSheet alloc] initWithTitle:[ids count] > 1 ? [TGLPlural stringForKey:@"chat.delete.count" count:(NSInteger)[ids count]] : nil
                                        delegate:self cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                          destructiveButtonTitle:[[choices objectAtIndex:0] boolValue] ? NSLocalizedString(@"chat.delete.everyone", nil) : NSLocalizedString(@"chat.delete.me", nil)
                               otherButtonTitles:[choices count] > 1 ? NSLocalizedString(@"chat.delete.me", nil) : nil, nil];
    sheet.tag = kSheetDelete;
    [sheet showInView:self.view];
}

- (void)performDelete:(NSArray *)ids everyone:(BOOL)everyone
{
    TGLChats *c = [TGLChats sharedChats];
    __weak TGLConversationViewController *weak = self;
    if (_actionBusy || c.openPeer != _peer) return;
    _actionBusy = YES;
    [self showBusy:YES];
    [c deleteMessageIDs:ids inPeer:_peer forEveryone:everyone completion:^(NSError *error) {
        TGLConversationViewController *s = weak;
        if (!s) return;
        s->_actionBusy = NO;
        [s showBusy:NO];
        if (error) [s alertError:error];
        else if (s->_selecting) [s exitSelection];
    }];
}

- (void)showBusy:(BOOL)busy
{
    if (busy) {
        UIActivityIndicatorView *sp = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleWhite];
        [sp startAnimating];
        self.navigationItem.rightBarButtonItem = [[UIBarButtonItem alloc] initWithCustomView:sp];
    } else if (!_selecting) {
        _hadTitle = NO;                                            /* puts the avatar back */
        [self updateHeader];
    } else {
        self.navigationItem.rightBarButtonItem = nil;
    }
}

/* ---- actions: forward ---- */

- (void)beginForward:(NSArray *)ids
{
    NSArray *msgs = [self liveMessagesForIDs:ids];
    __weak TGLConversationViewController *weak = self;
    TGLForwardPickerViewController *pick;
    UINavigationController *nav;
    if ([msgs count] == 0 || _actionBusy || _picker) return;
    for (TGLMessage *m in msgs) {
        if (!m.canForward) {
            [self alertText:NSLocalizedString(@"error.forward_restricted", nil)];
            return;
        }
    }
    _pendingIDs = [ids copy];
    pick = [[TGLForwardPickerViewController alloc] initWithHandler:^(TGLPeer *to) { [weak confirmForwardTo:to]; }
                                                            cancel:^{ [weak dismissPicker]; }];
    nav = [[UINavigationController alloc] initWithRootViewController:pick];
    _picker = nav;
    [_bar.textView resignFirstResponder];
    [self presentViewController:nav animated:YES completion:nil];
}

- (void)dismissPicker
{
    if (_picker) [self dismissViewControllerAnimated:YES completion:nil];
    _picker = nil;
}

- (NSString *)titleForPeer:(TGLPeer *)peer
{
    TGLChats *c = [TGLChats sharedChats];
    TGLDialog *d = [c dialogForPeer:peer];
    if (d) return d.title;
    if (peer.type == TGLPeerTypeUser && peer.peerID == [[[TGLClient sharedClient] loginInfo] userID]) return NSLocalizedString(@"chat.saved", nil);
    for (TGLContact *k in c.contacts) if ([k.peer isEqual:peer]) return k.displayName;
    return NSLocalizedString(@"chat.unknown", nil);
}

/* The confirmation names the chat. The picker stays up under it, so "Cancel" returns to the list. */
- (void)confirmForwardTo:(TGLPeer *)to
{
    NSUInteger n = [_pendingIDs count];
    NSString *name = [self titleForPeer:to];
    NSString *msg = [NSString stringWithFormat:[TGLPlural formatForKey:@"chat.forward.count" count:(NSInteger)n], (long)n, name];
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"chat.menu.forward", nil) message:msg delegate:self
                                      cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                                      otherButtonTitles:NSLocalizedString(@"chat.menu.forward", nil), nil];
    a.tag = kAlertForward;
    _pendingTarget = to;
    [a show];
}

/* One request, never repeated by us: if the answer is lost the error says so and the user decides. */
- (void)performForwardTo:(TGLPeer *)to
{
    TGLChats *c = [TGLChats sharedChats];
    NSArray *ids = _pendingIDs;
    TGLPeer *from = _peer;
    __weak TGLConversationViewController *weak = self;
    if (_actionBusy || !to || c.openPeer != _peer || [ids count] == 0) return;
    _actionBusy = YES;
    [self showBusy:YES];
    [c forwardMessageIDs:ids fromPeer:from toPeer:to completion:^(NSError *error) {
        TGLConversationViewController *s = weak;
        UIViewController *root;
        if (!s) return;
        s->_actionBusy = NO;
        [s showBusy:NO];
        if (error) { [s alertError:error]; return; }
        if (s->_selecting) [s exitSelection];
        root = [[[UIApplication sharedApplication] keyWindow] rootViewController];
        if ([root isKindOfClass:[TGLRootViewController class]]) [(TGLRootViewController *)root openChat:to];      /* then open it */
    }];
}

/* ---- selection mode ---- */

- (void)enterSelectionWith:(int32_t)messageID
{
    if (_selecting) return;
    if (_editMessageID) [self endEdit];
    _selecting = YES;
    _selected = [NSMutableArray arrayWithObject:[NSNumber numberWithInt:messageID]];
    [_bar.textView resignFirstResponder];
    _bar.hidden = YES;
    _selToolbar.hidden = NO;
    self.navigationItem.hidesBackButton = YES;
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                style:UIBarButtonItemStyleBordered target:self action:@selector(exitSelection)];
    self.navigationItem.rightBarButtonItem = nil;
    [self updateSelectionUI];
    [self layoutBarAndTable];
    [_table reloadData];
}

- (void)exitSelection
{
    if (!_selecting) return;
    _selecting = NO;
    _selected = nil;
    _bar.hidden = NO;
    _selToolbar.hidden = YES;
    self.navigationItem.hidesBackButton = NO;
    self.navigationItem.leftBarButtonItem = nil;
    _hadTitle = NO;
    [self updateHeader];                                           /* title and avatar come back */
    [self layoutBarAndTable];
    [_table reloadData];
}

- (void)toggleSelection:(int32_t)messageID
{
    NSNumber *n = [NSNumber numberWithInt:messageID];
    NSUInteger i;
    if ([_selected containsObject:n]) {
        [_selected removeObject:n];
    } else {
        if ([_selected count] >= TGL_SELECT_MAX) {
            [self alertText:NSLocalizedString(@"chat.select.limit", nil)];
            return;
        }
        [_selected addObject:n];
    }
    [self updateSelectionUI];
    for (i = 0; i < [_rows count]; i++) {                          /* only the rows of that message are redrawn */
        TGLChatRow *r = [_rows objectAtIndex:i];
        if (r.kind == TGLRowMessage && r.message.messageID == messageID) {
            TGLChatCell *cell = (TGLChatCell *)[_table cellForRowAtIndexPath:[NSIndexPath indexPathForRow:(NSInteger)i inSection:0]];
            [cell setSelecting:YES selected:[_selected containsObject:n]];
        }
    }
}

- (void)updateSelectionUI
{
    NSUInteger n = [_selected count];
    BOOL canDelete = n > 0, canForward = n > 0;
    NSArray *msgs = [self liveMessagesForIDs:_selected];
    for (TGLMessage *m in msgs) {
        canDelete = canDelete && (m.canDeleteForMe || m.canDeleteForAll);
        canForward = canForward && m.canForward;
    }
    if (!msgs) canDelete = canForward = NO;
    _selDelete.enabled = canDelete && !_actionBusy;
    _selForward.enabled = canForward && !_actionBusy;
    self.navigationItem.titleView = [TGLTheme titleViewWithTitle:[TGLPlural stringForKey:@"chat.selected.count" count:(NSInteger)n] subtitle:nil];
}

- (void)selectionDeleteTapped { [self askDelete:[_selected copy]]; }
- (void)selectionForwardTapped { [self beginForward:[_selected copy]]; }

/* ---- alerts ---- */

- (void)alertView:(UIAlertView *)alert clickedButtonAtIndex:(NSInteger)index
{
    if (index == [alert cancelButtonIndex]) return;
    if (alert.tag == kAlertFormatting) {
        TGLMessage *m = [[TGLChats sharedChats] messageWithID:_pendingEditID];
        if (m && m.canEdit) [self startEdit:m];
    } else if (alert.tag == kAlertForward) {
        TGLPeer *to = _pendingTarget;
        if (_picker) [self dismissViewControllerAnimated:YES completion:nil];
        _picker = nil;
        [self performForwardTo:to];
    }
}

/* ---- action sheets ---- */

- (void)showFailedSheetForMessage:(TGLMessage *)m
{
    NSString *why = [[TGLChats sharedChats] failureReasonForMessage:m];       /* the server's reason, when it gave one */
    UIActionSheet *s = [[UIActionSheet alloc] initWithTitle:why ? why : NSLocalizedString(@"chat.failed.title", nil) delegate:self
                                          cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                                     destructiveButtonTitle:NSLocalizedString(@"chat.delete", nil)
                                          otherButtonTitles:NSLocalizedString(@"chat.retry", nil), nil];
    _sheetMessage = m;
    s.tag = kSheetFailed;
    [s showInView:self.view];
}

- (void)showLinkSheet:(NSURL *)url
{
    UIActionSheet *s = [[UIActionSheet alloc] initWithTitle:[url absoluteString] delegate:self
                                          cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil) destructiveButtonTitle:nil
                                          otherButtonTitles:NSLocalizedString(@"chat.link.open", nil), nil];
    _sheetURL = url;
    s.tag = kSheetLink;
    [s showInView:self.view];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    if (sheet.tag == kSheetAttach) {
        _pendingSource = (index != [sheet cancelButtonIndex] && (NSUInteger)index < [_attachChoices count])
                       ? [[_attachChoices objectAtIndex:index] integerValue] : -1;
        if (_pendingSource < 0) { _photoBusy = NO; [self updateAttach]; }
        return;
    }
    if (index == [sheet cancelButtonIndex]) return;
    if (sheet.tag == kSheetDelete) {
        NSInteger k = index == [sheet destructiveButtonIndex] ? 0 : 1;
        if ((NSUInteger)k < [_deleteChoices count]) [self performDelete:_pendingIDs everyone:[[_deleteChoices objectAtIndex:k] boolValue]];
        return;
    }
    if (sheet.tag == kSheetFailed && _sheetMessage) {
        if (index == [sheet destructiveButtonIndex]) [[TGLChats sharedChats] discardMessage:_sheetMessage];
        else [[TGLChats sharedChats] retryMessage:_sheetMessage];
    } else if (sheet.tag == kSheetLink && _sheetURL) {
        NSString *scheme = [[_sheetURL scheme] lowercaseString];
        if ([scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"]) [[UIApplication sharedApplication] openURL:_sheetURL];
    }
}

- (void)actionSheet:(UIActionSheet *)sheet didDismissWithButtonIndex:(NSInteger)index
{
    _sheetMessage = nil;
    _sheetURL = nil;
    if (sheet.tag == kSheetAttach && _pendingSource >= 0) {          /* the sheet is gone: now the picker can come up */
        NSInteger src = _pendingSource;
        _pendingSource = -1;
        [self presentPickerForSource:(UIImagePickerControllerSourceType)src];
    }
}

/* ---- photos: attach, pick, prepare, preview, send ---- */

static BOOL TGLIsPad(void) { return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad; }

- (BOOL)canAttachPhotos
{
    return [UIImagePickerController isSourceTypeAvailable:UIImagePickerControllerSourceTypeCamera] ||
           [UIImagePickerController isSourceTypeAvailable:UIImagePickerControllerSourceTypePhotoLibrary];
}

/* The paperclip is there only where sending is allowed (the bar itself hides it for a read-only chat, editing and recording) and
 * while no other photo step is in progress. */
- (void)updateAttach
{
    _bar.attachEnabled = [self canAttachPhotos] && !_photoBusy;
}

- (void)attachTapped
{
    TGLVoiceRecorder *r = [TGLVoiceRecorder sharedRecorder];
    UIActionSheet *s;
    NSMutableArray *choices = [NSMutableArray array];
    if (!_visible || _editMessageID || _selecting || _photoBusy || _micDown || r.busy || _bar.blockedText || [TGLChats sharedChats].openPeer != _peer) return;
    s = [[UIActionSheet alloc] initWithTitle:nil delegate:self cancelButtonTitle:nil destructiveButtonTitle:nil otherButtonTitles:nil];
    if ([UIImagePickerController isSourceTypeAvailable:UIImagePickerControllerSourceTypeCamera]) {          /* what the device lacks is not offered */
        [s addButtonWithTitle:NSLocalizedString(@"chat.photo.take", nil)];
        [choices addObject:[NSNumber numberWithInteger:UIImagePickerControllerSourceTypeCamera]];
    }
    if ([UIImagePickerController isSourceTypeAvailable:UIImagePickerControllerSourceTypePhotoLibrary]) {
        [s addButtonWithTitle:NSLocalizedString(@"chat.photo.library", nil)];
        [choices addObject:[NSNumber numberWithInteger:UIImagePickerControllerSourceTypePhotoLibrary]];
    }
    if ([choices count] == 0) return;
    s.cancelButtonIndex = [s addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    s.tag = kSheetAttach;
    _attachChoices = choices;
    _pendingSource = -1;
    _photoBusy = YES;
    [self updateAttach];
    [_bar.textView resignFirstResponder];
    if (TGLIsPad()) [s showFromRect:_bar.attachButton.frame inView:_bar animated:YES];
    else [s showInView:self.view];
}

- (void)presentPickerForSource:(UIImagePickerControllerSourceType)src
{
    UIImagePickerController *p;
    BOOL camera = src == UIImagePickerControllerSourceTypeCamera;
    if ([TGLChats sharedChats].openPeer != _peer || [TGLVoiceRecorder sharedRecorder].busy || ![UIImagePickerController isSourceTypeAvailable:src]) {
        _photoBusy = NO;
        [self updateAttach];
        return;
    }
    if (camera ? ![TGLPhotoPrep cameraAllowed] : ![TGLPhotoPrep libraryAllowed]) {       /* denied: say where to switch it on */
        _photoBusy = NO;
        [self updateAttach];
        [self alertText:camera ? NSLocalizedString(@"chat.photo.denied.camera", nil) : NSLocalizedString(@"chat.photo.denied.library", nil)];
        return;
    }
    [[TGLVoicePlayer sharedPlayer] stop];
    p = [[UIImagePickerController alloc] init];
    p.sourceType = src;
    p.mediaTypes = [NSArray arrayWithObject:@"public.image"];                /* pictures only. A photo taken here is NOT saved to the camera roll. */
    p.allowsEditing = NO;
    p.delegate = self;
    _photoPicker = p;
    if (TGLIsPad() && !camera) {
        _popover = [[UIPopoverController alloc] initWithContentViewController:p];
        _popover.delegate = self;
        [_popover presentPopoverFromRect:_bar.attachButton.frame inView:_bar permittedArrowDirections:UIPopoverArrowDirectionDown animated:YES];
    } else {
        [self presentViewController:p animated:YES completion:nil];
    }
}

- (void)closePhotoPicker
{
    if (_popover) {
        [_popover setDelegate:nil];
        [_popover dismissPopoverAnimated:YES];
        _popover = nil;
    } else if (_photoPicker && self.presentedViewController == _photoPicker) {
        [self dismissViewControllerAnimated:YES completion:nil];
    }
    _photoPicker.delegate = nil;
    _photoPicker = nil;
}

- (void)imagePickerControllerDidCancel:(UIImagePickerController *)picker
{
    [self closePhotoPicker];
    _photoBusy = NO;
    [self updateAttach];
}

- (void)popoverControllerDidDismissPopover:(UIPopoverController *)pc
{
    _popover = nil;                                                   /* tapped outside: nothing was chosen */
    _photoPicker.delegate = nil;
    _photoPicker = nil;
    _photoBusy = NO;
    [self updateAttach];
}

- (void)imagePickerController:(UIImagePickerController *)picker didFinishPickingMediaWithInfo:(NSDictionary *)info
{
    BOOL camera = picker.sourceType == UIImagePickerControllerSourceTypeCamera;
    NSURL *url = [info objectForKey:UIImagePickerControllerReferenceURL];
    UIImage *img = [info objectForKey:UIImagePickerControllerOriginalImage];
    NSUInteger token = ++_photoToken;
    __weak TGLConversationViewController *weak = self;
    TGLPhotoPrepCompletion done = ^(NSMutableData *jpeg, CGSize size, NSInteger err) {
        TGLConversationViewController *s = weak;
        if (!s || s->_photoToken != token) {                         /* abandoned meanwhile (logout, server switch): nothing leaves */
            if ([jpeg length]) memset([jpeg mutableBytes], 0, [jpeg length]);
            return;
        }
        [s photoPrepared:jpeg error:err tries:0];
    };
    [self closePhotoPicker];
    [self showBusy:YES];
    if (camera || !url) [TGLPhotoPrep prepareFromImage:img completion:done];        /* drawn down on a worker and released */
    else [TGLPhotoPrep prepareFromAssetURL:url fallbackImage:img completion:done];     /* read as encoded bytes, decoded at the target size */
}

- (void)photoPrepared:(NSMutableData *)jpeg error:(NSInteger)err tries:(int)tries
{
    TGLPhotoPreviewViewController *pv;
    if (self.presentedViewController && tries < 8) {                  /* the picker is still sliding away */
        NSMutableData *keep = jpeg;
        NSUInteger token = _photoToken;
        __weak TGLConversationViewController *weak = self;
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.25 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            TGLConversationViewController *s = weak;
            if (s && s->_photoToken == token) [s photoPrepared:keep error:err tries:tries + 1];
            else if ([keep length]) memset([keep mutableBytes], 0, [keep length]);
        });
        return;
    }
    [self showBusy:NO];
    if (self.presentedViewController) {                               /* something else is on screen and stays: the picture is dropped, not forced */
        if ([jpeg length]) memset([jpeg mutableBytes], 0, [jpeg length]);
        jpeg = nil;
    }
    if (!jpeg || [TGLChats sharedChats].openPeer != _peer || _closed) {
        if ([jpeg length]) memset([jpeg mutableBytes], 0, [jpeg length]);
        _photoBusy = NO;
        [self updateAttach];
        if (!jpeg && _visible) [self alertText:err == TGLPhotoPrepErrorProportions ? NSLocalizedString(@"chat.photo.proportions", nil) : NSLocalizedString(@"chat.photo.unreadable", nil)];
        return;
    }
    pv = [[TGLPhotoPreviewViewController alloc] initWithJPEG:jpeg];
    pv.delegate = self;
    _preview = pv;
    _photoNav = [[UINavigationController alloc] initWithRootViewController:pv];
    if (TGLIsPad()) _photoNav.modalPresentationStyle = UIModalPresentationFormSheet;
    [self presentViewController:_photoNav animated:YES completion:nil];
}

- (void)endPhotoPreviewAnimated:(BOOL)animated
{
    if (_photoNav && self.presentedViewController == _photoNav) [self dismissViewControllerAnimated:animated completion:nil];
    _photoNav = nil;
    _preview.delegate = nil;
    _preview = nil;
    _photoBusy = NO;
    [self updateAttach];
}

- (void)photoPreviewDidCancel:(TGLPhotoPreviewViewController *)preview
{
    [self endPhotoPreviewAnimated:YES];
}

- (void)photoPreview:(TGLPhotoPreviewViewController *)preview didConfirmJPEG:(NSMutableData *)jpeg caption:(NSString *)caption
{
    TGLChats *c = [TGLChats sharedChats];
    TGLDialog *d = [self dialog];
    BOOL ok = c.openPeer == _peer && !_closed && !(d && !d.canWrite);
    [self endPhotoPreviewAnimated:YES];
    if (ok) {
        _forceBottom = YES;
        [c sendPhotoJPEG:jpeg caption:caption replyTo:_replyToID];    /* wiped there once the core has its copy */
        [self endReply];
    } else {
        if ([jpeg length]) memset([jpeg mutableBytes], 0, [jpeg length]);
        [self alertText:NSLocalizedString(@"chat.readonly", nil)];
    }
}

/* Logout, a server switch or anything that makes the picture's destination meaningless: nothing stays on screen or in memory. */
- (void)abortPhotoFlowNotification:(NSNotification *)n
{
    _photoToken++;
    [_popover setDelegate:nil];
    [_popover dismissPopoverAnimated:NO];
    _popover = nil;
    _photoPicker.delegate = nil;
    if (_photoPicker && self.presentedViewController == _photoPicker) [self dismissViewControllerAnimated:NO completion:nil];
    _photoPicker = nil;
    [_preview discard];
    if (_photoNav && self.presentedViewController == _photoNav) [self dismissViewControllerAnimated:NO completion:nil];
    _photoNav = nil;
    _preview.delegate = nil;
    _preview = nil;
    _photoBusy = NO;
    [self updateAttach];
}

- (void)didRotateFromInterfaceOrientation:(UIInterfaceOrientation)from
{
    [super didRotateFromInterfaceOrientation:from];
    if (_popover && _photoPicker)
        [_popover presentPopoverFromRect:_bar.attachButton.frame inView:_bar permittedArrowDirections:UIPopoverArrowDirectionDown animated:NO];
}

@end
