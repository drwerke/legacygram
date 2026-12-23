/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLWallpaper: the chat background, one for all chats. The choice is in the user defaults; a picture of the user's own is one
 * JPEG in the app's folder (file protection, never backed up, never uploaded, removed on logout like the other local data).
 * A missing or damaged file shows the default background. Main thread only unless said otherwise. */
#import <UIKit/UIKit.h>

extern NSString *const TGLWallpaperDidChangeNotification;

@interface TGLWallpaper : NSObject
/* An id of core/tgl_wallpaper.h, or "photo" (only while its file is there). */
+ (NSString *)currentID;
+ (BOOL)hasPhoto;
/* "photo" is accepted only while the file is there. */
+ (void)choose:(NSString *)wallpaperID;
/* A library picture cut to the screen: read as encoded bytes, decoded downsampled, orientation applied. nil: unreadable. */
+ (void)preparePhotoAtAssetURL:(NSURL *)url completion:(void (^)(UIImage *photo))completion;
/* Stores a prepared picture and makes it the background. */
+ (void)savePhoto:(UIImage *)photo completion:(void (^)(BOOL ok))completion;
/* Logout: the picture and the choice of it go. Any thread. */
+ (void)removePersonal;
+ (BOOL)isDark;                     /* spinners drawn on the background must be light */
+ (CGFloat)pillAlpha;               /* of the dark pill behind text drawn on the background */
/* The size of a conversation on this device (points). */
+ (CGSize)conversationSizeForOrientation:(UIInterfaceOrientation)orientation;
@end

/* A view that shows a background and never redraws while things move above it. */
@interface TGLWallpaperView : UIView
/* wallpaperID nil: follows the choice (and its changes). */
- (id)initWithFrame:(CGRect)frame wallpaperID:(NSString *)wallpaperID;
/* A prepared picture not stored yet (the preview). */
- (id)initWithFrame:(CGRect)frame photo:(UIImage *)photo;
@property (nonatomic) BOOL thumbnail;               /* the picture is scaled to fill instead of cut from the centre */
@end

/* Centred text on its own dark pill: readable on any background. */
@interface TGLBackdropLabel : UILabel
@property (nonatomic, copy) NSString *wallpaperID;     /* nil: the chosen one; the preview names the one it shows */
@end
