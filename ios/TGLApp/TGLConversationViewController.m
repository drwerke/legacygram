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
#import "TGLChatGroupExtras.h"
#import "TGLStickerPanel.h"
#import "TGLSplitViewController.h"
#include "tgl_layout.h"
#import "TGLChatViews.h"
#import "TGLChatsExtras.h"
#import "TGLClient.h"
#import "TGLFormat.h"
#import "TGLImages.h"
#import "TGLPhotoPrep.h"
#import "TGLWallpaper.h"
#import "TGLPhotoPreviewViewController.h"
#import "TGLErrorText.h"
#import "TGLForwardPickerViewController.h"
#import "TGLFileFlow.h"
#import "TGLAlbumViewControllers.h"
#import "TGLOnceButton.h"
#import "TGLPhotoViewerController.h"
#import "TGLProfileViewController.h"
#import "TGLRootViewController.h"
#import "TGLTheme.h"
#import "TGLVoicePlayer.h"
#import "TGLVideoPlayer.h"
#import "TGLGifPlayer.h"
#import "TGLGifView.h"
#import "TGLSecretMedia.h"
#import "TGLImageFile.h"
#import "TGLFileOpener.h"
#import "TGLVoiceRecorder.h"
#import "TGLRoundRecorder.h"
#import "TGLSendFiles.h"
#import "TGLSched.h"
#include "tgl_chats.h"
#import "TGLVideoPreviewViewController.h"
#import "TGLCalls.h"
#import "TGLShared.h"
#import "TGLSeenViewController.h"
#import "TGLMore.h"
#import "TGLPinBar.h"
#import "TGLChatSearchBar.h"
#import <QuartzCore/QuartzCore.h>
#import "TGLLinks.h"
#import "TGLPollUI.h"
#import "TGLReactionBar.h"
#import "TGLRich.h"
#import "TGLBots.h"
#import "TGLThreadFlow.h"

/* Message actions: the menu on a long press (Copy, Forward, Edit, Delete, More...), editing in the composer, delete and forward,
 * and the selection mode. Every action names its messages by server id and chat, never by row, and checks them again against the
 * live list when it runs: the list may have changed under an open menu, sheet or picker. */
static const NSInteger kAttachFile = 100;          /* not a UIImagePickerControllerSourceType */
static const NSInteger kAttachAlbum = 101;
static const NSInteger kAttachPoll = 102;

@interface TGLConversationViewController () <TGLSchedHost, TGLChatCellMenuTarget, UIAlertViewDelegate, TGLMicButtonDelegate, TGLVoiceRecorderDelegate,
                                              UIImagePickerControllerDelegate, UINavigationControllerDelegate, UIPopoverControllerDelegate,
                                              TGLPhotoPreviewDelegate, TGLStickerPanelDelegate,
                                              TGLRoundRecorderDelegate, TGLVideoPreviewDelegate>
@end

enum { kSheetFailed = 1, kSheetLink = 2, kSheetDelete = 3, kSheetAttach = 4, kSheetPin = 5 };
enum { kAlertFormatting = 1, kAlertForward = 2, kAlertInfo = 3, kAlertAddStickers = 4 };
#define TGL_SELECT_MAX 100
static NSString *const kChatCell = @"chat";

@implementation TGLConversationViewController {
    TGLPeer *_peer;
    UITableView *_table;
    TGLInputBar *_bar;
    TGLChatGroupExtras *_groupExtras;             /* groups and channels only */
    TGLStickerPanel *_stickers;                   /* nil while closed: everything it holds goes with it */
    TGLBotsController *_bots;                     /* bot keyboard, START, commands, buttons */
    CGFloat _kbHeight[2];                         /* the last keyboard height seen, portrait and landscape */
    TGLStickerSet *_addSet;                       /* offered by the alert */
    UIActivityIndicatorView *_centerSpinner, *_headerSpinner;
    UILabel *_emptyLabel;
    UIView *_headerView, *_footerView;
    NSArray *_rows;
    CGFloat _layoutWidth, _kbOverlap;
    BOOL _resolving;
    BOOL _laidOut, _needsApply, _visible, _loadingOlder, _loadFailed, _forceBottom, _rotNearBottom;
    int32_t _readMark;
    TGLMessage *_sheetMessage;
    NSURL *_sheetURL;
    NSString *_lastTitle, *_lastSubtitle;
    BOOL _hadTitle, _closed, _spinnerArmed;
    UIBarButtonItem *_avatarItem;            /* title bar, right: the picture (opens the profile) */
    UIBarButtonItem *_callItem, *_videoItem; /* and the call buttons next to it, only where a call is possible */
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
    NSString *_draftShown;                        /* the draft as this screen last put it in the field (or saved it) */
    int32_t _draftReply, _draftReplyShown;        /* _draftReply: its reply waits for the message to be loaded */
    TGLPinBar *_pinBar;
    TGLSchedFlow *_sched;                         /* scheduled messages (TGLSched.h) */
    NSUInteger _pinIndex;                         /* which pinned message the strip shows, 0 = newest */
    int32_t _pinNewest, _pinPending;              /* _pinPending: waiting for the "notify members" answer */
    TGLChatSearchBar *_chatSearch;                /* not nil while searching in this chat */
    NSString *_searchText;
    NSArray *_searchShown;                        /* the results the strip was last updated from */
    NSUInteger _searchIndex;                      /* 0 = the newest result */
    UIButton *_latestButton;                      /* while the history shown is a window into the past */
    BOOL _jumpAsked, _loadingNewer, _wasDetached;
    NSString *_replyName, *_replyText, *_flashKey;
    /* voice recording */
    NSTimer *_recTimer;
    TGLOnceButton *_onceButton;                  /* view once, shown while recording; its value is read when the recording ends */
    BOOL _onceUnderFinger;
    BOOL _micDown, _recStarted, _recQuiet;       /* _recQuiet: the end of this recording needs no hint (slide, system, leaving) */
    BOOL _micPending, _roundRec;                  /* a press that may still be a tap; the recording under way is a round video */
    TGLRoundOverlay *_roundOverlay;
    TGLVideoPreviewViewController *_videoPreview;
    UILabel *_hintLabel;
    /* sending a photo: state that must survive the view being unloaded (nothing here is a view of the bar or the table) */
    BOOL _photoBusy;                              /* a sheet, picker, preparation or preview is up: no second one, no recording */
    NSArray *_attachChoices;                      /* UIImagePickerControllerSourceType of the buttons of the attach sheet, or kAttachFile */
    BOOL _pickAsFile;                             /* the library picker was opened to send an original as a file */
    NSInteger _pendingSource;                     /* chosen in the sheet, presented when the sheet is gone (-1 = none) */
    UIImagePickerController *_photoPicker;
    UIPopoverController *_popover;                /* iPad: the library picker */
    UINavigationController *_photoNav;            /* the preview screen */
    TGLPhotoPreviewViewController *_preview;
    NSUInteger _photoToken;                       /* a preparation that finishes after the flow was abandoned is dropped */
    /* iPad: what closeChat has to take down, where a sheet points, and what stays in place across a rotation */
    UIActionSheet *_openSheet;
    TGLReactionBar *_reactionBar;
    NSMutableSet *_revealed;                /* stable keys of the messages whose spoilers were uncovered */
    UIAlertView *_openAlert;                      /* only those whose delegate is this screen */
    CGRect _sheetAnchor;
    NSString *_rotKey;
    CGFloat _rotY;
    TGLThreadFlow *_thread;                 /* not nil: this screen shows a discussion (TGLThreadFlow.h) */
    /* the chat was closed in the store by a screen above: it is being opened again under the rows already shown */
    BOOL _resuming, _resumeJumped;
    int32_t _resumeAnchor;                  /* a message that was on screen; 0: the newest were */
    int _resumeTries, _threadJumps;
}

- (id)initWithPeer:(TGLPeer *)peer
{
    return [self initWithPeer:peer thread:nil];
}

- (id)initWithThreadOfPeer:(TGLPeer *)peer messageID:(int32_t)messageID
{
    /* the group is not known yet: a peer of its own, equal to nothing that is open */
    return [self initWithPeer:[TGLPeer peerWithType:TGLPeerTypeNone peerID:0]
                       thread:[[TGLThreadFlow alloc] initWithPeer:peer messageID:messageID]];
}

- (id)initWithPeer:(TGLPeer *)peer thread:(TGLThreadFlow *)thread
{
    self = [super initWithNibName:nil bundle:nil];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        __weak TGLConversationViewController *weakSelf = self;
        _peer = peer;
        _thread = thread;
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
        [nc addObserver:self selector:@selector(wallpaperChanged) name:TGLWallpaperDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(dialogsChanged) name:TGLChatsDialogsDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(dialogsChanged) name:TGLChatsOpenInfoDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(connectionChanged) name:TGLClientConnectionDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(appBecameActive) name:UIApplicationDidBecomeActiveNotification object:nil];
        [nc addObserver:self selector:@selector(extrasChanged) name:TGLMoreDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(saveDraft) name:UIApplicationDidEnterBackgroundNotification object:nil];
        _draftShown = @"";
        [nc addObserver:self selector:@selector(voiceFailed:) name:TGLVoicePlayerFailedNotification object:nil];
        [nc addObserver:self selector:@selector(showMessageNotification:) name:TGLShowMessageNotification object:nil];
        [nc addObserver:self selector:@selector(searchNotification:) name:TGLSearchInChatNotification object:nil];
        [nc addObserver:self selector:@selector(voiceFailed:) name:TGLVideoPlayerFailedNotification object:nil];
        [nc addObserver:self selector:@selector(voiceFailed:) name:TGLImageFileFailedNotification object:nil];
        [nc addObserver:self selector:@selector(voiceFailed:) name:TGLFileOpenerFailedNotification object:nil];
        [nc addObserver:self selector:@selector(voiceFailed:) name:TGLGifFailedNotification object:nil];
        if (_thread) {
            _spinnerArmed = YES;                                /* the tap must be felt at once */
            TGLThreadFind(_thread.postPeer, _thread.postID, ^(TGLThreadState *state, NSError *error) {
                [weakSelf threadFound:state error:error];
            });
        } else {
            [[TGLChats sharedChats] openPeer:peer completion:^(NSError *error) { [weakSelf firstPageDone:error]; }];
            [[TGLMore shared] loadPins];
        }
    }
    return self;
}

- (void)firstPageDone:(NSError *)error
{
    _loadingOlder = NO;
    _loadFailed = (error != nil && [error code] != TGLClientErrorInterrupted);
    [self updateSpinners];
}

/* ---- thread mode ---- */

- (BOOL)threadMode { return _thread != nil; }

- (BOOL)showsChatOfPeer:(TGLPeer *)peer { return !_thread && [_peer isEqual:peer]; }

- (void)threadFound:(TGLThreadState *)state error:(NSError *)error
{
    __weak TGLConversationViewController *weakSelf = self;
    if (_closed) return;
    if (!state) {
        if (error && [error code] != TGLClientErrorInterrupted && ![TGLErrorText isHandledGlobally:error])
            [self alertText:[error code] == TGL_ERR_ARG ? NSLocalizedString(@"thread.error", nil) : [TGLErrorText messageForError:error]];
        [self performSelector:@selector(leaveFailedThread) withObject:nil afterDelay:0.45];   /* never pop during the push */
        return;
    }
    _thread.state = state;
    _peer = [state newGroupPeer];
    if ([self isViewLoaded]) {
        [self attachBots];
        [self restoreThreadDraft];
        if (!self.view.window) return;          /* another tab is in front, with its own chat: opened when this one shows */
    }
    [[TGLChats sharedChats] openThread:state peer:_peer completion:^(NSError *e) {
        [weakSelf firstPageDone:e];
        [weakSelf loadOlderIfNeeded];
    }];
    [self updateHeader];
}

- (void)leaveFailedThread
{
    if (self.navigationController.topViewController == self) [self.navigationController popViewControllerAnimated:YES];
}

- (void)attachBots
{
    if (_bots) return;
    _bots = [[TGLBotsController alloc] initWithOwner:self peer:_peer];
    [_bots attachToView:self.view bar:_bar];
}

- (void)restoreThreadDraft
{
    if ([_bar.textView.text length] || ![[_thread draft] length]) return;
    _bar.textView.text = [_thread draft];
    [_bar textChanged];
    [self relayoutBarAnimated];
}

- (void)threadTappedInMessage:(TGLMessage *)m
{
    if (_selecting) { [self toggleSelection:m.messageID]; return; }
    if (_thread || m.messageID <= 0 || self.navigationController.topViewController != self) return;   /* no second push */
    [_bar.textView resignFirstResponder];
    [self.navigationController pushViewController:[[TGLConversationViewController alloc] initWithThreadOfPeer:_peer messageID:m.messageID]
                                         animated:YES];
}

/* ---- the chat again after a screen above used the store ---- */

/* The store has one open chat. The rows stay as they are until the store has what they were showing, so there is no empty flash
 * and the scroll position holds (applyMessages anchors on the first visible row). */
- (void)resumeIfDisplaced
{
    TGLChats *c = [TGLChats sharedChats];
    __weak TGLConversationViewController *weakSelf = self;
    void (^done)(NSError *);
    if (_closed || c.openPeer == _peer || (_thread && !_thread.state)) return;
    _resuming = [_rows count] > 0;
    _resumeJumped = NO;
    _resumeTries = 0;
    _resumeAnchor = 0;
    if (_resuming && ![self nearBottom])
        for (NSIndexPath *ip in [_table indexPathsForVisibleRows]) {
            TGLChatRow *r = (NSUInteger)ip.row < [_rows count] ? [_rows objectAtIndex:ip.row] : nil;
            if (r.kind == TGLRowMessage && r.message.messageID > 0) { _resumeAnchor = r.message.messageID; break; }
        }
    [self endSearch];
    _loadingOlder = YES;
    _loadingNewer = NO;
    _loadFailed = NO;
    _readMark = 0;
    done = ^(NSError *error) { [weakSelf resumeStep:error]; };
    [c closePeer];                                             /* also leaves a discussion in the same group */
    if (_thread) {
        [c openThread:_thread.state peer:_peer completion:done];
    } else {
        [c openPeer:_peer completion:done];
        [[TGLMore shared] loadPins];
    }
}

- (BOOL)resumeReady
{
    TGLChats *c = [TGLChats sharedChats];
    return c.historyLoaded && (!_resumeAnchor || [c messageWithID:_resumeAnchor]);
}

/* The newest messages the store remembers may not reach back to what was on screen: a page or two more, else the window around it. */
- (void)resumeStep:(NSError *)error
{
    TGLChats *c = [TGLChats sharedChats];
    __weak TGLConversationViewController *weakSelf = self;
    if (c.openPeer != _peer) return;
    if (_resuming && !error && c.historyLoaded && ![self resumeReady]) {
        if (!c.historyComplete && _resumeTries < 2) {
            _resumeTries++;
            [c loadOlderWithCompletion:^(NSError *e) { [weakSelf resumeStep:e]; }];
            return;
        }
        if (!_thread && !_resumeJumped) {
            _resumeJumped = YES;
            [[TGLMore shared] jumpToMessage:_resumeAnchor completion:^(NSError *e) { [weakSelf resumeStep:e]; }];
            return;
        }
    }
    _loadingOlder = NO;
    _loadFailed = (error != nil && [error code] != TGLClientErrorInterrupted);
    _resumeAnchor = 0;                                         /* whatever arrives now is shown */
    if (_resuming && c.historyLoaded) {
        _resuming = NO;
        [self messagesChanged];
    }
    [self updateSpinners];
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
    TGLWallpaperView *wall = [[TGLWallpaperView alloc] initWithFrame:v.bounds wallpaperID:nil];       /* behind the table: it never scrolls */
    v.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    wall.autoresizingMask = v.autoresizingMask;
    [v addSubview:wall];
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

    _pinBar = [[TGLPinBar alloc] initWithFrame:CGRectMake(0, 0, b.size.width, TGL_PIN_BAR_HEIGHT)];
    _pinBar.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    _pinBar.hidden = YES;
    [_pinBar addTarget:self action:@selector(pinBarTapped) forControlEvents:UIControlEventTouchUpInside];
    [_pinBar.closeButton addTarget:self action:@selector(pinBarClosed) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_pinBar];

    _latestButton = [UIButton buttonWithType:UIButtonTypeCustom];
    [_latestButton setTitle:@"\u2193" forState:UIControlStateNormal];
    [_latestButton setTitleColor:[TGLTheme accentColor] forState:UIControlStateNormal];
    _latestButton.titleLabel.font = [UIFont boldSystemFontOfSize:24];
    _latestButton.backgroundColor = [UIColor colorWithWhite:1 alpha:0.92];
    _latestButton.layer.cornerRadius = 22;
    _latestButton.layer.borderWidth = 1;
    _latestButton.layer.borderColor = [UIColor colorWithWhite:0.7 alpha:1].CGColor;
    _latestButton.accessibilityLabel = NSLocalizedString(@"search.latest", nil);
    _latestButton.hidden = YES;
    [_latestButton addTarget:self action:@selector(latestTapped) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_latestButton];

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
    _bar.micRecordsVideo = [self videoMode];
    [_bar.attachButton addTarget:self action:@selector(attachTapped) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_bar];
    if (!_thread) _sched = [[TGLSchedFlow alloc] initWithController:self peer:_peer bar:_bar];     /* no scheduling in a discussion */
    if (_bots) [_bots attachToView:self.view bar:_bar];
    else if (!_thread || _thread.state) [self attachBots];
    [_bar.stickerButton addTarget:self action:@selector(stickerTapped) forControlEvents:UIControlEventTouchUpInside];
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
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.react", nil) action:@selector(tglReact:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.reactions", nil) action:@selector(tglReactions:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"poll.menu.retract", nil) action:@selector(tglRetract:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"poll.menu.stop", nil) action:@selector(tglStopPoll:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.reply", nil) action:@selector(tglReply:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.open", nil) action:@selector(tglOpen:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"gif.save", nil) action:@selector(tglSaveGif:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"gif.remove", nil) action:@selector(tglRemoveGif:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.pin", nil) action:@selector(tglPin:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.unpin", nil) action:@selector(tglUnpin:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.forward", nil) action:@selector(tglForward:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.edit", nil) action:@selector(tglEdit:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.delete", nil) action:@selector(tglDelete:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.seen", nil) action:@selector(tglSeen:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.listened", nil) action:@selector(tglListened:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.readat", nil) action:@selector(tglReadAt:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"chat.menu.more", nil) action:@selector(tglMore:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"format.bold", nil) action:@selector(tglBold:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"format.italic", nil) action:@selector(tglItalic:)],
        [[UIMenuItem alloc] initWithTitle:NSLocalizedString(@"format.code", nil) action:@selector(tglCode:)], nil];

    _centerSpinner = [[UIActivityIndicatorView alloc] initWithActivityIndicatorStyle:UIActivityIndicatorViewStyleGray];
    _centerSpinner.autoresizingMask = UIViewAutoresizingFlexibleLeftMargin | UIViewAutoresizingFlexibleRightMargin |
                                      UIViewAutoresizingFlexibleTopMargin | UIViewAutoresizingFlexibleBottomMargin;
    [self.view addSubview:_centerSpinner];
    _emptyLabel = [[TGLBackdropLabel alloc] initWithFrame:CGRectZero];
    _emptyLabel.text = NSLocalizedString(@"chat.empty", nil);
    _emptyLabel.hidden = YES;
    [self.view addSubview:_emptyLabel];

    _hadTitle = NO;
    _draftShown = @""; _draftReplyShown = 0;
    [self applyDraft];
    if (_thread) [self restoreThreadDraft];
    [self updateHeader];
    [self updateSpinners];
    [self tintSpinners];
    /* A remembered chat appears within a few milliseconds without any network: the spinner must not flash before it. */
    if (!_spinnerArmed) [self performSelector:@selector(armSpinner) withObject:nil afterDelay:0.4];
}

- (void)tintSpinners
{
    UIColor *c = [TGLWallpaper isDark] ? [UIColor whiteColor] : [UIColor grayColor];
    _centerSpinner.color = c;
    _headerSpinner.color = c;
}

- (void)wallpaperChanged
{
    [self tintSpinners];
    [_table reloadData];                            /* the date pills follow the background */
}

- (void)armSpinner
{
    _spinnerArmed = YES;
    [self updateSpinners];
}

- (void)viewDidUnload
{
    [self saveDraft];                               /* the field goes away with the view */
    _avatarView = nil;
    _selToolbar = nil; _selDelete = nil; _selForward = nil;
    [_stickers close];
    _stickers = nil;
    [self endSearch];
    _pinBar = nil; _latestButton = nil;
    _table = nil; _bar = nil; _centerSpinner = nil; _headerSpinner = nil; _emptyLabel = nil; _headerView = nil; _footerView = nil;
    _laidOut = NO;
    _needsApply = YES;
    _hadTitle = NO;
    _resuming = NO;
    _rows = [NSArray array];
    [super viewDidUnload];
}

- (void)didReceiveMemoryWarning
{
    [super didReceiveMemoryWarning];
    for (TGLChatRow *r in _rows) [r discardLayout];
    if (!_visible) [self closeStickers];            /* on screen the panel only drops its pictures itself */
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
    [self resumeIfDisplaced];
    [self updateHeader];
}

- (void)viewDidAppear:(BOOL)animated
{
    [super viewDidAppear:animated];
    [_sched refresh];
    _visible = YES;
    if (_thread) TGLThreadSetVisible(YES);
    [self maybeMarkRead];
    [self gifSettle];
    /* "last seen 5 minutes ago" ages: refresh the subtitle once a minute while the chat is on screen. */
    [_statusTimer invalidate];
    _statusTimer = [NSTimer scheduledTimerWithTimeInterval:60 target:self selector:@selector(statusTick) userInfo:nil repeats:YES];
}

- (void)statusTick { [self updateHeader]; }

- (void)viewWillDisappear:(BOOL)animated
{
    [_reactionBar dismiss];
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [super viewWillDisappear:animated];
    _visible = NO;
    if (_thread) TGLThreadSetVisible(NO);
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(gifPick) object:nil];
    [[TGLGifPlayer sharedPlayer] stopForPeer:_peer];
    [self abandonRecording];                                  /* never record while another screen is in front */
    [self closeStickers];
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
    [self endSearch];
    [self saveDraft];
    [[TGLVoicePlayer sharedPlayer] stopForPeer:_peer];
    [[TGLImageFile shared] stopForPeer:_peer];
    [[TGLFileOpener shared] stopForPeer:_peer];
    [[TGLVideoPlayer sharedPlayer] stopForPeer:_peer];       /* leaving the chat stops the voice message (simplest and safest) */
    if (!_closed && c.openPeer == _peer) [c closePeer];
    _closed = YES;                              /* the same chat may be open again when this object is released */
}

/* iPad: the split replaces this screen without popping it, so what a pop does (and what must not outlive the screen: sheets and
 * alerts hold an unretained delegate) happens here. */
- (void)closeChat
{
    [_reactionBar dismiss];
    TGLChats *c = [TGLChats sharedChats];
    if (_closed) return;
    [_sched close];
    if (_thread) TGLThreadSetVisible(NO);
    [self endSearch];
    [self saveDraft];
    [self abandonRecording];
    [self abortPhotoFlowNotification:nil];
    [[UIMenuController sharedMenuController] setMenuVisible:NO animated:NO];
    [_openSheet setDelegate:nil];
    [_openSheet dismissWithClickedButtonIndex:[_openSheet cancelButtonIndex] animated:NO];
    _openSheet = nil;
    [_openAlert setDelegate:nil];
    [_openAlert dismissWithClickedButtonIndex:[_openAlert cancelButtonIndex] animated:NO];
    _openAlert = nil;
    [self closeStickers];
    [_bots close];
    [[TGLGifPlayer sharedPlayer] stopForPeer:_peer];
    [_bar.textView resignFirstResponder];
    _picker = nil;                                             /* a form sheet: the split takes it down */
    [[TGLVoicePlayer sharedPlayer] stopForPeer:_peer];
    [[TGLVideoPlayer sharedPlayer] stopForPeer:_peer];
    if (c.openPeer == _peer) [c closePeer];
    _closed = YES;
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
    CGFloat panelH = _stickers ? [self stickerPanelHeight] : [_bots panelHeight];
    CGFloat bottom = MAX(b.size.height - MAX(_kbOverlap, panelH), barH);
    /* GIF search: the panel takes all there is above the keyboard (the field and at least a row, also in landscape). */
    _stickers.frame = _stickers.searching ? CGRectMake(0, 0, b.size.width, b.size.height - _kbOverlap)
                                          : CGRectMake(0, b.size.height - panelH, b.size.width, panelH);
    if (_stickers.searching) [self performSelector:@selector(raiseSearchingPanel) withObject:nil afterDelay:0];
    CGRect barFrame = CGRectMake(0, bottom - barH, b.size.width, barH);
    CGFloat top = _chatSearch ? TGL_CHAT_SEARCH_HEIGHT : _pinBar && !_pinBar.hidden ? TGL_PIN_BAR_HEIGHT : 0;
    _latestButton.frame = CGRectMake(b.size.width - 52, bottom - barH - 52, 44, 44);
    [self.view bringSubviewToFront:_latestButton];
    [_bots layoutWithBarFrame:barFrame];
    CGRect tableFrame = CGRectMake(0, top, b.size.width, bottom - barH - top);
    CGFloat oldH = _table.frame.size.height;
    [_thread layoutInView:self.view overBar:_selecting ? nil : _bar];
    if (CGRectEqualToRect(barFrame, _bar.frame) && CGRectEqualToRect(tableFrame, _table.frame)) return;
    _bar.frame = barFrame;
    [_thread layoutInView:self.view overBar:_selecting ? nil : _bar];
    [_groupExtras layoutOverBar:_bar];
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

/* After whatever else the layout brought to the front. */
- (void)raiseSearchingPanel
{
    if (_stickers.searching) [self.view bringSubviewToFront:_stickers];
}

- (void)willRotateToInterfaceOrientation:(UIInterfaceOrientation)o duration:(NSTimeInterval)d
{
    [_reactionBar dismiss];
    [super willRotateToInterfaceOrientation:o duration:d];
    [[UIMenuController sharedMenuController] setMenuVisible:NO animated:NO];
    if (_popover) [_popover dismissPopoverAnimated:NO];              /* shown again at the new place after the rotation */
}

/* The width is about to change (a rotation, iPad): rows will get new heights, so remember what is being looked at while the
 * table still has its old layout. */
- (void)viewWillLayoutSubviews
{
    NSArray *vis;
    NSIndexPath *ip;
    [super viewWillLayoutSubviews];
    if (!_laidOut || fabs(self.view.bounds.size.width - _layoutWidth) <= 0.5) return;
    _rotNearBottom = [self nearBottom];
    _rotKey = nil;
    vis = [_table indexPathsForVisibleRows];
    if (_rotNearBottom || [vis count] == 0) return;
    ip = [vis objectAtIndex:0];
    if ((NSUInteger)ip.row >= [_rows count]) return;
    _rotKey = [(TGLChatRow *)[_rows objectAtIndex:ip.row] key];
    _rotY = [_table rectForRowAtIndexPath:ip].origin.y - _table.contentOffset.y;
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
        else if (_rotKey) [self scrollRow:_rotKey toOffset:_rotY];
        _rotKey = nil;
    }
}

- (void)scrollRow:(NSString *)key toOffset:(CGFloat)offset
{
    NSUInteger i;
    for (i = 0; i < [_rows count]; i++) {
        CGFloat y;
        if (![[(TGLChatRow *)[_rows objectAtIndex:i] key] isEqualToString:key]) continue;
        y = [_table rectForRowAtIndexPath:[NSIndexPath indexPathForRow:(NSInteger)i inSection:0]].origin.y - offset;
        _table.contentOffset = CGPointMake(0, MIN(MAX(y, 0), MAX(0, _table.contentSize.height - _table.bounds.size.height)));
        return;
    }
}

/* ---- stickers ---- */

/* As tall as the keyboard of this orientation was last time, else its usual height. */
- (CGFloat)stickerPanelHeight
{
    BOOL land = UIInterfaceOrientationIsLandscape(self.interfaceOrientation);
    CGFloat h = _kbHeight[land ? 1 : 0];
    if (h <= 0) h = TGLIsPad() ? (land ? 352 : 264) : (land ? 162 : 216);
    return MIN(h, floor(self.view.bounds.size.height * 0.65));
}

- (void)stickerTapped
{
    TGLDialog *d;
    if (_stickers) {                              /* back to the keyboard */
        [_bar.textView becomeFirstResponder];
        return;
    }
    d = [self limits];
    if (d && !d.canStickers && !d.canGifs) {
        [self alertText:NSLocalizedString(@"error.stickers_forbidden", nil)];
        return;
    }
    if (_selecting || _editMessageID) return;
    [_bots hidePanel];
    _stickers = [[TGLStickerPanel alloc] initWithFrame:CGRectMake(0, self.view.bounds.size.height, self.view.bounds.size.width,
                                                                  [self stickerPanelHeight])];
    _stickers.delegate = self;
    [_stickers setStickersAllowed:!d || d.canStickers gifsAllowed:!d || d.canGifs peerType:_peer.type peerID:_peer.peerID];
    [self.view addSubview:_stickers];
    _bar.stickerPanelOpen = YES;
    [_bar.textView resignFirstResponder];
    [_stickers open];
    [self relayoutBarAnimated];
}

- (void)closeStickers
{
    if (!_stickers) return;
    [_stickers close];
    [_stickers removeFromSuperview];
    _stickers = nil;
    _bar.stickerPanelOpen = NO;
    [self layoutBarAndTable];
}

- (void)textViewDidBeginEditing:(UITextView *)tv { [self closeStickers]; [_bots systemKeyboardOpens]; }

- (void)stickerPanel:(TGLStickerPanel *)panel didPick:(TGLSticker *)sticker
{
    TGLChats *c = [TGLChats sharedChats];
    __weak TGLConversationViewController *weakSelf = self;
    if (c.openPeer != _peer || _editMessageID || _selecting) return;
    _forceBottom = YES;
    [c sendSticker:sticker.docID replyTo:_replyToID completion:^(NSError *error) {
        if (error) [weakSelf alertText:[TGLErrorText messageForError:error]];
    }];
    [self endReply];
}

- (void)stickerPanel:(TGLStickerPanel *)panel didPickGif:(TGLGif *)gif fromResults:(BOOL)results
{
    __weak TGLConversationViewController *weakSelf = self;
    if ([TGLChats sharedChats].openPeer != _peer || _editMessageID || _selecting) return;
    _forceBottom = YES;
    [TGLGifs send:gif.docID fromResults:results replyTo:_replyToID peerType:_peer.type peerID:_peer.peerID
       completion:^(TGLGifLibrary *lib, NSError *error) {
        if (error) [weakSelf alertText:error.code == TGL_CHATS_ERR_RIGHTS ? NSLocalizedString(@"gif.forbidden", nil)
                                                                          : [TGLErrorText messageForError:error]];
    }];
    [self endReply];
}

- (void)stickerPanelSearchingChanged:(TGLStickerPanel *)panel
{
    if (!panel.searching) [self.view insertSubview:panel aboveSubview:_bar];
    [self relayoutBarAnimated];
}

/* A tap on a received sticker: the name of its set, and a way to add the set when it is not installed. */
- (void)showSetOfSticker:(TGLMessage *)m
{
    __weak TGLConversationViewController *weakSelf = self;
    TGLPeer *peer = _peer;
    NSString *title = [m.stickerAlt length] ? [NSString stringWithFormat:@"%@ %@", m.stickerAlt, NSLocalizedString(@"msg.sticker", nil)]
                                            : NSLocalizedString(@"msg.sticker", nil);
    [_bar.textView resignFirstResponder];
    if (_resolving || m.messageID <= 0) return;
    _resolving = YES;
    [[TGLClient sharedClient] stickerOp:TGLStickerOpResolve setID:0 accessHash:0 messageID:m.messageID peerType:peer.type peerID:peer.peerID
                             completion:^(id result, NSError *error) {
        [weakSelf showStickerSet:[(TGLStickerLibrary *)result resolved] title:title error:error];
    }];
}

- (void)showStickerSet:(TGLStickerSet *)set title:(NSString *)title error:(NSError *)error
{
    UIAlertView *a;
    NSString *msg = set && [set.title length] ? [NSString stringWithFormat:NSLocalizedString(@"sticker.set", nil), set.title]
                                              : NSLocalizedString(@"sticker.unknown_set", nil);
    _resolving = NO;
    if (!_visible || _closed) return;
    if (error && [error code] != TGLClientErrorInterrupted && ![TGLErrorText isHandledGlobally:error]) {
        [self alertText:[TGLErrorText messageForError:error]];
        return;
    }
    _addSet = set && !set.installed ? set : nil;
    a = [[UIAlertView alloc] initWithTitle:title message:msg delegate:self
                         cancelButtonTitle:NSLocalizedString(_addSet ? @"alert.cancel" : @"alert.ok", nil) otherButtonTitles:nil];
    if (_addSet) [a addButtonWithTitle:NSLocalizedString(@"stickers.add", nil)];
    a.tag = kAlertAddStickers;
    _openAlert = a;
    [a show];
}

- (void)installStickerSet:(TGLStickerSet *)set
{
    __weak TGLConversationViewController *weakSelf = self;
    if (!set) return;
    [[TGLClient sharedClient] stickerOp:TGLStickerOpInstall setID:set.setID accessHash:set.accessHash messageID:0 peerType:0 peerID:0
                             completion:^(id result, NSError *error) {
        TGLConversationViewController *s = weakSelf;
        if (!s || !s->_visible) return;
        [s alertText:error ? [TGLErrorText messageForError:error] : NSLocalizedString(@"stickers.added", nil)];
    }];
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
    if (TGLIsPad())                                                    /* a floating or split keyboard moves nothing */
        _kbOverlap = tgl_layout_keyboard_overlap((int)self.view.bounds.size.height, (int)CGRectGetMinY(inView), (int)CGRectGetMaxY(inView));
    if (_kbOverlap >= 100 && !(TGLIsPad() && CGRectGetMaxY(inView) < self.view.bounds.size.height - 1))
        _kbHeight[UIInterfaceOrientationIsLandscape(self.interfaceOrientation) ? 1 : 0] = _kbOverlap;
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
    if (!_editMessageID && !_thread)            /* it would show in the whole group */
        [[TGLMore shared] setTypingAction:[[tv.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] length]
                                              ? TGL_TYPING_TEXT : TGL_TYPING_NONE forPeer:_peer];
    [_bar textChanged];
    [_bots textChanged];
    [self relayoutBarAnimated];
}

- (BOOL)textView:(UITextView *)tv shouldChangeTextInRange:(NSRange)range replacementText:(NSString *)text
{
    return [tv.text length] - range.length + [text length] <= 4096;
}

/* ---- formatting: the selection menu of the text field writes the markers that are read when sending ---- */

- (BOOL)canPerformAction:(SEL)action withSender:(id)sender
{
    if (action == @selector(tglBold:) || action == @selector(tglItalic:) || action == @selector(tglCode:))
        return [_bar.textView isFirstResponder] && _bar.textView.selectedRange.length > 0;
    return [super canPerformAction:action withSender:sender];
}

- (void)tglBold:(id)sender   { [self wrapSelectionWith:@"**"]; }
- (void)tglItalic:(id)sender { [self wrapSelectionWith:@"__"]; }
- (void)tglCode:(id)sender   { [self wrapSelectionWith:@"`"]; }

/* A marker only counts at a word boundary, so the selection is first widened to whole words. */
- (void)wrapSelectionWith:(NSString *)mark
{
    UITextView *tv = _bar.textView;
    NSString *text = tv.text, *inner;
    NSRange r = tv.selectedRange;
    NSCharacterSet *space = [NSCharacterSet whitespaceAndNewlineCharacterSet];
    NSCharacterSet *edge = [NSCharacterSet characterSetWithCharactersInString:@" \n\t\r.,;:!?()[]{}\"'\u00ab\u00bb"];
    NSUInteger a = r.location, b = NSMaxRange(r);
    if (b > [text length]) return;
    while (a < b && [space characterIsMember:[text characterAtIndex:a]]) a++;
    while (b > a && [space characterIsMember:[text characterAtIndex:b - 1]]) b--;
    if (a == b) return;
    while (a > 0 && ![edge characterIsMember:[text characterAtIndex:a - 1]] && ![edge characterIsMember:[text characterAtIndex:a]]) a--;
    while (b < [text length] && ![edge characterIsMember:[text characterAtIndex:b]] && ![edge characterIsMember:[text characterAtIndex:b - 1]]) b++;
    if ([text length] + 2 * [mark length] > 4096) return;
    inner = [NSString stringWithFormat:@"%@%@%@", mark, [text substringWithRange:NSMakeRange(a, b - a)], mark];
    tv.text = [text stringByReplacingCharactersInRange:NSMakeRange(a, b - a) withString:inner];
    tv.selectedRange = NSMakeRange(a + [inner length], 0);
    [_bar textChanged];
    [self relayoutBarAnimated];
}

- (void)sendTapped
{
    NSString *text = _bar.textView.text;
    if (_editMessageID) { [self confirmEdit]; return; }
    if ([[text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]] length] == 0) return;
    _forceBottom = YES;
    [[TGLChats sharedChats] sendText:text replyTo:_replyToID];
    [[TGLMore shared] messageSent];
    _draftShown = @""; _draftReply = _draftReplyShown = 0;
    [self endReply];
    _bar.textView.text = @"";
    [_bar textChanged];
    [_bots textChanged];
    [self relayoutBarAnimated];
}

/* ---- scheduled messages (TGLSchedHost) ---- */

- (int32_t)schedReplyID { return _replyToID; }

- (void)schedSendSilently
{
    [[TGLClient sharedClient] storeLocal:YES work:^int(struct tgl_chats *s) { tgl_chats_next_silent(s); return TGL_OK; } completion:nil];
    [self sendTapped];                                      /* local commands keep their order: this one is the silent one */
}

- (void)schedDidSchedule:(NSString *)text
{
    if (![_bar.textView.text isEqualToString:text]) return;
    [[TGLMore shared] messageSent];
    _draftShown = @""; _draftReply = _draftReplyShown = 0;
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

/* The button records round videos when the user chose it and the device has a camera (chosen with a short tap, remembered). */
- (BOOL)videoMode
{
    return [TGLRoundRecorder cameraCount] > 0 && [[NSUserDefaults standardUserDefaults] boolForKey:@"tglRecordVideo"];
}

- (void)toggleRecordMode
{
    BOOL video = ![self videoMode];
    [[NSUserDefaults standardUserDefaults] setBool:video forKey:@"tglRecordVideo"];
    _bar.micRecordsVideo = video;
    [self showHint:video ? NSLocalizedString(@"chat.video.hint", nil) : NSLocalizedString(@"chat.voice.hint", nil)];
}

/* The press has lasted: it is a recording, not a tap. */
- (void)beginHeldRecording
{
    TGLDialog *d = [self limits];
    if (!_micPending) return;
    _micPending = NO;
    if (!_visible || [TGLChats sharedChats].openPeer != _peer) return;
    _micDown = YES;
    _recQuiet = NO;
    [_onceButton removeFromSuperview];                         /* off for every new recording */
    _onceButton = nil;
    _onceUnderFinger = NO;
    [[TGLVoicePlayer sharedPlayer] stop];                      /* the speaker and the microphone are not used together */
    _roundRec = [self videoMode];
    if (!_roundRec) {
        TGLVoiceRecorder *r = [TGLVoiceRecorder sharedRecorder];
        r.delegate = self;
        if (![r start]) _micDown = NO;
        return;
    }
    if (d && !d.canRound) {
        _micDown = NO;
        [self showHint:NSLocalizedString(@"error.round_forbidden", nil)];
    } else if ([[TGLCalls shared] inCall]) {
        _micDown = NO;
        [self showHint:NSLocalizedString(@"chat.voice.incall", nil)];
    } else {
        [[TGLVideoPlayer sharedPlayer] stop];
        [TGLRoundRecorder sharedRecorder].delegate = self;
        if (![[TGLRoundRecorder sharedRecorder] start]) _micDown = NO;
    }
}

/* Disappearing media goes to a person only: not a group, channel or comments, not Saved Messages, not a bot. */
- (BOOL)canSendOnce
{
    TGLDialog *d = [self dialog];
    return !_thread && _peer.type == TGLPeerTypeUser && d && !d.isSelf && !d.bot;
}

/* While recording one finger holds the microphone: the "1" above it is reached by sliding onto it (or tapped with another). */
- (void)showOnceButton
{
    if (![self canSendOnce]) return;
    _onceButton = [[TGLOnceButton alloc] initWithFrame:CGRectZero];
    _onceButton.toggle = YES;
    [self.view addSubview:_onceButton];
    [self layoutOnceButton];
}

- (void)layoutOnceButton
{
    _onceButton.frame = CGRectMake(self.view.bounds.size.width - 31 - TGL_ONCE_SIDE / 2, CGRectGetMinY(_bar.frame) - TGL_ONCE_SIDE - 20,
                                   TGL_ONCE_SIDE, TGL_ONCE_SIDE);
}

- (BOOL)recorderBusy
{
    return [TGLVoiceRecorder sharedRecorder].busy || [TGLRoundRecorder sharedRecorder].busy;
}

- (void)cancelRecording
{
    if (_roundRec) [[TGLRoundRecorder sharedRecorder] cancelWithReason:TGLVoiceEndCancelled];
    else [[TGLVoiceRecorder sharedRecorder] cancelWithReason:TGLVoiceEndCancelled];
}

- (void)endRecordingUI
{
    [_roundOverlay removeFromSuperview];
    _roundOverlay = nil;
    [_onceButton removeFromSuperview];                         /* kept: the recording that just ended reads it */
    [_recTimer invalidate];
    _recTimer = nil;
    if (_recStarted && !_thread) [[TGLMore shared] setTypingAction:TGL_TYPING_NONE forPeer:_peer];
    _recStarted = NO;
    [_bar setRecording:NO];
}

/* The screen goes away or is replaced: nothing may keep recording. */
- (void)abandonRecording
{
    TGLVoiceRecorder *r = [TGLVoiceRecorder sharedRecorder];
    TGLRoundRecorder *v = [TGLRoundRecorder sharedRecorder];
    _micDown = NO;
    _micPending = NO;
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(beginHeldRecording) object:nil];
    if (r.delegate == self && r.busy) {
        _recQuiet = YES;
        [r cancelWithReason:TGLVoiceEndCancelled];
    }
    if (v.delegate == self && v.busy) {
        _recQuiet = YES;
        [v cancelWithReason:TGLVoiceEndCancelled];
    }
    [self endRecordingUI];
}

- (void)micButtonDidBegin:(TGLMicButton *)button
{
    if (!_visible || _editMessageID || _selecting || _photoBusy || [self recorderBusy] || [TGLChats sharedChats].openPeer != _peer) return;
    _micPending = YES;
    /* Without a camera there is nothing to switch to: record from the first moment, as before. */
    if ([TGLRoundRecorder cameraCount] == 0) [self beginHeldRecording];
    else [self performSelector:@selector(beginHeldRecording) withObject:nil afterDelay:0.22 inModes:[NSArray arrayWithObject:NSRunLoopCommonModes]];
}

- (void)micButton:(TGLMicButton *)button didMoveBy:(CGFloat)dx at:(CGPoint)point
{
    BOOL onOnce;
    if (!_micDown) return;
    /* entering the "1" switches it, leaving it changes nothing */
    onOnce = _onceButton.superview &&
             CGRectContainsPoint(CGRectInset(_onceButton.bounds, -10, -10), [_onceButton convertPoint:point fromView:nil]);
    if (onOnce && !_onceUnderFinger) [_onceButton switchOnce];
    _onceUnderFinger = onOnce;
    [_bar setSlideOffset:dx];
    if (dx < -100 && [self recorderBusy]) {                    /* slid far enough: cancelled, even before the finger is lifted */
        _micDown = NO;
        _recQuiet = YES;
        [self cancelRecording];
    }
}

- (void)micButtonDidEnd:(TGLMicButton *)button systemCancelled:(BOOL)cancelled
{
    if (_micPending) {                                         /* let go at once: a tap switches between voice and video */
        _micPending = NO;
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(beginHeldRecording) object:nil];
        if (!cancelled) [self toggleRecordMode];
        return;
    }
    if (!_micDown) return;
    _micDown = NO;
    if (![self recorderBusy]) return;
    _onceButton.userInteractionEnabled = NO;                   /* what was chosen when the finger left is what goes */
    if (cancelled) {                                           /* the system took the touch (an alert, a call): no recording */
        _recQuiet = YES;
        [self cancelRecording];
    } else if (_roundRec) {
        [[TGLRoundRecorder sharedRecorder] finish];
    } else {
        [[TGLVoiceRecorder sharedRecorder] finish];
    }
}

- (void)recTick
{
    TGLVoiceRecorder *r = [TGLVoiceRecorder sharedRecorder];
    TGLRoundRecorder *v = [TGLRoundRecorder sharedRecorder];
    if (!_recStarted) return;
    if (!_thread) [[TGLMore shared] setTypingAction:_roundRec ? TGL_TYPING_REC_VIDEO : TGL_TYPING_REC_VOICE forPeer:_peer];   /* at most every 5 s */
    if (_roundRec) {
        if (v.delegate != self) return;
        [_bar setRecordingElapsedMs:v.elapsedMs];
        [_roundOverlay setElapsedMs:v.elapsedMs];
        [self layoutOnceButton];
        _roundOverlay.frame = CGRectMake(0, 0, self.view.bounds.size.width, CGRectGetMinY(_bar.frame));
        if ([[TGLCalls shared] inCall]) {
            _micDown = NO;
            [v cancelWithReason:TGLVoiceEndInterrupted];
        } else if (v.limitReached) {                           /* the minute is over: it is sent as it is */
            _micDown = NO;
            [v finish];
        }
        return;
    }
    if (r.delegate != self) return;
    [_bar setRecordingElapsedMs:r.elapsedMs];
    [self layoutOnceButton];
    if (r.limitReached) {                                      /* the 10 minutes are over: it is sent as it is */
        _micDown = NO;
        [r finish];
    }
}

- (void)roundRecorderDidStart:(TGLRoundRecorder *)recorder
{
    _recStarted = YES;
    [[TGLGifPlayer sharedPlayer] stop];
    [_bar setRecording:YES];
    _roundOverlay = [[TGLRoundOverlay alloc] initWithRecorder:recorder];
    _roundOverlay.frame = CGRectMake(0, 0, self.view.bounds.size.width, CGRectGetMinY(_bar.frame));
    [self.view addSubview:_roundOverlay];
    [self showOnceButton];
    [_recTimer invalidate];
    _recTimer = [NSTimer scheduledTimerWithTimeInterval:0.1 target:self selector:@selector(recTick) userInfo:nil repeats:YES];
}

- (void)roundRecorder:(TGLRoundRecorder *)recorder didFinishWithVideo:(TGLOutVideo *)video
{
    TGLChats *c = [TGLChats sharedChats];
    [self endRecordingUI];
    if (c.openPeer == _peer) {
        _forceBottom = YES;
        [c sendVideo:video caption:nil replyTo:_replyToID ttl:_onceButton.ttl];
        [self endReply];
    } else {
        [TGLSendFiles remove:video.path];
    }
}

- (void)roundRecorder:(TGLRoundRecorder *)recorder didEndWithReason:(TGLVoiceRecorderEnd)reason
{
    BOOL quiet = _recQuiet;
    [self endRecordingUI];
    _recQuiet = NO;
    if (!_visible) return;
    switch (reason) {
    case TGLVoiceEndTooShort:    [self showHint:NSLocalizedString(@"chat.video.hint", nil)]; break;
    case TGLVoiceEndCancelled:   if (!quiet) [self showHint:NSLocalizedString(@"chat.video.hint", nil)]; break;
    case TGLVoiceEndInterrupted: [self showHint:NSLocalizedString(@"chat.voice.cancelled", nil)]; break;
    case TGLVoiceEndDenied:      [self alertText:NSLocalizedString(@"chat.video.denied", nil)]; break;
    case TGLVoiceEndNoMicrophone: [self alertText:NSLocalizedString(@"chat.voice.nomic", nil)]; break;
    case TGLVoiceEndFailed:      [self alertText:NSLocalizedString(@"chat.video.fail", nil)]; break;
    default: break;
    }
}

- (void)voiceRecorderDidStart:(TGLVoiceRecorder *)recorder
{
    _recStarted = YES;
    [[TGLGifPlayer sharedPlayer] stop];
    [_bar setRecording:YES];
    [self showOnceButton];
    [_recTimer invalidate];
    _recTimer = [NSTimer scheduledTimerWithTimeInterval:0.1 target:self selector:@selector(recTick) userInfo:nil repeats:YES];
}

- (void)voiceRecorder:(TGLVoiceRecorder *)recorder didFinishWithData:(NSMutableData *)ogg durationMs:(NSInteger)ms waveform:(NSData *)wave
{
    TGLChats *c = [TGLChats sharedChats];
    [self endRecordingUI];
    if (c.openPeer == _peer) {
        _forceBottom = YES;
        [c sendVoiceData:ogg durationMs:ms waveform:wave replyTo:_replyToID ttl:_onceButton.ttl];     /* wiped there */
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

/* The rights that decide what can be sent. A group that may be commented without joining says nothing usable about them. */
- (TGLDialog *)limits
{
    TGLDialog *d = [self dialog];
    return _thread && d && !d.canWrite ? nil : d;
}

- (NSString *)subtitleForDialog:(TGLDialog *)d
{
    switch ([[TGLClient sharedClient] connectionState]) {
    case TGLConnectionStateConnecting: return NSLocalizedString(@"settings.conn.connecting", nil);
    case TGLConnectionStateWaiting:    return NSLocalizedString(@"settings.conn.waiting", nil);
    default: break;
    }
    if (_thread) return [_thread subtitle];
    NSString *busy = [[TGLMore shared] typingTextForPeer:_peer];
    if (busy) return busy;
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
    if (_thread) { [self updateThreadHeader]; return; }
    if (!_hadTitle || ![title isEqualToString:_lastTitle] || (sub != _lastSubtitle && ![sub isEqualToString:_lastSubtitle])) {
        UIImageView *av = nil;
        BOOL newAvatar = !_hadTitle || !_avatarItem || ![title isEqualToString:_lastTitle];   /* "typing..." comes and goes */
        _hadTitle = YES;
        _lastTitle = [title copy];
        _lastSubtitle = [sub copy];
        self.title = title;                                     /* for the back button of pushed screens */
        self.navigationItem.titleView = [TGLTheme titleViewWithTitle:title subtitle:sub];
        [self makeTappable:self.navigationItem.titleView];
        if (d && newAvatar) {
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
    if (_stickers && (blocked || (d && !d.canStickers && !d.canGifs))) [self closeStickers];
    else if (d) [_stickers setStickersAllowed:d.canStickers gifsAllowed:d.canGifs peerType:_peer.type peerID:_peer.peerID];
    if (blocked != _bar.blockedText && ![blocked isEqualToString:_bar.blockedText]) {
        _bar.blockedText = blocked;
        [self layoutBarAndTable];
    }
    [self updateAttach];
    if (!_groupExtras && (_peer.type == TGLPeerTypeGroup || _peer.type == TGLPeerTypeChannel)) {
        __weak TGLConversationViewController *weakSelf = self;
        _groupExtras = [[TGLChatGroupExtras alloc] initWithController:self peer:_peer
                                                                 jump:^(int32_t mid) { [weakSelf jumpToMessageID:mid state:0]; }];
    }
    [_groupExtras updateWithDialog:d];
    [_groupExtras layoutOverBar:_bar];
}

/* A title and the count; no picture, calls or group extras. Tapping the title opens the group. */
- (void)updateThreadHeader
{
    NSString *title, *sub, *blocked;
    TGLDialog *d = [self limits];
    if ([TGLChats sharedChats].openPeer == _peer && [TGLChats sharedChats].openThread) _thread.state = [TGLChats sharedChats].openThread;
    title = [_thread title];
    sub = [self subtitleForDialog:nil];
    if (!_hadTitle || ![title isEqualToString:_lastTitle] || (sub != _lastSubtitle && ![sub isEqualToString:_lastSubtitle])) {
        _hadTitle = YES;
        _lastTitle = [title copy];
        _lastSubtitle = [sub copy];
        self.title = title;
        self.navigationItem.titleView = [TGLTheme titleViewWithTitle:title subtitle:sub];
        if (_thread.state) [self makeTappable:self.navigationItem.titleView];
    }
    blocked = [_thread blockedText];
    if (_stickers && (blocked || (d && !d.canStickers && !d.canGifs))) [self closeStickers];
    else if (d) [_stickers setStickersAllowed:d.canStickers gifsAllowed:d.canGifs peerType:_peer.type peerID:_peer.peerID];
    if (blocked != _bar.blockedText && ![blocked isEqualToString:_bar.blockedText]) {
        _bar.blockedText = blocked;
        [self layoutBarAndTable];
    }
    [_thread layoutInView:self.view overBar:_bar];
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
        [b setImage:[TGLCalls receiverGlyphWithSize:24 color:[UIColor whiteColor]] forState:UIControlStateNormal];
        b.accessibilityLabel = NSLocalizedString(@"a11y.chat.call", nil);
        [b addTarget:self action:@selector(callTapped) forControlEvents:UIControlEventTouchUpInside];
        _callItem = [[UIBarButtonItem alloc] initWithCustomView:b];
        {
            UIButton *vb = [UIButton buttonWithType:UIButtonTypeCustom];
            vb.frame = b.frame;
            [vb setImage:[TGLCalls cameraGlyphWithSize:22 color:[UIColor whiteColor]] forState:UIControlStateNormal];
            vb.accessibilityLabel = NSLocalizedString(@"a11y.chat.videocall", nil);
            [vb addTarget:self action:@selector(videoCallTapped) forControlEvents:UIControlEventTouchUpInside];
            _videoItem = [[UIBarButtonItem alloc] initWithCustomView:vb];
        }
        self.navigationItem.rightBarButtonItems = [NSArray arrayWithObjects:_avatarItem, _callItem, _videoItem, nil];
    } else {
        _callItem = _videoItem = nil;
        self.navigationItem.rightBarButtonItems = _avatarItem ? [NSArray arrayWithObject:_avatarItem] : nil;
    }
}

- (void)callTapped { [[TGLCalls shared] startCallToPeer:_peer]; }
- (void)videoCallTapped { [[TGLCalls shared] startVideoCallToPeer:_peer]; }

- (void)updateSpinners
{
    TGLChats *c = [TGLChats sharedChats];
    BOOL loaded = _resuming || (c.openPeer == _peer && c.historyLoaded);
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

- (void)extrasChanged
{
    if (![self isViewLoaded]) return;
    [self updateHeader];
    [self applyDraft];
    [self updatePinBar];
    [self updateDetached];
    [self updateSearch];
}

/* ---- the window into the past, and back ---- */

- (void)updateDetached
{
    BOOL detached = !_thread && [[TGLMore shared] historyDetached] && [TGLChats sharedChats].openPeer == _peer;
    _latestButton.hidden = !detached || _selecting;
}

- (void)latestTapped
{
    _jumpID = 0;
    _forceBottom = YES;
    [[TGLMore shared] showLatest];
}

- (void)loadNewerIfNeeded
{
    __weak TGLConversationViewController *weakSelf = self;
    if (_loadingNewer || _jumpID || ![[TGLMore shared] historyDetached] || [TGLChats sharedChats].openPeer != _peer) return;
    if (_table.contentSize.height - (_table.contentOffset.y + _table.bounds.size.height) > 240) return;
    _loadingNewer = YES;
    [[TGLMore shared] loadNewerWithCompletion:^(NSError *error) {
        TGLConversationViewController *s = weakSelf;
        if (s) s->_loadingNewer = NO;                            /* a failure is retried by the next scroll */
    }];
}

/* ---- search in this chat ---- */

- (void)searchNotification:(NSNotification *)n
{
    if (_closed || _thread || ![_peer isEqual:[[n userInfo] objectForKey:@"peer"]]) return;
    if (self.presentedViewController) [self dismissViewControllerAnimated:YES completion:nil];
    if (self.navigationController.topViewController != self) [self.navigationController popToViewController:self animated:YES];
    [self beginSearch];
}

- (void)beginSearch
{
    if (_chatSearch || _selecting || ![self isViewLoaded]) return;
    _chatSearch = [[TGLChatSearchBar alloc] initWithFrame:CGRectMake(0, 0, self.view.bounds.size.width, TGL_CHAT_SEARCH_HEIGHT)];
    _chatSearch.autoresizingMask = UIViewAutoresizingFlexibleWidth;
    _chatSearch.searchBar.delegate = self;
    [_chatSearch.olderButton addTarget:self action:@selector(searchOlder) forControlEvents:UIControlEventTouchUpInside];
    [_chatSearch.newerButton addTarget:self action:@selector(searchNewer) forControlEvents:UIControlEventTouchUpInside];
    [self.view addSubview:_chatSearch];
    _chatSearch.olderButton.enabled = _chatSearch.newerButton.enabled = NO;
    [self updatePinBar];
    [self layoutBarAndTable];
    [_chatSearch.searchBar performSelector:@selector(becomeFirstResponder) withObject:nil afterDelay:0.4];
}

- (void)endSearch
{
    if (!_chatSearch) return;
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(runSearch) object:nil];
    [NSObject cancelPreviousPerformRequestsWithTarget:_chatSearch.searchBar];
    [_chatSearch.searchBar resignFirstResponder];
    [_chatSearch removeFromSuperview];
    _chatSearch = nil;
    _searchText = nil;
    _searchShown = nil;
    [[TGLMore shared] clearSearch];
    [self updatePinBar];
    [self layoutBarAndTable];
}

- (void)searchBar:(UISearchBar *)bar textDidChange:(NSString *)text
{
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(runSearch) object:nil];
    [self performSelector:@selector(runSearch) withObject:nil afterDelay:0.7];     /* not one request per key */
}

- (void)searchBarSearchButtonClicked:(UISearchBar *)bar
{
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(runSearch) object:nil];
    [self runSearch];
    [bar resignFirstResponder];
}

- (void)searchBarCancelButtonClicked:(UISearchBar *)bar { [self endSearch]; }

- (void)runSearch
{
    NSString *q = [_chatSearch.searchBar.text stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    __weak TGLConversationViewController *weakSelf = self;
    if (!_chatSearch || [q isEqualToString:_searchText]) return;
    _searchText = [q copy];
    _searchShown = nil;
    _chatSearch.olderButton.enabled = _chatSearch.newerButton.enabled = NO;
    if (![q length]) {
        [[TGLMore shared] clearSearch];
        [_chatSearch setStatus:@""];
        return;
    }
    [_chatSearch setStatus:NSLocalizedString(@"search.searching", nil)];
    [[TGLMore shared] search:q inPeer:_peer completion:^(NSError *error) {
        TGLConversationViewController *s = weakSelf;
        if (!s || !s->_chatSearch) return;
        if (error) {
            s->_searchText = nil;                                 /* asking again is allowed */
            [s->_chatSearch setStatus:[TGLMore searchErrorText:error wait:[[TGLMore shared] searchWait]]];
        } else if (![[[TGLMore shared] searchHits] count]) {
            [s->_chatSearch setStatus:NSLocalizedString(@"search.none", nil)];
        }
    }];
}

/* New results: the newest one is shown at once. An older page only moves the counters. */
- (void)updateSearch
{
    NSArray *hits = [[TGLMore shared] searchHits];
    BOOL first;
    if (!_chatSearch || ![[[TGLMore shared] searchPeer] isEqual:_peer] || hits == _searchShown || ![_searchText length]) return;
    first = [_searchShown count] == 0;
    _searchShown = hits;
    if (![hits count]) return;
    if (first) _searchIndex = 0;
    [self showSearchPosition];
    if (first) [self jumpToMessageID:[(TGLHit *)[hits objectAtIndex:0] messageID] state:0];
}

- (void)showSearchPosition
{
    NSUInteger n = [_searchShown count];
    if (_searchIndex >= n) _searchIndex = n ? n - 1 : 0;
    [_chatSearch setStatus:[NSString stringWithFormat:NSLocalizedString(@"search.position", nil), (long)(_searchIndex + 1),
                                                     (long)MAX([[TGLMore shared] searchTotal], (NSInteger)n)]];
    _chatSearch.olderButton.enabled = _searchIndex + 1 < n || [[TGLMore shared] searchHasMore];
    _chatSearch.newerButton.enabled = _searchIndex > 0;
}

- (void)searchOlder
{
    [_chatSearch.searchBar resignFirstResponder];
    if (_searchIndex + 1 >= [_searchShown count]) {
        if ([[TGLMore shared] searchHasMore]) [[TGLMore shared] searchMoreWithCompletion:nil];
        return;
    }
    _searchIndex++;
    [self showSearchPosition];
    [self jumpToMessageID:[(TGLHit *)[_searchShown objectAtIndex:_searchIndex] messageID] state:0];
    if (_searchIndex + 3 >= [_searchShown count] && [[TGLMore shared] searchHasMore])
        [[TGLMore shared] searchMoreWithCompletion:nil];
}

- (void)searchNewer
{
    [_chatSearch.searchBar resignFirstResponder];
    if (!_searchIndex) return;
    _searchIndex--;
    [self showSearchPosition];
    [self jumpToMessageID:[(TGLHit *)[_searchShown objectAtIndex:_searchIndex] messageID] state:0];
}

/* ---- pinned messages ---- */

- (void)updatePinBar
{
    NSArray *pins = [[TGLMore shared] pinsForPeer:_peer];
    TGLPin *pin;
    BOOL show = [pins count] && !_selecting && ![[TGLMore shared] pinsHiddenForPeer:_peer] && [TGLChats sharedChats].openPeer == _peer;
    if (!_pinBar) return;
    if (_chatSearch || _thread) show = NO;
    if (show) {
        pin = [pins objectAtIndex:0];
        if (pin.messageID != _pinNewest || _pinIndex >= [pins count]) _pinIndex = 0;    /* something new was pinned: show it */
        _pinNewest = pin.messageID;
        pin = [pins objectAtIndex:_pinIndex];
        [_pinBar setText:pin.text index:_pinIndex count:[pins count]];
    }
    if (_pinBar.hidden == !show) return;
    _pinBar.hidden = !show;
    [self layoutBarAndTable];
}

/* Shows the message, then moves on to the next older one for the next tap. */
- (void)pinBarTapped
{
    NSArray *pins = [[TGLMore shared] pinsForPeer:_peer];
    TGLPin *pin;
    if (_pinIndex >= [pins count]) return;
    pin = [pins objectAtIndex:_pinIndex];
    _pinIndex = (_pinIndex + 1) % [pins count];
    [self updatePinBar];
    [self jumpToMessageID:pin.messageID state:0];
}

- (void)pinBarClosed
{
    [[TGLMore shared] hidePinsForPeer:_peer];
}

- (BOOL)messagePinned:(int32_t)messageID
{
    for (TGLPin *pin in [[TGLMore shared] pinsForPeer:_peer])
        if (pin.messageID == messageID) return YES;
    return NO;
}

- (void)setPinned:(BOOL)pinned message:(int32_t)messageID silent:(BOOL)silent
{
    __weak TGLConversationViewController *weakSelf = self;
    [[TGLMore shared] setMessagePinned:pinned message:messageID silent:silent peer:_peer completion:^(NSError *error) {
        TGLConversationViewController *s = weakSelf;
        if (s && error && ![TGLErrorText isHandledGlobally:error] && [error code] != TGLClientErrorInterrupted)
            [s alertText:[TGLMore pinErrorText:error]];
    }];
}

/* In groups the members can be told or not; elsewhere there is nothing to ask. */
- (void)pinMessage:(TGLMessage *)m
{
    TGLDialog *d = [self dialog];
    UIActionSheet *s;
    if (_peer.type != TGLPeerTypeGroup && !(_peer.type == TGLPeerTypeChannel && d && !d.broadcast)) {
        [self setPinned:YES message:m.messageID silent:NO];
        return;
    }
    _pinPending = m.messageID;
    s = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"pin.ask", nil) delegate:self
                           cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil) destructiveButtonTitle:nil
                           otherButtonTitles:NSLocalizedString(@"pin.notify", nil), NSLocalizedString(@"pin.silent", nil), nil];
    s.tag = kSheetPin;
    [self presentSheet:s];
}

/* ---- drafts ---- */

/* Puts the chat's draft into the field, but only while the field holds what this screen put there itself: a text being typed is
 * never replaced by what arrives from another device. */
- (void)applyDraft
{
    TGLDraft *d = [[TGLMore shared] draftForPeer:_peer];
    NSString *text = d ? d.text : @"";
    if (_thread || !_bar || _editMessageID || _closed || ![_bar.textView.text isEqualToString:_draftShown] || _replyToID != _draftReplyShown) return;
    if ([text isEqualToString:_draftShown] && d.replyID == _draftReplyShown && !_draftReply) return;
    if (_replyToID && d.replyID != _replyToID) [self endReply];
    _draftShown = [text copy];
    _bar.textView.text = text;
    _draftReply = d.replyID;
    _draftReplyShown = _replyToID;
    [self applyDraftReply];
    [_bar textChanged];
    [self relayoutBarAnimated];
}

/* The answered message may arrive after the draft: the panel shows when it is there. The keyboard does not open by itself. */
- (void)applyDraftReply
{
    TGLMessage *m;
    if (!_draftReply || !_bar || _replyToID || _editMessageID || [TGLChats sharedChats].openPeer != _peer) return;
    m = [[TGLChats sharedChats] messageWithID:_draftReply];
    if (!m || !m.canReply) return;
    [self showReplyTo:m];
    _draftReply = 0;
    _draftReplyShown = _replyToID;
    [_bar textChanged];
    [self relayoutBarAnimated];
}

- (void)saveDraft
{
    NSString *text;
    int32_t reply = _replyToID ? _replyToID : _draftReply;          /* one not loaded yet stays in the draft */
    if (!_bar || _closed) return;
    text = _editMessageID ? _savedDraft : _bar.textView.text;       /* while editing the field holds the old message */
    if (!text) text = @"";
    if (_thread) { [_thread saveDraft:text]; return; }              /* never the group's draft */
    if ([text isEqualToString:_draftShown] && reply == (_draftReplyShown ? _draftReplyShown : _draftReply)) return;   /* untouched */
    _draftShown = [text copy];
    _draftReply = 0;
    _draftReplyShown = reply;
    [[TGLMore shared] setDraft:text replyTo:reply peer:_peer];
}

- (void)dialogsChanged
{
    if ([self isViewLoaded] && [TGLChats sharedChats].openPeer == _peer) [_bots messagesChanged];   /* a bot chat is known late */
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

- (void)appBecameActive { [self maybeMarkRead]; [self gifSettle]; }

/* The GIF that plays by itself is picked once the table stands still: the delayed call only runs in the default run loop mode, which a
 * finger or a deceleration leaves. */
- (void)gifSettle
{
    [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(gifPick) object:nil];
    if (_visible) [self performSelector:@selector(gifPick) withObject:nil afterDelay:0.3];
}

- (void)gifPick
{
    if (_visible && !_bar.recording && !self.presentedViewController && [TGLChats sharedChats].openPeer == _peer)
        TGLGifPickInTable(_table, _peer);
}

- (void)messagesChanged
{
    if ([TGLChats sharedChats].openPeer != _peer || ![self isViewLoaded]) return;
    if (_resuming && ![self resumeReady]) return;          /* the old rows stay until the new ones hold what they showed */
    _resuming = NO;
    if (_thread) [self updateHeader];                      /* count and rights come with the messages */
    [self gifSettle];                                      /* new rows may move or bring a GIF */
    [[UIMenuController sharedMenuController] setMenuVisible:NO animated:NO];    /* its message may be a different one now */
    [self revalidateActions];
    [self applyDraftReply];
    [_sched refresh];
    if (!_laidOut) { _needsApply = YES; return; }
    [self applyMessages];
}

/* The run of pictures and videos of one album starting at `at`, nil when it is a single message. */
- (NSArray *)albumAt:(NSUInteger)at in:(NSArray *)msgs
{
    TGLMessage *first = [msgs objectAtIndex:at];
    NSUInteger end;
    for (end = at; end < [msgs count] && end - at < TGL_ALBUM_MAX; end++) {
        TGLMessage *m = [msgs objectAtIndex:end];
        if (!first.groupedID || m.groupedID != first.groupedID || m.outgoing != first.outgoing || m.fromID != first.fromID ||
            m.service || m.secret || !(m.hasPhoto || m.hasVideo || m.photoPending) || m.videoRound) break;
    }
    return end - at > 1 ? [msgs subarrayWithRange:NSMakeRange(at, end - at)] : nil;
}

/* The ids an action on `messageID` covers: the whole album it is drawn in. */
- (NSArray *)idsWithAlbumOf:(int32_t)messageID
{
    for (TGLChatRow *r in _rows) {
        if (!r.album || ![r containsMessageID:messageID]) continue;
        NSMutableArray *ids = [NSMutableArray array];
        for (TGLMessage *m in r.album)
            if (m.messageID > 0) [ids addObject:[NSNumber numberWithInt:m.messageID]];
        return ids;
    }
    return [NSArray arrayWithObject:[NSNumber numberWithInt:messageID]];
}

- (void)tappedTile:(TGLChatRow *)tile ofRow:(TGLChatRow *)row cell:(TGLChatCell *)cell
{
    TGLMessage *m = tile.message;
    NSUInteger i = [row.tiles indexOfObjectIdenticalTo:tile];
    [_bar.textView resignFirstResponder];
    if (m.sendState == TGLSendStateFailed) [self showFailedSheetForMessage:m];
    else if (m.sendState == TGLSendStatePending) [[TGLChats sharedChats] discardMessage:m];       /* the cross on the tile */
    else if (![cell.chatView retryAlbumTile:i])                       /* the viewer swipes through the album in its order */
        [self presentViewController:[[TGLPhotoViewerController alloc] initWithSharedMessages:row.album index:i peer:_peer
                                        total:(NSInteger)[row.album count] loadMore:nil] animated:YES completion:nil];
}

- (NSArray *)rowsForMessages:(NSArray *)msgs
{
    NSMutableDictionary *old = [NSMutableDictionary dictionaryWithCapacity:[_rows count]];
    NSMutableArray *rows = [NSMutableArray arrayWithCapacity:[msgs count] + 8];
    TGLDialog *d = [self dialog];
    BOOL group = _peer.type != TGLPeerTypeUser && !(d && d.broadcast);
    NSInteger lastDay = NSIntegerMin;
    for (TGLChatRow *r in _rows) [old setObject:r forKey:r.key];
    NSMutableSet *albumKeys = [NSMutableSet set];
    for (NSUInteger at = 0, n = [msgs count]; at < n; at++) {
        TGLMessage *m = [msgs objectAtIndex:at];
        NSArray *album = [self albumAt:at in:msgs];
        NSString *rowKey = m.stableKey;
        TGLChatRow *r;
        BOOL show = group && !m.outgoing && !m.service && [m.fromName length] > 0;
        if (album) {                                  /* the key survives late and deleted items; unique if the group is split */
            rowKey = [NSString stringWithFormat:@"G%lld", (long long)m.groupedID];
            if ([albumKeys containsObject:rowKey]) rowKey = [rowKey stringByAppendingString:m.stableKey];
            [albumKeys addObject:rowKey];
            at += [album count] - 1;
        }
        r = [old objectForKey:rowKey];
        if (!r || r.showSender != show || (album ? ![r.album isEqualToArray:album] : r.message != m || r.album != nil)) {   /* unchanged messages keep their row, and its measured layout */
            NSInteger day = [TGLFormat dayNumber:m.timestamp];
            r = album ? [TGLChatRow albumRowWithMessages:album key:rowKey showSender:show day:day]
              : m.service ? [TGLChatRow pillRowWithText:m.displayText key:m.stableKey message:m day:day]
                          : [TGLChatRow messageRow:m showSender:show day:day];
            r.spoilersRevealed = [_revealed containsObject:m.stableKey];
        }
        if (r.day != lastDay) {
            NSString *key = [NSString stringWithFormat:@"D%ld", (long)r.day];
            TGLChatRow *dr = [old objectForKey:key];
            if (!dr) dr = [TGLChatRow pillRowWithText:[TGLFormat dayTitle:m.timestamp] key:key message:nil day:r.day];
            [rows addObject:dr];
            lastDay = r.day;
        }
        [rows addObject:r];
        if (_thread.state.root > 0 && [r containsMessageID:_thread.state.root]) {
            TGLChatRow *sr = [old objectForKey:@"T"];
            if (!sr) sr = [TGLChatRow pillRowWithText:NSLocalizedString(@"thread.started", nil) key:@"T" message:nil day:r.day];
            [rows addObject:sr];
        }
    }
    return rows;
}

/* Takes the snapshot from TGLChats and updates the table without moving what the user is looking at. */
- (void)applyMessages
{
    TGLChats *c = [TGLChats sharedChats];
    BOOL hadRows = [_rows count] > 0;
    BOOL detached = [[TGLMore shared] historyDetached];
    /* in a window into the past the newest row is not the present: new rows below do not pull the view down */
    BOOL stick = !hadRows || _forceBottom || (!detached && !_wasDetached && [self nearBottom]);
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
    _wasDetached = detached;
    [self updateSpinners];
    [self maybeMarkRead];
    [self loadOlderIfNeeded];
    if (_jumpID) [self continueJump];
    [_bots messagesChanged];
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
        TGLChatRow *r = [_rows objectAtIndex:i];
        if (r.message && !r.message.outgoing && [r newestMessageID] > 0) { newest = [r newestMessageID]; break; }
    }
    d = [self dialog];
    unread = (!_thread && d && (d.unread > 0 || d.unreadMark || d.reactions > 0)) || newest > _readMark;
    if (!unread) return;
    if (newest > _readMark) _readMark = newest;
    if (_thread)                                           /* the group's own unread count is not touched from here */
        [[TGLClient sharedClient] storeLocal:NO work:^int(struct tgl_chats *s) { return tgl_chats_thread_read(s); } completion:nil];
    else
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
        cell.chatView.menuTarget = self;
        [cell setRow:r width:[self rowWidthForTable:tv]];
        cell.chatView.flash = _flashKey != nil && [r.key isEqualToString:_flashKey];
        [cell setSelecting:_selecting && r.kind == TGLRowMessage && r.message.messageID > 0
                  selected:_selecting && r.message.messageID > 0 && [_selected containsObject:[NSNumber numberWithInt:r.message.messageID]]];
    }
    return cell;
}

- (void)scrollViewDidScroll:(UIScrollView *)sv
{
    if (_laidOut) [self loadOlderIfNeeded];
    if (_laidOut) [self loadNewerIfNeeded];
    if (_visible) TGLGifCheckOnScreen(_table);
    [self gifSettle];
}

- (void)scrollViewWillBeginDragging:(UIScrollView *)sv
{
    [[UIMenuController sharedMenuController] setMenuVisible:NO animated:NO];
    [_reactionBar dismiss];
}

/* ---- gestures ---- */

- (TGLChatRow *)rowAtPoint:(CGPoint)p cell:(TGLChatCell **)cellOut
{
    NSIndexPath *ip = [_table indexPathForRowAtPoint:p];
    if (!ip || (NSUInteger)ip.row >= [_rows count]) return nil;
    if (cellOut) *cellOut = (TGLChatCell *)[_table cellForRowAtIndexPath:ip];
    return [_rows objectAtIndex:ip.row];
}

- (void)noteSheetAnchor:(UIGestureRecognizer *)g
{
    CGPoint p = [g locationInView:self.view];
    _sheetAnchor = CGRectMake(p.x, p.y, 1, 1);
}

/* iPad: a sheet has to say what it belongs to. */
- (void)presentSheet:(UIActionSheet *)sheet
{
    _openSheet = sheet;
    if (!TGLIsPad()) [sheet showInView:self.view];
    else if (_selecting && sheet.tag == kSheetDelete) [sheet showFromBarButtonItem:_selDelete animated:YES];
    else [sheet showFromRect:_sheetAnchor inView:self.view animated:YES];
}

- (void)tableTapped:(UITapGestureRecognizer *)g
{
    TGLChatCell *cell = nil;
    TGLChatRow *row = [self rowAtPoint:[g locationInView:_table] cell:&cell];
    [self noteSheetAnchor:g];
    if (_selecting) {
        if (row && row.kind == TGLRowMessage && row.message.messageID > 0) [self toggleSelection:row.message.messageID];
        return;
    }
    if (row && cell && row.kind == TGLRowMessage) {
        CGPoint p = [g locationInView:cell.chatView];
        TGLMessage *m = row.message;
        for (NSValue *v in row.buttonRects)
            if (CGRectContainsPoint([v CGRectValue], p)) return;          /* a bot button: it has its own action */
        if (CGRectContainsPoint(row.threadRect, p)) return;               /* the comment bar too */
        {
            TGLReaction *rx = [row reactionAtPoint:p];
            if (rx) {
                if (rx.kind == TGL_REACT_UNICODE && m.messageID > 0) [self sendReaction:rx.value message:m.messageID];
                return;
            }
        }
        if (row.showSender && m.fromID > 0 && CGRectContainsPoint(CGRectInset(row.nameRect, -4, -4), p)) {       /* a member's name */
            [_bar.textView resignFirstResponder];
            [self openProfileOfPeer:[TGLPeer peerWithType:TGLPeerTypeUser peerID:m.fromID]];
            return;
        }
        if (m.replyToID > 0 && !CGRectIsEmpty(row.quoteRect) && CGRectContainsPoint(CGRectInset(row.quoteRect, -4, -4), p)) {
            [self jumpToMessageID:m.replyToID state:m.replyState];            /* the quote: scroll to the original */
            return;
        }
        if (row.album && [row tileAtPoint:p]) {
            [self tappedTile:[row tileAtPoint:p] ofRow:row cell:cell];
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
        if (row.hasSecret && CGRectContainsPoint(row.photoRect, p)) {
            [_bar.textView resignFirstResponder];
            [TGLSecretMedia tapMessage:m peer:_peer presenter:self];
            return;
        }
        if (row.hasSticker && CGRectContainsPoint(row.photoRect, p)) {
            [self showSetOfSticker:m];
            return;
        }
        if (row.hasVideo && CGRectContainsPoint(row.photoRect, p)) {
            [_bar.textView resignFirstResponder];
            [[TGLVideoPlayer sharedPlayer] tapMessage:m peer:_peer presenter:self];
            return;
        }
        if (row.hasGif && CGRectContainsPoint(row.photoRect, p)) {
            [_bar.textView resignFirstResponder];
            [[TGLGifPlayer sharedPlayer] tapMessage:m peer:_peer presenter:self];
            return;
        }
        if (row.hasImageFile && CGRectContainsPoint(row.voiceRect, p)) {
            if (m.sendState == TGLSendStatePending) { [[TGLChats sharedChats] discardMessage:m]; return; }
            [_bar.textView resignFirstResponder];
            [[TGLFileOpener shared] tapMessage:m peer:_peer presenter:self
                                          rect:[cell.chatView convertRect:row.voiceRect toView:_table] view:_table];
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
        if (row.pollBubble && m.messageID > 0 && CGRectContainsPoint(CGRectInset(row.bubbleRect, -4, -4), p) &&
            [TGLPollUI tap:CGPointMake(p.x - row.textOrigin.x, p.y - row.textOrigin.y) row:row view:cell.chatView peer:_peer controller:self]) {
            [_bar.textView resignFirstResponder];
            return;
        }
        {
            TGLTextHit *hit = [row hitAtPoint:p];
            if (hit) { [self openHit:hit row:row cell:cell]; return; }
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
        TGLRememberCopy(_peer, 0);
        [self showHint:NSLocalizedString(@"chat.copied", nil)];
        break;
    case TGLHitMention:
        [_bar.textView resignFirstResponder];
        TGLLinksOpenUsername(hit.string, self);
        break;
    case TGLHitUser:
        if (hit.userID > 0) {
            [_bar.textView resignFirstResponder];
            [self openProfileOfPeer:[TGLPeer peerWithType:TGLPeerTypeUser peerID:hit.userID]];
        }
        break;
    case TGLHitLink:
        [_bar.textView resignFirstResponder];
        if (hit.confirm) [self showLinkSheet:hit.url];      /* what is shown is not where it goes: the address first */
        else TGLLinksOpen(hit.url, self);
        break;
    }
}

/* ---- bots ---- */

- (void)botButtonTappedInMessage:(TGLMessage *)m row:(int)row column:(int)column
{
    if (!_selecting && [TGLChats sharedChats].openPeer == _peer) [_bots tapButtonOfMessage:m row:row column:column];
}

- (void)botReplyTo:(TGLMessage *)m { [self beginReply:m]; }

/* ---- reactions ---- */

- (void)sendReaction:(NSString *)emoji message:(int32_t)messageID
{
    __weak TGLConversationViewController *weak = self;
    if ([TGLChats sharedChats].openPeer != _peer) return;
    TGLReactTap(_peer, messageID, emoji, ^(NSError *error) { if (error) [weak alertError:error]; });
}

- (void)showReactionBarForMessage:(int32_t)messageID
{
    __weak TGLConversationViewController *weak = self;
    __weak TGLReactionBar *bar;
    CGRect anchor = CGRectZero;
    NSUInteger i;
    for (i = 0; i < [_rows count]; i++) {
        TGLChatRow *r = [_rows objectAtIndex:i];
        if (r.kind == TGLRowMessage && r.message.messageID == messageID) {
            CGRect q = [_table rectForRowAtIndexPath:[NSIndexPath indexPathForRow:(NSInteger)i inSection:0]];
            anchor = [_table convertRect:CGRectOffset(r.bubbleRect, 0, q.origin.y) toView:self.view];
            break;
        }
    }
    if (i == [_rows count]) return;
    [_reactionBar dismiss];
    _reactionBar = [[TGLReactionBar alloc] initInView:self.view anchor:anchor pick:^(NSString *e) { [weak sendReaction:e message:messageID]; }];
    bar = _reactionBar;
    TGLReactAllowed(_peer, NO, ^(NSArray *cached, NSError *e) {
        if ([cached count]) [bar setEmoji:cached note:nil];
        if (!weak || !bar) return;
        TGLReactAllowed([weak peerOfScreen], YES, ^(NSArray *fresh, NSError *error) {
            if (fresh) [bar setEmoji:fresh note:NSLocalizedString(@"react.off", nil)];
            else if (![cached count]) [bar setEmoji:[NSArray array] note:NSLocalizedString(@"react.failed", nil)];
        });
    });
}

- (TGLPeer *)peerOfScreen { return _peer; }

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
    [self noteSheetAnchor:g];
    row = [self rowAtPoint:[g locationInView:_table] cell:&cell];
    if (!row || !cell || row.kind != TGLRowMessage) return;
    p = [g locationInView:cell.chatView];
    if (!CGRectContainsPoint(row.bubbleRect, p)) return;
    m = [row tileAtPoint:p] ? [row tileAtPoint:p].message : row.message;      /* an album: reply answers the pressed item */
    text = row.album ? row.message.caption : (m.hasPhoto || m.hasVideo || m.hasImage || m.hasFile || m.hasGif) ? m.caption : m.displayText;
    if (m.poll) text = [m.poll copyText];
    if (m.canCopy && [text length]) mask |= TGLMenuCopy;
    if (m.messageID > 0 && m.sendState == TGLSendStateNone && !m.service) {      /* actions need a message the server knows */
        if (m.canReply) mask |= TGLMenuReply;
        if (m.canForward) mask |= TGLMenuForward;
        if (m.canEdit) mask |= TGLMenuEdit;
        if (m.canDeleteForMe || m.canDeleteForAll) mask |= TGLMenuDelete;
        mask |= TGLMenuMore;
        mask |= TGLMenuReact;
        if (m.poll && [m.poll canRetract]) mask |= TGLMenuRetract;
        if (m.poll && !m.poll.closed && m.outgoing && !m.forwarded) mask |= TGLMenuStopPoll;
        if (m.canListReactions && [m.reactions count] && _peer.type != TGLPeerTypeUser) mask |= TGLMenuReactions;
        switch (TGLSeenOffer(_peer, [self dialog], m)) {
        case TGL_SEEN_OFFER_SEEN:      mask |= TGLMenuSeen; break;
        case TGL_SEEN_OFFER_LISTENED:  mask |= TGLMenuListened; break;
        case TGL_SEEN_OFFER_READ_DATE: mask |= TGLMenuReadAt; break;
        case TGL_SEEN_OFFER_NONE:      break;
        }
    }
    if (m.hasGif && m.messageID > 0) mask |= TGLMenuOpen;              /* full screen, also where a tap plays in the bubble */
    if (m.gifSavable && !m.secret) mask |= [TGLGifs isSaved:m.gifID] ? TGLMenuRemoveGif : TGLMenuSaveGif;
    if (m.messageID > 0 && m.sendState == TGLSendStateNone && !m.service && !_thread && [[TGLMore shared] canPinInPeer:_peer])
        mask |= [self messagePinned:m.messageID] ? TGLMenuUnpin : TGLMenuPin;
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

- (void)saveGif:(int32_t)messageID remove:(BOOL)remove
{
    __weak TGLConversationViewController *weakSelf = self;
    [TGLGifs saveMessage:messageID peerType:_peer.type peerID:_peer.peerID unsave:remove completion:^(TGLGifLibrary *lib, NSError *error) {
        if (error) [weakSelf alertText:[TGLErrorText messageForError:error]];
    }];
}

- (void)chatCellView:(TGLChatCellView *)view menuAction:(TGLChatMenuAction)action messageID:(int32_t)messageID
{
    TGLMessage *m = [[TGLChats sharedChats] messageWithID:messageID];       /* by id: what the row shows now does not matter */
    NSArray *ids = [self idsWithAlbumOf:messageID];
    if (!m || [TGLChats sharedChats].openPeer != _peer) return;
    switch (action) {
    case TGLChatMenuOpen:    [[TGLGifPlayer sharedPlayer] openMessage:m peer:_peer presenter:self]; break;
    case TGLChatMenuSaveGif:
    case TGLChatMenuRemoveGif: [self saveGif:messageID remove:action == TGLChatMenuRemoveGif]; break;
    case TGLChatMenuReply:   [self beginReply:m]; break;
    case TGLChatMenuForward: [self beginForward:ids]; break;
    case TGLChatMenuEdit:    [self beginEdit:m]; break;
    case TGLChatMenuDelete:  [self askDelete:ids]; break;
    case TGLChatMenuMore:    [self enterSelectionWith:messageID]; break;
    case TGLChatMenuSeen:    [self openSeenForMessage:m]; break;
    case TGLChatMenuPin:     [self pinMessage:m]; break;
    case TGLChatMenuUnpin:   [self setPinned:NO message:m.messageID silent:NO]; break;
    case TGLChatMenuReact:   [self showReactionBarForMessage:messageID]; break;
    case TGLChatMenuRetract: [TGLPollUI retract:messageID peer:_peer controller:self]; break;
    case TGLChatMenuStopPoll: [TGLPollUI stop:messageID peer:_peer controller:self]; break;
    case TGLChatMenuReactions:
        [_bar.textView resignFirstResponder];
        [self.navigationController pushViewController:[[TGLSeenViewController alloc] initReactionsWithPeer:_peer messageID:messageID]
                                             animated:YES];
        break;
    case TGLChatMenuCopied:  TGLRememberCopy(_peer, [m.entities count] ? messageID : 0); break;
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
    TGLProfileViewController *profile = [[TGLProfileViewController alloc] initWithPeer:peer];
    if (TGLIsPad()) [TGLSheetNavigationController presentScreen:profile from:self];
    else [self.navigationController pushViewController:profile animated:YES];
}

- (void)openSeenForMessage:(TGLMessage *)m
{
    tgl_seen_offer_kind kind = TGLSeenOffer(_peer, [self dialog], m);
    TGLSeenViewController *screen;
    if (kind == TGL_SEEN_OFFER_NONE || _selecting || self.navigationController.topViewController != self) return;
    [_bar.textView resignFirstResponder];
    screen = [[TGLSeenViewController alloc] initWithPeer:_peer messageID:m.messageID kind:kind];
    if (TGLIsPad()) [TGLSheetNavigationController presentScreen:screen from:self];
    else [self.navigationController pushViewController:screen animated:YES];
}

/* ---- replies ---- */


/* The panel above the field: the sender and one line of the message the next message answers. The keyboard opens: the user types now. */
- (void)beginReply:(TGLMessage *)m
{
    if (!m.canReply || m.messageID <= 0 || _selecting || _editBusy) return;
    if (_editMessageID) [self endEdit];
    _draftReply = 0;
    [self showReplyTo:m];
    [_bar textChanged];
    [self relayoutBarAnimated];
    [_bar.textView becomeFirstResponder];
}

- (void)showReplyTo:(TGLMessage *)m
{
    NSString *name = m.outgoing ? NSLocalizedString(@"chat.you", nil) : ([m.fromName length] ? m.fromName : NSLocalizedString(@"chat.someone", nil));
    _replyToID = m.messageID;
    _replyName = [name copy];
    _replyText = [m.maskedText copy];                              /* "Photo" + caption, "Voice message", the text... */
    if ([_replyText length] > 200) _replyText = [_replyText substringToIndex:[_replyText rangeOfComposedCharacterSequencesForRange:NSMakeRange(0, 200)].length];
    [_bar setReplyName:_replyName text:_replyText];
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

- (void)cancelReplyTapped { _draftReply = 0; [self endReply]; }

/* A tap on a quote. The original is scrolled to the middle and highlighted for a moment; when it is not among what is loaded, the history around it is asked for (a window that may not reach the present). A deleted original says so. */
- (void)jumpToMessageID:(int32_t)mid state:(NSInteger)state
{
    if (_selecting || state == 2) return;
    [_bar.textView resignFirstResponder];
    _jumpID = mid;
    _jumpAsked = NO;
    _threadJumps = 0;
    [self continueJump];
}

- (void)continueJump
{
    TGLChats *c = [TGLChats sharedChats];
    NSUInteger i, n = [_rows count];
    __weak TGLConversationViewController *weakSelf = self;
    if (!_jumpID) return;
    if (c.openPeer != _peer) { _jumpID = 0; return; }
    if (!_laidOut) return;                                          /* applyMessages calls again */
    for (i = 0; i < n; i++)
        if ([(TGLChatRow *)[_rows objectAtIndex:i] containsMessageID:_jumpID]) break;
    if (i < n) {
        _jumpID = 0;
        _flashKey = [[(TGLChatRow *)[_rows objectAtIndex:i] key] copy];
        [_table scrollToRowAtIndexPath:[NSIndexPath indexPathForRow:(NSInteger)i inSection:0] atScrollPosition:UITableViewScrollPositionMiddle animated:YES];
        [self refreshFlash];
        [NSObject cancelPreviousPerformRequestsWithTarget:self selector:@selector(endFlash) object:nil];
        [self performSelector:@selector(endFlash) withObject:nil afterDelay:1.6];
        return;
    }
    if (_jumpAsked) return;                                         /* the history around it is on its way */
    _jumpAsked = YES;
    if (_thread) { [self loadOlderForJump]; return; }               /* a window into the group would leave the discussion */
    [[TGLMore shared] jumpToMessage:_jumpID completion:^(NSError *error) {
        TGLConversationViewController *s = weakSelf;
        if (!s || !s->_jumpID) return;
        if (error) {
            s->_jumpID = 0;
            [s showHint:NSLocalizedString(@"chat.reply.far", nil)];
        } else {
            [s performSelector:@selector(continueJump) withObject:nil afterDelay:0.3];    /* if no new rows call it first */
        }
    }];
}

/* In a discussion the original of a quote is looked for page by page, a few at most. */
- (void)loadOlderForJump
{
    TGLChats *c = [TGLChats sharedChats];
    __weak TGLConversationViewController *weakSelf = self;
    if (c.historyComplete || _threadJumps >= 5) {
        _jumpID = 0;
        [self showHint:NSLocalizedString(@"chat.reply.far", nil)];
        return;
    }
    _threadJumps++;
    [c loadOlderWithCompletion:^(NSError *error) {
        TGLConversationViewController *s = weakSelf;
        if (!s || !s->_jumpID) return;
        if (error) { s->_jumpID = 0; return; }
        s->_jumpAsked = NO;
        [s performSelector:@selector(continueJump) withObject:nil afterDelay:0.3];
    }];
}

/* "Show in Chat" from the profile's lists (only offered for a loaded message): back to this screen, then scroll to it. */
- (void)showMessageNotification:(NSNotification *)n
{
    NSNumber *mid = [[n userInfo] objectForKey:@"message"];
    if (_closed || _thread || [TGLChats sharedChats].openPeer != _peer || ![_peer isEqual:[[n userInfo] objectForKey:@"peer"]]) return;
    if (self.presentedViewController) [self dismissViewControllerAnimated:YES completion:nil];       /* iPad: the profile sheet */
    if (self.navigationController.topViewController != self) [self.navigationController popToViewController:self animated:YES];
    [self performSelector:@selector(jumpToShown:) withObject:mid afterDelay:0.5];
}

- (void)jumpToShown:(NSNumber *)mid { [self jumpToMessageID:[mid intValue] state:0]; }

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
        _openAlert = a;
        _pendingEditID = m.messageID;
        [a show];
        return;
    }
    [self startEdit:m];
}

- (void)startEdit:(TGLMessage *)m
{
    NSString *orig = (m.hasPhoto || m.hasVideo || m.hasImage || m.hasFile || m.hasGif) ? m.caption : m.displayText;
    if (!orig) orig = @"";
    [self endReply];                                                      /* one panel above the field: an edit replaces a reply */
    [self closeStickers];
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
    [self presentSheet:sheet];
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
    [_bar.textView resignFirstResponder];
    if (TGLIsPad()) {
        [TGLSheetNavigationController presentScreen:pick from:self];
        _picker = pick.navigationController;
        return;
    }
    nav = [[UINavigationController alloc] initWithRootViewController:pick];
    _picker = nav;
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
    _openAlert = a;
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
    [_bots hidePanel];
    if (_selecting) return;
    [self closeStickers];
    if (_editMessageID) [self endEdit];
    _selecting = YES;
    _selected = [[self idsWithAlbumOf:messageID] mutableCopy];
    [_bar.textView resignFirstResponder];
    _bar.hidden = YES;
    _selToolbar.hidden = NO;
    self.navigationItem.hidesBackButton = YES;
    self.navigationItem.leftBarButtonItem = [[UIBarButtonItem alloc] initWithTitle:NSLocalizedString(@"alert.cancel", nil)
                                                style:UIBarButtonItemStyleBordered target:self action:@selector(exitSelection)];
    self.navigationItem.rightBarButtonItem = nil;
    [self updateSelectionUI];
    [self updatePinBar];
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
    [self updatePinBar];
    [self layoutBarAndTable];
    [_table reloadData];
}

- (void)toggleSelection:(int32_t)messageID
{
    NSArray *ids = [self idsWithAlbumOf:messageID];
    BOOL on = ![_selected containsObject:[NSNumber numberWithInt:messageID]];
    NSUInteger i;
    if (on) {
        if ([_selected count] + [ids count] > TGL_SELECT_MAX) {
            [self alertText:NSLocalizedString(@"chat.select.limit", nil)];
            return;
        }
        for (NSNumber *n in ids)
            if (![_selected containsObject:n]) [_selected addObject:n];
    } else {
        [_selected removeObjectsInArray:ids];
    }
    [self updateSelectionUI];
    for (i = 0; i < [_rows count]; i++) {                          /* only the rows of that message are redrawn */
        TGLChatRow *r = [_rows objectAtIndex:i];
        if (r.kind == TGLRowMessage && [r containsMessageID:messageID]) {
            TGLChatCell *cell = (TGLChatCell *)[_table cellForRowAtIndexPath:[NSIndexPath indexPathForRow:(NSInteger)i inSection:0]];
            [cell setSelecting:YES selected:on];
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
    if (alert.tag == kAlertAddStickers) {
        [self installStickerSet:_addSet];
    } else if (alert.tag == kAlertFormatting) {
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
    [self presentSheet:s];
}

- (void)showLinkSheet:(NSURL *)url
{
    UIActionSheet *s = [[UIActionSheet alloc] initWithTitle:[[url absoluteString] length] > 1000
                                              ? [[[url absoluteString] substringToIndex:1000] stringByAppendingString:@"\u2026"]
                                              : [url absoluteString] delegate:self
                                          cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil) destructiveButtonTitle:nil
                                          otherButtonTitles:NSLocalizedString(@"chat.link.open", nil), nil];
    _sheetURL = url;
    s.tag = kSheetLink;
    [self presentSheet:s];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    if (sheet.tag == kSheetAttach) {
        _pendingSource = (index != [sheet cancelButtonIndex] && (NSUInteger)index < [_attachChoices count])
                       ? [[_attachChoices objectAtIndex:index] integerValue] : -1;
        if (_pendingSource < 0) { _photoBusy = NO; [self updateAttach]; }
        return;
    }
    if (index < 0 || index == [sheet cancelButtonIndex]) return;       /* -1: an iPad popover closed by a tap outside */
    if (sheet.tag == kSheetDelete) {
        NSInteger k = index == [sheet destructiveButtonIndex] ? 0 : 1;
        if ((NSUInteger)k < [_deleteChoices count]) [self performDelete:_pendingIDs everyone:[[_deleteChoices objectAtIndex:k] boolValue]];
        return;
    }
    if (sheet.tag == kSheetPin) {
        if (_pinPending) [self setPinned:YES message:_pinPending silent:index != [sheet firstOtherButtonIndex]];
        _pinPending = 0;
        return;
    }
    if (sheet.tag == kSheetFailed && _sheetMessage) {
        if (index == [sheet destructiveButtonIndex]) [[TGLChats sharedChats] discardMessage:_sheetMessage];
        else [[TGLChats sharedChats] retryMessage:_sheetMessage];
    } else if (sheet.tag == kSheetLink && _sheetURL) {
        TGLLinksOpen(_sheetURL, self);
    }
}

- (void)actionSheet:(UIActionSheet *)sheet didDismissWithButtonIndex:(NSInteger)index
{
    _sheetMessage = nil;
    _sheetURL = nil;
    _openSheet = nil;
    if (sheet.tag == kSheetAttach && _pendingSource < 0 && !_photoPicker) { _photoBusy = NO; [self updateAttach]; }
    if (sheet.tag == kSheetAttach && _pendingSource >= 0) {          /* the sheet is gone: now the picker can come up */
        NSInteger src = _pendingSource;
        _pendingSource = -1;
        [self presentPickerForSource:(UIImagePickerControllerSourceType)src];
    }
}

/* ---- photos: attach, pick, prepare, preview, send ---- */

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
    UIActionSheet *s;
    NSMutableArray *choices = [NSMutableArray array];
    if (!_visible || _editMessageID || _selecting || _photoBusy || _micDown || [self recorderBusy] || _bar.blockedText || [TGLChats sharedChats].openPeer != _peer) return;
    s = [[UIActionSheet alloc] initWithTitle:nil delegate:self cancelButtonTitle:nil destructiveButtonTitle:nil otherButtonTitles:nil];
    if ([UIImagePickerController isSourceTypeAvailable:UIImagePickerControllerSourceTypeCamera]) {          /* what the device lacks is not offered */
        [s addButtonWithTitle:NSLocalizedString(@"chat.photo.take", nil)];
        [choices addObject:[NSNumber numberWithInteger:UIImagePickerControllerSourceTypeCamera]];
    }
    if ([UIImagePickerController isSourceTypeAvailable:UIImagePickerControllerSourceTypePhotoLibrary]) {
        [s addButtonWithTitle:NSLocalizedString(@"chat.photo.library", nil)];
        [choices addObject:[NSNumber numberWithInteger:UIImagePickerControllerSourceTypePhotoLibrary]];
        [s addButtonWithTitle:NSLocalizedString(@"chat.attach.album", nil)];
        [choices addObject:[NSNumber numberWithInteger:kAttachAlbum]];
        if (![self limits] || [self limits].canFiles) {
            [s addButtonWithTitle:NSLocalizedString(@"chat.attach.file", nil)];
            [choices addObject:[NSNumber numberWithInteger:kAttachFile]];
        }
    }
    if ([self limits].canPolls) {
        [s addButtonWithTitle:NSLocalizedString(@"poll.attach", nil)];
        [choices addObject:[NSNumber numberWithInteger:kAttachPoll]];
    }
    if ([choices count] == 0) return;
    s.cancelButtonIndex = [s addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    s.tag = kSheetAttach;
    _attachChoices = choices;
    _pendingSource = -1;
    _photoBusy = YES;
    [self updateAttach];
    [_bar.textView resignFirstResponder];
    _openSheet = s;
    if (TGLIsPad()) [s showFromRect:_bar.attachButton.frame inView:_bar animated:YES];
    else [s showInView:self.view];
}

- (void)presentPollForm
{
    __weak TGLConversationViewController *weak = self;
    _photoBusy = NO;
    [self updateAttach];
    [TGLPollUI createInPeer:_peer broadcast:[self dialog].broadcast replyTo:_replyToID controller:self sent:^{ [weak pollSent]; }];
}

- (void)pollSent { [self endReply]; }

- (void)presentPickerForSource:(UIImagePickerControllerSourceType)src
{
    UIImagePickerController *p;
    BOOL camera;
    if ((NSInteger)src == kAttachAlbum) { [self presentAlbumPicker]; return; }
    if ((NSInteger)src == kAttachPoll) { [self presentPollForm]; return; }
    _pickAsFile = (NSInteger)src == kAttachFile;
    if (_pickAsFile) src = UIImagePickerControllerSourceTypePhotoLibrary;
    camera = src == UIImagePickerControllerSourceTypeCamera;
    if ([TGLChats sharedChats].openPeer != _peer || [self recorderBusy] || ![UIImagePickerController isSourceTypeAvailable:src]) {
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
    /* What is taken here is NOT saved to the camera roll. Videos only where they may be sent. */
    if ([[UIImagePickerController availableMediaTypesForSourceType:src] containsObject:@"public.movie"] &&
        (_pickAsFile || !([self limits] && ![self limits].canVideo))) {
        p.mediaTypes = [NSArray arrayWithObjects:@"public.image", @"public.movie", nil];
        p.videoQuality = UIImagePickerControllerQualityTypeHigh;              /* the original: it is compressed when sent */
        p.videoMaximumDuration = 600;
    } else {
        p.mediaTypes = [NSArray arrayWithObject:@"public.image"];
    }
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

- (void)presentAlbumPicker
{
    TGLAlbumPickerViewController *pick;
    UINavigationController *nav;
    __weak TGLConversationViewController *weak = self;
    BOOL ok = [TGLChats sharedChats].openPeer == _peer && ![self recorderBusy];
    _photoBusy = NO;
    [self updateAttach];
    if (!ok) return;
    if (![TGLPhotoPrep libraryAllowed]) { [self alertText:NSLocalizedString(@"chat.photo.denied.library", nil)]; return; }
    [[TGLVoicePlayer sharedPlayer] stop];
    pick = [[TGLAlbumPickerViewController alloc] initWithVideos:![self limits] || [self limits].canVideo];
    pick.allowsOnce = [self canSendOnce];
    pick.onDone = ^(NSArray *items, NSString *caption) { [weak sendAlbum:items caption:caption]; };
    nav = [[UINavigationController alloc] initWithRootViewController:pick];
    if (TGLIsPad()) nav.modalPresentationStyle = UIModalPresentationFormSheet;
    [self presentViewController:nav animated:YES completion:nil];
}

/* items: nil when the user cancelled. */
- (void)sendAlbum:(NSArray *)items caption:(NSString *)caption
{
    TGLChats *c = [TGLChats sharedChats];
    TGLDialog *d = [self limits];
    __weak TGLConversationViewController *weak = self;
    [self dismissViewControllerAnimated:YES completion:nil];
    if (![items count]) return;
    if (c.openPeer != _peer || _closed || (d && !d.canWrite)) {
        for (TGLAlbumItem *item in items) [item discard];
        [self alertText:NSLocalizedString(@"chat.readonly", nil)];
        return;
    }
    _forceBottom = YES;
    [c sendAlbum:items caption:caption replyTo:_replyToID completion:^(NSError *error) { if (error) [weak alertError:error]; }];
    [self endReply];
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
    if (_pickAsFile) {
        NSURL *temp = [info objectForKey:UIImagePickerControllerMediaURL];
        if (temp) [TGLSendFiles remove:[temp path]];                  /* the picker's own copy: the original is read instead */
        [self closePhotoPicker];
        _photoBusy = NO;
        [self updateAttach];
        if (url && !_closed) [[TGLFileFlow shared] sendAssetURL:url peer:_peer replyTo:_replyToID from:self];
        [self endReply];
        return;
    }
    UIImage *img = [info objectForKey:UIImagePickerControllerOriginalImage];
    NSUInteger token = ++_photoToken;
    NSURL *movie = [info objectForKey:UIImagePickerControllerMediaURL];
    __weak TGLConversationViewController *weak = self;
    if (movie) {
        [self closePhotoPicker];
        [self videoPicked:movie token:token tries:0];
        return;
    }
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
    pv.allowsOnce = [self canSendOnce];
    pv.delegate = self;
    _preview = pv;
    _photoNav = [[UINavigationController alloc] initWithRootViewController:pv];
    if (TGLIsPad()) _photoNav.modalPresentationStyle = UIModalPresentationFormSheet;
    [self presentViewController:_photoNav animated:YES completion:nil];
}

/* ---- videos from the library or the camera ---- */

- (void)videoPicked:(NSURL *)url token:(NSUInteger)token tries:(int)tries
{
    __weak TGLConversationViewController *weak = self;
    if (self.presentedViewController && tries < 8) {                  /* the picker is still sliding away */
        dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.25 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
            TGLConversationViewController *s = weak;
            if (s && s->_photoToken == token) [s videoPicked:url token:token tries:tries + 1];
            else [TGLSendFiles remove:[url path]];
        });
        return;
    }
    if (self.presentedViewController || [TGLChats sharedChats].openPeer != _peer || _closed || _photoToken != token) {
        [TGLSendFiles remove:[url path]];
        _photoBusy = NO;
        [self updateAttach];
        return;
    }
    _videoPreview = [[TGLVideoPreviewViewController alloc] initWithURL:url];
    _videoPreview.delegate = self;
    _videoPreview.allowsOnce = [self canSendOnce];
    _photoNav = [[UINavigationController alloc] initWithRootViewController:_videoPreview];
    if (TGLIsPad()) _photoNav.modalPresentationStyle = UIModalPresentationFormSheet;
    [self presentViewController:_photoNav animated:YES completion:nil];
}

- (void)videoPreviewDidCancel:(TGLVideoPreviewViewController *)preview
{
    [self endPhotoPreviewAnimated:YES];
}

- (void)videoPreview:(TGLVideoPreviewViewController *)preview didPrepare:(TGLOutVideo *)video caption:(NSString *)caption ttl:(NSInteger)ttl
{
    TGLChats *c = [TGLChats sharedChats];
    TGLDialog *d = [self limits];
    BOOL ok = c.openPeer == _peer && !_closed && !(d && !d.canVideo);
    [self endPhotoPreviewAnimated:YES];
    if (ok) {
        _forceBottom = YES;
        [c sendVideo:video caption:caption replyTo:_replyToID ttl:ttl];
        [self endReply];
    } else {
        [TGLSendFiles remove:video.path];
        [self alertText:NSLocalizedString(@"error.videos_forbidden", nil)];
    }
}

- (void)endPhotoPreviewAnimated:(BOOL)animated
{
    if (_photoNav && self.presentedViewController == _photoNav) [self dismissViewControllerAnimated:animated completion:nil];
    _photoNav = nil;
    _preview.delegate = nil;
    _preview = nil;
    _videoPreview.delegate = nil;
    _videoPreview = nil;
    _photoBusy = NO;
    [self updateAttach];
}

- (void)photoPreviewDidCancel:(TGLPhotoPreviewViewController *)preview
{
    [self endPhotoPreviewAnimated:YES];
}

- (void)photoPreview:(TGLPhotoPreviewViewController *)preview didConfirmJPEG:(NSMutableData *)jpeg caption:(NSString *)caption ttl:(NSInteger)ttl
{
    TGLChats *c = [TGLChats sharedChats];
    TGLDialog *d = [self limits];
    BOOL ok = c.openPeer == _peer && !_closed && !(d && !d.canWrite);
    [self endPhotoPreviewAnimated:YES];
    if (ok) {
        _forceBottom = YES;
        [c sendPhotoJPEG:jpeg caption:caption replyTo:_replyToID ttl:ttl];    /* wiped there once the core has its copy */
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
    [_videoPreview discard];
    _videoPreview.delegate = nil;
    _videoPreview = nil;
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
