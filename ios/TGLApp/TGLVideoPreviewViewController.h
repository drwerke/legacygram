/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLVideoPreviewViewController: the screen between choosing a video and sending it: the picture with play, length and size,
 * a caption, Send and Cancel. Send compresses here (progress, Cancel) and hands over the finished file. It owns the picked
 * temporary file and deletes it when done. */
#import <UIKit/UIKit.h>
#import "TGLVideoPrep.h"

@class TGLVideoPreviewViewController;
@protocol TGLVideoPreviewDelegate <NSObject>
/* The video and its file are the delegate's from here. The delegate dismisses the screen. */
- (void)videoPreview:(TGLVideoPreviewViewController *)preview didPrepare:(TGLOutVideo *)video caption:(NSString *)caption
                 ttl:(NSInteger)ttl;                          /* view once / timer (TGLOnceButton), 0 = an ordinary video */
- (void)videoPreviewDidCancel:(TGLVideoPreviewViewController *)preview;
@end

@interface TGLVideoPreviewViewController : UIViewController <UITextFieldDelegate>
@property (nonatomic, weak) id<TGLVideoPreviewDelegate> delegate;
- (id)initWithURL:(NSURL *)url;
@property (nonatomic) BOOL allowsOnce;           /* set before presenting: the chat takes disappearing media */
- (void)discard;                /* logout, chat closed: stops the compression, deletes the picked file */
@end
