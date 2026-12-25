/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPhotoPreviewViewController: the screen between choosing a picture and sending it: the picture, a caption field, Send and Cancel.
 * It owns the prepared JPEG (small: at most 1280 px) and the caption text in plain instance variables, so a memory warning that
 * unloads the view loses nothing: the picture is decoded again for the screen when the view comes back. */
#import <UIKit/UIKit.h>

@class TGLPhotoPreviewViewController;
@protocol TGLPhotoPreviewDelegate <NSObject>
/* Send was tapped: `jpeg` now belongs to the delegate (wipe it after use); caption may be empty. The delegate dismisses the screen. */
- (void)photoPreview:(TGLPhotoPreviewViewController *)preview didConfirmJPEG:(NSMutableData *)jpeg caption:(NSString *)caption
                 ttl:(NSInteger)ttl;                          /* view once / timer (TGLOnceButton), 0 = an ordinary photo */
/* Cancel was tapped (the JPEG has been wiped). The delegate dismisses the screen. */
- (void)photoPreviewDidCancel:(TGLPhotoPreviewViewController *)preview;
@end

@interface TGLPhotoPreviewViewController : UIViewController <UITextFieldDelegate>
@property (nonatomic, weak) id<TGLPhotoPreviewDelegate> delegate;
- (id)initWithJPEG:(NSMutableData *)jpeg;
@property (nonatomic) BOOL allowsOnce;           /* set before presenting: the chat takes disappearing media */
/* Wipes the picture and the caption (logout, server switch, chat closed). */
- (void)discard;
@end
