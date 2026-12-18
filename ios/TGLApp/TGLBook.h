/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLBook: address book sync, main-thread side (core/tgl_book.h on the client thread, TGLClient in between).
 *
 * PRIVACY: this class never touches the address book, and never triggers the iOS permission prompt, until the user taps
 * the sync button of our own explanation screen (-startSyncWithCompletion:). Automatic re-syncs (at most once a day) exist
 * only after that, only when the permission is already granted, and never ask for it. Only names and phone numbers are read.
 * The sync switch is per account and OFF by default; it is kept in NSUserDefaults (a flag and two dates, no contact data).
 * What was uploaded is remembered by the core in a sealed file (see TGLClient). Nothing here logs anything. */
#import <Foundation/Foundation.h>

extern NSString *const TGLBookDidChangeNotification;      /* main thread: info, reading, enabled or access may have changed */
extern NSString *const TGLBookErrorDomain;

typedef NS_ENUM(NSInteger, TGLBookAccess) { TGLBookAccessNotDetermined = 0, TGLBookAccessDenied, TGLBookAccessRestricted, TGLBookAccessAuthorized };

/* Immutable snapshot of tgl_book_progress, published by the client thread. */
@interface TGLBookInfo : NSObject
@property (nonatomic, readonly) BOOL ready;               /* the saved state was restored (or there is none): commands are accepted */
@property (nonatomic, readonly) BOOL active;              /* a run (sync or delete) is under way, paused or waiting for the network */
@property (nonatomic, readonly) BOOL retrying;            /* active, last step failed: continues by itself when back online */
@property (nonatomic, readonly) BOOL waiting;             /* flood wait */
@property (nonatomic, readonly) BOOL failed;              /* the last run stopped with an error (errorText may say which) */
@property (nonatomic, readonly) BOOL deleting, deletePending;
@property (nonatomic, readonly, copy) NSString *errorText;
@property (nonatomic, readonly) NSInteger total, sent, matched, failedNumbers, uploaded, uploadedMatched;
+ (TGLBookInfo *)infoWithReady:(BOOL)ready active:(BOOL)active retrying:(BOOL)retrying waiting:(BOOL)waiting failed:(BOOL)failed
                      deleting:(BOOL)deleting deletePending:(BOOL)deletePending errorText:(NSString *)errorText
                         total:(NSInteger)total sent:(NSInteger)sent matched:(NSInteger)matched failedNumbers:(NSInteger)failedNumbers
                      uploaded:(NSInteger)uploaded uploadedMatched:(NSInteger)uploadedMatched;
@end

@interface TGLBook : NSObject
+ (TGLBook *)sharedBook;                                  /* touching it only registers observers */

@property (nonatomic, readonly) BOOL enabled;             /* this account has turned sync on */
@property (nonatomic, readonly, strong) NSDate *lastSync; /* last complete sync of this account; nil = never */
@property (nonatomic, readonly, strong) TGLBookInfo *info;/* nil until the client thread published it */
@property (nonatomic, readonly) BOOL reading;             /* the address book is being read right now */
/* Reading, or a run under way: the screens show "in progress". */
@property (nonatomic, readonly) BOOL working;
/* Never prompts. */
- (TGLBookAccess)access;
/* The text for a denied or restricted permission (where to change it on iOS 6). */
+ (NSString *)accessDeniedText:(TGLBookAccess)access;

/* The one entry point that may read the address book and show the iOS prompt: call it only from an explicit tap (the sync
 * button of the explanation screen, or "Sync now"). completion (main thread, once): nil on success, else a localized
 * message to show. A sync that was accepted turns the switch on. */
- (void)startSyncWithCompletion:(void (^)(NSString *message))completion;
/* Switch off: stops the current sync and future ones. Keeps what was uploaded (and the means to delete it). */
- (void)stopSyncing;
/* Removes uploaded contacts (see core/tgl_book.h); also turns the sync off. also = erase every saved number of people not
 * on Telegram, including those uploaded by other devices and apps. completion as above. */
- (void)deleteUploadedAlsoUnmatched:(BOOL)also completion:(void (^)(NSString *message))completion;
/* Short text for the Settings row: Off / On / In progress. */
- (NSString *)summaryText;
@end

/* For TGLClient (client thread, any thread). `test` is the environment of the caller: the flag and the dates are kept per
 * server, and what one server does must never touch the record of the other. */
@interface TGLBook (Client)
+ (void)submitInfo:(TGLBookInfo *)info environment:(NSUInteger)env;   /* dropped on the main thread when env is not the current one */
+ (void)resetForEnvironment;                              /* main thread: the user switched server */
+ (void)noteSyncDoneForUser:(int64_t)uid test:(BOOL)test; /* a sync finished completely */
+ (void)noteForgetDoneForUser:(int64_t)uid test:(BOOL)test;   /* unmatched numbers were made eligible again */
+ (void)noteDeleteDoneForUser:(int64_t)uid test:(BOOL)test;
+ (void)wipeStoredForTest:(BOOL)test;                     /* logout, reset: the flag and the dates of every account of that server */
@end
