/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLRich.h. */
#import "TGLRich.h"
#import "TGLChatsInternal.h"
#import "TGLClient.h"
#import "TGLSeen.h"
#include "tgl_chats_react.h"

@implementation TGLEntity
@synthesize type, range, string, userID;
@end

@implementation TGLReaction
@synthesize kind, emoji, value, count, mine;
@end

NSArray *TGLEntitiesFromFmt(const tgl_fmt *f)
{
    NSMutableArray *a;
    uint32_t i;
    if (!f) return nil;
    a = [NSMutableArray arrayWithCapacity:f->n];
    for (i = 0; i < f->n; i++) {
        TGLEntity *e = [[TGLEntity alloc] init];
        e.type = f->e[i].type;
        e.range = NSMakeRange(f->e[i].off, f->e[i].len);
        e.string = [NSString stringWithUTF8String:tgl_fmt_str(f, i)];
        e.userID = f->e[i].type == TGL_FMT_MENTION_NAME ? f->e[i].id : 0;
        [a addObject:e];
    }
    return a;
}

NSArray *TGLEntitiesShifted(NSArray *entities, NSUInteger shift)
{
    NSMutableArray *a;
    if (!shift) return entities;
    a = [NSMutableArray arrayWithCapacity:[entities count]];
    for (TGLEntity *e in entities) {
        TGLEntity *x = [[TGLEntity alloc] init];
        x.type = e.type;
        x.range = NSMakeRange(e.range.location + shift, e.range.length);
        x.string = e.string;
        x.userID = e.userID;
        [a addObject:x];
    }
    return a;
}

NSString *TGLMaskSpoilers(NSString *text, NSArray *entities)
{
    NSMutableString *s = nil;
    for (TGLEntity *e in entities) {
        NSUInteger i;
        if (e.type != TGL_FMT_SPOILER || NSMaxRange(e.range) > [text length]) continue;
        if (!s) s = [text mutableCopy];
        for (i = e.range.location; i < NSMaxRange(e.range); i++)
            [s replaceCharactersInRange:NSMakeRange(i, 1) withString:@"\u2592"];
    }
    return s ? s : text;
}

NSString *TGLReactionDisplay(NSString *value)
{
    /* The heart and its like are sent without U+FE0F. */
    if ([value length] == 1 && [value characterAtIndex:0] >= 0x2000 && [value characterAtIndex:0] < 0x3000)
        return [value stringByAppendingString:@"\uFE0F"];
    return value;
}

NSArray *TGLReactionsFrom(const tgl_react *r)
{
    NSMutableArray *a;
    int i;
    if (!r) return nil;
    a = [NSMutableArray arrayWithCapacity:r->n];
    for (i = 0; i < r->n; i++) {
        TGLReaction *x = [[TGLReaction alloc] init];
        x.kind = r->r[i].kind;
        x.count = r->r[i].count;
        x.mine = r->r[i].mine != 0;
        if (x.kind == TGL_REACT_UNICODE) {
            x.value = [NSString stringWithUTF8String:r->r[i].emoji];
            if (![x.value length]) continue;
            x.emoji = TGLReactionDisplay(x.value);
        } else {
            x.emoji = x.kind == TGL_REACT_PAID ? @"\u2B50" : @"\u25C6";       /* custom emoji pictures are not loaded */
        }
        [a addObject:x];
    }
    return a;
}

static NSArray *TGLAllowedList(tgl_chats *s, tgl_peer p)
{
    static char list[TGL_ALLOWED_MAX][TGL_REACT_EMOJI];                 /* client thread only */
    int i, n = tgl_chats_react_allowed(s, p, list, TGL_ALLOWED_MAX);
    NSMutableArray *a;
    if (n < 0) return nil;
    a = [NSMutableArray arrayWithCapacity:(NSUInteger)n];
    for (i = 0; i < n; i++) {
        NSString *e = [NSString stringWithUTF8String:list[i]];
        if (e) [a addObject:e];
    }
    return a;
}

static TGLSeenResult *TGLWhoResult(tgl_chats *s, const tgl_reactor_list *l, TGLChatsBuilder *builder)
{
    TGLSeenResult *r = [[TGLSeenResult alloc] init];
    NSMutableArray *readers = [NSMutableArray arrayWithCapacity:(NSUInteger)l->count];
    int i;
    for (i = 0; i < l->count; i++) {
        TGLSeenReader *x = [[TGLSeenReader alloc] init];
        const tgl_reactor *e = &l->e[i];
        x.userID = e->who.id;
        x.peerType = e->who.type;
        x.date = e->date;
        x.info = [builder profileFromStore:s peer:e->who].info;
        x.reaction = e->kind == TGL_REACT_UNICODE ? TGLReactionDisplay([NSString stringWithUTF8String:e->emoji])
                                                  : e->kind == TGL_REACT_PAID ? @"\u2B50" : @"\u25C6";
        [readers addObject:x];
    }
    r.status = TGL_SEEN_OK;
    r.readers = readers;
    return r;
}

id TGLReactPerform(tgl_chats *s, tgl_peer p, NSInteger op, int msgID, NSString *emoji, TGLChatsBuilder *builder, int *rc)
{
    const char *u = [emoji UTF8String];
    tgl_reactor_list *l;
    id result = nil;
    *rc = TGL_OK;
    switch (op) {
    case TGLReactBegin:  *rc = tgl_chats_react_begin(s, p, msgID, u ? u : ""); break;
    case TGLReactUndo:   tgl_chats_react_undo(s, p, msgID); break;
    case TGLReactCopied: tgl_chats_remember_copy(s, p, msgID); break;
    case TGLReactCached: result = TGLAllowedList(s, p); break;
    case TGLReactLoad:
        *rc = tgl_chats_react_load(s, p);
        if (*rc == TGL_OK) result = TGLAllowedList(s, p);
        break;
    case TGLReactSend:   *rc = tgl_chats_react_send(s, p, msgID); break;
    case TGLReactWho:
        if (!(l = (tgl_reactor_list *)malloc(sizeof *l))) { *rc = TGL_ERR_MEM; break; }
        *rc = tgl_chats_react_list(s, p, msgID, l);
        if (*rc == TGL_OK) result = TGLWhoResult(s, l, builder);
        free(l);
        break;
    default: *rc = TGL_ERR_ARG; break;
    }
    return result;
}

static void TGLReactRequest(TGLPeer *peer, TGLReactOp op, int32_t messageID, NSString *emoji, TGLActionCompletion completion)
{
    BOOL local = op <= TGLReactCopied;
    [[TGLClient sharedClient] actionOp:local ? TGLActionReactLocal : TGLActionReact peerType:peer.type peerID:peer.peerID messageIDs:nil
                                  text:emoji targetType:0 targetID:messageID flag:NO seconds:op completion:completion];
}

void TGLReactTap(TGLPeer *peer, int32_t messageID, NSString *value, void (^completion)(NSError *))
{
    TGLReactRequest(peer, TGLReactBegin, messageID, value, ^(id r, NSError *e) {
        if (e) { completion(e); return; }
        TGLReactRequest(peer, TGLReactSend, messageID, nil, ^(id r2, NSError *e2) {
            if (e2) TGLReactRequest(peer, TGLReactUndo, messageID, nil, ^(id r3, NSError *e3) {});   /* refused offline */
            completion(e2);
        });
    });
}

void TGLReactAllowed(TGLPeer *peer, BOOL fromServer, void (^completion)(NSArray *, NSError *))
{
    TGLReactRequest(peer, fromServer ? TGLReactLoad : TGLReactCached, 0, nil, ^(id r, NSError *e) {
        completion([r isKindOfClass:[NSArray class]] ? r : nil, e);
    });
}

void TGLReactWhoLoad(TGLPeer *peer, int32_t messageID, void (^completion)(TGLSeenResult *, NSError *))
{
    TGLReactRequest(peer, TGLReactWho, messageID, nil, ^(id r, NSError *e) {
        completion([r isKindOfClass:[TGLSeenResult class]] ? r : nil, e);
    });
}

void TGLRememberCopy(TGLPeer *peer, int32_t messageID)
{
    TGLReactRequest(peer, TGLReactCopied, messageID, nil, ^(id r, NSError *e) {});
}
