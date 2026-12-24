/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLPollUI.h. */
#import "TGLPollUI.h"
#import "TGLPollViewControllers.h"
#import "TGLErrorText.h"
#import "TGLClient.h"

@implementation TGLPollUI

+ (void (^)(NSError *))report
{
    return ^(NSError *error) {
        if (!error || [TGLErrorText isHandledGlobally:error] || [error code] == TGLClientErrorInterrupted) return;
        [[[UIAlertView alloc] initWithTitle:NSLocalizedString(@"app.name", nil) message:[TGLErrorText messageForError:error]
                                   delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil) otherButtonTitles:nil] show];
    };
}

+ (void)results:(TGLMessage *)m peer:(TGLPeer *)peer controller:(UIViewController *)vc
{
    [vc.navigationController pushViewController:[[TGLPollVotesViewController alloc] initWithPoll:m.poll messageID:m.messageID peer:peer]
                                       animated:YES];
}

/* An option or the button was chosen, by touch or from the VoiceOver sheet. */
+ (BOOL)act:(NSInteger)hit message:(TGLMessage *)m view:(UIView *)view peer:(TGLPeer *)peer controller:(UIViewController *)vc
{
    TGLPoll *p = m.poll;
    if (hit >= 0 && [p canVote]) {
        if (p.multiple) {
            TGLPollSetTicks(p.pollID, TGLPollTicks(p.pollID) ^ (1u << hit));
            [view setNeedsDisplay];
        } else {
            TGLPollVote(peer, m.messageID, 1u << hit, [self report]);
        }
        return YES;
    }
    if (hit == TGLPollHitVote) {
        unsigned ticks = TGLPollTicks(p.pollID);
        if (ticks && [p canVote]) {
            TGLPollSetTicks(p.pollID, 0);
            TGLPollVote(peer, m.messageID, ticks, [self report]);
        }
        return YES;
    }
    if ((hit == TGLPollHitResults || hit >= 0) && p.publicVoters && p.showsResults && p.total > 0) {
        [self results:m peer:peer controller:vc];
        return YES;
    }
    return NO;
}

/* VoiceOver cannot point at a drawing: the options are offered as the buttons of a sheet. */
+ (void)spoken:(TGLMessage *)m view:(UIView *)view peer:(TGLPeer *)peer controller:(UIViewController *)vc
{
    TGLPoll *p = m.poll;
    NSMutableArray *names = [NSMutableArray array], *hits = [NSMutableArray array];
    NSUInteger i;
    if ([p canVote]) {
        for (i = 0; i < [p.options count]; i++) {
            NSString *t = [[p.options objectAtIndex:i] text];
            if (p.multiple && (TGLPollTicks(p.pollID) & (1u << i))) t = [@"\u2713 " stringByAppendingString:t];
            [names addObject:t];
            [hits addObject:[NSNumber numberWithInteger:(NSInteger)i]];
        }
        if (p.multiple) {
            [names addObject:NSLocalizedString(@"poll.vote", nil)];
            [hits addObject:[NSNumber numberWithInteger:TGLPollHitVote]];
        }
    } else if (p.publicVoters && p.showsResults && p.total > 0) {
        [names addObject:NSLocalizedString(@"poll.view_results", nil)];
        [hits addObject:[NSNumber numberWithInteger:TGLPollHitResults]];
    }
    if (![names count]) return;
    TGLPollSheet(p.question, names, -1, vc.view, ^(NSInteger index) {
        if ((NSUInteger)index < [hits count])
            [self act:[[hits objectAtIndex:(NSUInteger)index] integerValue] message:m view:view peer:peer controller:vc];
    });
}

+ (BOOL)tap:(CGPoint)point row:(TGLChatRow *)row view:(UIView *)view peer:(TGLPeer *)peer controller:(UIViewController *)vc
{
    NSInteger hit;
    if (row.message.sendState != TGLSendStateNone) return NO;
    if (UIAccessibilityIsVoiceOverRunning()) {
        [self spoken:row.message view:view peer:peer controller:vc];
        return YES;
    }
    hit = [row.pollBubble hitAtPoint:point];
    if (hit == TGLPollHitNone) return NO;
    return [self act:hit message:row.message view:view peer:peer controller:vc];
}

+ (void)retract:(int32_t)messageID peer:(TGLPeer *)peer controller:(UIViewController *)vc
{
    TGLPollVote(peer, messageID, 0, [self report]);
}

+ (void)stop:(int32_t)messageID peer:(TGLPeer *)peer controller:(UIViewController *)vc
{
    TGLPollSheet(NSLocalizedString(@"poll.stop.ask", nil), [NSArray arrayWithObject:NSLocalizedString(@"poll.menu.stop", nil)], 0, vc.view,
                 ^(NSInteger index) { TGLPollStopPoll(peer, messageID, [self report]); });
}

+ (void)createInPeer:(TGLPeer *)peer broadcast:(BOOL)broadcast replyTo:(int32_t)replyTo controller:(UIViewController *)vc
                sent:(void (^)(void))sent
{
    TGLPollCreateViewController *form = [[TGLPollCreateViewController alloc] initWithPeer:peer broadcast:broadcast replyTo:replyTo sent:sent];
    UINavigationController *nav = [[UINavigationController alloc] initWithRootViewController:form];
    nav.modalPresentationStyle = UIModalPresentationFormSheet;
    [vc presentViewController:nav animated:YES completion:nil];
}
@end
