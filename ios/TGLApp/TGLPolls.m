/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLPolls.h. The work on the chat store runs as blocks on the client thread. */
#import "TGLPolls.h"
#import "TGLClient.h"
#import "TGLChatsInternal.h"
#import "TGLPlural.h"
#import "TGLSeen.h"
#import <objc/runtime.h>

@implementation TGLPollOption
@synthesize text, percent, voters, chosen, correct;
@end

@implementation TGLPoll
@synthesize pollID, question, solution, options, total, closeDate, closed, publicVoters, multiple, quiz, noRevote, showsResults, voted;

- (BOOL)openNow { return !closed && (!closeDate || [[NSDate date] timeIntervalSince1970] < closeDate); }
- (BOOL)canVote { return [self openNow] && !voted; }
- (BOOL)canRetract { return [self openNow] && voted && !quiz && !noRevote; }

- (NSString *)typeLine
{
    if (closed) return NSLocalizedString(@"poll.type.final", nil);
    if (quiz) return publicVoters ? NSLocalizedString(@"poll.type.quiz_public", nil) : NSLocalizedString(@"poll.type.quiz", nil);
    return publicVoters ? NSLocalizedString(@"poll.type.public", nil) : NSLocalizedString(@"poll.type.anonymous", nil);
}

- (NSString *)totalLine
{
    if (total < 0) return @"";
    if (!total) return NSLocalizedString(@"poll.votes.none", nil);
    return [TGLPlural stringForKey:@"poll.votes.count" count:total];
}

- (NSString *)copyText
{
    NSMutableString *s = [NSMutableString stringWithString:question];
    for (TGLPollOption *o in options) [s appendFormat:@"\n\u2022 %@", o.text];
    return s;
}
@end

static NSString *TGLPollStr(const char *s) { NSString *x = [NSString stringWithUTF8String:s]; return x ? x : @""; }

TGLPoll *TGLPollFrom(const tgl_poll *p)
{
    TGLPoll *x;
    NSMutableArray *a;
    int i, pct[TGL_POLL_MAX_OPTIONS];
    if (!p) return nil;
    x = [[TGLPoll alloc] init];
    a = [NSMutableArray arrayWithCapacity:p->n];
    tgl_poll_percents(p, pct);
    for (i = 0; i < p->n; i++) {
        TGLPollOption *o = [[TGLPollOption alloc] init];
        o.text = TGLPollStr(tgl_poll_text(p, i));
        o.percent = pct[i];
        o.voters = p->opt[i].voters;
        o.chosen = (p->opt[i].flags & TGL_POLL_CHOSEN) != 0;
        o.correct = (p->opt[i].flags & TGL_POLL_CORRECT) != 0;
        [a addObject:o];
    }
    x.pollID = p->id;
    x.question = TGLPollStr(tgl_poll_question(p));
    x.solution = TGLPollStr(tgl_poll_solution(p));
    x.options = a;
    x.total = p->total;
    x.closeDate = p->close_date;
    x.closed = (p->flags & TGL_POLL_CLOSED) != 0;
    x.publicVoters = (p->flags & TGL_POLL_PUBLIC) != 0;
    x.multiple = (p->flags & TGL_POLL_MULTIPLE) != 0;
    x.quiz = (p->flags & TGL_POLL_QUIZ) != 0;
    x.noRevote = (p->flags & TGL_POLL_NO_REVOTE) != 0;
    x.showsResults = tgl_poll_shows_results(p) != 0;
    x.voted = tgl_poll_chosen(p) != 0;
    return x;
}

static NSMutableDictionary *TGLTicks(void)
{
    static NSMutableDictionary *d;
    if (!d) d = [[NSMutableDictionary alloc] init];
    return d;
}

unsigned TGLPollTicks(int64_t pollID)
{
    return [[TGLTicks() objectForKey:[NSNumber numberWithLongLong:pollID]] unsignedIntValue];
}

void TGLPollSetTicks(int64_t pollID, unsigned mask)
{
    NSNumber *k = [NSNumber numberWithLongLong:pollID];
    if (mask) [TGLTicks() setObject:[NSNumber numberWithUnsignedInt:mask] forKey:k];
    else [TGLTicks() removeObjectForKey:k];
}

static tgl_peer TGLPollPeer(TGLPeer *peer)
{
    tgl_peer p;
    p.type = (tgl_peer_type)peer.type;
    p.id = peer.peerID;
    return p;
}

void TGLPollVote(TGLPeer *peer, int32_t messageID, unsigned mask, void (^completion)(NSError *))
{
    tgl_peer p = TGLPollPeer(peer);
    [[TGLClient sharedClient] storeLocal:YES work:^int(tgl_chats *s) { return tgl_chats_poll_begin(s, p, messageID, mask); }
                              completion:^(NSError *error) {
        if (error) { completion(error); return; }
        [[TGLClient sharedClient] storeLocal:NO work:^int(tgl_chats *s) { return tgl_chats_poll_send(s, p, messageID); }
                                  completion:^(NSError *sent) {
            if (sent)                                                     /* refused offline: nothing went out */
                [[TGLClient sharedClient] storeLocal:YES work:^int(tgl_chats *s) { tgl_chats_poll_undo(s, p, messageID); return TGL_OK; }
                                          completion:^(NSError *e) {}];
            completion(sent);
        }];
    }];
}

void TGLPollStopPoll(TGLPeer *peer, int32_t messageID, void (^completion)(NSError *))
{
    tgl_peer p = TGLPollPeer(peer);
    [[TGLClient sharedClient] storeLocal:NO work:^int(tgl_chats *s) { return tgl_chats_poll_stop(s, p, messageID); } completion:completion];
}

void TGLPollVotersLoad(TGLPeer *peer, int32_t messageID, NSInteger option, NSString *offset,
                       void (^completion)(NSArray *, NSString *, NSError *))
{
    tgl_peer p = TGLPollPeer(peer);
    NSString *from = [offset copy];
    NSMutableArray *readers = [NSMutableArray array];
    NSMutableString *next = [NSMutableString string];
    TGLChatsBuilder *builder = [[TGLChatsBuilder alloc] init];
    [[TGLClient sharedClient] storeLocal:NO work:^int(tgl_chats *s) {
        tgl_poll_voter_list *l = (tgl_poll_voter_list *)malloc(sizeof *l);
        int rc, i;
        if (!l) return TGL_ERR_MEM;
        rc = tgl_chats_poll_votes(s, p, messageID, (int)option, [from UTF8String], l);
        if (rc == TGL_OK) {
            for (i = 0; i < l->count; i++) {
                TGLSeenReader *x = [[TGLSeenReader alloc] init];
                x.userID = l->e[i].who.id;
                x.peerType = l->e[i].who.type;
                x.date = l->e[i].date;
                x.info = [builder profileFromStore:s peer:l->e[i].who].info;
                [readers addObject:x];
            }
            [next appendString:TGLPollStr(l->next)];
        }
        free(l);
        return rc;
    } completion:^(NSError *error) { completion(error ? nil : readers, next, error); }];
}

void TGLPollSendNew(TGLPeer *peer, NSString *question, NSArray *options, BOOL anonymous, BOOL multiple, BOOL quiz,
                    NSInteger correct, NSString *solution, int32_t replyTo, int64_t randomID,
                    void (^completion)(int64_t, NSError *))
{
    tgl_peer p = TGLPollPeer(peer);
    NSArray *opts = [options copy];
    NSString *q = [question copy], *why = [solution copy];
    __block int64_t rid = randomID;
    [[TGLClient sharedClient] storeLocal:NO work:^int(tgl_chats *s) {
        tgl_poll_new x;
        int i;
        memset(&x, 0, sizeof x);
        x.question = [q UTF8String];
        x.n = (int)MIN([opts count], (NSUInteger)TGL_POLL_NEW_MAX);
        for (i = 0; i < x.n; i++) x.option[i] = [[opts objectAtIndex:(NSUInteger)i] UTF8String];
        x.anonymous = anonymous;
        x.multiple = multiple;
        x.quiz = quiz;
        x.correct = (int)correct;
        x.solution = [why UTF8String];
        return tgl_chats_poll_create(s, p, &x, replyTo, &rid);
    } completion:^(NSError *error) { completion(rid, error); }];
}

@interface TGLPollSheetTarget : NSObject <UIActionSheetDelegate>
@property (nonatomic, copy) void (^picked)(NSInteger index);
@end

@implementation TGLPollSheetTarget
@synthesize picked;
- (void)actionSheet:(UIActionSheet *)sheet didDismissWithButtonIndex:(NSInteger)index
{
    if (index >= 0 && index != [sheet cancelButtonIndex] && picked) picked(index);
    picked = nil;
}
@end

void TGLPollSheet(NSString *title, NSArray *buttons, NSInteger destructive, UIView *view, void (^picked)(NSInteger))
{
    static char key;
    TGLPollSheetTarget *t = [[TGLPollSheetTarget alloc] init];
    UIActionSheet *s = [[UIActionSheet alloc] initWithTitle:title delegate:t cancelButtonTitle:nil destructiveButtonTitle:nil otherButtonTitles:nil];
    t.picked = picked;
    for (NSString *b in buttons) [s addButtonWithTitle:b];
    if (destructive >= 0) s.destructiveButtonIndex = destructive;
    s.cancelButtonIndex = [s addButtonWithTitle:NSLocalizedString(@"alert.cancel", nil)];
    objc_setAssociatedObject(s, &key, t, OBJC_ASSOCIATION_RETAIN_NONATOMIC);     /* the sheet keeps its delegate alive */
    [s showInView:view];
}
