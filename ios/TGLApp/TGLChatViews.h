/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLChatViews: row model, cell and input bar of the conversation screen.
 *
 * A row computes its geometry once per table width (sizeWithFont: / CoreText, never in scroll callbacks) and keeps it;
 * the cell draws everything itself in one view. Main thread only. */
#import <UIKit/UIKit.h>
#import "TGLChats.h"

typedef NS_ENUM(NSInteger, TGLRowKind) { TGLRowMessage = 0, TGLRowPill /* day separator or service message */ };

@interface TGLChatRow : NSObject
+ (TGLChatRow *)messageRow:(TGLMessage *)message showSender:(BOOL)showSender day:(NSInteger)day;
+ (TGLChatRow *)pillRowWithText:(NSString *)text key:(NSString *)key message:(TGLMessage *)message day:(NSInteger)day;
@property (nonatomic, readonly) TGLRowKind kind;
@property (nonatomic, readonly, strong) TGLMessage *message;        /* nil for day separators */
@property (nonatomic, readonly, copy) NSString *key;
@property (nonatomic, readonly) BOOL showSender;
@property (nonatomic, readonly) NSInteger day;
@property (nonatomic, readonly) CGFloat height;
@property (nonatomic, readonly) CGRect bubbleRect, pillRect, nameRect, failedRect;
/* Forwarded messages: the two-line "Forwarded from / name" header inside the bubble (zero rect otherwise). */
@property (nonatomic, readonly) CGRect fwdRect;
/* Replies: the quoted block (line, name, one line of the original) above the content, zero rect when the message is no reply. A tap on
 * it jumps to the original. */
@property (nonatomic, readonly) CGRect quoteRect;
@property (nonatomic, readonly) CGPoint textOrigin, timeOrigin, statusOrigin;
@property (nonatomic, readonly, copy) NSString *text;               /* pill text */
@property (nonatomic, readonly, copy) NSString *timeString;
@property (nonatomic, readonly) UIImage *statusImage;               /* nil: none */
@property (nonatomic, readonly, copy) NSString *accessibilityText;
/* Photo messages (message.hasPhoto): the picture's rectangle in the cell, with the aspect ratio of the real picture, so
 * nothing moves when it arrives. Without a caption the time and ticks sit on the picture (timePillRect). */
@property (nonatomic, readonly) BOOL hasPhoto, timeOnPhoto;
@property (nonatomic, readonly) CGRect photoRect, timePillRect;
/* Videos and round videos (message.hasVideo): photoRect is the thumbnail's rectangle (a circle for a round video, which has no bubble
 * behind it when bubbleless: no sender name and not forwarded). Same time pill rules as a photo. */
@property (nonatomic, readonly) BOOL hasVideo, bubbleless;
/* Stickers (message.hasSticker): photoRect is the sticker's rectangle (at most 160 pt, real aspect ratio), there is never a bubble behind it
 * (bubbleless) and the time sits in a small pill on its lower right corner (timePillRect, timeOnPhoto). */
@property (nonatomic, readonly) BOOL hasSticker;
/* Voice messages (message.hasVoice): the rectangle of the play button + waveform + duration inside the bubble. */
@property (nonatomic, readonly) BOOL hasVoice;
@property (nonatomic, readonly) CGRect voiceRect;
@property (nonatomic, readonly, strong) NSData *voiceBars;            /* one byte 0..31 per bar of the waveform at the laid-out width */
- (void)layoutForWidth:(CGFloat)width;
- (NSURL *)URLAtPoint:(CGPoint)point;                               /* point in the cell's coordinates */
- (void)drawText;                                                   /* message rows: text at textOrigin in the current context */
- (void)discardLayout;
@end

typedef NS_ENUM(NSInteger, TGLChatMenuAction) { TGLChatMenuForward = 0, TGLChatMenuEdit, TGLChatMenuDelete, TGLChatMenuMore, TGLChatMenuReply };
enum { TGLMenuCopy = 1, TGLMenuForward = 2, TGLMenuEdit = 4, TGLMenuDelete = 8, TGLMenuMore = 16, TGLMenuReply = 32 };

@class TGLChatCellView;
@protocol TGLChatCellMenuTarget <NSObject>
/* messageID is the server id captured when the menu was opened: the row may have been replaced since, the id still names the
 * message the user pointed at. */
- (void)chatCellView:(TGLChatCellView *)view menuAction:(TGLChatMenuAction)action messageID:(int32_t)messageID;
@end

@interface TGLChatCellView : UIView
@property (nonatomic, strong) TGLChatRow *row;
@property (nonatomic, copy) NSString *menuText;                     /* text offered by the Copy menu item */
@property (nonatomic) unsigned menuMask;                            /* TGLMenu* bits of the items the open menu offers */
@property (nonatomic) int32_t menuMessageID;
/* YES while the row is highlighted after a jump to it from a quote (a tint behind the row; the screen clears it after a moment). */
@property (nonatomic) BOOL flash;
@property (nonatomic, weak) id<TGLChatCellMenuTarget> menuTarget;
/* Photo rows. YES while the picture failed or is not available offline: a tap asks for it again. */
- (BOOL)photoCanRetry;
- (void)retryPhoto;
- (void)cancelPhoto;                                                /* the cell goes away: stop loading */
- (void)cancelVoice;
- (void)cancelSticker;                                              /* the cell is reused: the sticker view forgets its message */
- (void)cancelVideo;                                                /* the cell is reused: the video view forgets its message */
@end

@interface TGLChatCell : UITableViewCell
@property (nonatomic, readonly, strong) TGLChatCellView *chatView;
- (void)setRow:(TGLChatRow *)row width:(CGFloat)width;
/* Selection mode: a check circle in a gutter on the left; the row is laid out for the width minus +selectionGutter. */
+ (CGFloat)selectionGutter;
- (void)setSelecting:(BOOL)selecting selected:(BOOL)selected;
@end

/* The microphone button: hold to record. Reports the touch; the screen decides what it means. */
@class TGLMicButton;
@protocol TGLMicButtonDelegate <NSObject>
- (void)micButtonDidBegin:(TGLMicButton *)button;
- (void)micButton:(TGLMicButton *)button didMoveBy:(CGFloat)dx;                     /* horizontal distance from the first touch, negative = left */
- (void)micButtonDidEnd:(TGLMicButton *)button systemCancelled:(BOOL)cancelled;     /* finger lifted (or the system took the touch away) */
@end
@interface TGLMicButton : UIButton
@property (nonatomic, weak) id<TGLMicButtonDelegate> micDelegate;
@end

/* Input bar: growing text view (up to 5 lines), Send button, or an explanation when the chat is read-only. */
@interface TGLInputBar : UIView
@property (nonatomic, readonly, strong) UITextView *textView;
@property (nonatomic, readonly, strong) UIButton *sendButton;
/* Shown in place of Send while the field is empty (and not editing). */
@property (nonatomic, readonly, strong) TGLMicButton *micButton;
/* The paperclip at the left of the field: attaches a picture. Hidden while the chat is read-only, while editing a message and while
 * recording; attachEnabled lets the screen turn it off for other reasons (no camera and no library, a picker already open). */
@property (nonatomic, readonly, strong) UIButton *attachButton;
@property (nonatomic) BOOL attachEnabled;
/* Recording look: the field is replaced by a red dot, the timer and "slide to cancel". */
@property (nonatomic, readonly) BOOL recording;
- (void)setRecording:(BOOL)recording;
- (void)setRecordingElapsedMs:(NSInteger)ms;
- (void)setSlideOffset:(CGFloat)dx;                                 /* dx <= 0: the finger's distance to the left */
@property (nonatomic, copy) NSString *blockedText;                  /* non-nil: show this instead of the field */
/* Editing a message: a bar above the field ("Edit message", the original text, a cancel cross) and the Send button reads as a
 * confirmation. nil: normal. */
@property (nonatomic, copy) NSString *editText;
@property (nonatomic, readonly, strong) UIButton *cancelEditButton;
/* Replying: a panel above the field with a coloured line, the sender's name and one line of the original, and a cross. name and text nil:
 * no reply. An edit bar takes the place of the panel while editing. */
@property (nonatomic, readonly) BOOL replying;
@property (nonatomic, readonly, strong) UIButton *cancelReplyButton;
- (void)setReplyName:(NSString *)name text:(NSString *)text;
- (CGFloat)heightForWidth:(CGFloat)width;
- (void)textChanged;                                                /* refreshes the Send button */
@end
