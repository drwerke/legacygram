/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLLinks.h. */
#import "TGLLinks.h"
#import "TGLChats.h"
#import "TGLConversationViewController.h"
#import "TGLInviteLinks.h"
#import "TGLSplitViewController.h"

/* Letters, digits and underscore, 4 to 32, a letter first; not one of the words that start other kinds of t.me addresses. */
static BOOL TGLIsUsername(NSString *s)
{
    NSUInteger i, n = [s length];
    if (n < 4 || n > 32) return NO;
    for (i = 0; i < n; i++) {
        unichar c = [s characterAtIndex:i];
        BOOL letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!letter && (i == 0 || !((c >= '0' && c <= '9') || c == '_'))) return NO;
    }
    return ![[NSArray arrayWithObjects:@"joinchat", @"share", @"addstickers", @"addemoji", @"addtheme", @"addlist", @"proxy", @"socks",
              @"login", @"confirmphone", @"setlanguage", @"invoice", @"boost", @"giftcode", @"contact", nil] containsObject:[s lowercaseString]];
}

NSString *TGLLinkUsername(NSURL *url)
{
    NSString *host = [[url host] lowercaseString], *scheme = [[url scheme] lowercaseString], *path;
    if (!([scheme isEqualToString:@"http"] || [scheme isEqualToString:@"https"])) return nil;
    if (!([host isEqualToString:@"t.me"] || [host isEqualToString:@"telegram.me"])) return nil;
    if ([url query] || [url fragment]) return nil;                      /* bot parameters and the like: not handled here */
    path = [url path];
    if ([path hasPrefix:@"/"]) path = [path substringFromIndex:1];
    return TGLIsUsername(path) ? path : nil;
}

static void TGLSafari(NSURL *url)
{
    NSString *s = [[url scheme] lowercaseString];
    if ([s isEqualToString:@"http"] || [s isEqualToString:@"https"] || [s isEqualToString:@"mailto"] || [s isEqualToString:@"tel"])
        [[UIApplication sharedApplication] openURL:url];
}

/* The open chat is global: the new conversation takes the place of the one on screen instead of covering it. */
void TGLLinksShowPeer(TGLPeer *peer, UIViewController *from)
{
    UINavigationController *nav = from.navigationController;
    NSMutableArray *stack;
    /* in a discussion the open peer is its group: a link to the group itself must still lead there */
    if (!([from isKindOfClass:[TGLConversationViewController class]] && ((TGLConversationViewController *)from).threadMode) &&
        [peer isEqual:[TGLChats sharedChats].openPeer]) return;
    if ([TGLSplitViewController showPeer:peer]) return;
    if (nav.topViewController != from) return;                          /* the user went elsewhere meanwhile */
    stack = [NSMutableArray arrayWithArray:nav.viewControllers];
    if ([from isKindOfClass:[TGLConversationViewController class]]) {
        [(TGLConversationViewController *)from closeChat];
        [stack removeLastObject];
    }
    [stack addObject:[[TGLConversationViewController alloc] initWithPeer:peer]];
    [nav setViewControllers:stack animated:YES];
}

static void TGLResolve(NSString *name, NSURL *fallback, UIViewController *from)
{
    __weak UIViewController *weak = from;
    [[TGLChats sharedChats] resolveUsername:name completion:^(TGLPeer *peer, NSError *error) {
        UIViewController *vc = weak;
        if (!vc || !vc.view.window) return;
        if (peer) TGLLinksShowPeer(peer, vc);
        else TGLSafari(fallback);
    }];
}

void TGLLinksOpen(NSURL *url, UIViewController *from)
{
    NSString *name = TGLLinkUsername(url);
    if ([TGLInviteLinks openURL:[url absoluteString] fromViewController:from]) return;
    if (name) TGLResolve(name, url, from);
    else TGLSafari(url);
}

void TGLLinksOpenUsername(NSString *name, UIViewController *from)
{
    NSURL *web;
    if (!TGLIsUsername(name) && [name length] > 32) return;
    web = [NSURL URLWithString:[@"https://t.me/" stringByAppendingString:[name stringByAddingPercentEscapesUsingEncoding:NSUTF8StringEncoding]]];
    TGLResolve(name, web, from);
}
