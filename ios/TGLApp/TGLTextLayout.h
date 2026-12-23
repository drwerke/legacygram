/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLTextLayout: CoreText layout of one message text with its formatting, and what a tap on it means.
 *
 * Measuring and drawing use the same CTFrame, so the bubble is exactly as big as its text. Main thread only. */
#import <UIKit/UIKit.h>

typedef NS_ENUM(NSInteger, TGLHitKind) { TGLHitLink, TGLHitMention, TGLHitUser, TGLHitCode, TGLHitSpoiler };
@interface TGLTextHit : NSObject
@property (nonatomic) TGLHitKind kind;
@property (nonatomic, strong) NSURL *url;             /* link: http, https, mailto or tel only */
@property (nonatomic, copy) NSString *string;         /* mention: the user name; code: the text to copy */
@property (nonatomic) int64_t userID;
@property (nonatomic) BOOL confirm;                   /* link: what is visible is not where it goes */
@end

@interface TGLTextLayout : NSObject
- (id)initWithText:(NSString *)text entities:(NSArray *)entities;     /* TGLEntity, indexes into text; nil: none */
@property (nonatomic) BOOL revealed;                  /* spoilers shown; set before drawing */
/* Size of the text wrapped to maxWidth; lastLineWidth receives the width of the last line (for the time stamp). */
- (CGSize)measureWithMaxWidth:(CGFloat)maxWidth lastLineWidth:(CGFloat *)lastLineWidth;
/* Draws into the current UIKit context; origin is the top left of the text. Must follow a measure call. */
- (void)drawAtPoint:(CGPoint)origin;
/* What is under a point given relative to the text's top left, or nil. */
- (TGLTextHit *)hitAtPoint:(CGPoint)point;
/* Frees the CTFrame (it is rebuilt on demand); for memory warnings. */
- (void)discardFrame;
@end
