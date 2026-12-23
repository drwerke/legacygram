/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLGroups.m */
#import "TGLGroups.h"
#import "TGLClient.h"
#import "TGLErrorText.h"
#import <UIKit/UIKit.h>
#include "tgl_chats_int.h"

@implementation TGLMember
@synthesize userID = _userID, role = _role, isSelf = _isSelf, canEdit = _canEdit, rights = _rights, name = _name;
@end

@implementation TGLGroupResult
@synthesize peer = _peer, missing = _missing, members = _members, next = _next, total = _total, messageID = _messageID;
@synthesize more = _more, available = _available, known = _known, link = _link, rights = _rights, invite = _invite;
@end

static NSString *TGLText(const char *s)
{
    NSString *r = s ? [NSString stringWithUTF8String:s] : nil;
    return r ? r : @"";
}

TGLGroupResult *TGLGroupsPerform(tgl_chats *s, tgl_peer peer, NSDictionary *q, int *rc)
{
    TGLGroupResult *r = [[TGLGroupResult alloc] init];
    TGLGroupOp op = (TGLGroupOp)[[q objectForKey:@"op"] integerValue];
    const char *text = [[q objectForKey:@"text"] UTF8String];
    const char *about = [[q objectForKey:@"about"] UTF8String];
    int64_t user = [[q objectForKey:@"user"] longLongValue];
    int64_t ids[TGL_GROUPS_MAX_PICK], missing[TGL_GROUPS_MAX_PICK];
    size_t n = 0, nm = 0, i;
    tgl_peer out;
    char link[320];
    int av = 0, msg = 0;
    memset(&out, 0, sizeof out);
    link[0] = 0;
    for (NSNumber *u in [q objectForKey:@"users"]) {
        if (n < TGL_GROUPS_MAX_PICK) ids[n++] = [u longLongValue];
    }
    if (!text) text = "";
    *rc = TGL_OK;
    switch (op) {
    case TGLGroupOpRights: {
        tgl_group_rights g;
        memset(&g, 0, sizeof g);
        r.known = tgl_groups_rights(s, peer, &g) != 0;
        r.rights = g;
        break;
    }
    case TGLGroupOpCreate:        *rc = tgl_groups_create(s, text, ids, n, &out, missing, &nm); break;
    case TGLGroupOpCreateChannel: *rc = tgl_groups_create_channel(s, text, about ? about : "", &out); break;
    case TGLGroupOpCheckName:     *rc = tgl_groups_check_username(s, peer, text, &av); r.available = av != 0; break;
    case TGLGroupOpSetName:       *rc = tgl_groups_set_username(s, peer, text); break;
    case TGLGroupOpSetTitle:      *rc = tgl_groups_set_title(s, peer, text); break;
    case TGLGroupOpSetAbout:      *rc = tgl_groups_set_about(s, peer, text); break;
    case TGLGroupOpSetPhoto: {
        NSData *d = [q objectForKey:@"jpeg"];
        *rc = tgl_groups_set_photo(s, peer, (const uint8_t *)[d bytes], [d length]);
        break;
    }
    case TGLGroupOpAdd:           *rc = tgl_groups_add(s, peer, ids, n, missing, &nm); break;
    case TGLGroupOpMembers: {
        tgl_member m[TGL_GROUPS_PAGE];
        NSMutableArray *a = [NSMutableArray array];
        int next = 0, more = 0, total = 0;
        *rc = tgl_groups_members(s, peer, text, (int)[[q objectForKey:@"offset"] integerValue], m, &n, &next, &more, &total);
        for (i = 0; *rc == TGL_OK && i < n; i++) {
            TGLMember *x = [[TGLMember alloc] init];
            x.userID = m[i].user_id;
            x.role = m[i].role;
            x.isSelf = m[i].is_self != 0;
            x.canEdit = m[i].can_edit != 0;
            x.rights = m[i].adm;
            x.name = TGLText(m[i].name);
            [a addObject:x];
        }
        r.members = a;
        r.next = next;
        r.more = more != 0;
        r.total = total;
        break;
    }
    case TGLGroupOpRemove:        *rc = tgl_groups_remove(s, peer, user); break;
    case TGLGroupOpSetAdmin:      *rc = tgl_groups_set_admin(s, peer, user, (unsigned)[[q objectForKey:@"rights"] unsignedIntegerValue]); break;
    case TGLGroupOpLeave:         *rc = tgl_groups_leave(s, peer); break;
    case TGLGroupOpDelete:        *rc = tgl_groups_delete(s, peer); break;
    case TGLGroupOpLink:          *rc = tgl_groups_invite_link(s, peer, link, sizeof link); break;
    case TGLGroupOpRevoke:        *rc = tgl_groups_invite_revoke(s, peer, text, link, sizeof link); break;
    case TGLGroupOpCheckInvite: {
        tgl_invite_info in;
        memset(&in, 0, sizeof in);
        *rc = tgl_groups_check_invite(s, text, &in);
        r.invite = in;
        out = in.peer;
        break;
    }
    case TGLGroupOpImportInvite:  *rc = tgl_groups_import_invite(s, text, &out); break;
    case TGLGroupOpJoin:          *rc = tgl_groups_join(s, peer); break;
    case TGLGroupOpSendText:      *rc = tgl_groups_send_text(s, peer, text); break;
    case TGLGroupOpNextMention:   *rc = tgl_groups_next_mention(s, peer, &msg); r.messageID = msg; break;
    case TGLGroupOpReadMention:   *rc = tgl_groups_mention_read(s, peer, (int)[[q objectForKey:@"message"] integerValue]); break;
    case TGLGroupOpClearMentions: *rc = tgl_groups_mentions_clear(s, peer); break;
    }
    if (out.type != TGL_PEER_NONE) r.peer = [TGLPeer peerWithType:(TGLPeerType)out.type peerID:out.id];
    if (link[0]) r.link = TGLText(link);
    if (nm) {
        NSMutableArray *a = [NSMutableArray array];
        for (i = 0; i < nm && i < TGL_GROUPS_MAX_PICK; i++) {
            tgl_peer u;
            u.type = TGL_PEER_USER;
            u.id = missing[i];
            [a addObject:TGLText(tgl_chats_x_title(s, u))];
        }
        r.missing = a;
    }
    return r;
}

@implementation TGLGroups

+ (void)run:(TGLGroupOp)op peer:(TGLPeer *)peer args:(NSDictionary *)args completion:(TGLGroupCompletion)completion
{
    NSMutableDictionary *q = [NSMutableDictionary dictionaryWithDictionary:args ? args : [NSDictionary dictionary]];
    [q setObject:[NSNumber numberWithInteger:op] forKey:@"op"];
    [[TGLClient sharedClient] actionOp:(op == TGLGroupOpRights ? TGLActionGroupsLocal : TGLActionGroups)
                              peerType:peer.type peerID:peer.peerID messageIDs:[NSArray arrayWithObject:q] text:nil targetType:0 targetID:0
                                  flag:NO seconds:0 completion:^(id result, NSError *error) {
        if (completion) completion(result, error);
    }];
}

+ (NSString *)messageForError:(NSError *)error
{
    NSString *m = [[error userInfo] objectForKey:TGLClientRPCMessageKey];
    NSString *text = nil;
    if ([error code] == TGL_GROUPS_BAD_NAME) return NSLocalizedString(@"groups.error.name_bad", nil);
    if ([error code] == TGL_GROUPS_REQUESTED) return NSLocalizedString(@"groups.requested", nil);
    if ([error code] == TGL_GROUPS_UNSUPPORTED) return NSLocalizedString(@"groups.error.webview", nil);
    if (m) text = [[NSDictionary dictionaryWithObjectsAndKeys:
        NSLocalizedString(@"groups.error.rights", nil), @"CHAT_ADMIN_REQUIRED",
        NSLocalizedString(@"groups.error.rights", nil), @"RIGHT_FORBIDDEN",
        NSLocalizedString(@"error.write_forbidden", nil), @"CHAT_WRITE_FORBIDDEN",
        NSLocalizedString(@"error.privacy", nil), @"USER_PRIVACY_RESTRICTED",
        NSLocalizedString(@"error.privacy", nil), @"USER_NOT_MUTUAL_CONTACT",
        NSLocalizedString(@"groups.error.name_taken", nil), @"USERNAME_OCCUPIED",
        NSLocalizedString(@"groups.error.name_taken", nil), @"USERNAME_PURCHASE_AVAILABLE",
        NSLocalizedString(@"groups.error.name_bad", nil), @"USERNAME_INVALID",
        NSLocalizedString(@"groups.error.too_many_public", nil), @"CHANNELS_ADMIN_PUBLIC_TOO_MUCH",
        NSLocalizedString(@"groups.error.too_many", nil), @"CHANNELS_TOO_MUCH",
        NSLocalizedString(@"groups.error.full", nil), @"USERS_TOO_MUCH",
        NSLocalizedString(@"groups.error.too_many_admins", nil), @"ADMINS_TOO_MUCH",
        NSLocalizedString(@"groups.error.owner", nil), @"USER_CREATOR",
        NSLocalizedString(@"groups.error.kicked", nil), @"USER_KICKED",
        NSLocalizedString(@"groups.error.link_dead", nil), @"INVITE_HASH_EXPIRED",
        NSLocalizedString(@"groups.error.link_dead", nil), @"INVITE_HASH_INVALID",
        NSLocalizedString(@"groups.error.already", nil), @"USER_ALREADY_PARTICIPANT",
        NSLocalizedString(@"groups.error.title", nil), @"CHAT_TITLE_EMPTY",
        NSLocalizedString(@"groups.error.bot", nil), @"USER_BOT",
        NSLocalizedString(@"groups.error.bot", nil), @"BOT_GROUPS_BLOCKED",
        nil] objectForKey:m];
    return text ? text : [TGLErrorText messageForError:error];
}

+ (void)alert:(NSString *)text
{
    UIAlertView *a = [[UIAlertView alloc] initWithTitle:nil message:text delegate:nil cancelButtonTitle:NSLocalizedString(@"alert.ok", nil)
                                      otherButtonTitles:nil];
    [a show];
}

+ (void)alertError:(NSError *)error
{
    if (error && ![TGLErrorText isHandledGlobally:error]) [self alert:[self messageForError:error]];
}

@end
