/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLRootViewController.m */
#import "TGLRootViewController.h"
#import "TGLClient.h"
#import "TGLApiKeys.h"
#import "TGLApiKeysViewController.h"
#import "TGLErrorText.h"
#import "TGLLaunchViewController.h"
#import "TGLWelcomeViewController.h"
#import "TGLPhoneViewController.h"
#import "TGLCodeViewController.h"
#import "TGLPasswordViewController.h"
#import "TGLSignUpViewController.h"
#import "TGLContactsViewController.h"
#import "TGLDialogsViewController.h"
#import "TGLChats.h"
#import "TGLCalls.h"
#import "TGLCallsViewController.h"
#import "TGLSettingsViewController.h"
#import "TGLTheme.h"
#import "TGLServerViewController.h"
#import "TGLConversationViewController.h"
#import "TGLSplitViewController.h"

enum { kAlertKeyRejected = 1, kAlertLoggedOut = 2, kSheetDeleteSession = 3 };

@implementation TGLRootViewController {
    UIViewController *_current;
    TGLLaunchViewController *_launch;
    UINavigationController *_loginNav;
    UITabBarController *_tabs;
    TGLSplitViewController *_split;       /* iPad only: holds _tabs */
    UIViewController *_main;              /* the logged-in screen: _split on iPad, else _tabs */
    UINavigationController *_chatsNav, *_callsNav;
    TGLWelcomeViewController *_welcome;
    TGLPhoneViewController *_phone;
    BOOL _includeWelcome;
    BOOL _keyPromptVisible;
    UINavigationController *_keysNav;     /* first screen when there is no api pair at all (mandatory, nothing connects before) */
    UINavigationController *_keysModal;   /* the keys screen over whatever is shown, after Telegram refused the pair */
    BOOL _launchOffersKeys;               /* the launch screen's button opens the keys screen instead of retrying */
    UIAlertView *_keyAlert;
    UIActionSheet *_deleteSheet;
}

- (void)viewDidLoad
{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    __weak TGLRootViewController *weakSelf = self;
    [super viewDidLoad];
    self.view.backgroundColor = [TGLTheme backgroundColor];
    _launch = [[TGLLaunchViewController alloc] init];
    _launch.retryHandler = ^{
        TGLRootViewController *s = weakSelf;
        if (s->_launchOffersKeys) [s presentKeysWithNotice:nil];
        else [s startConnect];
    };
    [self showChild:_launch];

    [nc addObserver:self selector:@selector(loginChanged) name:TGLClientLoginDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(connectionChanged) name:TGLClientConnectionDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(keyRejected) name:TGLClientKeyRejectedNotification object:nil];
    [nc addObserver:self selector:@selector(loggedOut) name:TGLClientLoggedOutNotification object:nil];
    [nc addObserver:self selector:@selector(environmentChanged) name:TGLClientEnvironmentDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(keysStateChanged) name:TGLClientKeysStateDidChangeNotification object:nil];
    [nc addObserver:self selector:@selector(keysRejected:) name:TGLClientKeysRejectedNotification object:nil];
    [nc addObserver:self selector:@selector(updateChatsBadge) name:TGLChatsDialogsDidChangeNotification object:nil];
    [self startConnect];
    [self route];                    /* a persisted READY session is known before the first connect */
}

- (void)dealloc { [[NSNotificationCenter defaultCenter] removeObserver:self]; }

/* ---- rotation: portrait on iPhone, anything on iPad ---- */

- (BOOL)shouldAutorotate { return YES; }
- (UIInterfaceOrientationMask)supportedInterfaceOrientations
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? UIInterfaceOrientationMaskAll : UIInterfaceOrientationMaskPortrait;
}
- (BOOL)shouldAutorotateToInterfaceOrientation:(UIInterfaceOrientation)o
{
    return UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad ? YES : o == UIInterfaceOrientationPortrait;
}

/* ---- connection at launch ---- */

- (void)startConnect
{
    __weak TGLRootViewController *weakSelf = self;
    TGLClient *client = [TGLClient sharedClient];
    switch (client.keysState) {
    case TGLKeysStateUnknown:
        [_launch showStatus:NSLocalizedString(@"launch.connecting", nil) spinning:YES retry:NO];
        return;
    case TGLKeysStateWaiting:         /* the Keychain is locked after a reboot: wait, never ask */
        _launchOffersKeys = NO;
        _launch.retryTitle = nil;
        [_launch showStatus:NSLocalizedString(@"launch.keys_waiting", nil) spinning:YES retry:NO];
        return;
    case TGLKeysStateNeeded:
        [self showFirstKeysScreen];
        return;
    case TGLKeysStateReady:
        break;
    }
    if (_keysNav && _current == _keysNav) {
        _keysNav = nil;
        [self showChild:_launch];
    }
    _launchOffersKeys = NO;
    _launch.retryTitle = nil;
    [_launch showStatus:NSLocalizedString(@"launch.connecting", nil) spinning:YES retry:NO];
    [client connectWithCompletion:^(TGLLoginInfo *info, NSError *error) {
        TGLRootViewController *s = weakSelf;
        if (!s) return;
        if (!error) { [s route]; return; }
        if ([TGLErrorText isHandledGlobally:error]) return;
        if ([[error domain] isEqualToString:TGLClientErrorDomain] && ([error code] == -4 || [error code] == -5 ||
            [error code] == -6 || [error code] == -7 || [error code] == -9)) {
            /* network trouble: the client retries by itself; the status shows it */
            [s connectionChanged];
            return;
        }
        if (s->_current == s->_launch)
            [s->_launch showStatus:[TGLErrorText messageForError:error] spinning:NO retry:YES];
    }];
}

/* ---- api keys ---- */

- (void)keysStateChanged { [self startConnect]; }

/* No pair anywhere (a public build, first launch): this is the first screen, and nothing connects before it is saved. */
- (void)showFirstKeysScreen
{
    __weak TGLRootViewController *weakSelf = self;
    TGLApiKeysViewController *vc;
    if (_keysNav && _current == _keysNav) return;
    vc = [[TGLApiKeysViewController alloc] init];
    vc.mandatory = YES;
    vc.doneHandler = ^{ [weakSelf startConnect]; };        /* keysState is Ready by now: connects and shows the launch screen */
    _keysNav = [[UINavigationController alloc] initWithRootViewController:vc];
    [self showChild:_keysNav];
}

/* Telegram refused the pair (while connecting, or on the first call of the login). The login is untouched: the keys screen opens
 * with the api_id filled in, and after saving the connection starts again (the phone number typed meanwhile is still there). */
- (void)keysRejected:(NSNotification *)n
{
    BOOL flood = [[[n userInfo] objectForKey:TGLClientKeysFloodKey] boolValue];
    if (_keysModal) return;
    if (_current == _launch) {                       /* if the screen is dismissed, the launch screen still leads back to it */
        _launchOffersKeys = YES;
        _launch.retryTitle = NSLocalizedString(@"launch.keys_button", nil);
        [_launch showStatus:NSLocalizedString(@"launch.keys_rejected", nil) spinning:NO retry:YES];
    }
    [self presentKeysWithNotice:flood ? NSLocalizedString(@"keys.rejected.flood", nil) : NSLocalizedString(@"keys.rejected", nil)];
}

- (void)presentKeysWithNotice:(NSString *)notice
{
    __weak TGLRootViewController *weakSelf = self;
    TGLApiKeysViewController *vc;
    UIViewController *top = self;
    if (_keysModal) return;
    vc = [[TGLApiKeysViewController alloc] init];
    vc.modal = YES;
    vc.noticeText = notice ? notice : NSLocalizedString(@"keys.rejected", nil);
    vc.prefillAPIID = [TGLApiKeys currentAPIID];
    vc.doneHandler = ^{
        TGLRootViewController *s = weakSelf;
        [s dismissKeysModal];
        [s startConnect];                            /* asks the client to connect again (a failed connect had stopped it) */
    };
    vc.cancelHandler = ^{ [weakSelf dismissKeysModal]; };
    _keysModal = [[UINavigationController alloc] initWithRootViewController:vc];
    if (TGLIsPad()) _keysModal.modalPresentationStyle = UIModalPresentationFormSheet;
    while (top.presentedViewController) top = top.presentedViewController;
    [top presentViewController:_keysModal animated:YES completion:nil];
}

- (void)popLoginTop { [_loginNav popViewControllerAnimated:YES]; [self startConnect]; }

- (void)dismissKeysModal
{
    UINavigationController *m = _keysModal;
    _keysModal = nil;
    [m.presentingViewController dismissViewControllerAnimated:YES completion:nil];
}

- (void)connectionChanged
{
    if (_current != _launch || !_launch) return;
    switch ([[TGLClient sharedClient] connectionState]) {
    case TGLConnectionStateWaiting:
        [_launch showStatus:NSLocalizedString(@"launch.waiting", nil) spinning:YES retry:NO];
        break;
    case TGLConnectionStateConnecting:
        [_launch showStatus:NSLocalizedString(@"launch.connecting", nil) spinning:YES retry:NO];
        break;
    default:
        break;
    }
}

- (void)loginChanged { [self route]; }

/* The user switched server (TGLClient already dropped every snapshot, picture and address book info of the old one): nothing
 * of the old account may stay on screen, so the whole tree is thrown away and the launch screen starts again. */
- (void)environmentChanged
{
    [_keyAlert setDelegate:nil];
    [_keyAlert dismissWithClickedButtonIndex:[_keyAlert cancelButtonIndex] animated:NO];
    _keyAlert = nil;
    [_deleteSheet setDelegate:nil];
    [_deleteSheet dismissWithClickedButtonIndex:[_deleteSheet cancelButtonIndex] animated:NO];
    _deleteSheet = nil;
    _keyPromptVisible = NO;
    _keysModal = nil;
    [_split closeChat];
    [self dismissViewControllerAnimated:NO completion:nil];       /* a photo viewer or other modal screen */
    _split = nil; _main = nil;
    _loginNav = nil; _tabs = nil; _chatsNav = nil; _welcome = nil; _phone = nil;
    [self showChild:_launch];
    [self startConnect];
    [self route];
}

/* ---- routing ---- */

- (void)route
{
    TGLLoginInfo *info = [[TGLClient sharedClient] loginInfo];
    if (!info) return;
    if (info.state == TGLLoginStateReady) {
        if (!_main || _current != _main) {
            _loginNav = nil; _welcome = nil; _phone = nil;
            [self showChild:[self makeMain]];
        }
        return;
    }
    if (_current != _loginNav) {
        _includeWelcome = (info.state == TGLLoginStatePhone);
        if (_split) {                                 /* logout: no chat or sheet of the old account stays */
            [_split closeChat];
            if (self.presentedViewController && !_keysModal) [self dismissViewControllerAnimated:NO completion:nil];
        }
        _split = nil;
        _main = nil;
        _tabs = nil;
        _chatsNav = nil;
        _welcome = nil;
        _phone = nil;
        _loginNav = [[UINavigationController alloc] initWithRootViewController:[self rootForLogin]];
        [self showChild:_loginNav];
    }
    [self reconcileLoginStack:info.state];
}

- (TGLPhoneViewController *)phoneController
{
    if (!_phone) _phone = [[TGLPhoneViewController alloc] init];
    return _phone;
}

- (UIViewController *)rootForLogin
{
    __weak TGLRootViewController *weakSelf = self;
    if (!_includeWelcome) return [self phoneController];
    _welcome = [[TGLWelcomeViewController alloc] init];
    _welcome.startHandler = ^{
        TGLRootViewController *s = weakSelf;
        [s->_loginNav pushViewController:[s phoneController] animated:YES];
    };
    _welcome.keysHandler = ^{
        TGLRootViewController *s = weakSelf;
        TGLApiKeysViewController *vc = [[TGLApiKeysViewController alloc] init];
        vc.prefillAPIID = [TGLApiKeys currentAPIID];
        vc.doneHandler = ^{ [weakSelf popLoginTop]; };
        [s->_loginNav pushViewController:vc animated:YES];
    };
    _welcome.serverHandler = ^{
        TGLRootViewController *s = weakSelf;
        [s->_loginNav pushViewController:[[TGLServerViewController alloc] init] animated:YES];
    };
    return _welcome;
}

- (void)reconcileLoginStack:(TGLLoginState)state
{
    UIViewController *top = _loginNav.topViewController;
    NSMutableArray *stack = [NSMutableArray array];
    Class want = Nil;
    UIViewController *extra = nil;

    if (_includeWelcome && _welcome) [stack addObject:_welcome];
    [stack addObject:[self phoneController]];
    switch (state) {
    case TGLLoginStateCode:     want = [TGLCodeViewController class]; break;
    case TGLLoginStatePassword: want = [TGLPasswordViewController class]; break;
    case TGLLoginStateSignUp:   want = [TGLSignUpViewController class]; break;
    default: break;
    }
    if (want == Nil) {                                   /* PHONE */
        if (top == _welcome || top == _phone) return;
        [_loginNav setViewControllers:stack animated:YES];
        return;
    }
    if ([top isKindOfClass:want]) return;
    extra = [[want alloc] init];
    [stack addObject:extra];
    [_loginNav setViewControllers:stack animated:YES];
}

/* iPad: the same tabs, in the left column of the split. */
- (UIViewController *)makeMain
{
    UITabBarController *tabs = [self makeTabs];
    _split = TGLIsPad() ? [[TGLSplitViewController alloc] initWithMaster:tabs] : nil;
    _main = _split ? (UIViewController *)_split : tabs;
    return _main;
}

- (UITabBarController *)makeTabs
{
    UINavigationController *contacts, *chats, *calls, *settings;
    TGLContactsViewController *c = [[TGLContactsViewController alloc] init];
    TGLDialogsViewController *h = [[TGLDialogsViewController alloc] init];
    TGLCallsViewController *k = [[TGLCallsViewController alloc] init];
    TGLSettingsViewController *s = [[TGLSettingsViewController alloc] init];
    contacts = [[UINavigationController alloc] initWithRootViewController:c];
    chats = [[UINavigationController alloc] initWithRootViewController:h];
    calls = [[UINavigationController alloc] initWithRootViewController:k];
    settings = [[UINavigationController alloc] initWithRootViewController:s];
    contacts.tabBarItem = [[UITabBarItem alloc] initWithTitle:NSLocalizedString(@"tab.contacts", nil)
                                                        image:[TGLTheme tabIcon:@"contacts"] tag:0];
    chats.tabBarItem = [[UITabBarItem alloc] initWithTitle:NSLocalizedString(@"tab.chats", nil)
                                                     image:[TGLTheme tabIcon:@"chats"] tag:1];
    settings.tabBarItem = [[UITabBarItem alloc] initWithTitle:NSLocalizedString(@"tab.settings", nil)
                                                        image:[TGLTheme tabIcon:@"settings"] tag:3];
    calls.tabBarItem = [[UITabBarItem alloc] initWithTitle:NSLocalizedString(@"tab.calls", nil)
                                                     image:[TGLTheme tabIcon:@"calls"] tag:2];
    _tabs = [[UITabBarController alloc] init];
    _tabs.viewControllers = [NSArray arrayWithObjects:contacts, chats, calls, settings, nil];
    _tabs.selectedIndex = 1;
    _chatsNav = chats;
    _callsNav = calls;
    [[NSNotificationCenter defaultCenter] addObserver:self selector:@selector(updateCallsBadge) name:TGLCallLogDidChangeNotification object:nil];
    [self updateChatsBadge];
    [self updateCallsBadge];
    return _tabs;
}

/* Tab badge of the Calls tab: incoming calls missed since it was last open. */
- (void)updateCallsBadge
{
    NSInteger n = [TGLCalls shared].missedUnseen;
    _callsNav.tabBarItem.badgeValue = n > 0 ? [NSString stringWithFormat:@"%ld", (long)n] : nil;
}

/* Tab badge: unread messages of chats that are not muted. */
- (void)updateChatsBadge
{
    NSInteger n = [[TGLChats sharedChats] totalUnread];
    _chatsNav.tabBarItem.badgeValue = n > 0 ? [NSString stringWithFormat:@"%ld", (long)n] : nil;
}

- (BOOL)isMainScreenShown { return _main && _current == _main; }

- (BOOL)canShowBanner
{
    return [self isMainScreenShown] && !self.presentedViewController && !_keyAlert && !_deleteSheet;
}

- (void)openChat:(TGLPeer *)peer
{
    if (![self isMainScreenShown]) return;
    if (self.presentedViewController) [self dismissViewControllerAnimated:NO completion:nil];
    _tabs.selectedViewController = _chatsNav;
    if (!peer) {
        [_chatsNav popToRootViewControllerAnimated:NO];
        return;
    }
    if (_split) { [_split showPeer:peer]; return; }
    if ([_chatsNav.topViewController isKindOfClass:[TGLConversationViewController class]] &&
        [(TGLConversationViewController *)_chatsNav.topViewController showsChatOfPeer:peer]) return;
    [_chatsNav popToRootViewControllerAnimated:NO];
    [_chatsNav pushViewController:[[TGLConversationViewController alloc] initWithPeer:peer] animated:NO];
}

/* Swaps the top-level child with a short cross-fade. */
- (void)showChild:(UIViewController *)next
{
    UIViewController *old = _current;
    if (next == old) return;
    [self addChildViewController:next];
    next.view.frame = self.view.bounds;
    next.view.autoresizingMask = UIViewAutoresizingFlexibleWidth | UIViewAutoresizingFlexibleHeight;
    _current = next;
    if (!old) {
        [self.view addSubview:next.view];
        [next didMoveToParentViewController:self];
        return;
    }
    next.view.alpha = 0;
    [self.view addSubview:next.view];
    [old willMoveToParentViewController:nil];
    [UIView animateWithDuration:0.25 animations:^{ next.view.alpha = 1; }
                     completion:^(BOOL finished) {
        [old.view removeFromSuperview];
        [old removeFromParentViewController];
        [next didMoveToParentViewController:self];
    }];
}

/* ---- global alerts ---- */

- (void)loggedOut
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"loggedout.title", nil)
                                                message:NSLocalizedString(@"loggedout.message", nil) delegate:self
                                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
    a.tag = kAlertLoggedOut;
    [a show];
}

- (void)keyRejected
{
    UIAlertView *a;
    if (_keyPromptVisible) return;
    _keyPromptVisible = YES;
    a = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"keyrejected.title", nil)
                                   message:NSLocalizedString(@"keyrejected.message", nil) delegate:self
                         cancelButtonTitle:NSLocalizedString(@"keyrejected.retry", nil)
                         otherButtonTitles:NSLocalizedString(@"keyrejected.delete", nil), nil];
    a.tag = kAlertKeyRejected;
    _keyAlert = a;
    [a show];
}

- (void)alertView:(UIAlertView *)alert clickedButtonAtIndex:(NSInteger)index
{
    UIActionSheet *sheet;
    if (alert.tag != kAlertKeyRejected) return;
    if (index == [alert cancelButtonIndex]) {                 /* Try again */
        _keyPromptVisible = NO;
        [[TGLClient sharedClient] connectWithCompletion:nil];
        return;
    }
    sheet = [[UIActionSheet alloc] initWithTitle:NSLocalizedString(@"keyrejected.confirm", nil) delegate:self
                               cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                          destructiveButtonTitle:NSLocalizedString(@"keyrejected.confirm.delete", nil) otherButtonTitles:nil];
    sheet.tag = kSheetDeleteSession;
    _deleteSheet = sheet;
    if (TGLIsPad()) [sheet showFromRect:CGRectMake(CGRectGetMidX(self.view.bounds), CGRectGetMidY(self.view.bounds), 1, 1)
                                inView:self.view animated:YES];
    else [sheet showInView:self.view];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    TGLClient *client = [TGLClient sharedClient];
    if (sheet.tag != kSheetDeleteSession) return;
    if (index == [sheet destructiveButtonIndex]) {
        _keyPromptVisible = NO;
        [client resetWithCompletion:^(TGLLoginInfo *info, NSError *error) {
            [client connectWithCompletion:nil];            /* new handshake on a clean slate */
        }];
    } else {
        _keyPromptVisible = NO;
        [self keyRejected];                                 /* declined: ask again, nothing happens by itself */
    }
}

@end
