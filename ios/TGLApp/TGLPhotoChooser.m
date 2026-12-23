/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLPhotoChooser.m */
#import "TGLPhotoChooser.h"
#import "TGLPhotoPrep.h"
#import "TGLGroups.h"
#import "TGLTheme.h"

@interface TGLPhotoChooser () <UIImagePickerControllerDelegate, UINavigationControllerDelegate, UIPopoverControllerDelegate>
@end

@implementation TGLPhotoChooser {
    UIImagePickerController *_picker;
    UIPopoverController *_popover;
    void (^_done)(NSData *);
}

- (void)chooseFrom:(UIViewController *)presenter rect:(CGRect)rect inView:(UIView *)view completion:(void (^)(NSData *))completion
{
    if (_picker) return;
    if (![TGLPhotoPrep libraryAllowed] || ![UIImagePickerController isSourceTypeAvailable:UIImagePickerControllerSourceTypePhotoLibrary]) {
        [TGLGroups alert:NSLocalizedString(@"groups.photo.denied", nil)];
        return;
    }
    _done = [completion copy];
    _picker = [[UIImagePickerController alloc] init];
    _picker.sourceType = UIImagePickerControllerSourceTypePhotoLibrary;
    _picker.delegate = self;
    if (UI_USER_INTERFACE_IDIOM() == UIUserInterfaceIdiomPad) {
        _popover = [[UIPopoverController alloc] initWithContentViewController:_picker];
        _popover.delegate = self;
        [_popover presentPopoverFromRect:rect inView:view permittedArrowDirections:UIPopoverArrowDirectionAny animated:YES];
    } else {
        [presenter presentViewController:_picker animated:YES completion:nil];
    }
}

- (void)close
{
    if (_popover) [_popover dismissPopoverAnimated:YES];
    else [_picker dismissViewControllerAnimated:YES completion:nil];
    _popover = nil;
    _picker = nil;
}

- (void)popoverControllerDidDismissPopover:(UIPopoverController *)p { _popover = nil; _picker = nil; _done = nil; }

- (void)imagePickerControllerDidCancel:(UIImagePickerController *)p { [self close]; _done = nil; }

- (void)imagePickerController:(UIImagePickerController *)p didFinishPickingMediaWithInfo:(NSDictionary *)info
{
    void (^done)(NSData *) = _done;
    _done = nil;
    [TGLPhotoPrep prepareFromAssetURL:[info objectForKey:UIImagePickerControllerReferenceURL]
                        fallbackImage:[info objectForKey:UIImagePickerControllerOriginalImage]
                           completion:^(NSMutableData *jpeg, CGSize size, NSInteger error) {
        if (!jpeg) [TGLGroups alert:NSLocalizedString(@"chat.photo.unreadable", nil)];
        else if (done) done(jpeg);
    }];
    [self close];
}

- (void)dealloc
{
    _picker.delegate = nil;
    _popover.delegate = nil;
    [_popover dismissPopoverAnimated:NO];
}

@end
