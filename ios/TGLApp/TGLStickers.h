/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The sticker library as the UI sees it: immutable copies of core/tgl_stickers.h, made on the client thread and handed to
 * the main thread in the completion of a sticker command. */
#import <Foundation/Foundation.h>
#import "TGLClient.h"
#include "tgl_stickers.h"

@interface TGLSticker : NSObject
@property (nonatomic) int64_t docID;
@property (nonatomic) int kind;                        /* 1 static WebP, 2 Lottie, 3 video, 0 unknown */
@property (nonatomic) int width, height;
@property (nonatomic) BOOL hasThumb;                   /* the document has a real thumbnail */
@property (nonatomic, copy) NSString *alt;             /* the emoji it stands for */
@end

@interface TGLStickerSet : NSObject
@property (nonatomic) int64_t setID, accessHash;
@property (nonatomic) int count;
@property (nonatomic) BOOL installed, hasThumb;
@property (nonatomic) int64_t coverID;                 /* a sticker to stand for a set without an icon (0: none known) */
@property (nonatomic, copy) NSString *title;
@end

@interface TGLStickerLibrary : NSObject
@property (nonatomic) BOOL setsLoaded;                 /* the set list is known, even when it is empty */
@property (nonatomic, strong) NSArray *sets;           /* TGLStickerSet, the installed ones in their order */
@property (nonatomic, strong) NSArray *recent, *faved; /* TGLSticker */
@property (nonatomic, strong) NSArray *stickers;       /* TGLSticker: the set that was asked for; nil while its contents are unknown */
@property (nonatomic, strong) TGLStickerSet *resolved; /* TGLStickerOpResolve: the set of the message */
@end

/* Client thread. setID 0: no set contents. */
TGLStickerLibrary *TGLStickerLibraryFromStore(const tgl_stickers *l, int64_t setID);
TGLStickerSet *TGLStickerSetFromView(const tgl_sticker_set_view *v);
