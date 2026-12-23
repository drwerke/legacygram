/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLStickers.h"

@implementation TGLSticker
@synthesize docID, kind, width, height, hasThumb, alt;
@end

@implementation TGLStickerSet
@synthesize setID, accessHash, count, installed, hasThumb, coverID, title;
@end

@implementation TGLStickerLibrary
@synthesize setsLoaded, sets, recent, faved, stickers, resolved;
@end

static NSArray *TGLStickerList(const tgl_stickers *l, tgl_stk_source src, int64_t setID)
{
    NSMutableArray *a = [NSMutableArray array];
    tgl_sticker_doc d;
    size_t i;
    for (i = 0; tgl_stickers_at(l, src, setID, i, &d); i++) {
        TGLSticker *s = [[TGLSticker alloc] init];
        NSString *alt = [NSString stringWithUTF8String:d.alt];
        s.docID = d.id;
        s.kind = d.kind;
        s.width = d.w;
        s.height = d.h;
        s.hasThumb = d.thumb_type[0] != 0;
        s.alt = alt ? alt : @"";
        [a addObject:s];
    }
    return a;
}

TGLStickerSet *TGLStickerSetFromView(const tgl_sticker_set_view *v)
{
    TGLStickerSet *s = [[TGLStickerSet alloc] init];
    NSString *t = [NSString stringWithUTF8String:v->title];
    s.setID = v->id;
    s.accessHash = v->access_hash;
    s.count = v->count;
    s.installed = v->installed != 0;
    s.hasThumb = v->has_thumb != 0;
    s.coverID = v->cover_id;
    s.title = t ? t : @"";
    return s;
}

TGLStickerLibrary *TGLStickerLibraryFromStore(const tgl_stickers *l, int64_t setID)
{
    TGLStickerLibrary *lib = [[TGLStickerLibrary alloc] init];
    NSMutableArray *sets = [NSMutableArray array];
    tgl_sticker_set_view v;
    size_t i;
    lib.setsLoaded = tgl_stickers_sets_loaded(l) != 0;
    for (i = 0; tgl_stickers_set_at(l, i, &v); i++) {
        [sets addObject:TGLStickerSetFromView(&v)];
        if (v.id == setID && v.loaded) lib.stickers = TGLStickerList(l, TGL_STK_SET, setID);
    }
    lib.sets = sets;
    lib.recent = TGLStickerList(l, TGL_STK_RECENT, 0);
    lib.faved = TGLStickerList(l, TGL_STK_FAVED, 0);
    return lib;
}
