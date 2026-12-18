/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLBook.m */
#import "TGLBook.h"
#import "TGLClient.h"
#import "TGLErrorText.h"
#import <UIKit/UIKit.h>
#import <AddressBook/AddressBook.h>
#include "tgl_common.h"

NSString *const TGLBookDidChangeNotification = @"TGLBookDidChange";
NSString *const TGLBookErrorDomain = @"org.legacygram.book";

#define TGL_BOOK_RESYNC_S      (24 * 3600.0)       /* automatic re-sync: at most once a day */
#define TGL_BOOK_FORGET_S      (7 * 24 * 3600.0)   /* unmatched numbers get another chance at most once a week */
#define TGL_BOOK_AUTO_GAP_S    60.0                /* never retry an automatic attempt faster than this */
#define TGL_BOOK_PROMPT_WAIT_S 600                 /* how long a read waits for the answer to the iOS prompt */
#define TGL_BOOK_READ_CAP      20000               /* names+numbers taken from the phone; the core keeps at most 5000 distinct */

/* ---- the address book (runs on the book queue, never on the main thread) ------------------------------------ */

/* Reads names and phone numbers, nothing else (no photos, e-mails, notes). One ABAddressBookRef, created, used and released
 * in this one function: the reference is not thread safe, and the permission callback (arbitrary queue) only signals a
 * semaphore instead of touching it. Returns nil when the book cannot be read; *granted tells whether the permission is there. */
static NSArray *TGLReadAddressBook(BOOL request, BOOL *granted)
{
    CFErrorRef err = NULL;
    ABAddressBookRef ab = ABAddressBookCreateWithOptions(NULL, &err);
    CFArrayRef people;
    CFIndex i, n;
    NSMutableArray *out;
    *granted = NO;
    if (err) CFRelease(err);
    if (!ab) return nil;
    if (request) {
        dispatch_semaphore_t sem = dispatch_semaphore_create(0);
        __block BOOL ok = NO;
        ABAddressBookRequestAccessWithCompletion(ab, ^(bool g, CFErrorRef e) {      /* e is not ours to release */
            ok = g;
            dispatch_semaphore_signal(sem);
        });
        if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, (int64_t)TGL_BOOK_PROMPT_WAIT_S * NSEC_PER_SEC)) != 0 || !ok) {
            CFRelease(ab);
            return nil;
        }
    }
    if (ABAddressBookGetAuthorizationStatus() != kABAuthorizationStatusAuthorized) {
        CFRelease(ab);
        return nil;
    }
    *granted = YES;
    people = ABAddressBookCopyArrayOfAllPeople(ab);
    out = [NSMutableArray array];
    n = people ? CFArrayGetCount(people) : 0;
    for (i = 0; i < n && [out count] < TGL_BOOK_READ_CAP; i++) {
        @autoreleasepool {
            ABRecordRef rec = CFArrayGetValueAtIndex(people, i);          /* borrowed from the array */
            ABMultiValueRef phones = ABRecordCopyValue(rec, kABPersonPhoneProperty);
            CFIndex k, pc = phones ? ABMultiValueGetCount(phones) : 0;
            NSString *first, *last;
            if (pc <= 0) {
                if (phones) CFRelease(phones);
                continue;
            }
            first = CFBridgingRelease(ABRecordCopyValue(rec, kABPersonFirstNameProperty));
            last = CFBridgingRelease(ABRecordCopyValue(rec, kABPersonLastNameProperty));
            if (![first length] && ![last length]) {                         /* a company only: its name is the name */
                first = CFBridgingRelease(ABRecordCopyValue(rec, kABPersonOrganizationProperty));
                last = nil;
            }
            for (k = 0; k < pc; k++) {                                        /* every number of the person */
                NSString *num = CFBridgingRelease(ABMultiValueCopyValueAtIndex(phones, k));
                if ([num isKindOfClass:[NSString class]] && [num length])
                    [out addObject:[NSArray arrayWithObjects:num, first ? first : @"", last ? last : @"", nil]];
            }
            CFRelease(phones);
        }
    }
    if (people) CFRelease(people);
    CFRelease(ab);
    return out;
}

/* ---- snapshot ------------------------------------------------------------------------------------------------ */

@implementation TGLBookInfo
@synthesize ready = _ready, active = _active, retrying = _retrying, waiting = _waiting, failed = _failed, deleting = _deleting,
    deletePending = _deletePending, errorText = _errorText, total = _total, sent = _sent, matched = _matched,
    failedNumbers = _failedNumbers, uploaded = _uploaded, uploadedMatched = _uploadedMatched;

+ (TGLBookInfo *)infoWithReady:(BOOL)ready active:(BOOL)active retrying:(BOOL)retrying waiting:(BOOL)waiting failed:(BOOL)failed
                      deleting:(BOOL)deleting deletePending:(BOOL)deletePending errorText:(NSString *)errorText
                         total:(NSInteger)total sent:(NSInteger)sent matched:(NSInteger)matched failedNumbers:(NSInteger)failedNumbers
                      uploaded:(NSInteger)uploaded uploadedMatched:(NSInteger)uploadedMatched
{
    TGLBookInfo *r = [[TGLBookInfo alloc] init];
    r->_ready = ready; r->_active = active; r->_retrying = retrying; r->_waiting = waiting; r->_failed = failed;
    r->_deleting = deleting; r->_deletePending = deletePending; r->_errorText = [errorText copy];
    r->_total = total; r->_sent = sent; r->_matched = matched; r->_failedNumbers = failedNumbers;
    r->_uploaded = uploaded; r->_uploadedMatched = uploadedMatched;
    return r;
}
@end

/* ---- stored flag and dates (any thread) -------------------------------------------------------------------- */

/* One record per environment: the keys keep their old names, so the existing test record stays valid. */
static NSString *TGLBookDefaultsKey(BOOL test)
{
    return test ? @"org.legacygram.book.test" : @"org.legacygram.book";
}

/* Main thread: the server in use now. */
static BOOL TGLBookTest(void) { return [[TGLClient sharedClient] testServer]; }

/* The record of the account `uid`, or nil when the stored one belongs to somebody else. */
static NSDictionary *TGLBookStored(BOOL test, int64_t uid)
{
    NSDictionary *d = [[NSUserDefaults standardUserDefaults] dictionaryForKey:TGLBookDefaultsKey(test)];
    if (!d || uid <= 0 || [[d objectForKey:@"uid"] longLongValue] != uid) return nil;
    return d;
}

/* Sets (value) or removes (NSNull) keys of the record of `uid`; a record of another account is replaced. */
static void TGLBookUpdate(BOOL test, int64_t uid, NSDictionary *changes)
{
    @synchronized ([TGLBook class]) {
        NSMutableDictionary *d = [NSMutableDictionary dictionaryWithDictionary:TGLBookStored(test, uid)];
        for (NSString *k in changes) {
            id v = [changes objectForKey:k];
            if ([v isKindOfClass:[NSNull class]]) [d removeObjectForKey:k]; else [d setObject:v forKey:k];
        }
        [d setObject:[NSNumber numberWithLongLong:uid] forKey:@"uid"];
        [[NSUserDefaults standardUserDefaults] setObject:d forKey:TGLBookDefaultsKey(test)];
    }
}

/* ---- TGLBook ------------------------------------------------------------------------------------------------- */

@implementation TGLBook {
    dispatch_queue_t _queue;               /* serial: the address book is read on one queue, never on the main thread */
    TGLBookInfo *_info;
    BOOL _reading;
    NSTimeInterval _lastAuto;
}

@synthesize info = _info, reading = _reading;

+ (TGLBook *)sharedBook
{
    static TGLBook *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ shared = [[TGLBook alloc] init]; });
    return shared;
}

- (id)init
{
    self = [super init];
    if (self) {
        NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
        _queue = dispatch_queue_create("org.legacygram.book", DISPATCH_QUEUE_SERIAL);
        /* Observers only: nothing here reads the address book. */
        [nc addObserver:self selector:@selector(maybeAutoSync) name:UIApplicationDidBecomeActiveNotification object:nil];
        [nc addObserver:self selector:@selector(maybeAutoSync) name:TGLClientConnectionDidChangeNotification object:nil];
        [nc addObserver:self selector:@selector(maybeAutoSync) name:TGLClientLoginDidChangeNotification object:nil];
    }
    return self;
}

- (int64_t)userID { return [[[TGLClient sharedClient] loginInfo] userID]; }
- (void)changed { [[NSNotificationCenter defaultCenter] postNotificationName:TGLBookDidChangeNotification object:self]; }

- (BOOL)enabled { return [[TGLBookStored(TGLBookTest(), [self userID]) objectForKey:@"enabled"] boolValue]; }
- (NSDate *)lastSync { return [TGLBookStored(TGLBookTest(), [self userID]) objectForKey:@"lastSync"]; }
- (BOOL)working { return _reading || _info.active; }

- (TGLBookAccess)access
{
    switch (ABAddressBookGetAuthorizationStatus()) {
    case kABAuthorizationStatusDenied:     return TGLBookAccessDenied;
    case kABAuthorizationStatusRestricted: return TGLBookAccessRestricted;
    case kABAuthorizationStatusAuthorized: return TGLBookAccessAuthorized;
    default:                               return TGLBookAccessNotDetermined;
    }
}

+ (NSString *)accessDeniedText:(TGLBookAccess)access
{
    if (access == TGLBookAccessRestricted) return NSLocalizedString(@"book.access.restricted", nil);
    return NSLocalizedString(@"book.access.denied", nil);
}

- (NSString *)summaryText
{
    if (self.working) return NSLocalizedString(@"book.row.working", nil);
    return self.enabled ? NSLocalizedString(@"book.row.on", nil) : NSLocalizedString(@"book.row.off", nil);
}

- (NSString *)messageForError:(NSError *)e
{
    if ([[e domain] isEqualToString:TGLClientErrorDomain]) {
        if ([e code] == TGLClientErrorBookNoKey) return NSLocalizedString(@"book.err.nokey", nil);
        if ([e code] == TGLClientErrorBookNotReady) return NSLocalizedString(@"book.err.notready", nil);
        if ([e code] == TGLClientErrorOffline || [e code] == TGLClientErrorLoggedOut) return NSLocalizedString(@"book.err.notready", nil);
    }
    return [TGLErrorText messageForError:e];
}

/* ---- sync ---- */

- (BOOL)forgetDue
{
    NSDate *d = [TGLBookStored(TGLBookTest(), [self userID]) objectForKey:@"lastForget"];
    return !d || -[d timeIntervalSinceNow] >= TGL_BOOK_FORGET_S;
}

/* allowPrompt: YES only for the user's tap. Otherwise a missing permission is never asked for. */
- (void)beginAllowingPrompt:(BOOL)allowPrompt completion:(void (^)(NSString *))completion
{
    TGLBookAccess a = [self access];
    BOOL request = a == TGLBookAccessNotDetermined, forget;
    int64_t uid = [self userID];
    NSUInteger env = [[TGLClient sharedClient] environmentGeneration];
    if (a == TGLBookAccessDenied || a == TGLBookAccessRestricted) {
        if (completion) completion([TGLBook accessDeniedText:a]);
        return;
    }
    if (request && !allowPrompt) {
        if (completion) completion(nil);
        return;
    }
    if (uid <= 0 || _reading || _info.active) {
        if (completion) completion(nil);
        return;
    }
    if (!_info.ready) {
        if (completion) completion(NSLocalizedString(@"book.err.notready", nil));
        return;
    }
    _reading = YES;
    forget = [self forgetDue];
    [self changed];
    dispatch_async(_queue, ^{
        BOOL granted = NO;
        NSArray *entries = TGLReadAddressBook(request, &granted);
        dispatch_async(dispatch_get_main_queue(), ^{
            if (!entries) {
                TGLBookAccess now = [self access];
                _reading = NO;
                [self changed];
                if (completion) completion(now == TGLBookAccessAuthorized || now == TGLBookAccessNotDetermined
                                           ? NSLocalizedString(@"book.err.read", nil) : [TGLBook accessDeniedText:now]);
                return;
            }
            if ([self userID] != uid || [[TGLClient sharedClient] environmentGeneration] != env) {   /* logged out, changed account or server meanwhile: the consent was for the other one */
                _reading = NO;
                [self changed];
                if (completion) completion(NSLocalizedString(@"book.err.notready", nil));
                return;
            }
            [[TGLClient sharedClient] bookPrepareEntries:entries forgetUnmatched:forget completion:^(NSError *error, NSInteger toSend) {
                if ([[TGLClient sharedClient] environmentGeneration] != env) {       /* the server was switched: this run belonged to the other one */
                    if (completion) completion(nil);
                    return;
                }
                _reading = NO;
                if (!error) TGLBookUpdate(TGLBookTest(), uid, [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:YES] forKey:@"enabled"]);
                [self changed];
                if (completion) completion(error ? [self messageForError:error] : nil);
            }];
        });
    });
}

- (void)startSyncWithCompletion:(void (^)(NSString *))completion
{
    [self beginAllowingPrompt:YES completion:completion];
}

/* Once a day at most, only when sync is on, the permission is already there and the connection is up. Silent. */
- (void)maybeAutoSync
{
    NSDate *last;
    NSTimeInterval now = [NSDate timeIntervalSinceReferenceDate];
    TGLClient *client = [TGLClient sharedClient];
    if (!self.enabled || _reading || _info.active || !_info.ready || _info.deletePending) return;
    if (client.loginInfo.state != TGLLoginStateReady || client.connectionState != TGLConnectionStateConnected) return;
    if ([self access] != TGLBookAccessAuthorized) return;           /* revoked: stop quietly, the screen says it */
    last = self.lastSync;
    if (last && -[last timeIntervalSinceNow] < TGL_BOOK_RESYNC_S) return;
    if (_lastAuto && now - _lastAuto < TGL_BOOK_AUTO_GAP_S) return;
    _lastAuto = now;
    [self beginAllowingPrompt:NO completion:nil];
}

- (void)stopSyncing
{
    int64_t uid = [self userID];
    if (uid > 0) TGLBookUpdate(TGLBookTest(), uid, [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:NO] forKey:@"enabled"]);
    [[TGLClient sharedClient] bookCancel];
    [self changed];
}

- (void)deleteUploadedAlsoUnmatched:(BOOL)also completion:(void (^)(NSString *))completion
{
    int64_t uid = [self userID];
    if (uid > 0) TGLBookUpdate(TGLBookTest(), uid, [NSDictionary dictionaryWithObject:[NSNumber numberWithBool:NO] forKey:@"enabled"]);   /* deleting turns sync off */
    [self changed];
    [[TGLClient sharedClient] bookDeleteResetSaved:also completion:^(NSError *error) {
        [self changed];
        if (!completion) return;
        if (error && [[error domain] isEqualToString:TGLClientErrorDomain] && [error code] == TGL_ERR_ARG)
            completion(NSLocalizedString(@"book.err.nothing", nil));
        else
            completion(error ? [self messageForError:error] : nil);
    }];
}

/* ---- from the client thread ---- */

+ (void)submitInfo:(TGLBookInfo *)info environment:(NSUInteger)env
{
    dispatch_async(dispatch_get_main_queue(), ^{
        TGLBook *b = [TGLBook sharedBook];
        BOOL wasReady;
        if (env != [[TGLClient sharedClient] environmentGeneration]) return;      /* published by the server we left */
        wasReady = b->_info.ready;
        b->_info = info;
        [b changed];
        if (!wasReady && info.ready) [b maybeAutoSync];
    });
}

/* Main thread, when the user switches server: nothing of the other account may stay (progress, reading flag). The stored
 * flags are per environment and are not touched. */
+ (void)resetForEnvironment
{
    TGLBook *b = [TGLBook sharedBook];
    b->_info = nil;
    b->_reading = NO;
    b->_lastAuto = 0;
    [b changed];
}

+ (void)noteSyncDoneForUser:(int64_t)uid test:(BOOL)test
{
    TGLBookUpdate(test, uid, [NSDictionary dictionaryWithObject:[NSDate date] forKey:@"lastSync"]);
}

+ (void)noteForgetDoneForUser:(int64_t)uid test:(BOOL)test
{
    TGLBookUpdate(test, uid, [NSDictionary dictionaryWithObject:[NSDate date] forKey:@"lastForget"]);
}

+ (void)noteDeleteDoneForUser:(int64_t)uid test:(BOOL)test
{
    TGLBookUpdate(test, uid, [NSDictionary dictionaryWithObject:[NSNull null] forKey:@"lastSync"]);
}

+ (void)wipeStoredForTest:(BOOL)test
{
    @synchronized ([TGLBook class]) {
        [[NSUserDefaults standardUserDefaults] removeObjectForKey:TGLBookDefaultsKey(test)];
    }
}
@end
