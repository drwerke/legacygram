/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Polls for the UI: the immutable poll of a message snapshot and what the user can do with it. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"
#include "tgl_chats_poll.h"

@interface TGLPollOption : NSObject
@property (nonatomic, copy) NSString *text;
@property (nonatomic) NSInteger percent, voters;                  /* voters -1: not known */
@property (nonatomic) BOOL chosen, correct;
@end

@interface TGLPoll : NSObject
@property (nonatomic) int64_t pollID;
@property (nonatomic, copy) NSString *question, *solution;
@property (nonatomic, copy) NSArray *options;                     /* TGLPollOption */
@property (nonatomic) NSInteger total;                            /* -1: not known */
@property (nonatomic) NSInteger closeDate;
@property (nonatomic) BOOL closed, publicVoters, multiple, quiz, noRevote, showsResults, voted;
- (BOOL)canVote;                                                  /* asked now: a close date may have passed */
- (BOOL)canRetract;
- (NSString *)typeLine;                                           /* "Anonymous Poll", "Quiz", "Final Results"... */
- (NSString *)totalLine;
- (NSString *)copyText;                                           /* question and options, one per line */
@end

TGLPoll *TGLPollFrom(const tgl_poll *p);                          /* client thread; nil: none */

/* Main thread. The boxes ticked in a several-answers poll before "Vote" is tapped (bit i = option i). */
unsigned TGLPollTicks(int64_t pollID);
void TGLPollSetTicks(int64_t pollID, unsigned mask);

/* Main thread. The vote is shown at once and undone if it cannot be sent. mask 0 retracts. */
void TGLPollVote(TGLPeer *peer, int32_t messageID, unsigned mask, void (^completion)(NSError *error));
void TGLPollStopPoll(TGLPeer *peer, int32_t messageID, void (^completion)(NSError *error));
/* A page of the voters of one option of a public poll. readers: TGLSeenReader; next "" = no more. */
void TGLPollVotersLoad(TGLPeer *peer, int32_t messageID, NSInteger option, NSString *offset,
                       void (^completion)(NSArray *readers, NSString *next, NSError *error));
/* A new poll. randomID: 0 at first, the value given back afterwards, so that a retry never sends twice. */
void TGLPollSendNew(TGLPeer *peer, NSString *question, NSArray *options, BOOL anonymous, BOOL multiple, BOOL quiz,
                    NSInteger correct, NSString *solution, int32_t replyTo, int64_t randomID,
                    void (^completion)(int64_t randomID, NSError *error));

/* A question to the user as a sheet; `picked` gets the index of the button, not called on cancel. */
void TGLPollSheet(NSString *title, NSArray *buttons, NSInteger destructive, UIView *view, void (^picked)(NSInteger index));
