/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Saved GIFs and GIF search as the UI sees them (core/tgl_gifs.h): immutable copies made on the client thread, delivered to the
 * main thread. All methods: main thread. */
#import <Foundation/Foundation.h>
#import "TGLClient.h"

@interface TGLGif : NSObject
@property (nonatomic) int64_t docID;
@property (nonatomic) int width, height;
@property (nonatomic) BOOL hasThumb;                   /* a real small thumbnail can be downloaded */
@property (nonatomic, strong) NSData *stripped;        /* the inline thumbnail as a JPEG, nil when none */
@end

@interface TGLGifLibrary : NSObject
@property (nonatomic, strong) NSArray *saved, *results;          /* TGLGif */
@property (nonatomic) BOOL savedLoaded, searched, complete;
@property (nonatomic) unsigned query;                            /* the number of the current query */
@property (nonatomic, copy) NSString *botName;
@end

typedef void (^TGLGifCompletion)(TGLGifLibrary *library, NSError *error);

@interface TGLGifs : NSObject
/* Is GIF `docID` in the saved list, as far as this screen has seen it. */
+ (BOOL)isSaved:(int64_t)docID;
+ (void)cachedWithCompletion:(TGLGifCompletion)completion;                 /* no network */
+ (void)loadSavedWithCompletion:(TGLGifCompletion)completion;              /* nothing is asked while the list is fresh */
+ (void)setQuery:(NSString *)text peerType:(NSInteger)type peerID:(int64_t)peerID completion:(TGLGifCompletion)completion;   /* no network */
+ (void)search:(unsigned)query more:(BOOL)more completion:(TGLGifCompletion)completion;
+ (void)saveDocument:(int64_t)docID unsave:(BOOL)unsave completion:(TGLGifCompletion)completion;
+ (void)saveMessage:(int32_t)messageID peerType:(NSInteger)type peerID:(int64_t)peerID unsave:(BOOL)unsave completion:(TGLGifCompletion)completion;
/* Sends into the open chat, like a sticker: pending at once. fromResults: a search result (sent through the bot). */
+ (void)send:(int64_t)docID fromResults:(BOOL)results replyTo:(int32_t)replyTo peerType:(NSInteger)type peerID:(int64_t)peerID
  completion:(TGLGifCompletion)completion;
@end
