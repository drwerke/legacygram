/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLFileOpener.m */
#import "TGLFileOpener.h"
#import "TGLImageFile.h"
#import "TGLImagesInternal.h"
#import "TGLShared.h"
#import "TGLClient.h"
#import <QuickLook/QuickLook.h>
#import <MobileCoreServices/MobileCoreServices.h>
#include "tgl_filename.h"
#include "tgl_media.h"

NSString *const TGLFileOpenerDidChangeNotification = @"TGLFileOpenerDidChange";
NSString *const TGLFileOpenerFailedNotification = @"TGLFileOpenerFailed";

#define TGL_FILE_SPARE (50LL << 20)          /* free space left for the system after our copy and the other app's */

static NSString *TGLOpenFolder(void) { return [NSTemporaryDirectory() stringByAppendingPathComponent:@"tglopen"]; }

static const char *TGLCString(NSString *s) { const char *c = [s UTF8String]; return c ? c : ""; }

/* The type other apps are matched by: from the ending, else from the MIME type. nil when neither is known to the system. */
static NSString *TGLTypeForFile(NSString *name, NSString *mime)
{
    NSString *ext = [name pathExtension], *uti = nil;
    if ([ext length])
        uti = CFBridgingRelease(UTTypeCreatePreferredIdentifierForTag(kUTTagClassFilenameExtension, (__bridge CFStringRef)ext, NULL));
    if ((!uti || [uti hasPrefix:@"dyn."]) && [mime length]) {
        NSString *m = CFBridgingRelease(UTTypeCreatePreferredIdentifierForTag(kUTTagClassMIMEType, (__bridge CFStringRef)mime, NULL));
        if (m && ![m hasPrefix:@"dyn."]) uti = m;
    }
    return uti;
}

/* A safe name; one without an ending gets the ending of its MIME type, so that other apps know what it is. */
static NSString *TGLSafeName(NSString *name, NSString *mime)
{
    char out[TGL_FILENAME_MAX + 1];
    NSString *safe;
    tgl_filename_sanitize(TGLCString(name), out, sizeof out);
    safe = [NSString stringWithUTF8String:out];
    if (!safe) safe = @"file";
    if (![[safe pathExtension] length] && [mime length]) {
        NSString *uti = TGLTypeForFile(@"", mime);
        NSString *ext = uti ? CFBridgingRelease(UTTypeCopyPreferredTagWithClass((__bridge CFStringRef)uti, kUTTagClassFilenameExtension)) : nil;
        if ([ext length]) safe = [safe stringByAppendingPathExtension:ext];
    }
    return safe;
}

/* A new private folder with an empty protected file of that name in it; nil when the disk refuses. */
static NSString *TGLNewFile(NSString *name, NSData *data)
{
    NSFileManager *fm = [NSFileManager defaultManager];
    NSDictionary *protect = [NSDictionary dictionaryWithObject:NSFileProtectionCompleteUnlessOpen forKey:NSFileProtectionKey];
    CFUUIDRef uuid = CFUUIDCreate(NULL);
    NSString *dir = [TGLOpenFolder() stringByAppendingPathComponent:CFBridgingRelease(CFUUIDCreateString(NULL, uuid))], *path;
    CFRelease(uuid);
    if (![fm createDirectoryAtPath:dir withIntermediateDirectories:YES attributes:protect error:NULL]) return nil;
    [[NSURL fileURLWithPath:TGLOpenFolder() isDirectory:YES] setResourceValue:[NSNumber numberWithBool:YES]
                                                                      forKey:NSURLIsExcludedFromBackupKey error:NULL];
    path = [dir stringByAppendingPathComponent:name];
    if (![fm createFileAtPath:path contents:data attributes:protect]) {
        [fm removeItemAtPath:dir error:NULL];
        return nil;
    }
    return path;
}

@interface TGLFileOpener () <UIActionSheetDelegate, UIAlertViewDelegate, UIDocumentInteractionControllerDelegate,
                             QLPreviewControllerDataSource, QLPreviewControllerDelegate>
@end

@implementation TGLFileOpener {
    /* the one file being downloaded or offered */
    TGLPeer *_peer;
    TGLMessage *_message;
    NSString *_path, *_jobKey;
    BOOL _ready, _sending;
    float _fraction;
    NSUInteger _gen;
    /* where the menus come from */
    __weak UIViewController *_presenter;
    __weak UIView *_view;
    CGRect _rect;
    UIActionSheet *_sheet;
    UIAlertView *_warning;
    NSInteger _previewIndex, _openIndex;
    UIDocumentInteractionController *_doc;
    __weak QLPreviewController *_preview;
}

+ (TGLFileOpener *)shared
{
    static TGLFileOpener *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ shared = [[TGLFileOpener alloc] init]; });
    return shared;
}

+ (void)removeAllFiles { [[NSFileManager defaultManager] removeItemAtPath:TGLOpenFolder() error:NULL]; }

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        [nc addObserver:self selector:@selector(sessionEnded) name:TGLClientEnvironmentDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(sessionEnded) name:TGLClientLoggedOutNotification object:nil];
        [nc addObserver:self selector:@selector(dismissMenus) name:UIApplicationWillChangeStatusBarOrientationNotification object:nil];
    }
    return self;
}

- (void)postChange { [[NSNotificationCenter defaultCenter] postNotificationName:TGLFileOpenerDidChangeNotification object:self]; }

- (void)fail:(NSString *)text
{
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLFileOpenerFailedNotification object:self
                                                      userInfo:[NSDictionary dictionaryWithObject:text forKey:@"text"]];
}

- (void)dismissMenus
{
    UIActionSheet *sheet = _sheet;
    _sheet = nil;
    [sheet dismissWithClickedButtonIndex:[sheet cancelButtonIndex] animated:NO];
    [_doc dismissMenuAnimated:NO];
}

/* Stops the download and forgets the file; its folder goes too. */
- (void)discard
{
    BOOL changed = _jobKey != nil;
    _gen++;
    if (_jobKey) [[TGLClient sharedClient] cancelMediaJobKey:_jobKey];
    _jobKey = nil;
    [self dismissMenus];
    _doc.delegate = nil;
    _doc = nil;
    [_warning dismissWithClickedButtonIndex:[_warning cancelButtonIndex] animated:NO];
    _warning = nil;
    if (_path) [[NSFileManager defaultManager] removeItemAtPath:[_path stringByDeletingLastPathComponent] error:NULL];
    _path = nil;
    _peer = nil;
    _message = nil;
    _ready = _sending = NO;
    if (changed) [self postChange];
}

- (void)sessionEnded
{
    QLPreviewController *preview = _preview;
    [preview dismissViewControllerAnimated:NO completion:nil];
    [self discard];
    [TGLFileOpener removeAllFiles];
}

/* Another app may still be copying the file: it is then left for -didEndSending (or the next launch). */
- (void)stopForPeer:(TGLPeer *)peer
{
    if (_peer && [_peer isEqual:peer] && !_sending && !_preview) [self discard];
}

- (void)close { if (!_peer && !_sending) [self discard]; }
- (BOOL)holdsTemporaryFile { return _path != nil || _sending; }

- (float)downloadFractionForPeer:(TGLPeer *)peer messageID:(int32_t)messageID
{
    if (_jobKey && _message.messageID == messageID && [_peer isEqual:peer]) return _fraction;
    return [[TGLImageFile shared] downloadFractionForPeer:peer messageID:messageID];
}

- (void)tapMessage:(TGLMessage *)m peer:(TGLPeer *)peer presenter:(UIViewController *)presenter rect:(CGRect)rect view:(UIView *)view
{
    BOOL same;
    long long size, freeBytes;
    NSDictionary *fs;
    if (!peer || m.messageID <= 0) return;
    if (m.hasImage && m.imageDownload) {                 /* a picture we show ourselves: the viewer has its own "Open In" */
        if (_jobKey) [self discard];
        [[TGLImageFile shared] tapMessage:m peer:peer presenter:presenter];
        return;
    }
    if (!m.hasFile) { [self fail:NSLocalizedString(@"file.not_ready", nil)]; return; }
    same = _peer && _message.messageID == m.messageID && [_peer isEqual:peer];
    if (same && _jobKey) { [self discard]; return; }                        /* the second tap cancels */
    [[TGLImageFile shared] stop];
    _presenter = presenter;
    _view = view;
    _rect = rect;
    if (same && _ready && [[NSFileManager defaultManager] fileExistsAtPath:_path]) { [self showMenu]; return; }
    [self discard];
    size = m.fileSize;
    if (size <= 0 || size > TGL_MEDIA_MAX_DOC) {
        [self fail:[NSString stringWithFormat:NSLocalizedString(@"file.too_big", nil),
                    [NSByteCountFormatter stringFromByteCount:TGL_MEDIA_MAX_DOC countStyle:NSByteCountFormatterCountStyleFile]]];
        return;
    }
    fs = [[NSFileManager defaultManager] attributesOfFileSystemForPath:NSTemporaryDirectory() error:NULL];
    freeBytes = [[fs objectForKey:NSFileSystemFreeSize] longLongValue];
    if (fs && freeBytes < 2 * size + TGL_FILE_SPARE) {
        [self fail:[NSString stringWithFormat:NSLocalizedString(@"file.no_space", nil),
                    [NSByteCountFormatter stringFromByteCount:2 * size + TGL_FILE_SPARE countStyle:NSByteCountFormatterCountStyleFile]]];
        return;
    }
    _peer = peer;
    _message = m;
    if (tgl_filename_risky(TGLCString(TGLSafeName(m.fileName, m.fileMime)), TGLCString(m.fileMime))) {
        _warning = [[UIAlertView alloc] initWithTitle:NSLocalizedString(@"file.risky.title", nil) message:NSLocalizedString(@"file.risky.body", nil)
                                             delegate:self cancelButtonTitle:NSLocalizedString(@"alert.cancel", nil)
                                    otherButtonTitles:NSLocalizedString(@"file.risky.download", nil), nil];
        [_warning show];
        return;
    }
    [self start];
}

- (void)alertView:(UIAlertView *)alert clickedButtonAtIndex:(NSInteger)index
{
    if (alert != _warning) return;
    _warning = nil;
    if (index == alert.cancelButtonIndex) [self discard];
    else [self start];
}

- (void)start
{
    __weak TGLFileOpener *weak = self;
    NSUInteger gen;
    TGLMediaJob *job;
    if (!_peer) return;
    if (![[TGLClient sharedClient] networkPossible]) { [self discard]; [self fail:NSLocalizedString(@"file.net", nil)]; return; }
    _path = TGLNewFile(TGLSafeName(_message.fileName, _message.fileMime), nil);
    if (!_path) { [self discard]; [self fail:NSLocalizedString(@"file.disk", nil)]; return; }
    gen = ++_gen;
    _fraction = 0;
    _jobKey = [NSString stringWithFormat:@"FD|%lu", (unsigned long)gen];
    job = [[TGLMediaJob alloc] init];
    job.key = _jobKey;
    job.path = _path;
    job.peerType = _peer.type;
    job.peerID = _peer.peerID;
    job.messageID = _message.messageID;
    job.priority = 2;                               /* the user asked for it */
    job.progress = ^(float f) {                     /* client thread */
        dispatch_async(dispatch_get_main_queue(), ^{ [weak progress:f generation:gen]; });
    };
    job.completion = ^(NSData *unused, TGLMediaStatus st) {
        dispatch_async(dispatch_get_main_queue(), ^{ [weak finished:st generation:gen]; });
    };
    [[TGLClient sharedClient] submitMediaJob:job];
    [self postChange];
}

- (void)progress:(float)f generation:(NSUInteger)gen
{
    if (gen != _gen || !_jobKey) return;
    _fraction = f;
    [self postChange];
}

- (void)finished:(TGLMediaStatus)status generation:(NSUInteger)gen
{
    UIViewController *p = _presenter;
    if (gen != _gen || !_jobKey) return;
    if (status != TGLMediaStatusOK) {
        NSString *text = status == TGLMediaStatusNet ? NSLocalizedString(@"file.net", nil)
                       : status == TGLMediaStatusDisk ? NSLocalizedString(@"file.disk", nil) : NSLocalizedString(@"file.failed", nil);
        [self discard];
        if (status != TGLMediaStatusAborted) [self fail:text];
        return;
    }
    _jobKey = nil;
    _ready = YES;
    [self postChange];
    /* The menu only where the user still is; otherwise the next tap shows it. */
    if (p.view.window && !p.presentedViewController && _view.window &&
        [UIApplication sharedApplication].applicationState == UIApplicationStateActive &&
        ([[TGLChats sharedChats].openPeer isEqual:_peer] || [TGLSharedSession isShowingPeer:_peer]))
        [self showMenu];
}

- (NSURL *)fileURL { return _path ? [NSURL fileURLWithPath:_path] : nil; }

- (void)showMenu
{
    UIView *view = _view;
    NSString *name = [_path lastPathComponent];
    if (!_path || !view.window) return;
    [self dismissMenus];
    _sheet = [[UIActionSheet alloc] init];
    _sheet.delegate = self;
    _sheet.title = name;
    _previewIndex = -1;
    if (tgl_filename_previewable(TGLCString(name), TGLCString(_message.fileMime)) && [QLPreviewController canPreviewItem:[self fileURL]])
        _previewIndex = [_sheet addButtonWithTitle:NSLocalizedString(@"file.preview", nil)];
    _openIndex = [_sheet addButtonWithTitle:NSLocalizedString(@"file.open_in", nil)];
    _sheet.cancelButtonIndex = [_sheet addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    if (UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad) [_sheet showFromRect:_rect inView:view animated:YES];
    else [_sheet showInView:view.window];
}

- (void)actionSheet:(UIActionSheet *)sheet clickedButtonAtIndex:(NSInteger)index
{
    if (sheet != _sheet) return;
    _sheet = nil;
    if (index < 0 || index == sheet.cancelButtonIndex || !_path) return;
    /* Not while the sheet is still on its way out. */
    if (index == _previewIndex) [self performSelector:@selector(showPreview) withObject:nil afterDelay:0];
    else if (index == _openIndex) [self performSelector:@selector(showOpenIn) withObject:nil afterDelay:0];
}

- (void)showPreview
{
    UIViewController *p = _presenter;
    QLPreviewController *preview;
    if (!_path || !p.view.window || p.presentedViewController) return;
    preview = [[QLPreviewController alloc] init];
    preview.dataSource = self;
    preview.delegate = self;
    preview.modalPresentationStyle = UIModalPresentationFullScreen;
    _preview = preview;
    [p presentViewController:preview animated:YES completion:nil];
}

- (NSInteger)numberOfPreviewItemsInPreviewController:(QLPreviewController *)controller { return _path ? 1 : 0; }
- (id<QLPreviewItem>)previewController:(QLPreviewController *)controller previewItemAtIndex:(NSInteger)index { return [self fileURL]; }

- (void)previewControllerDidDismiss:(QLPreviewController *)controller
{
    _preview = nil;
    if (!_sending) [self discard];
}

- (UIDocumentInteractionController *)documentControllerForPath:(NSString *)path mime:(NSString *)mime
{
    UIDocumentInteractionController *doc = [UIDocumentInteractionController interactionControllerWithURL:[NSURL fileURLWithPath:path]];
    NSString *uti = TGLTypeForFile([path lastPathComponent], mime);
    if (uti) doc.UTI = uti;
    doc.name = [path lastPathComponent];
    doc.delegate = self;
    return doc;
}

- (void)noApp
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:nil message:NSLocalizedString(@"file.no_app", nil) delegate:nil
                                      cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil];
    [a show];
}

- (void)showOpenIn
{
    UIView *view = _view;
    BOOL shown;
    if (!_path || !view.window) return;
    _doc = [self documentControllerForPath:_path mime:_message.fileMime];
    if (UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad) shown = [_doc presentOpenInMenuFromRect:_rect inView:view animated:YES];
    else shown = [_doc presentOpenInMenuFromRect:CGRectZero inView:view.window animated:YES];
    if (!shown) [self noApp];
}

- (BOOL)openData:(NSData *)data name:(NSString *)name mime:(NSString *)mime fromItem:(UIBarButtonItem *)item view:(UIView *)view
{
    BOOL shown;
    if (!_sending) [self discard];
    _path = TGLNewFile(TGLSafeName(name, mime), data);
    if (!_path) { [self fail:NSLocalizedString(@"file.disk", nil)]; return NO; }
    _doc = [self documentControllerForPath:_path mime:mime];
    if (UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad) shown = [_doc presentOpenInMenuFromBarButtonItem:item animated:YES];
    else shown = [_doc presentOpenInMenuFromRect:CGRectZero inView:view animated:YES];
    if (!shown) [self noApp];
    return YES;
}

- (void)documentInteractionController:(UIDocumentInteractionController *)controller willBeginSendingToApplication:(NSString *)app
{
    if (controller == _doc) _sending = YES;
}

- (void)documentInteractionController:(UIDocumentInteractionController *)controller didEndSendingToApplication:(NSString *)app
{
    if (controller != _doc) return;
    _sending = NO;
    [self performSelector:@selector(discard) withObject:nil afterDelay:0];        /* not from inside its own delegate call */
}

+ (NSString *)badgeForName:(NSString *)name mime:(NSString *)mime
{
    NSString *ext = [[TGLSafeName(name, mime) pathExtension] uppercaseString];
    if ([mime hasPrefix:@"audio/"]) return @"\u266B";
    return [ext length] && [ext length] <= 4 ? ext : @"\u2022\u2022\u2022";
}

+ (UIColor *)badgeColorForName:(NSString *)name mime:(NSString *)mime
{
    if ([mime hasPrefix:@"audio/"]) return [UIColor colorWithRed:0.90 green:0.55 blue:0.20 alpha:1];
    if ([[[name pathExtension] lowercaseString] isEqualToString:@"pdf"]) return [UIColor colorWithRed:0.85 green:0.25 blue:0.22 alpha:1];
    return [UIColor colorWithRed:0.36 green:0.56 blue:0.77 alpha:1];
}

@end
