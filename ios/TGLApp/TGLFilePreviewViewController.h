/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLFilePreviewViewController: what is about to be sent as a file (name, size, to whom), a caption, and for a library original
 * the choice to leave the place and date in. Present it in a navigation controller. Main thread only. */
#import <UIKit/UIKit.h>

@interface TGLFilePreviewViewController : UIViewController <UITextFieldDelegate>
- (id)initWithName:(NSString *)name bytes:(long long)bytes destination:(NSString *)destination thumbnail:(UIImage *)thumbnail
      offersPlace:(BOOL)offersPlace;
@property (nonatomic, copy) void (^onSend)(NSString *caption, BOOL removePlace);
@property (nonatomic, copy) void (^onCancel)(void);
/* While the file is being prepared: the buttons other than Cancel are off and a spinner turns. */
- (void)setBusy:(BOOL)busy;
@end
