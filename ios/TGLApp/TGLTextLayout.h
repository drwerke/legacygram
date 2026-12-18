/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLTextLayout: CoreText layout of one message text, with tappable http/https links.
 *
 * Measuring and drawing use the same CTFrame, so the bubble is exactly as big as its text. Main thread only. */
#import <UIKit/UIKit.h>

@interface TGLTextLayout : NSObject
- (id)initWithText:(NSString *)text;
/* Size of the text wrapped to maxWidth; lastLineWidth receives the width of the last line (for the time stamp). */
- (CGSize)measureWithMaxWidth:(CGFloat)maxWidth lastLineWidth:(CGFloat *)lastLineWidth;
/* Draws into the current UIKit context; origin is the top left of the text. Must follow a measure call. */
- (void)drawAtPoint:(CGPoint)origin;
/* The http/https link under a point given relative to the text's top left, or nil. */
- (NSURL *)URLAtPoint:(CGPoint)point;
/* Frees the CTFrame (it is rebuilt on demand); for memory warnings. */
- (void)discardFrame;
@end
