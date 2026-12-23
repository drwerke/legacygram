/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* See TGLSeen.h. */
#import "TGLSeen.h"
#import "TGLChatsInternal.h"
#import "TGLClient.h"

@implementation TGLSeenReader
@synthesize userID, date, info, peerType, reaction;
@end

@implementation TGLSeenResult
@synthesize status, readers;
@end

/* Written on the client thread, read on the main one: whole ints, and a stale value only affects what the menu offers. */
static tgl_seen_limits sLimits;
static BOOL sHaveLimits;

static void TGLSeenKeepLimits(tgl_seen_limits l)
{
    dispatch_async(dispatch_get_main_queue(), ^{ sLimits = l; sHaveLimits = YES; });
}

TGLSeenResult *TGLSeenPerform(tgl_chats *s, tgl_peer p, int messageID, TGLChatsBuilder *builder, int *rc)
{
    tgl_seen_list *list;
    tgl_seen_limits lim;
    TGLSeenResult *r = nil;
    NSMutableArray *readers;
    int i;
    *rc = TGL_OK;
    if (messageID <= 0) {
        tgl_seen_load_limits(s);
    } else if (!(list = (tgl_seen_list *)malloc(sizeof *list))) {
        *rc = TGL_ERR_MEM;
    } else {
        *rc = tgl_seen_load(s, p, messageID, list);
        if (*rc == TGL_OK) {
            r = [[TGLSeenResult alloc] init];
            r.status = list->status;
            readers = [NSMutableArray arrayWithCapacity:(NSUInteger)list->count];
            for (i = 0; i < list->count; i++) {
                TGLSeenReader *x = [[TGLSeenReader alloc] init];
                tgl_peer u;
                u.type = TGL_PEER_USER;
                u.id = list->e[i].user_id;
                x.userID = u.id;
                x.date = list->e[i].date;
                x.info = [builder profileFromStore:s peer:u].info;
                [readers addObject:x];
            }
            r.readers = readers;
        }
        free(list);
    }
    tgl_seen_get_limits(s, &lim);
    if (lim.loaded) TGLSeenKeepLimits(lim);
    return r;
}

static void TGLSeenRequest(TGLPeer *peer, int32_t messageID, TGLActionCompletion completion)
{
    [[TGLClient sharedClient] actionOp:TGLActionSeen peerType:peer.type peerID:peer.peerID messageIDs:nil text:nil targetType:0
                              targetID:messageID flag:NO seconds:0 completion:completion];
}

tgl_seen_offer_kind TGLSeenOffer(TGLPeer *peer, TGLDialog *info, TGLMessage *m)
{
    static BOOL asking;
    tgl_seen_limits l = sLimits;
    tgl_seen_query q;
    if (!sHaveLimits) tgl_seen_defaults(&l);
    memset(&q, 0, sizeof q);
    q.type = (tgl_peer_type)peer.type;
    q.broadcast = info.broadcast;
    q.self_chat = info.isSelf;
    q.bot = info.bot;
    q.members = (int)info.members;
    q.out = m.outgoing;
    q.sent = m.messageID > 0 && m.sendState == TGLSendStateNone;
    q.service = m.service;
    q.read = m.read;
    q.voice = m.hasVoice || (m.hasVideo && m.videoRound);
    q.date = (int64_t)[m.date timeIntervalSince1970];
    q.now = (int64_t)[[NSDate date] timeIntervalSince1970];
    if (!sHaveLimits && !asking && q.out) {
        asking = YES;
        TGLSeenRequest(peer, 0, ^(id r, NSError *e) { asking = NO; });
    }
    return tgl_seen_offer(&l, &q);
}

void TGLSeenLoad(TGLPeer *peer, int32_t messageID, void (^completion)(TGLSeenResult *, NSError *))
{
    TGLSeenRequest(peer, messageID, ^(id r, NSError *e) {
        completion([r isKindOfClass:[TGLSeenResult class]] ? r : nil, e);
    });
}
