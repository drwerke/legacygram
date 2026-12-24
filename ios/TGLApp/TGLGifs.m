/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
#import "TGLGifs.h"
#import "TGLClientGifs.h"
#include <stdlib.h>

@implementation TGLGif
@synthesize docID, width, height, hasThumb, stripped;
@end

@implementation TGLGifLibrary
@synthesize saved, results, savedLoaded, searched, complete, query, botName;
@end

static NSMutableSet *sSaved;                 /* main thread: ids of the saved list as last delivered */

static NSArray *TGLGifList(const tgl_gifs *g, tgl_gifs_src src)
{
    NSMutableArray *a = [NSMutableArray array];
    tgl_gif_doc d;
    size_t i;
    for (i = 0; tgl_gifs_at(g, src, i, &d); i++) {
        TGLGif *x = [[TGLGif alloc] init];
        uint8_t *jpeg = NULL;
        size_t n = 0;
        x.docID = d.doc.id;
        x.width = d.doc.w;
        x.height = d.doc.h;
        x.hasThumb = d.doc.thumb_type[0] != 0;
        if (d.nthumb && tgl_photo_expand_stripped(d.thumb, d.nthumb, &jpeg, &n) == TGL_OK && jpeg) x.stripped = [NSData dataWithBytes:jpeg length:n];
        free(jpeg);
        [a addObject:x];
    }
    return a;
}

/* Runs `work` on the client thread and hands a copy of the library to `completion`. query: the number to report. */
static void TGLGifRun(BOOL local, int (^work)(struct tgl_chats *chats, tgl_gifs *g, unsigned *query), TGLGifCompletion completion)
{
    __block TGLGifLibrary *lib = nil;
    [[TGLClient sharedClient] storeLocal:local work:^int(struct tgl_chats *chats) {
        tgl_gifs *g = [[TGLClient sharedClient] gifStore];
        unsigned query = 0;
        int rc;
        if (!g) return TGL_ERR_ARG;
        rc = work(chats, g, &query);
        lib = [[TGLGifLibrary alloc] init];
        lib.savedLoaded = tgl_gifs_saved_loaded(g) != 0;
        lib.searched = tgl_gifs_searched(g) != 0;
        lib.complete = tgl_gifs_complete(g) != 0;
        lib.query = query;
        lib.saved = TGLGifList(g, TGL_GIFS_SAVED);
        lib.results = TGLGifList(g, TGL_GIFS_RESULTS);
        lib.botName = [NSString stringWithUTF8String:tgl_gifs_bot_name(g)];
        return rc;
    } completion:^(NSError *error) {
        if (lib.savedLoaded) {
            if (!sSaved) sSaved = [NSMutableSet set];
            [sSaved removeAllObjects];
            for (TGLGif *x in lib.saved) [sSaved addObject:[NSNumber numberWithLongLong:x.docID]];
        }
        if (completion) completion(lib, error);
    }];
}

/* Message `messageID` of the open chat, when that is still (type, peerID): its index, else -1. Client thread. */
static long TGLGifMessageIndex(struct tgl_chats *chats, NSInteger type, int64_t peerID, int32_t messageID)
{
    tgl_peer o = tgl_chats_opened(chats);
    size_t i = tgl_chats_message_count(chats);
    tgl_message_view v;
    if ((NSInteger)o.type != type || o.id != peerID) return -1;
    while (i-- > 0)
        if (tgl_chats_message_at(chats, i, &v) && v.id == messageID) return (long)i;
    return -1;
}

@implementation TGLGifs

+ (BOOL)isSaved:(int64_t)docID { return [sSaved containsObject:[NSNumber numberWithLongLong:docID]]; }

+ (void)cachedWithCompletion:(TGLGifCompletion)completion
{
    TGLGifRun(YES, ^int(struct tgl_chats *c, tgl_gifs *g, unsigned *q) { return TGL_OK; }, completion);
}

+ (void)loadSavedWithCompletion:(TGLGifCompletion)completion
{
    TGLGifRun(NO, ^int(struct tgl_chats *c, tgl_gifs *g, unsigned *q) { return tgl_gifs_load_saved(g); }, completion);
}

+ (void)setQuery:(NSString *)text peerType:(NSInteger)type peerID:(int64_t)peerID completion:(TGLGifCompletion)completion
{
    NSString *t = [text copy];
    TGLGifRun(YES, ^int(struct tgl_chats *c, tgl_gifs *g, unsigned *q) {
        tgl_peer p;
        p.type = (tgl_peer_type)type;
        p.id = peerID;
        *q = tgl_gifs_query(g, p, [t UTF8String]);
        return TGL_OK;
    }, completion);
}

+ (void)search:(unsigned)query more:(BOOL)more completion:(TGLGifCompletion)completion
{
    TGLGifRun(NO, ^int(struct tgl_chats *c, tgl_gifs *g, unsigned *q) {
        *q = query;
        return tgl_gifs_search(g, query, more);
    }, completion);
}

+ (void)saveDocument:(int64_t)docID unsave:(BOOL)unsave completion:(TGLGifCompletion)completion
{
    TGLGifRun(NO, ^int(struct tgl_chats *c, tgl_gifs *g, unsigned *q) { return tgl_gifs_save(g, docID, unsave); }, completion);
}

+ (void)saveMessage:(int32_t)messageID peerType:(NSInteger)type peerID:(int64_t)peerID unsave:(BOOL)unsave completion:(TGLGifCompletion)completion
{
    TGLGifRun(NO, ^int(struct tgl_chats *c, tgl_gifs *g, unsigned *q) {
        long i = TGLGifMessageIndex(c, type, peerID, messageID);
        return i < 0 ? TGL_ERR_ARG : tgl_gifs_save_message(g, (size_t)i, unsave);
    }, completion);
}

+ (void)send:(int64_t)docID fromResults:(BOOL)results replyTo:(int32_t)replyTo peerType:(NSInteger)type peerID:(int64_t)peerID
  completion:(TGLGifCompletion)completion
{
    TGLGifRun(YES, ^int(struct tgl_chats *c, tgl_gifs *g, unsigned *q) {
        tgl_peer o = tgl_chats_opened(c);
        int64_t lid;
        if ((NSInteger)o.type != type || o.id != peerID) return TGLClientErrorInterrupted;
        lid = tgl_gifs_send_begin(g, results ? TGL_GIFS_RESULTS : TGL_GIFS_SAVED, docID);
        if (lid <= 0) return (int)lid;
        if (replyTo > 0) (void)tgl_chats_send_set_reply(c, lid, (int)replyTo);
        [[TGLClient sharedClient] queueUnsent:lid];
        return TGL_OK;
    }, completion);
}
@end
