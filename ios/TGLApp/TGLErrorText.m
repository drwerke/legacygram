/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLErrorText.m: mapping of RPC error codes and core error codes to localized texts. */
#import "TGLErrorText.h"
#import "TGLClient.h"
#import "TGLPlural.h"
#include "tgl_client.h"

@implementation TGLErrorText

+ (BOOL)isHandledGlobally:(NSError *)error
{
    if (![[error domain] isEqualToString:TGLClientErrorDomain]) return NO;
    if ([error code] == TGLClientErrorLoggedOut || [error code] == TGLClientErrorKeyRejected) return YES;
    /* Telegram refused the api_id / api_hash: the root screen opens the keys screen, so no second alert is needed anywhere. */
    if ([error code] == TGLClientErrorRPC) {
        NSString *m = [[error userInfo] objectForKey:TGLClientRPCMessageKey];
        return m && tgl_rpc_is_api_invalid([m UTF8String]);
    }
    return NO;
}

/* FLOOD_WAIT_<seconds> -> "try again in N minutes/hours". */
+ (NSString *)floodMessage:(NSInteger)seconds
{
    NSInteger n;
    if (seconds >= 3600) {
        n = (seconds + 3599) / 3600;
        return [TGLPlural stringForKey:@"error.flood.hours.count" count:n];
    }
    n = (seconds + 59) / 60;
    if (n < 1) n = 1;
    return [TGLPlural stringForKey:@"error.flood.minutes.count" count:n];
}

+ (NSString *)messageForRPC:(NSString *)m
{
    if ([m isEqualToString:@"PHONE_NUMBER_INVALID"]) return NSLocalizedString(@"error.phone_invalid", nil);
    if ([m isEqualToString:@"PHONE_NUMBER_BANNED"]) return NSLocalizedString(@"error.phone_banned", nil);
    if ([m isEqualToString:@"PHONE_NUMBER_FLOOD"]) return NSLocalizedString(@"error.phone_flood", nil);
    if ([m isEqualToString:@"PHONE_PASSWORD_FLOOD"]) return NSLocalizedString(@"error.password_flood", nil);
    if ([m isEqualToString:@"API_ID_PUBLISHED_FLOOD"]) return NSLocalizedString(@"error.api_id_flood", nil);
    if ([m isEqualToString:@"CONNECTION_API_ID_INVALID"]) return NSLocalizedString(@"error.api_id_invalid", nil);
    if ([m isEqualToString:@"UPDATE_APP_TO_LOGIN"]) return NSLocalizedString(@"error.update_app", nil);
    if ([m isEqualToString:@"PHONE_CODE_INVALID"] || [m isEqualToString:@"PHONE_CODE_EMPTY"])
        return NSLocalizedString(@"error.code_invalid", nil);
    if ([m isEqualToString:@"PHONE_CODE_EXPIRED"]) return NSLocalizedString(@"error.code_expired", nil);
    if ([m isEqualToString:@"PASSWORD_HASH_INVALID"]) return NSLocalizedString(@"error.password_invalid", nil);
    if ([m isEqualToString:@"API_ID_INVALID"]) return NSLocalizedString(@"error.api_id_invalid", nil);
    if ([m isEqualToString:@"MESSAGE_EDIT_TIME_EXPIRED"]) return NSLocalizedString(@"error.edit_expired", nil);
    if ([m isEqualToString:@"MESSAGE_ID_INVALID"] || [m isEqualToString:@"MESSAGE_EMPTY"]) return NSLocalizedString(@"error.message_gone", nil);
    if ([m isEqualToString:@"MESSAGE_DELETE_FORBIDDEN"] || [m isEqualToString:@"CHAT_ADMIN_REQUIRED"]) return NSLocalizedString(@"error.delete_forbidden", nil);
    if ([m isEqualToString:@"CHAT_FORWARDS_RESTRICTED"]) return NSLocalizedString(@"error.forward_restricted", nil);
    if ([m isEqualToString:@"CHAT_WRITE_FORBIDDEN"] || [m isEqualToString:@"CHAT_SEND_PLAIN_FORBIDDEN"] ||
        [m isEqualToString:@"USER_BANNED_IN_CHANNEL"]) return NSLocalizedString(@"error.write_forbidden", nil);
    if ([m isEqualToString:@"CHAT_SEND_STICKERS_FORBIDDEN"]) return NSLocalizedString(@"error.stickers_forbidden", nil);
    if ([m isEqualToString:@"CHAT_SEND_DOCS_FORBIDDEN"]) return NSLocalizedString(@"error.files_forbidden", nil);
    if ([m isEqualToString:@"CHAT_SEND_VIDEOS_FORBIDDEN"]) return NSLocalizedString(@"error.videos_forbidden", nil);
    if ([m isEqualToString:@"CHAT_SEND_ROUNDVIDEOS_FORBIDDEN"]) return NSLocalizedString(@"error.round_forbidden", nil);
    if ([m isEqualToString:@"CHAT_SEND_MEDIA_FORBIDDEN"] || [m isEqualToString:@"CHAT_SEND_PHOTOS_FORBIDDEN"])
        return NSLocalizedString(@"error.media_forbidden", nil);
    if ([m isEqualToString:@"PHOTO_INVALID_DIMENSIONS"] || [m isEqualToString:@"PHOTO_CROP_SIZE_SMALL"]) return NSLocalizedString(@"error.photo_dimensions", nil);
    if ([m isEqualToString:@"IMAGE_PROCESS_FAILED"] || [m isEqualToString:@"PHOTO_EXT_INVALID"] || [m isEqualToString:@"PHOTO_SAVE_FILE_INVALID"] ||
        [m isEqualToString:@"MEDIA_INVALID"]) return NSLocalizedString(@"error.photo_rejected", nil);
    if ([m isEqualToString:@"MEDIA_CAPTION_TOO_LONG"]) return NSLocalizedString(@"error.caption_long", nil);
    if ([m isEqualToString:@"USER_IS_BLOCKED"] || [m isEqualToString:@"YOU_BLOCKED_USER"]) return NSLocalizedString(@"error.user_blocked", nil);
    if ([m isEqualToString:@"USER_PRIVACY_RESTRICTED"]) return NSLocalizedString(@"error.privacy", nil);
    if ([m isEqualToString:@"PEER_ID_INVALID"] || [m isEqualToString:@"CHANNEL_PRIVATE"] || [m isEqualToString:@"CHANNEL_INVALID"])
        return NSLocalizedString(@"error.peer_unavailable", nil);
    if ([m hasPrefix:@"FLOOD_WAIT_"]) {
        NSInteger s = [[m substringFromIndex:[@"FLOOD_WAIT_" length]] integerValue];
        return [self floodMessage:s];
    }
    return [NSString stringWithFormat:NSLocalizedString(@"error.server", nil), m];
}

+ (NSString *)messageForError:(NSError *)error
{
    NSString *raw;
    if (!error) return @"";
    if (![[error domain] isEqualToString:TGLClientErrorDomain])
        return [NSString stringWithFormat:NSLocalizedString(@"error.unexpected", nil), (long)[error code]];
    switch ([error code]) {
    case TGLClientErrorRPC:
        raw = [[error userInfo] objectForKey:TGLClientRPCMessageKey];
        return [self messageForRPC:raw ? raw : @"UNKNOWN"];
    case -4: case -5: case -6: case -9:   /* TGL_ERR_NET, TIMEOUT, PROTO, TRANSPORT */
        return NSLocalizedString(@"error.network", nil);
    case -7:                              /* TGL_ERR_SECURITY */
        return NSLocalizedString(@"error.security", nil);
    case -51:                             /* TGL_CHATS_ERR_DIMENSIONS: a photo Telegram would refuse */
        return NSLocalizedString(@"error.photo_dimensions", nil);
    case -52:                             /* TGL_CHATS_ERR_CAPTION */
        return NSLocalizedString(@"error.caption_long", nil);
    case -50:                             /* TGL_CHATS_ERR_RIGHTS: the core refused before asking the server */
        return NSLocalizedString(@"error.not_allowed", nil);
    case -53: return NSLocalizedString(@"filesend.too_big", nil);       /* TGL_CHATS_ERR_TOO_BIG */
    case TGLClientErrorNotConfigured: return NSLocalizedString(@"error.not_configured", nil);
    case TGLClientErrorKeysNotSaved:  return NSLocalizedString(@"error.keys_not_saved", nil);
    case TGLClientErrorOffline:       return NSLocalizedString(@"error.offline", nil);
    case TGLClientErrorInterrupted:   return NSLocalizedString(@"error.interrupted", nil);
    case TGLClientErrorInternal:      return NSLocalizedString(@"error.internal", nil);
    case TGLClientErrorUnsupported:   return NSLocalizedString(@"error.unsupported", nil);
    case TGLClientErrorLoggedOut:     return NSLocalizedString(@"error.logged_out", nil);
    case TGLClientErrorKeyRejected:   return NSLocalizedString(@"error.key_rejected", nil);
    default:
        return [NSString stringWithFormat:NSLocalizedString(@"error.unexpected", nil), (long)[error code]];
    }
}

@end
