/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLFileFlow.m */
#import "TGLFileFlow.h"
#import "TGLClient.h"
#import "TGLErrorText.h"
#import "TGLFilePreviewViewController.h"
#import "TGLFileSend.h"
#import "TGLForwardPickerViewController.h"
#import "TGLRootViewController.h"
#import "TGLSendFiles.h"
#import "TGLSplitViewController.h"
#include "tgl_chats.h"
#include "tgl_outfile.h"

#define TGL_WAIT_TICKS 40          /* half seconds to wait for a screen that can tell whether we are logged in */

@implementation TGLFileFlow {
    TGLOutFile *_incoming;          /* handed to us and not yet sent */
    NSTimer *_timer;
    int _ticks;
    UINavigationController *_nav;
    TGLFilePreviewViewController *_preview;
    NSUInteger _token;              /* a late completion of an abandoned flow is dropped */
}

+ (TGLFileFlow *)shared
{
    static TGLFileFlow *f;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ f = [[TGLFileFlow alloc] init]; });
    return f;
}

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        [nc addObserver:self selector:@selector(abort) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(abort) name:TGLClientEnvironmentDidChangeNotification object:nil];
    }
    return self;
}

+ (void)cleanInboxExcept:(NSURL *)keep
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSString *home = NSHomeDirectory(), *tmp = NSTemporaryDirectory(), *kept = [keep lastPathComponent];
    NSMutableArray *folders = [NSMutableArray array];
    /* Installed as a system app there is no sandbox: these folders are shared with other apps and are not ours to empty. What is
     * handed to us leaves the Inbox at once anyway. */
    if ([home rangeOfString:@"/Applications/"].location == NSNotFound) return;
    [folders addObject:[home stringByAppendingPathComponent:@"Documents/Inbox"]];
    for (NSString *n in [fm contentsOfDirectoryAtPath:tmp error:NULL])
        if ([n hasSuffix:@"-Inbox"]) [folders addObject:[tmp stringByAppendingPathComponent:n]];
    for (NSString *d in folders)
        for (NSString *n in [fm contentsOfDirectoryAtPath:d error:NULL])
            if (![n isEqualToString:kept]) [fm removeItemAtPath:[d stringByAppendingPathComponent:n] error:NULL];
}

- (TGLRootViewController *)root
{
    UIViewController *r = [[[[UIApplication sharedApplication] delegate] window] rootViewController];
    return [r isKindOfClass:[TGLRootViewController class]] ? (TGLRootViewController *)r : nil;
}

- (void)alert:(NSString *)text
{
    [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:text delegate:nil
                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
}

/* The chat picker or a preview goes away and nothing of the file stays. */
- (void)abort
{
    _token++;
    [_timer invalidate];
    _timer = nil;
    [_incoming discard];
    _incoming = nil;
    [self closeScreens];
}

- (void)closeScreens
{
    if (_nav.presentingViewController) [_nav.presentingViewController dismissViewControllerAnimated:YES completion:nil];
    _preview.onSend = nil;
    _preview.onCancel = nil;
    _preview = nil;
    _nav = nil;
}

/* Cancelled by the user, or swiped away by a tap on a notification. */
- (void)forgetClosedScreens
{
    if (_nav && !_nav.presentingViewController) {
        _token++;
        [_incoming discard];
        _incoming = nil;
        _preview = nil;
        _nav = nil;
    }
}

- (BOOL)receiveURL:(NSURL *)url
{
    NSFileManager *fm = [NSFileManager defaultManager];
    TGLOutFile *f;
    NSString *dest;
    unsigned long long size;
    if (![url isFileURL] || !tgl_outfile_in_inbox([[url path] fileSystemRepresentation], [NSHomeDirectory() fileSystemRepresentation]))
        return NO;
    size = [[fm attributesOfItemAtPath:[url path] error:NULL] fileSize];
    if (size == 0 || size > TGL_FILE_MAX) {
        [fm removeItemAtURL:url error:NULL];
        [self alert:NSLocalizedString(size ? @"filesend.too_big" : @"filesend.unreadable", nil)];
        return YES;
    }
    f = [[TGLOutFile alloc] init];
    f.name = [url lastPathComponent];
    dest = [TGLFilePrep newPathForName:f.name];
    if (![fm moveItemAtPath:[url path] toPath:dest error:NULL]) {
        [fm removeItemAtURL:url error:NULL];
        [self alert:NSLocalizedString(@"filesend.unreadable", nil)];
        return YES;
    }
    [TGLSendFiles protect:dest];
    f.path = dest;
    f.size = (long long)size;
    [self abort];                              /* a newer file replaces one that still waits */
    _incoming = f;
    _ticks = 0;
    _timer = [NSTimer scheduledTimerWithTimeInterval:0.5 target:self selector:@selector(tick) userInfo:nil repeats:YES];
    return YES;
}

/* Waits for the app to be in front and on a screen that says whether there is an account. */
- (void)tick
{
    TGLRootViewController *root = [self root];
    TGLLoginInfo *info = [[TGLClient sharedClient] loginInfo];
    UIViewController *top = root;
    TGLOutFile *f = _incoming;
    NSUInteger token = _token;
    __weak TGLFileFlow *weak = self;
    if (!f || [[UIApplication sharedApplication] applicationState] != UIApplicationStateActive) return;
    if (![root isMainScreenShown]) {
        if ((info && info.state != TGLLoginStateReady) || ++_ticks > TGL_WAIT_TICKS) {
            [self abort];
            [self alert:NSLocalizedString(@"filesend.not_logged_in", nil)];
        }
        return;
    }
    while (top.presentedViewController) {
        if (top.presentedViewController.isBeingDismissed) return;
        top = top.presentedViewController;
    }
    if (top.isBeingPresented) return;
    [_timer invalidate];
    _timer = nil;
    dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
        [TGLFilePrep describe:f];
        dispatch_async(dispatch_get_main_queue(), ^{
            TGLFileFlow *s = weak;
            if (s && s->_token == token) [s pickChatFrom:top];
        });
    });
}

- (void)pickChatFrom:(UIViewController *)top
{
    __weak TGLFileFlow *weak = self;
    TGLForwardPickerViewController *pick;
    pick = [[TGLForwardPickerViewController alloc] initWithHandler:^(TGLPeer *to) { [weak previewIncomingTo:to]; }
                                                            cancel:^{ [weak abort]; }];
    pick.title = NSLocalizedString(@"filesend.choose_chat", nil);
    _nav = [[UINavigationController alloc] initWithRootViewController:pick];
    if (UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad) _nav.modalPresentationStyle = UIModalPresentationFormSheet;
    [top presentViewController:_nav animated:YES completion:nil];
}

- (NSString *)titleForPeer:(TGLPeer *)peer
{
    TGLChats *c = [TGLChats sharedChats];
    TGLDialog *d = [c dialogForPeer:peer];
    if (peer.type == TGLPeerTypeUser && peer.peerID == [[[TGLClient sharedClient] loginInfo] userID])
        return NSLocalizedString(@"chat.saved", nil);
    if (d) return d.title;
    for (TGLContact *k in c.contacts) if ([k.peer isEqual:peer]) return k.displayName;
    return NSLocalizedString(@"chat.unknown", nil);
}

- (void)previewIncomingTo:(TGLPeer *)to
{
    TGLDialog *d = [[TGLChats sharedChats] dialogForPeer:to];
    TGLOutFile *f = _incoming;
    __weak TGLFileFlow *weak = self;
    if (!f) return;
    if (d && !d.canFiles) { [self alert:NSLocalizedString(@"error.files_forbidden", nil)]; return; }
    _preview = [[TGLFilePreviewViewController alloc] initWithName:f.name bytes:f.size destination:[self titleForPeer:to]
                                                        thumbnail:[f.thumb length] ? [UIImage imageWithData:f.thumb] : nil
                                                      offersPlace:NO];
    _preview.onSend = ^(NSString *caption, BOOL removePlace) {
        TGLFileFlow *s = weak;
        if (!s || !s->_incoming) return;
        s->_incoming = nil;                 /* the client's from here */
        [s send:f caption:caption replyTo:0 to:to];
        [s closeScreens];
        [[s root] openChat:to];
    };
    _preview.onCancel = ^{ [weak abort]; };
    [_nav pushViewController:_preview animated:YES];
}

- (void)send:(TGLOutFile *)f caption:(NSString *)caption replyTo:(int32_t)replyTo to:(TGLPeer *)to
{
    __weak TGLFileFlow *weak = self;
    [[TGLClient sharedClient] sendFile:f caption:caption replyTo:replyTo peerType:to.type peerID:to.peerID
                            completion:^(NSError *error) {
        if (error && ![TGLErrorText isHandledGlobally:error]) [weak alert:[TGLErrorText messageForError:error]];
    }];
}

- (void)sendAssetURL:(NSURL *)url peer:(TGLPeer *)peer replyTo:(int32_t)replyTo from:(UIViewController *)host
{
    __weak TGLFileFlow *weak = self;
    __weak UIViewController *weakHost = host;
    NSUInteger token;
    [self forgetClosedScreens];
    if (_incoming || _nav) return;
    token = ++_token;
    [TGLFilePrep inspectAssetURL:url completion:^(NSString *name, long long bytes, id thumbnail) {
        TGLFileFlow *s = weak;
        if (!s || s->_token != token || !weakHost) return;
        if (!name && bytes <= 0) { [s alert:NSLocalizedString(@"filesend.unreadable", nil)]; return; }
        if (bytes > (long long)TGL_FILE_MAX) { [s alert:NSLocalizedString(@"filesend.too_big", nil)]; return; }
        [s previewAsset:url name:name ? name : @"file" bytes:bytes thumbnail:thumbnail peer:peer replyTo:replyTo from:weakHost tries:0];
    }];
}

- (void)previewAsset:(NSURL *)url name:(NSString *)name bytes:(long long)bytes thumbnail:(UIImage *)thumbnail peer:(TGLPeer *)peer
             replyTo:(int32_t)replyTo from:(UIViewController *)host tries:(int)tries
{
    __weak TGLFileFlow *weak = self;
    NSUInteger token = _token;
    if (host.presentedViewController) {                  /* the library picker is still sliding away */
        if (tries < 8)
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.25 * NSEC_PER_SEC)), dispatch_get_main_queue(), ^{
                TGLFileFlow *s = weak;
                if (s && s->_token == token)
                    [s previewAsset:url name:name bytes:bytes thumbnail:thumbnail peer:peer replyTo:replyTo from:host tries:tries + 1];
            });
        return;
    }
    _preview = [[TGLFilePreviewViewController alloc] initWithName:name bytes:bytes destination:[self titleForPeer:peer]
                                                        thumbnail:thumbnail offersPlace:YES];
    _preview.onCancel = ^{ [weak abort]; };
    _preview.onSend = ^(NSString *caption, BOOL removePlace) {
        TGLFileFlow *s = weak;
        if (!s) return;
        [s->_preview setBusy:YES];
        [TGLFilePrep prepareAssetURL:url removePlace:removePlace completion:^(TGLOutFile *f, TGLFilePrepError error) {
            TGLFileFlow *t = weak;
            if (!t || t->_token != token) { [f discard]; return; }           /* cancelled meanwhile */
            if (!f) {
                [t->_preview setBusy:NO];
                [t alert:[TGLFilePrep messageForError:error]];
                return;
            }
            [t send:f caption:caption replyTo:replyTo to:peer];
            [t closeScreens];
        }];
    };
    _nav = [[UINavigationController alloc] initWithRootViewController:_preview];
    if (UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad) _nav.modalPresentationStyle = UIModalPresentationFormSheet;
    [host presentViewController:_nav animated:YES completion:nil];
}

@end
