/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLFileSend: a file that is about to be sent as it is. The copy lives in TGLSendFiles (private, emptied at launch and logout);
 * whoever holds the object owns the file until it is handed to the client. */
#import <Foundation/Foundation.h>

@interface TGLOutFile : NSObject
@property (nonatomic, copy) NSString *path, *name, *mime;        /* mime may be nil: the core takes it from the name */
@property (nonatomic, strong) NSData *thumb;                     /* pictures only */
@property (nonatomic) NSInteger width, height;
@property (nonatomic) long long size;
- (void)discard;
@end

typedef enum { TGLFilePrepOK = 0, TGLFilePrepTooBig, TGLFilePrepNoSpace, TGLFilePrepUnreadable, TGLFilePrepCannotStrip } TGLFilePrepError;

@interface TGLFilePrep : NSObject
/* A new private path for a file with this name (the name is cleaned; the ending stays, so ImageIO and others can tell). */
+ (NSString *)newPathForName:(NSString *)name;
/* Fills size, thumbnail and pixels from the file at out.path. Blocking: call from a worker. */
+ (void)describe:(TGLOutFile *)out;
/* The original bytes of a library item, unchanged except, when removePlace, for the place and date (JPEG, PNG, MOV, MP4; any
 * other format cannot be promised clean and fails). The completion runs on the main thread. */
+ (void)prepareAssetURL:(NSURL *)url removePlace:(BOOL)removePlace completion:(void (^)(TGLOutFile *file, TGLFilePrepError error))completion;
/* Name, bytes and a small picture of a library item, on the main thread. name is nil when it cannot be read. */
+ (void)inspectAssetURL:(NSURL *)url completion:(void (^)(NSString *name, long long bytes, id thumbnail))completion;
+ (NSString *)messageForError:(TGLFilePrepError)error;
@end
