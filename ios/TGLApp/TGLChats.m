/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLChats.m: immutable snapshots of the C chat store, and the main-thread facade that talks to TGLClient.
 *
 * Threading: TGLChatsBuilder runs on the client thread and only reads the store. The facade (TGLChats) is touched by the
 * main thread only, except for the mailbox (guarded by a lock). Nothing is logged or written to disk. */
#import "TGLSendFiles.h"
#import "TGLAlbumViewControllers.h"
#import "TGLVideoPrep.h"
#import "TGLChatsInternal.h"
#import "TGLRich.h"
#include "tgl_chats_bots.h"
#import "TGLPolls.h"
#import "TGLThreads.h"
#import "TGLFormat.h"
#import "TGLImages.h"
#include "tgl_gif.h"
#include "tgl_media.h"
#import "TGLSecretMedia.h"
#import "TGLSecretChats.h"
#include <stdlib.h>
#include <string.h>

NSString *const TGLChatsDialogsDidChangeNotification = @"TGLChatsDialogsDidChange";
NSString *const TGLChatsMessagesDidChangeNotification = @"TGLChatsMessagesDidChange";
NSString *const TGLChatsContactsDidChangeNotification = @"TGLChatsContactsDidChange";
NSString *const TGLChatsOpenInfoDidChangeNotification = @"TGLChatsOpenInfoDidChange";
NSString *const TGLChatsVoiceProgressNotification = @"TGLChatsVoiceProgress";
NSString *const TGLChatsSelfPhotoDidChangeNotification = @"TGLChatsSelfPhotoDidChange";

#define TGL_MAX_CLIENT_TEXT 4096

static NSString *TGLStrN(const char *s)
{
    NSString *r = s ? [NSString stringWithUTF8String:s] : nil;
    return r ? r : @"";
}

/* ------------------------------------------------------------------------------------------------------ */
@implementation TGLPeer {
    TGLPeerType _type;
    int64_t _peerID;
}
@synthesize type = _type, peerID = _peerID;

+ (TGLPeer *)peerWithType:(TGLPeerType)type peerID:(int64_t)peerID
{
    TGLPeer *p = [[TGLPeer alloc] init];
    p->_type = type;
    p->_peerID = peerID;
    return p;
}
- (id)copyWithZone:(NSZone *)zone { return self; }       /* immutable */
- (BOOL)isEqual:(id)o
{
    if (o == self) return YES;
    if (![o isKindOfClass:[TGLPeer class]]) return NO;
    return [(TGLPeer *)o type] == _type && [(TGLPeer *)o peerID] == _peerID;
}
- (NSUInteger)hash { return (NSUInteger)(_peerID * 31 + _type); }
@end

/* ------------------------------------------------------------------------------------------------------ */
@interface TGLProfilePhoto ()
@property (nonatomic, readwrite) int64_t photoID;
@property (nonatomic, readwrite) NSInteger width, height;
@end
@implementation TGLProfilePhoto
@synthesize photoID, width, height;
@end

@interface TGLProfile ()
@property (nonatomic, readwrite, strong) TGLPeer *peer;
@property (nonatomic, readwrite, strong) TGLDialog *info;
@property (nonatomic, readwrite, copy) NSString *phone, *username, *about, *inviteLink;
@property (nonatomic, readwrite) BOOL isContact, isBot, isDeleted, isSelf, loaded, blocked;
@property (nonatomic, readwrite) NSInteger commonChats, members, online, photoTotal;
@property (nonatomic, readwrite, copy) NSArray *photos;
@end
@implementation TGLProfile
@synthesize peer, info, phone, username, about, inviteLink, isContact, isBot, isDeleted, isSelf, loaded, blocked, commonChats, members,
    online, photoTotal, photos;
@end

/* ------------------------------------------------------------------------------------------------------ */
@interface TGLMessage () {
    @public
    uint64_t _sig;
    NSTimeInterval _timestamp;
}
@property (nonatomic, readwrite) int32_t messageID;
@property (nonatomic, readwrite) int64_t localID;
@property (nonatomic, readwrite) BOOL outgoing, read, edited, service;
@property (nonatomic, readwrite) TGLSendState sendState;
@property (nonatomic, readwrite) int64_t fromID;
@property (nonatomic, readwrite, copy) NSString *fromName, *displayText, *stableKey, *caption;
@property (nonatomic, readwrite, copy) NSString *maskedText;
@property (nonatomic, readwrite, copy) NSArray *entities, *reactions, *displayEntities;
@property (nonatomic, readwrite) BOOL canListReactions;
@property (nonatomic, readwrite, strong) NSData *markup;
@property (nonatomic, readwrite, copy) NSString *botName;
@property (nonatomic, readwrite, strong) TGLPoll *poll;
@property (nonatomic, readwrite, strong) TGLThreadInfo *threadInfo;
@property (nonatomic, readwrite) BOOL secret, secretExpired;
@property (nonatomic, readwrite) NSInteger secretKind, secretTTL;
@property (nonatomic, readwrite) BOOL hasPhoto;
@property (nonatomic, readwrite) int64_t photoID;
@property (nonatomic, readwrite) NSInteger photoWidth, photoHeight;
@property (nonatomic, readwrite, strong) NSData *photoThumb;
@property (nonatomic, readwrite) BOOL hasVoice, voiceUnread, photoPending;
@property (nonatomic, readwrite, strong) NSData *photoLocalData;
@property (nonatomic, readwrite) NSInteger sendTTL;
@property (nonatomic, readwrite) NSInteger voiceDuration, voiceSize;
@property (nonatomic, readwrite, copy) NSData *voiceWave;
@property (nonatomic, readwrite) BOOL hasVideo, videoRound, videoThumbDownload;
@property (nonatomic, readwrite) BOOL hasGif, gifImage, gifDownload, gifThumbDownload, gifSavable;
@property (nonatomic, readwrite) int64_t gifID;
@property (nonatomic, readwrite) NSInteger gifWidth, gifHeight, gifSize;
@property (nonatomic, readwrite, copy) NSData *gifThumb;
@property (nonatomic, readwrite) NSInteger videoDuration, videoSize, videoWidth, videoHeight, videoMime;
@property (nonatomic, readwrite, strong) NSData *videoThumb;
@property (nonatomic, readwrite) BOOL hasImage, imageDownload, imageUnreadable, imageThumbDownload;
@property (nonatomic, readwrite) NSInteger imageWidth, imageHeight, imageSize;
@property (nonatomic, readwrite, strong) NSData *imageThumb;
@property (nonatomic, readwrite, copy) NSString *fileName;
@property (nonatomic, readwrite) BOOL hasFile;
@property (nonatomic, readwrite) long long fileSize;
@property (nonatomic, readwrite, copy) NSString *fileMime;
@property (nonatomic, readwrite) BOOL hasSticker, stickerDownload, stickerThumbDownload;
@property (nonatomic, readwrite) NSInteger stickerKind, stickerWidth, stickerHeight;
@property (nonatomic, readwrite) int64_t stickerID;
@property (nonatomic, readwrite, copy) NSString *stickerAlt, *stickerSet;
@property (nonatomic, readwrite) BOOL forwarded, hasEntities, canCopy, canEdit, canDeleteForMe, canDeleteForAll, canForward, deleteForAllOnly;
@property (nonatomic, readwrite, copy) NSString *forwardName;
@property (nonatomic, readwrite) BOOL canReply;
@property (nonatomic, readwrite) int32_t replyToID;
@property (nonatomic, readwrite) int64_t groupedID;
@property (nonatomic, readwrite) NSInteger replyState;
@property (nonatomic, readwrite, copy) NSString *replyName, *replyText;
@property (nonatomic, readwrite) int64_t expireAt;
@property (nonatomic, readwrite) NSInteger timerSeconds;
@end

@implementation TGLSecretMessageSpec
@synthesize number, replyNumber, randomID, date, expireAt, ttl, replyState, outgoing, read, service, pending, failed, canCopy, reply;
@synthesize text, preview, replyName, replyText, entities;
@end

@implementation TGLMessage
@synthesize messageID, localID, outgoing, read, edited, service, sendState, fromID, fromName, displayText, stableKey, caption, hasPhoto,
    photoID, photoWidth, photoHeight, photoThumb;
@synthesize secret, secretExpired, secretKind, secretTTL;
@synthesize hasVoice, voiceUnread, voiceDuration, voiceSize, voiceWave, photoPending, photoLocalData, sendTTL;
@synthesize gifSavable, gifID, hasGif, gifImage, gifDownload, gifThumbDownload, gifWidth, gifHeight, gifSize, gifThumb;
@synthesize hasVideo, videoRound, videoThumbDownload, videoDuration, videoSize, videoWidth, videoHeight, videoMime, videoThumb;
@synthesize hasImage, imageDownload, imageUnreadable, imageThumbDownload, imageWidth, imageHeight, imageSize, imageThumb, fileName, hasFile, fileSize, fileMime;
@synthesize hasSticker, stickerDownload, stickerThumbDownload, stickerKind, stickerWidth, stickerHeight, stickerID, stickerAlt, stickerSet;
@synthesize displayEntities, entities, maskedText, reactions, canListReactions, markup, botName, poll, threadInfo;
@synthesize forwarded, hasEntities, canCopy, canEdit, canDeleteForMe, canDeleteForAll, canForward, deleteForAllOnly, forwardName;
@synthesize groupedID, canReply, replyToID, replyState, replyName, replyText;
@synthesize expireAt, timerSeconds, timeMark;

+ (TGLMessage *)secretMessage:(TGLSecretMessageSpec *)p
{
    TGLMessage *m = [[TGLMessage alloc] init];
    m.messageID = p.number;
    m.localID = p.randomID;
    m->_timestamp = p.date;
    m.outgoing = p.outgoing;
    m.read = p.read;
    m.service = p.service;
    m.sendState = p.pending ? TGLSendStatePending : p.failed ? TGLSendStateFailed : TGLSendStateNone;
    m.fromName = @"";
    m.forwardName = @"";
    m.displayText = p.text;
    m.entities = p.entities;
    m.displayEntities = p.entities;
    m.maskedText = p.preview;
    m.stableKey = [NSString stringWithFormat:@"s%lld", p.randomID];
    m.canCopy = p.canCopy;
    m.canDeleteForAll = !p.service;
    m.canReply = !p.service;
    if (p.reply) {
        m.replyToID = p.replyNumber ? p.replyNumber : INT32_MAX;          /* gone: a quote that says so */
        m.replyState = p.replyState;
        m.replyName = p.replyName;
        m.replyText = p.replyText;
    }
    m.expireAt = p.expireAt;
    m.timerSeconds = p.ttl;
    return m;
}

- (NSTimeInterval)timestamp { return _timestamp; }
- (NSDate *)date { return [NSDate dateWithTimeIntervalSince1970:_timestamp]; }
@end

/* ------------------------------------------------------------------------------------------------------ */
@interface TGLDialog () {
    @public
    uint64_t _sig;
    NSInteger _statusKind;                 /* tgl_user_status */
    NSTimeInterval _wasOnline;
    BOOL _deleted;
}
@property (nonatomic, readwrite, strong) TGLPeer *peer;
@property (nonatomic, readwrite, copy) NSString *title, *initials;
@property (nonatomic, readwrite) BOOL isSelf, bot, broadcast, verified, canWrite, pinned, muted, unreadMark, archived, canStickers, canGifs, canVideo, canRound, canFiles, canPolls;
@property (nonatomic, readwrite) NSInteger members, unread;
@property (nonatomic, readwrite) NSInteger mentions, reactions;
@property (nonatomic, readwrite) int64_t photoID;
@property (nonatomic, readwrite, strong) TGLMessage *last;
@end

@implementation TGLDialog
@synthesize peer, title, initials, isSelf, bot, broadcast, verified, canWrite, pinned, muted, unreadMark, archived, members, unread, mentions, reactions, last, photoID;

/* Computed when asked, so that "last seen 5 minutes ago" can age without rebuilding anything. */
- (NSString *)statusText
{
    if (peer.type != TGLPeerTypeUser || isSelf || _deleted) return @"";
    if (bot) return NSLocalizedString(@"chat.bot", nil);
    return [TGLFormat statusTextForKind:_statusKind wasOnline:_wasOnline];
}
- (BOOL)online { return peer.type == TGLPeerTypeUser && !isSelf && !bot && _statusKind == TGL_STATUS_ONLINE; }
@end

/* ------------------------------------------------------------------------------------------------------ */
@interface TGLContact () {
    @public
    uint64_t _sig;
    NSInteger _statusKind;
    NSTimeInterval _wasOnline;
}
@property (nonatomic, readwrite, strong) TGLPeer *peer;
@property (nonatomic, readwrite, copy) NSString *firstName, *lastName, *displayName, *username, *phone, *initials;
@property (nonatomic, readwrite) BOOL bot, deleted;
@property (nonatomic, readwrite) int64_t photoID;
@end

@implementation TGLContact
@synthesize peer, firstName, lastName, displayName, username, phone, initials, bot, deleted, photoID;
- (NSString *)statusText
{
    if (deleted) return @"";
    if (bot) return NSLocalizedString(@"chat.bot", nil);
    return [TGLFormat statusTextForKind:_statusKind wasOnline:_wasOnline];
}
- (BOOL)online { return !deleted && !bot && _statusKind == TGL_STATUS_ONLINE; }
@end

@implementation TGLContactsSnapshot {
    @public
    NSArray *_contacts;
    BOOL _loaded;
}
@synthesize contacts = _contacts, loaded = _loaded;
@end

@implementation TGLInfoSnapshot {
    @public
    TGLPeer *_peer;
    NSUInteger _generation;
    TGLDialog *_info;
}
@synthesize peer = _peer, generation = _generation, info = _info;
@end

@implementation TGLDialogsSnapshot {
    @public
    NSArray *_dialogs;
    BOOL _loaded, _complete, _archiveLoaded, _archiveComplete, _archivePresent;
    NSInteger _totalUnread, _archiveUnread;
    NSArray *_archiveDialogs;
}
@synthesize dialogs = _dialogs, loaded = _loaded, complete = _complete, totalUnread = _totalUnread;
@synthesize archiveDialogs = _archiveDialogs, archiveLoaded = _archiveLoaded, archiveComplete = _archiveComplete,
    archivePresent = _archivePresent, archiveUnread = _archiveUnread;
@end

@implementation TGLMessagesSnapshot {
    @public
    TGLPeer *_peer;
    NSUInteger _generation;
    NSArray *_messages;
    BOOL _loaded, _complete;
    TGLThreadState *_thread;
}
@synthesize peer = _peer, generation = _generation, messages = _messages, loaded = _loaded, complete = _complete, thread = _thread;
@end

/* ---- text for messages (client thread; NSLocalizedString is thread safe) ---------------------------------- */

static NSString *TGLWithName(NSString *prefix, NSString *name)
{
    return [name length] ? [NSString stringWithFormat:@"%@ %@", prefix, name] : prefix;
}

static NSString *TGLServiceName(const tgl_message_view *v)
{
    if (v->out) return NSLocalizedString(@"chat.you", nil);
    if (v->from_name[0]) return TGLStrN(v->from_name);
    return NSLocalizedString(@"chat.someone", nil);
}

/* other: format with the actor's name first; you: the same sentence for our own actions. */
static NSString *TGLServiceText(const tgl_message_view *v, NSString *other, NSString *you, NSString *arg)
{
    if (v->out) return [NSString stringWithFormat:you, arg];
    return [NSString stringWithFormat:other, TGLServiceName(v), arg];
}

static NSString *TGLServiceSentence(const tgl_message_view *v)
{
    NSString *arg = TGLStrN(v->service_arg);
    switch (v->service) {
    case TGL_SVC_GROUP_CREATED:
        return TGLServiceText(v, NSLocalizedString(@"svc.created", nil), NSLocalizedString(@"svc.created.you", nil), arg);
    case TGL_SVC_TITLE_CHANGED:
        return TGLServiceText(v, NSLocalizedString(@"svc.title", nil), NSLocalizedString(@"svc.title.you", nil), arg);
    case TGL_SVC_PHOTO_CHANGED:
        return TGLServiceText(v, NSLocalizedString(@"svc.photo", nil), NSLocalizedString(@"svc.photo.you", nil), arg);
    case TGL_SVC_PHOTO_REMOVED:
        return TGLServiceText(v, NSLocalizedString(@"svc.photo_removed", nil), NSLocalizedString(@"svc.photo_removed.you", nil), arg);
    case TGL_SVC_USER_ADDED:
        return TGLServiceText(v, NSLocalizedString(@"svc.added", nil), NSLocalizedString(@"svc.added.you", nil), arg);
    case TGL_SVC_USER_REMOVED:
        return TGLServiceText(v, NSLocalizedString(@"svc.removed", nil), NSLocalizedString(@"svc.removed.you", nil), arg);
    case TGL_SVC_USER_LEFT:
        return TGLServiceText(v, NSLocalizedString(@"svc.left", nil), NSLocalizedString(@"svc.left.you", nil), arg);
    case TGL_SVC_USER_JOINED:
        return TGLServiceText(v, NSLocalizedString(@"svc.joined", nil), NSLocalizedString(@"svc.joined.you", nil), arg);
    case TGL_SVC_PINNED:
        return TGLServiceText(v, NSLocalizedString(@"svc.pinned", nil), NSLocalizedString(@"svc.pinned.you", nil), arg);
    case TGL_SVC_CHANNEL_CREATED:
        return [NSString stringWithFormat:NSLocalizedString(@"svc.channel_created", nil), arg];
    case TGL_SVC_UPGRADED:       return NSLocalizedString(@"svc.upgraded", nil);
    case TGL_SVC_CALL: {                  /* arg: a letter for the reason and the talking time in seconds (core/tgl_chats.c) */
        const char *a = v->service_arg ? v->service_arg : "-0";
        char reason = a[0];
        int dur = atoi(a + 1);
        NSString *what;
        if (dur > 0) {
            what = v->out ? NSLocalizedString(@"svc.call.out", nil) : NSLocalizedString(@"svc.call.in", nil);
            return [NSString stringWithFormat:NSLocalizedString(@"svc.call.duration", nil), what, dur / 60, dur % 60];
        }
        if (reason == 'm') return v->out ? NSLocalizedString(@"svc.call.cancelled", nil) : NSLocalizedString(@"svc.call.missed", nil);
        if (reason == 'b') return NSLocalizedString(@"svc.call.declined", nil);
        if (reason == 'h' || reason == 'd') return v->out ? NSLocalizedString(@"svc.call.cancelled", nil) : NSLocalizedString(@"svc.call.declined", nil);
        return NSLocalizedString(@"svc.call", nil);
    }
    case TGL_SVC_CONTACT_JOINED: return [NSString stringWithFormat:NSLocalizedString(@"svc.contact_joined", nil), TGLServiceName(v)];
    case TGL_SVC_CUSTOM:         if ([arg length]) return arg; /* fall through */
    default:                     return NSLocalizedString(@"svc.other", nil);
    }
}

static NSString *TGLMediaLabel(const tgl_message_view *v)
{
    NSString *name = TGLStrN(v->media_name);
    NSString *base = nil;
    switch (v->kind) {
    case TGL_MSG_PHOTO:       base = NSLocalizedString(@"msg.photo", nil); break;
    case TGL_MSG_VIDEO:       base = NSLocalizedString(@"msg.video", nil); break;
    case TGL_MSG_VOICE:       base = NSLocalizedString(@"msg.voice", nil); break;
    case TGL_MSG_AUDIO:       base = NSLocalizedString(@"msg.audio", nil); break;
    case TGL_MSG_STICKER:     base = NSLocalizedString(@"msg.sticker", nil);
        if (name.length) base = [NSString stringWithFormat:@"%@ %@", name, base];       /* the alt emoji, then the word */
        break;
    case TGL_MSG_GIF:         base = NSLocalizedString(@"msg.gif", nil); break;
    case TGL_MSG_ROUND_VIDEO: base = NSLocalizedString(@"msg.round", nil); break;
    case TGL_MSG_FILE:        base = NSLocalizedString(@"msg.file", nil); break;
    case TGL_MSG_CONTACT:     base = NSLocalizedString(@"msg.contact", nil); break;
    case TGL_MSG_LOCATION:    base = NSLocalizedString(@"msg.location", nil); break;
    case TGL_MSG_POLL:        base = NSLocalizedString(@"msg.poll", nil); break;
    default:                  base = NSLocalizedString(@"msg.unsupported", nil); break;
    }
    if (v->kind == TGL_MSG_FILE || v->kind == TGL_MSG_CONTACT || v->kind == TGL_MSG_POLL) return TGLWithName(base, name);
    return base;
}

static NSString *TGLDisplayText(const tgl_message_view *v)
{
    NSString *text = TGLStrN(v->text);
    if (v->kind == TGL_MSG_SERVICE) return TGLServiceSentence(v);
    if (v->ttl || v->expired) return TGLSecretLabel(v->kind, v->out != 0, v->expired != 0);     /* the words only, no caption */
    if (v->kind == TGL_MSG_TEXT) return [text length] ? text : NSLocalizedString(@"msg.unsupported", nil);
    return TGLWithName(TGLMediaLabel(v), text);
}

/* The preview of a pinned message: what the chat list would say for it. */
NSString *TGLPinnedText(int kind, const char *text, const char *media)
{
    tgl_message_view v;
    memset(&v, 0, sizeof v);
    v.kind = (tgl_msg_kind)kind;
    v.text = text;
    v.media_name = media;
    v.from_name = v.service_arg = "";
    if (v.kind == TGL_MSG_SERVICE) v.kind = TGL_MSG_OTHER;
    return TGLDisplayText(&v);
}

/* ---- change detection ------------------------------------------------------------------------------------- */

static uint64_t TGLHashBytes(uint64_t h, const void *p, size_t n)
{
    const unsigned char *b = (const unsigned char *)p;
    size_t i;
    for (i = 0; i < n; i++) { h ^= b[i]; h *= 1099511628211ULL; }
    return h;
}
static uint64_t TGLHashInt(uint64_t h, int64_t v) { return TGLHashBytes(h, &v, sizeof v); }
static uint64_t TGLHashStr(uint64_t h, const char *s) { return TGLHashBytes(h, s, strlen(s) + 1); }

static uint64_t TGLHashMessage(uint64_t h, const tgl_message_view *v)
{
    h = TGLHashInt(h, v->id);
    h = TGLHashInt(h, v->local_id);
    h = TGLHashInt(h, v->date);
    h = TGLHashInt(h, (int64_t)v->out | ((int64_t)v->read << 1) | ((int64_t)v->edited << 2) | ((int64_t)v->send_state << 3) |
                      ((int64_t)v->kind << 8) | ((int64_t)v->service << 16));
    h = TGLHashInt(h, v->from_id);
    h = TGLHashStr(h, v->from_name);
    h = TGLHashStr(h, v->text);
    h = TGLHashBytes(h, v->fmt, v->fmt ? v->fmt->bytes : 0);
    h = TGLHashBytes(h, v->reactions, tgl_react_size(v->reactions));
    h = TGLHashBytes(h, v->markup, tgl_markup_size(v->markup));
    h = TGLHashBytes(h, v->poll, v->poll ? v->poll->size : 0);
    h = TGLHashStr(h, v->media_name);
    h = TGLHashStr(h, v->service_arg);
    h = TGLHashInt(h, v->grouped_id);
    h = TGLHashInt(h, v->edit_date);
    h = TGLHashInt(h, v->has_file ? v->file_size + 1 : 0);
    h = TGLHashInt(h, (int64_t)v->forwarded | ((int64_t)v->has_entities << 1) | ((int64_t)v->rights.can_copy << 2) |
                      ((int64_t)v->rights.can_edit << 3) | ((int64_t)v->rights.can_delete_me << 4) |
                      ((int64_t)v->rights.can_delete_all << 5) | ((int64_t)v->rights.delete_for_all_only << 6) |
                      ((int64_t)v->rights.can_forward << 7));
    h = TGLHashStr(h, v->fwd_name ? v->fwd_name : "");
    h = TGLHashInt(h, ((int64_t)v->ttl << 1) | v->expired);
    if (v->kind == TGL_MSG_PHOTO) {
        h = TGLHashInt(h, v->has_photo);
        h = TGLHashInt(h, v->photo_id);
        h = TGLHashInt(h, ((int64_t)v->photo_w << 20) ^ v->photo_h);
        h = TGLHashInt(h, (int64_t)v->photo_thumb_len);
        h = TGLHashInt(h, v->photo_pending);
    }
    if (v->kind == TGL_MSG_VOICE) {                  /* the dot, the length and the waveform change what a row shows */
        h = TGLHashInt(h, (int64_t)v->has_voice | ((int64_t)v->voice_unread << 1));
        h = TGLHashInt(h, ((int64_t)v->voice_duration << 24) ^ v->voice_size);
        h = TGLHashBytes(h, v->voice_wave, v->voice_wave ? v->voice_wave_len : 0);
    }
    if (v->kind == TGL_MSG_VIDEO || v->kind == TGL_MSG_ROUND_VIDEO) {      /* size, length and thumbnails decide the bubble */
        h = TGLHashInt(h, (int64_t)v->has_video | ((int64_t)v->video_mime << 1) | ((int64_t)v->video_thumb_dl << 4));
        h = TGLHashInt(h, ((int64_t)v->video_duration << 24) ^ v->video_size);
        h = TGLHashInt(h, ((int64_t)v->video_w << 20) ^ v->video_h);
        h = TGLHashInt(h, (int64_t)v->video_thumb_len);
    }
    h = TGLHashInt(h, (int64_t)v->gif_savable ^ v->gif_id);
    if (v->has_gif) {
        h = TGLHashInt(h, (int64_t)1 | ((int64_t)v->video_thumb_dl << 1));
        h = TGLHashInt(h, ((int64_t)v->video_w << 20) ^ v->video_h ^ ((int64_t)v->video_size << 32));
        h = TGLHashInt(h, (int64_t)v->video_thumb_len);
    }
    if (v->has_image) {
        h = TGLHashInt(h, (int64_t)v->image_download | ((int64_t)v->image_kind << 1) | ((int64_t)v->image_thumb_dl << 5));
        h = TGLHashInt(h, ((int64_t)v->image_w << 20) ^ v->image_h);
        h = TGLHashInt(h, ((int64_t)v->image_size << 24) ^ (int64_t)v->image_thumb_len);
    }
    if (v->kind == TGL_MSG_STICKER) {                /* the document, its kind, size, thumbnails and set decide what the row shows */
        h = TGLHashInt(h, (int64_t)v->has_sticker | ((int64_t)v->sticker_kind << 1) | ((int64_t)v->sticker_download << 4) | ((int64_t)v->sticker_thumb_dl << 5));
        h = TGLHashInt(h, v->sticker_id ^ ((int64_t)v->sticker_w << 20) ^ ((int64_t)v->sticker_h << 40));
        h = TGLHashStr(h, v->sticker_set ? v->sticker_set : "");
    }
    return h;
}

static uint64_t TGLHashDialog(const tgl_dialog_view *v)
{
    uint64_t h = 1469598103934665603ULL;
    h = TGLHashInt(h, v->peer.type);
    h = TGLHashInt(h, v->peer.id);
    h = TGLHashStr(h, v->title);
    h = TGLHashInt(h, (int64_t)v->is_self | ((int64_t)v->is_deleted << 1) | ((int64_t)v->is_bot << 2) |
                      ((int64_t)v->is_broadcast << 3) | ((int64_t)v->verified << 4) | ((int64_t)v->can_write << 5) |
                      ((int64_t)v->pinned << 6) | ((int64_t)v->muted << 7) | ((int64_t)v->unread_mark << 8) |
                      ((int64_t)v->has_last << 9) | ((int64_t)v->archived << 10) | ((int64_t)v->can_stickers << 11) | ((int64_t)v->can_video << 12) | ((int64_t)v->can_round << 13) | ((int64_t)v->can_files << 14) | ((int64_t)v->can_gifs << 15));
    h = TGLHashInt(h, v->members);
    h = TGLHashInt(h, v->unread);
    h = TGLHashInt(h, v->mentions);
    h = TGLHashInt(h, v->reactions_unread);
    h = TGLHashInt(h, v->photo_id);
    if (v->has_last) h = TGLHashMessage(h, &v->last);
    return h;
}

/* First letter of up to two words ("Mario Rossi" -> "MR"), whole composed characters. */
static NSString *TGLMakeInitials(NSString *title)
{
    NSMutableString *out = [NSMutableString string];
    for (NSString *w in [title componentsSeparatedByCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]) {
        if (![w length]) continue;
        [out appendString:[w substringWithRange:[w rangeOfComposedCharacterSequenceAtIndex:0]]];
        if ([out length] >= 2) break;
    }
    return [out length] ? [out uppercaseString] : @"?";
}

/* ------------------------------------------------------------------------------------------------------ */
@implementation TGLChatsBuilder {
    NSMutableDictionary *_dialogCache;      /* peer key -> TGLDialog of the previous snapshot */
    NSMutableDictionary *_messageCache;     /* stable key -> TGLMessage of the previous snapshot */
    NSArray *_lastDialogs;                  /* last published list */
    BOOL _lastLoaded, _lastComplete;
    NSArray *_lastArchive;                  /* last published archive rows and its flags / unread total */
    int _lastArchiveFlags, _lastArchiveUnread;
    NSMutableDictionary *_contactCache;     /* user id -> TGLContact */
    NSArray *_contactOrder;                 /* user ids, sorted by name */
    uint64_t _contactStructure;             /* hash of everything that decides the order */
    NSArray *_lastContacts;
    BOOL _lastContactsLoaded;
    uint64_t _infoSig;
    NSUInteger _infoGen;
    BOOL _haveInfo;
}

- (id)init
{
    self = [super init];
    if (self) {
        _dialogCache = [NSMutableDictionary dictionary];
        _messageCache = [NSMutableDictionary dictionary];
        _contactCache = [NSMutableDictionary dictionary];
    }
    return self;
}

- (void)reset
{
    [_dialogCache removeAllObjects];
    [_messageCache removeAllObjects];
    [_contactCache removeAllObjects];
    _lastDialogs = nil;
    _lastContacts = nil;
    _contactOrder = nil;
    _contactStructure = 0;
    _lastLoaded = _lastComplete = _lastContactsLoaded = NO;
    _lastArchive = nil;
    _haveInfo = NO;
}

/* ---- contacts ---- */

static NSString *TGLFoldKey(NSString *s)
{
    return [s stringByFoldingWithOptions:NSDiacriticInsensitiveSearch | NSCaseInsensitiveSearch locale:nil];
}

static NSString *TGLContactName(const tgl_user_view *u)
{
    NSString *first = TGLStrN(u->first_name), *last = TGLStrN(u->last_name);
    NSString *name = [[NSString stringWithFormat:@"%@ %@", first, last]
                      stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if ([name length]) return name;
    if (u->is_deleted) return NSLocalizedString(@"chat.deleted", nil);
    if (u->username[0]) return [@"@" stringByAppendingString:TGLStrN(u->username)];
    if (u->phone[0]) return [@"+" stringByAppendingString:TGLStrN(u->phone)];
    return NSLocalizedString(@"chat.unknown", nil);
}

- (TGLContactsSnapshot *)contactsFromStore:(tgl_chats *)s
{
    size_t i, n = tgl_chats_contact_count(s);
    NSMutableDictionary *fresh = [NSMutableDictionary dictionaryWithCapacity:n];
    NSMutableArray *ids = [NSMutableArray arrayWithCapacity:n];
    uint64_t structure = 1469598103934665603ULL;
    tgl_user_view u;
    BOOL loaded = tgl_chats_contacts_loaded(s) != 0;
    TGLContactsSnapshot *snap = [[TGLContactsSnapshot alloc] init];

    for (i = 0; i < n; i++) {
        NSNumber *key;
        TGLContact *c;
        uint64_t sig;
        if (!tgl_chats_contact_at(s, i, &u)) break;
        key = [NSNumber numberWithLongLong:u.peer.id];
        structure = TGLHashInt(structure, u.peer.id);
        structure = TGLHashStr(structure, u.first_name);
        structure = TGLHashStr(structure, u.last_name);
        sig = TGLHashInt(1469598103934665603ULL, u.peer.id);
        sig = TGLHashStr(sig, u.first_name);
        sig = TGLHashStr(sig, u.last_name);
        sig = TGLHashInt(sig, (int64_t)u.status | ((int64_t)u.was_online << 8));
        sig = TGLHashStr(sig, u.username);
        sig = TGLHashStr(sig, u.phone);
        sig = TGLHashInt(sig, (int64_t)u.is_bot | ((int64_t)u.is_deleted << 1));
        sig = TGLHashInt(sig, u.photo_id);
        c = [_contactCache objectForKey:key];
        if (!c || c->_sig != sig) {
            NSString *first = TGLStrN(u.first_name), *last = TGLStrN(u.last_name), *name = TGLContactName(&u);
            c = [[TGLContact alloc] init];
            c->_sig = sig;
            c.peer = [TGLPeer peerWithType:TGLPeerTypeUser peerID:u.peer.id];
            c.firstName = first;
            c.lastName = last;
            c.displayName = name;
            c.username = TGLStrN(u.username);
            c.phone = TGLStrN(u.phone);
            c.bot = u.is_bot != 0;
            c.deleted = u.is_deleted != 0;
            c.photoID = u.photo_id;
            if ([first length] || [last length]) {
                NSString *a = [first length] ? [first substringWithRange:[first rangeOfComposedCharacterSequenceAtIndex:0]] : @"";
                NSString *b = [last length] ? [last substringWithRange:[last rangeOfComposedCharacterSequenceAtIndex:0]] : @"";
                c.initials = [[a stringByAppendingString:b] uppercaseString];
            } else {
                c.initials = TGLMakeInitials(name);
            }
            c->_statusKind = (NSInteger)u.status;
            c->_wasOnline = u.was_online;
        }
        [fresh setObject:c forKey:key];
        [ids addObject:key];
    }
    _contactCache = fresh;
    if (!_contactOrder || structure != _contactStructure || [_contactOrder count] != [ids count]) {
        /* Names or membership changed: sort again (keys are folded once, not per comparison). */
        NSMutableDictionary *keys = [NSMutableDictionary dictionaryWithCapacity:[ids count]];
        for (NSNumber *k in ids) {
            TGLContact *c = [fresh objectForKey:k];
            [keys setObject:TGLFoldKey(c.displayName) forKey:k];
        }
        _contactOrder = [ids sortedArrayUsingComparator:^NSComparisonResult(id a, id b) {
            NSComparisonResult r = [[keys objectForKey:a] localizedCompare:[keys objectForKey:b]];
            return r != NSOrderedSame ? r : [(NSNumber *)a compare:b];
        }];
        _contactStructure = structure;
    }
    {
        NSMutableArray *list = [NSMutableArray arrayWithCapacity:[_contactOrder count]];
        for (NSNumber *k in _contactOrder) {
            TGLContact *c = [fresh objectForKey:k];
            if (c) [list addObject:c];
        }
        snap->_contacts = list;
    }
    snap->_loaded = loaded;
    if (_lastContacts && _lastContactsLoaded == loaded && [_lastContacts isEqualToArray:snap->_contacts]) return nil;
    _lastContacts = snap->_contacts;
    _lastContactsLoaded = loaded;
    return snap;
}

/* ---- the open chat's header ---- */

- (TGLInfoSnapshot *)infoFromStore:(tgl_chats *)s generation:(NSUInteger)generation
{
    tgl_peer p = tgl_chats_opened(s);
    tgl_dialog_view v;
    TGLInfoSnapshot *snap;
    uint64_t sig = 0;
    BOOL known;
    if (p.type == TGL_PEER_NONE) return nil;
    known = tgl_chats_peer_info(s, p, &v) != 0;
    if (known) {
        sig = TGLHashDialog(&v);
        sig = TGLHashInt(sig, (int64_t)v.status | ((int64_t)v.was_online << 8));
    }
    if (_haveInfo && _infoGen == generation && _infoSig == sig) return nil;
    _haveInfo = YES;
    _infoGen = generation;
    _infoSig = sig;
    snap = [[TGLInfoSnapshot alloc] init];
    snap->_generation = generation;
    snap->_peer = [TGLPeer peerWithType:(TGLPeerType)p.type peerID:p.id];
    snap->_info = known ? [self dialogFromView:&v sig:sig messages:[NSMutableDictionary dictionary]] : nil;
    return snap;
}

/* The quote of a reply: state, sender and one display text of the original, from the store's caches (no network). The text is
 * what a list would show for that message ("Photo", "Voice message", a caption...), cut so that a long original costs nothing. */
static NSInteger TGLReplyInfo(tgl_chats *store, int replyID, NSString **name, NSString **text)
{
    char *hidden;
    tgl_reply_preview pv;
    tgl_message_view fv;
    NSString *t;
    *name = @""; *text = @"";
    if (!store || replyID <= 0) return 0;
    (void)tgl_chats_reply_preview(store, tgl_chats_opened(store), replyID, &pv);
    if (pv.state != TGL_REPLY_READY) return pv.state;
    memset(&fv, 0, sizeof fv);
    fv.kind = pv.kind; fv.service = pv.service; fv.text = pv.text; fv.media_name = pv.media_name;
    hidden = tgl_fmt_mask(pv.text, pv.fmt);
    if (hidden) fv.text = hidden;
    fv.ttl = pv.ttl; fv.expired = pv.expired;
    fv.from_name = ""; fv.service_arg = ""; fv.fwd_name = ""; fv.sticker_set = "";
    t = TGLDisplayText(&fv);
    free(hidden);
    if ([t length] > 200) {
        NSRange r = [t rangeOfComposedCharacterSequencesForRange:NSMakeRange(0, 200)];
        t = [t substringToIndex:NSMaxRange(r)];
    }
    *name = TGLStrN(pv.from_name);
    *text = t;
    return TGL_REPLY_READY;
}

- (TGLMessage *)messageFromView:(const tgl_message_view *)v cache:(NSMutableDictionary *)fresh store:(tgl_chats *)store
{
    NSString *key = v->local_id ? [NSString stringWithFormat:@"L%lld", (long long)v->local_id]
                                : [NSString stringWithFormat:@"S%d", v->id];
    uint64_t sig = TGLHashMessage(1469598103934665603ULL, v);
    NSString *rName = @"", *rText = @"";
    NSInteger rState = TGLReplyInfo(store, v->reply_to_id, &rName, &rText);
    TGLMessage *m;
    /* A quote that gets its original (fetched, or edited) must rebuild the row: its signature covers the state and the strings. */
    sig = TGLHashInt(sig, ((int64_t)v->reply_to_id << 2) | rState | ((int64_t)v->rights.can_reply << 40));
    sig = TGLHashBytes(sig, [rName UTF8String], strlen([rName UTF8String]) + 1);
    sig = TGLHashBytes(sig, [rText UTF8String], strlen([rText UTF8String]) + 1);
    /* the bot's name is only known with the store: a row built without it must be built again */
    NSString *botName = v->markup ? TGLStrN(tgl_chats_bot_username(store, tgl_markup_bot(v->markup))) : nil;
    sig = TGLHashBytes(sig, [botName UTF8String] ? [botName UTF8String] : "", strlen([botName UTF8String] ? [botName UTF8String] : ""));
    /* a new counter rebuilds the row */
    TGLThreadInfo *thread = store && v->id > 0 ? TGLThreadInfoFrom(store, tgl_chats_opened(store), v->id) : nil;
    if (thread) sig = TGLHashInt(sig, (int64_t)thread.signature);
    m = [_messageCache objectForKey:key];
    if (!m || m->_sig != sig) {
        m = [[TGLMessage alloc] init];
        m->_sig = sig;
        m.messageID = v->id;
        m.localID = v->local_id;
        m->_timestamp = v->date;
        m.outgoing = v->out != 0;
        m.read = v->read != 0;
        m.edited = v->edited != 0;
        m.service = v->kind == TGL_MSG_SERVICE;
        m.sendState = v->send_state == TGL_SEND_PENDING ? TGLSendStatePending
                    : v->send_state == TGL_SEND_FAILED ? TGLSendStateFailed : TGLSendStateNone;
        m.fromID = v->from_id;
        m.fromName = TGLStrN(v->from_name);
        m.displayText = TGLDisplayText(v);
        m.entities = TGLEntitiesFromFmt(v->fmt);
        if (m.entities && !v->ttl && !v->expired) {
            NSString *raw = TGLStrN(v->text);
            if ([m.displayText hasSuffix:raw])
                m.displayEntities = TGLEntitiesShifted(m.entities, [m.displayText length] - [raw length]);
        }
        m.reactions = TGLReactionsFrom(v->reactions);
        m.canListReactions = v->reactions && v->reactions->can_list;
        if (v->markup) {
            m.markup = [NSData dataWithBytes:v->markup length:tgl_markup_size(v->markup)];
            m.botName = botName;
        }
        m.poll = TGLPollFrom(v->poll);
        m.threadInfo = thread;
        m.maskedText = m.displayText;
        if (v->fmt) {
            char *hidden = tgl_fmt_mask(v->text, v->fmt);
            if (hidden) {
                tgl_message_view w = *v;
                w.text = hidden;
                m.maskedText = TGLDisplayText(&w);
                free(hidden);
            }
        }
        m.stableKey = key;
        m.forwarded = v->forwarded != 0;
        m.forwardName = TGLStrN(v->fwd_name);
        m.hasEntities = v->has_entities != 0;
        m.canCopy = v->rights.can_copy != 0;
        m.canEdit = v->rights.can_edit != 0;
        m.canDeleteForMe = v->rights.can_delete_me != 0;
        m.canDeleteForAll = v->rights.can_delete_all != 0;
        m.deleteForAllOnly = v->rights.delete_for_all_only != 0;
        m.canForward = v->rights.can_forward != 0;
        m.canReply = v->rights.can_reply != 0;
        m.replyToID = v->reply_to_id;
        m.groupedID = v->grouped_id;
        m.replyState = rState;
        m.replyName = rName;
        m.replyText = rText;
        if (v->ttl || v->expired) {
            m.secret = YES;
            m.secretKind = v->kind;
            m.secretTTL = v->ttl;
            m.secretExpired = v->expired != 0;
            m.caption = TGLStrN(v->text);
        }
        if (v->kind == TGL_MSG_PHOTO && v->has_photo && v->photo_id != 0) {
            uint8_t *jpeg = NULL;
            size_t jn = 0;
            m.hasPhoto = YES;
            m.photoID = v->photo_id;
            m.photoWidth = v->photo_w;
            m.photoHeight = v->photo_h;
            m.caption = TGLStrN(v->text);
            if (v->photo_thumb && tgl_photo_thumb_jpeg(v, &jpeg, &jn) == TGL_OK && jpeg) m.photoThumb = [NSData dataWithBytes:jpeg length:jn];
            free(jpeg);
        }
        if (v->photo_pending) {                          /* a photo or a video of ours that is still being sent */
            const uint8_t *jp = NULL;
            size_t jn = 0;
            m.hasPhoto = YES;
            m.photoPending = YES;
            m.sendTTL = v->send_ttl;
            m.videoRound = v->kind == TGL_MSG_ROUND_VIDEO;
            m.photoWidth = v->photo_w;
            m.photoHeight = v->photo_h;
            m.caption = TGLStrN(v->text);
            /* The bytes that go out, copied once per change of the message (the cache keeps this object while nothing changes). A picture
             * above 1 MB is not copied: the bubble then shows a plain placeholder. */
            if (store && tgl_chats_send_photo_data(store, v->local_id, &jp, &jn) && jp && jn <= (1u << 20))
                m.photoLocalData = [NSData dataWithBytes:jp length:jn];
        }
        if ((v->kind == TGL_MSG_VIDEO || v->kind == TGL_MSG_ROUND_VIDEO) && v->has_video && v->id > 0) {
            uint8_t *jpeg = NULL;
            size_t jn = 0;
            m.hasVideo = YES;
            m.videoRound = v->kind == TGL_MSG_ROUND_VIDEO;
            m.videoDuration = v->video_duration;
            m.videoSize = v->video_size;
            m.videoWidth = v->video_w;
            m.videoHeight = v->video_h;
            m.videoMime = v->video_mime;
            m.videoThumbDownload = v->video_thumb_dl != 0;
            m.caption = TGLStrN(v->text);
            if (v->video_thumb && tgl_video_thumb_jpeg(v, &jpeg, &jn) == TGL_OK && jpeg) m.videoThumb = [NSData dataWithBytes:jpeg length:jn];
            free(jpeg);
        }
        if (v->has_file && (v->id > 0 || v->local_id != 0)) {
            m.hasFile = YES;
            m.fileSize = v->file_size;
            m.fileMime = TGLStrN(v->file_mime);
            m.fileName = TGLStrN(v->media_name);
            m.caption = TGLStrN(v->text);
        }
        if (v->has_gif && (v->id > 0 || v->local_id != 0)) {          /* also one of ours that is still being sent */
            m.gifSavable = v->gif_savable != 0;
            m.gifID = v->gif_id;
            uint8_t *jpeg = NULL;
            size_t jn = 0;
            BOOL image = v->has_image != 0;
            m.hasGif = YES;
            m.gifImage = image;
            m.gifSize = image ? v->image_size : v->video_size;
            m.gifWidth = image ? v->image_w : v->video_w;
            m.gifHeight = image ? v->image_h : v->video_h;
            m.gifDownload = image ? v->image_download != 0 && v->image_size <= TGL_GIF_MAX_BYTES : v->video_size <= TGL_MEDIA_MAX_VIDEO;
            m.gifThumbDownload = v->id > 0 && (image ? v->image_thumb_dl : v->video_thumb_dl) != 0;
            m.caption = TGLStrN(v->text);
            if ((image ? v->image_thumb != NULL : v->video_thumb != NULL) &&
                (image ? tgl_image_thumb_jpeg(v, &jpeg, &jn) : tgl_video_thumb_jpeg(v, &jpeg, &jn)) == TGL_OK && jpeg)
                m.gifThumb = [NSData dataWithBytes:jpeg length:jn];
            free(jpeg);
        }
        if (v->has_image && !v->has_gif && v->id > 0) {
            uint8_t *jpeg = NULL;
            size_t jn = 0;
            m.hasImage = YES;
            m.imageDownload = v->image_download != 0;
            m.imageUnreadable = v->image_kind == TGL_IMAGE_OTHER;
            m.imageThumbDownload = v->image_thumb_dl != 0;
            m.imageWidth = v->image_w;
            m.imageHeight = v->image_h;
            m.imageSize = v->image_size;
            m.fileName = TGLStrN(v->media_name);
            m.caption = TGLStrN(v->text);
            if (v->image_thumb && tgl_image_thumb_jpeg(v, &jpeg, &jn) == TGL_OK && jpeg) m.imageThumb = [NSData dataWithBytes:jpeg length:jn];
            free(jpeg);
        }
        if (v->kind == TGL_MSG_STICKER) {
            m.stickerAlt = TGLStrN(v->media_name);
            m.stickerSet = TGLStrN(v->sticker_set);
            if (v->has_sticker && (v->id > 0 || v->send_state != TGL_SEND_NONE)) {      /* a pending one too */
                m.hasSticker = YES;
                m.stickerKind = v->sticker_kind;
                m.stickerDownload = v->sticker_download != 0;
                m.stickerThumbDownload = v->sticker_thumb_dl != 0;
                m.stickerWidth = v->sticker_w;
                m.stickerHeight = v->sticker_h;
                m.stickerID = v->sticker_id;
            }
        }
        if (v->kind == TGL_MSG_VOICE && v->has_voice) {
            m.hasVoice = YES;
            m.voiceUnread = v->voice_unread != 0 && !v->out;      /* for our own message "unread" means the other side: no dot */
            m.voiceDuration = v->voice_duration;
            m.voiceSize = v->voice_size;
            m.voiceWave = (v->voice_wave && v->voice_wave_len) ? [NSData dataWithBytes:v->voice_wave length:v->voice_wave_len] : [NSData data];
        }
    }
    [fresh setObject:m forKey:key];
    return m;
}

/* Builds the immutable object. The signature of list rows leaves the presence out (the list does not show it); the
 * caller of infoFromStore adds it. */
- (TGLDialog *)dialogFromView:(const tgl_dialog_view *)vp sig:(uint64_t)sig messages:(NSMutableDictionary *)freshMessages
{
    const tgl_dialog_view v = *vp;
    NSString *title = TGLStrN(v.title);
    TGLDialog *d = [[TGLDialog alloc] init];
    d->_sig = sig;
    d.peer = [TGLPeer peerWithType:(TGLPeerType)v.peer.type peerID:v.peer.id];
    if (v.is_self) title = NSLocalizedString(@"chat.saved", nil);
    else if (![title length]) title = v.is_deleted ? NSLocalizedString(@"chat.deleted", nil) : NSLocalizedString(@"chat.unknown", nil);
    d.title = title;
    d.initials = TGLMakeInitials(title);
    d.isSelf = v.is_self != 0;
    d.bot = v.is_bot != 0;
    d.broadcast = v.is_broadcast != 0;
    d.verified = v.verified != 0;
    d.canWrite = v.can_write != 0;
    d.canStickers = v.can_stickers != 0;
    d.canGifs = v.can_gifs != 0;
    d.canVideo = v.can_video != 0;
    d.canFiles = v.can_files != 0;
    d.canPolls = v.can_polls != 0;
    d.canRound = v.can_round != 0;
    d.pinned = v.pinned != 0;
    d.muted = v.muted != 0;
    d.unreadMark = v.unread_mark != 0;
    d.archived = v.archived != 0;
    d.members = v.members;
    d.unread = v.unread;
    d.mentions = v.mentions;
    d.reactions = v.reactions_unread;
    d.photoID = v.photo_id;
    d->_deleted = v.is_deleted != 0;
    d->_statusKind = (NSInteger)v.status;
    d->_wasOnline = v.was_online;
    d.last = v.has_last ? [self messageFromView:&v.last cache:freshMessages store:NULL] : nil;
    return d;
}

- (TGLDialogsSnapshot *)dialogsFromStore:(tgl_chats *)s
{
    TGLDialogsSnapshot *snap = [[TGLDialogsSnapshot alloc] init];
    NSMutableArray *list = [NSMutableArray array], *alist = [NSMutableArray array];
    NSMutableDictionary *fresh = [NSMutableDictionary dictionary];
    NSMutableDictionary *freshMessages = [NSMutableDictionary dictionary];
    NSInteger total = tgl_chats_unread_total(s);        /* one rule for the tab badge, the icon badge and the notifications */
    size_t i, n = tgl_chats_dialog_count(s), na = tgl_chats_archive_count(s);
    tgl_dialog_view v;
    tgl_archive_info ai;

    for (i = 0; i < n + na; i++) {                      /* the list first, then the archive: one cache for both */
        NSNumber *key;
        TGLDialog *d;
        uint64_t sig;
        if (!(i < n ? tgl_chats_dialog_at(s, i, &v) : tgl_chats_archive_at(s, i - n, &v))) break;
        key = [NSNumber numberWithLongLong:v.peer.id * 4 + (int)v.peer.type];
        sig = TGLHashDialog(&v);
        d = [_dialogCache objectForKey:key];
        if (!d || d->_sig != sig) d = [self dialogFromView:&v sig:sig messages:freshMessages];
        [fresh setObject:d forKey:key];
        [(i < n ? list : alist) addObject:d];
    }
    _dialogCache = fresh;
    tgl_chats_archive_info(s, &ai);
    snap->_dialogs = list;
    snap->_archiveDialogs = alist;
    snap->_loaded = tgl_chats_dialogs_loaded(s) != 0;
    snap->_complete = tgl_chats_dialogs_complete(s) != 0;
    snap->_archiveLoaded = ai.loaded != 0;
    snap->_archiveComplete = ai.complete != 0;
    snap->_archivePresent = ai.present != 0;
    snap->_archiveUnread = ai.unread_messages;
    snap->_totalUnread = total;
    if (_lastDialogs && _lastLoaded == snap->_loaded && _lastComplete == snap->_complete && [_lastDialogs isEqualToArray:list] &&
        _lastArchive && _lastArchiveFlags == (ai.loaded | (ai.complete << 1) | (ai.present << 2)) && _lastArchiveUnread == ai.unread_messages &&
        [_lastArchive isEqualToArray:alist])
        return nil;                          /* same objects (TGLDialog has no isEqual:, so this is identity) in the same order */
    _lastDialogs = list;
    _lastArchive = alist;
    _lastArchiveFlags = ai.loaded | (ai.complete << 1) | (ai.present << 2);
    _lastArchiveUnread = ai.unread_messages;
    _lastLoaded = snap->_loaded;
    _lastComplete = snap->_complete;
    return snap;
}

- (TGLMessagesSnapshot *)messagesFromStore:(tgl_chats *)s generation:(NSUInteger)generation
{
    TGLMessagesSnapshot *snap = [[TGLMessagesSnapshot alloc] init];
    NSMutableArray *list = [NSMutableArray array];
    NSMutableDictionary *fresh = [NSMutableDictionary dictionary];
    tgl_peer p = tgl_chats_opened(s);
    size_t i, n;
    tgl_message_view v;

    snap->_generation = generation;
    if (p.type == TGL_PEER_NONE) {
        snap->_messages = list;
        _messageCache = fresh;
        return snap;
    }
    n = tgl_chats_message_count(s);
    snap->_thread = TGLThreadStateFrom(s);
    for (i = 0; i < n; i++) {
        if (!tgl_chats_message_at(s, i, &v)) break;
        if (snap->_thread && v.reply_to_id == snap->_thread.root) v.reply_to_id = 0;      /* every comment would quote the post */
        [list addObject:[self messageFromView:&v cache:fresh store:s]];
    }
    _messageCache = fresh;
    snap->_peer = [TGLPeer peerWithType:(TGLPeerType)p.type peerID:p.id];
    snap->_messages = list;
    snap->_loaded = tgl_chats_history_loaded(s) != 0;
    snap->_complete = tgl_chats_history_complete(s) != 0;
    return snap;
}

- (TGLSharedResult *)sharedFromStore:(tgl_chats *)s peer:(tgl_peer)p category:(NSInteger)category
{
    TGLSharedResult *r = [[TGLSharedResult alloc] init];
    NSMutableArray *items = [NSMutableArray array], *totals = [NSMutableArray array];
    NSMutableDictionary *unused = [NSMutableDictionary dictionary];
    tgl_shared_state st;
    tgl_shared_item it;
    tgl_message_view v;
    size_t i;
    int c;
    r.category = category;
    for (c = 0; c < TGL_SHARED_CATS; c++) {
        r.open = tgl_chats_shared_state(s, p, c, &st) != 0;
        [totals addObject:[NSNumber numberWithInt:st.total]];
    }
    r.totals = totals;
    if (tgl_chats_shared_state(s, p, (int)category, &st)) {
        r.loaded = st.loaded != 0;
        r.complete = st.complete != 0;
    }
    for (i = 0; tgl_chats_shared_at(s, p, (int)category, i, &it); i++) {
        TGLSharedItem *item;
        if (!tgl_chats_message_at(s, it.index, &v)) continue;
        item = [[TGLSharedItem alloc] init];
        item.message = [self messageFromView:&v cache:unused store:NULL];
        item.size = it.size;
        item.duration = it.duration;
        item.name = TGLStrN(it.name);
        item.info = TGLStrN(it.info);
        [items addObject:item];
    }
    r.items = items;
    return r;
}

/* Everything the store knows about one peer, for the profile screen. Client thread. */
- (TGLProfile *)profileFromStore:(tgl_chats *)s peer:(tgl_peer)p
{
    tgl_dialog_view v;
    tgl_profile_view pv;
    tgl_user_view u;
    TGLProfile *pr = [[TGLProfile alloc] init];
    size_t i, n;
    NSMutableArray *photos;
    pr.peer = [TGLPeer peerWithType:(TGLPeerType)p.type peerID:p.id];
    pr.commonChats = -1;
    pr.photoTotal = -1;
    pr.about = @"";
    pr.inviteLink = @"";
    pr.phone = @"";
    pr.username = @"";
    pr.photos = [NSArray array];
    if (tgl_chats_peer_info(s, p, &v)) pr.info = [self dialogFromView:&v sig:TGLHashDialog(&v) messages:[NSMutableDictionary dictionary]];
    if (p.type == TGL_PEER_USER && tgl_chats_user_find(s, p.id, &u)) {
        pr.phone = TGLStrN(u.phone);
        pr.username = TGLStrN(u.username);
        pr.isContact = u.is_contact != 0;
        pr.isBot = u.is_bot != 0;
        pr.isDeleted = u.is_deleted != 0;
        pr.isSelf = u.is_self != 0;
    }
    if (!tgl_chats_profile_view(s, p, &pv)) return pr;
    pr.loaded = pv.loaded != 0;
    pr.about = TGLStrN(pv.about);
    pr.inviteLink = TGLStrN(pv.invite_link);
    pr.commonChats = pv.common_chats;
    pr.members = pv.members;
    pr.online = pv.online;
    pr.blocked = pv.blocked != 0;
    pr.photoTotal = pv.photo_total;
    n = tgl_chats_profile_photo_count(s, p, NULL);
    photos = [NSMutableArray arrayWithCapacity:n];
    for (i = 0; i < n; i++) {
        int64_t pid = 0;
        int w = 0, h = 0;
        TGLProfilePhoto *ph;
        if (!tgl_chats_profile_photo_at(s, p, i, &pid, &w, &h) || pid == 0) continue;
        ph = [[TGLProfilePhoto alloc] init];
        ph.photoID = pid;
        ph.width = w;
        ph.height = h;
        [photos addObject:ph];
    }
    pr.photos = photos;
    return pr;
}
@end

/* ------------------------------------------------------------------------------------------------------ */
@implementation TGLChats {
    NSArray *_dialogs;
    BOOL _dialogsLoaded, _dialogsComplete, _archiveLoaded, _archiveComplete, _archivePresent;
    NSInteger _totalUnread, _archiveUnread;
    NSArray *_archiveDialogs;
    NSArray *_contacts;
    BOOL _contactsLoaded;
    TGLDialog *_openInfo;
    TGLPeer *_openPeer;
    NSArray *_messages;
    BOOL _historyLoaded, _historyComplete;
    NSUInteger _generation;
    BOOL _markReadInFlight;
    TGLThreadState *_openThread;
    /* mailbox: any thread, guarded by _lock */
    NSLock *_lock;
    TGLDialogsSnapshot *_boxDialogs;
    TGLMessagesSnapshot *_boxMessages;
    TGLContactsSnapshot *_boxContacts;
    TGLInfoSnapshot *_boxInfo;
    BOOL _boxReset, _boxScheduled, _boxSelfSet;
    int64_t _boxSelf;
    NSMutableDictionary *_boxProgress;      /* guarded by _lock: local id -> NSNumber fraction (negative = done) */
    NSMutableDictionary *_progress;         /* main thread: local id -> NSNumber fraction of the uploads in progress */
    NSMutableSet *_listened;                /* main thread: "peer:id" of voice messages already reported as listened */
    NSMutableDictionary *_failReasons;      /* main thread: local id -> localized reason of a refused send */
    NSMutableDictionary *_sentPhotos;       /* main thread: local id -> JPEG of the photos pending in the open chat (for the picture cache) */
    NSUInteger _acceptEnv;                  /* guarded by _lock: the only environment generation whose snapshots are taken */
    int64_t _selfPhotoID;
}

@synthesize dialogs = _dialogs, dialogsLoaded = _dialogsLoaded, dialogsComplete = _dialogsComplete,
    totalUnread = _totalUnread, archiveDialogs = _archiveDialogs, archiveLoaded = _archiveLoaded, archiveComplete = _archiveComplete,
    archivePresent = _archivePresent, archiveUnread = _archiveUnread, openPeer = _openPeer, messages = _messages, historyLoaded = _historyLoaded,
    historyComplete = _historyComplete, contacts = _contacts, contactsLoaded = _contactsLoaded, openInfo = _openInfo,
    selfPhotoID = _selfPhotoID, openThread = _openThread;

/* The secret chats count in the badges like the others. */
- (NSInteger)totalUnread { return _totalUnread + [[TGLSecretChats shared] totalUnread]; }

+ (TGLChats *)sharedChats
{
    static TGLChats *shared;
    static dispatch_once_t once;
    dispatch_once(&once, ^{ shared = [[TGLChats alloc] init]; });
    return shared;
}

- (id)init
{
    self = [super init];
    if (self) {
        _lock = [[NSLock alloc] init];
        _dialogs = [NSArray array];
        _archiveDialogs = [NSArray array];
        _messages = [NSArray array];
        _contacts = [NSArray array];
    }
    return self;
}

- (BOOL)acceptsEnvironment:(NSUInteger)env
{
    BOOL ok;
    [_lock lock];
    ok = env == _acceptEnv;
    [_lock unlock];
    return ok;
}

/* ---- mailbox ---------------------------------------------------------------------------------------------- */

/* Deposits only while `env` is the generation the main thread accepts (checked under the same lock as the reset, so no
 * snapshot of the old server can slip in after the reset). */
- (void)depositForEnvironment:(NSUInteger)env block:(void (^)(void))block
{
    BOOL schedule;
    [_lock lock];
    if (env != _acceptEnv) {
        [_lock unlock];
        return;
    }
    block();
    schedule = !_boxScheduled;
    _boxScheduled = YES;
    [_lock unlock];
    if (schedule) dispatch_async(dispatch_get_main_queue(), ^{ [self drain]; });
}

+ (void)submitDialogs:(TGLDialogsSnapshot *)s environment:(NSUInteger)env { TGLChats *c = [self sharedChats]; [c depositForEnvironment:env block:^{ c->_boxDialogs = s; }]; }
+ (void)submitMessages:(TGLMessagesSnapshot *)s environment:(NSUInteger)env { TGLChats *c = [self sharedChats]; [c depositForEnvironment:env block:^{ c->_boxMessages = s; }]; }
+ (void)submitContacts:(TGLContactsSnapshot *)s environment:(NSUInteger)env { TGLChats *c = [self sharedChats]; [c depositForEnvironment:env block:^{ c->_boxContacts = s; }]; }
+ (void)submitInfo:(TGLInfoSnapshot *)s environment:(NSUInteger)env { TGLChats *c = [self sharedChats]; [c depositForEnvironment:env block:^{ c->_boxInfo = s; }]; }
+ (void)submitVoiceProgress:(int64_t)localID fraction:(float)fraction environment:(NSUInteger)env
{
    TGLChats *c = [self sharedChats];
    [c depositForEnvironment:env block:^{
        if (!c->_boxProgress) c->_boxProgress = [NSMutableDictionary dictionary];
        [c->_boxProgress setObject:[NSNumber numberWithFloat:fraction] forKey:[NSNumber numberWithLongLong:localID]];
    }];
}
+ (void)submitSelfPhoto:(int64_t)photoID environment:(NSUInteger)env
{
    TGLChats *c = [self sharedChats];
    [c depositForEnvironment:env block:^{ c->_boxSelf = photoID; c->_boxSelfSet = YES; }];
}
+ (void)submitResetForEnvironment:(NSUInteger)env
{
    TGLChats *c = [self sharedChats];
    [c depositForEnvironment:env block:^{
        c->_boxReset = YES; c->_boxDialogs = nil; c->_boxMessages = nil; c->_boxContacts = nil; c->_boxInfo = nil; c->_boxSelfSet = NO; c->_boxProgress = nil;
    }];
}

+ (void)beginEnvironment:(NSUInteger)env
{
    TGLChats *c = [self sharedChats];
    [c->_lock lock];
    c->_acceptEnv = env;
    c->_boxDialogs = nil; c->_boxMessages = nil; c->_boxContacts = nil; c->_boxInfo = nil; c->_boxReset = NO; c->_boxSelfSet = NO; c->_boxProgress = nil;
    [c->_lock unlock];
    [c applyReset];                         /* a drain already scheduled finds empty boxes: nothing of the old server comes back */
}

- (void)drain
{
    TGLDialogsSnapshot *d;
    TGLMessagesSnapshot *m;
    TGLContactsSnapshot *c;
    TGLInfoSnapshot *i;
    BOOL reset, hasSelf;
    int64_t selfPhoto;
    NSDictionary *prog;
    [_lock lock];
    prog = _boxProgress;
    _boxProgress = nil;
    d = _boxDialogs; m = _boxMessages; c = _boxContacts; i = _boxInfo; reset = _boxReset; hasSelf = _boxSelfSet; selfPhoto = _boxSelf;
    _boxDialogs = nil; _boxMessages = nil; _boxContacts = nil; _boxInfo = nil; _boxReset = NO; _boxSelfSet = NO; _boxScheduled = NO;
    [_lock unlock];
    if (reset) [self applyReset];
    if (d) [self applyDialogs:d];
    if (c) [self applyContacts:c];
    if (m) [self applyMessages:m];
    if (i) [self applyInfo:i];
    if ([prog count]) {
        if (!_progress) _progress = [NSMutableDictionary dictionary];
        for (NSNumber *k in prog) {
            NSNumber *f = [prog objectForKey:k];
            if ([f floatValue] < 0) [_progress removeObjectForKey:k]; else [_progress setObject:f forKey:k];
        }
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsVoiceProgressNotification object:self];
    }
    if (hasSelf && selfPhoto != _selfPhotoID) {
        _selfPhotoID = selfPhoto;
        [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsSelfPhotoDidChangeNotification object:self];
    }
}

- (void)applyReset
{
    _dialogs = [NSArray array];
    _dialogsLoaded = NO;
    _dialogsComplete = NO;
    _totalUnread = 0;
    _archiveDialogs = [NSArray array];
    _archiveLoaded = _archiveComplete = _archivePresent = NO;
    _archiveUnread = 0;
    _openPeer = nil;
    _openThread = nil;
    _generation++;
    _messages = [NSArray array];
    _historyLoaded = NO;
    _historyComplete = NO;
    _markReadInFlight = NO;
    _contacts = [NSArray array];
    _contactsLoaded = NO;
    _openInfo = nil;
    _selfPhotoID = 0;
    [_progress removeAllObjects];
    [_failReasons removeAllObjects];
    _sentPhotos = nil;
    [_listened removeAllObjects];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsDialogsDidChangeNotification object:self];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsMessagesDidChangeNotification object:self];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsContactsDidChangeNotification object:self];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsOpenInfoDidChangeNotification object:self];
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsSelfPhotoDidChangeNotification object:self];
}

- (void)applyContacts:(TGLContactsSnapshot *)s
{
    _contacts = s.contacts;
    _contactsLoaded = s.loaded;
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsContactsDidChangeNotification object:self];
}

- (void)applyInfo:(TGLInfoSnapshot *)s
{
    if (!_openPeer || s.generation != _generation || ![s.peer isEqual:_openPeer]) return;
    _openInfo = s.info;
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsOpenInfoDidChangeNotification object:self];
}

- (void)applyDialogs:(TGLDialogsSnapshot *)s
{
    _dialogs = s.dialogs;
    _dialogsLoaded = s.loaded;
    _dialogsComplete = s.complete;
    _totalUnread = s.totalUnread;
    _archiveDialogs = s.archiveDialogs;
    _archiveLoaded = s.archiveLoaded;
    _archiveComplete = s.archiveComplete;
    _archivePresent = s.archivePresent;
    _archiveUnread = s.archiveUnread;
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsDialogsDidChangeNotification object:self];
}

/* Snapshots of a chat that is no longer (or not yet) the open one are dropped. */
- (void)applyMessages:(TGLMessagesSnapshot *)s
{
    if (!_openPeer || s.generation != _generation || ![s.peer isEqual:_openPeer]) return;
    _messages = s.messages;
    [self adoptSentPhotosIn:_messages];                  /* a photo delivered just now: its picture goes into the sealed cache */
    _historyLoaded = s.loaded;
    _historyComplete = s.complete;
    _openThread = s.thread;
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsMessagesDidChangeNotification object:self];
}

/* ---- API -------------------------------------------------------------------------------------------------- */

- (TGLDialog *)dialogForPeer:(TGLPeer *)peer
{
    for (TGLDialog *d in _dialogs) if ([d.peer isEqual:peer]) return d;
    for (TGLDialog *d in _archiveDialogs) if ([d.peer isEqual:peer]) return d;
    return nil;
}

- (void)loadMoreDialogsWithCompletion:(TGLChatsCompletion)completion
{
    [[TGLClient sharedClient] chatOp:TGLChatOpLoadDialogs peerType:0 peerID:0 generation:0 text:nil localID:0 completion:completion];
}

- (void)loadMoreArchiveWithCompletion:(TGLChatsCompletion)completion
{
    [[TGLClient sharedClient] chatOp:TGLChatOpLoadArchive peerType:0 peerID:0 generation:0 text:nil localID:0 completion:completion];
}

- (void)setArchived:(BOOL)archived forPeer:(TGLPeer *)peer completion:(TGLChatsCompletion)completion
{
    if (!peer) {
        [self finishWith:completion error:[NSError errorWithDomain:TGLClientErrorDomain code:TGLClientErrorInternal userInfo:nil]];
        return;
    }
    [[TGLClient sharedClient] actionOp:TGLActionArchive peerType:peer.type peerID:peer.peerID messageIDs:nil text:nil targetType:0
                              targetID:0 flag:archived seconds:0 completion:^(id r, NSError *e) { if (completion) completion(e); }];
}

/* ---- contacts ---- */

- (void)loadContactsWithCompletion:(TGLChatsCompletion)completion
{
    [[TGLClient sharedClient] contactOp:TGLContactOpLoad arg1:nil arg2:nil arg3:nil userID:0
                             completion:^(NSInteger t, int64_t i, NSError *e) { if (completion) completion(e); }];
}

static TGLPeer *TGLPeerFromResult(NSInteger type, int64_t peerID)
{
    return type > 0 ? [TGLPeer peerWithType:(TGLPeerType)type peerID:peerID] : nil;
}

- (void)addContactWithPhone:(NSString *)digits firstName:(NSString *)first lastName:(NSString *)last completion:(TGLPeerCompletion)completion
{
    [[TGLClient sharedClient] contactOp:TGLContactOpAdd arg1:digits arg2:first arg3:last userID:0
                             completion:^(NSInteger t, int64_t i, NSError *e) { if (completion) completion(TGLPeerFromResult(t, i), e); }];
}

- (void)deleteContact:(TGLContact *)contact completion:(TGLChatsCompletion)completion
{
    [[TGLClient sharedClient] contactOp:TGLContactOpDelete arg1:nil arg2:nil arg3:nil userID:contact.peer.peerID
                             completion:^(NSInteger t, int64_t i, NSError *e) { if (completion) completion(e); }];
}

- (void)resolveUsername:(NSString *)name completion:(TGLPeerCompletion)completion
{
    [[TGLClient sharedClient] contactOp:TGLContactOpResolve arg1:name arg2:nil arg3:nil userID:0
                             completion:^(NSInteger t, int64_t i, NSError *e) { if (completion) completion(TGLPeerFromResult(t, i), e); }];
}

- (void)openPeer:(TGLPeer *)peer completion:(TGLChatsCompletion)completion
{
    TGLClient *client = [TGLClient sharedClient];
    if (!peer) {
        [self closePeer];
        if (completion) dispatch_async(dispatch_get_main_queue(), ^{ completion(nil); });
        return;
    }
    _generation++;
    _openPeer = peer;
    _openThread = nil;
    _openInfo = nil;
    _messages = [NSArray array];
    _historyLoaded = NO;
    _historyComplete = NO;
    _markReadInFlight = NO;
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsMessagesDidChangeNotification object:self];
    /* Two commands: the local part runs before any queued network command, so a message typed meanwhile appears at once. */
    [client chatOp:TGLChatOpOpen peerType:peer.type peerID:peer.peerID generation:_generation text:nil localID:0 completion:nil];
    [client chatOp:TGLChatOpLoadOlder peerType:peer.type peerID:peer.peerID generation:_generation text:nil localID:0 completion:completion];
}

- (void)openThread:(TGLThreadState *)thread peer:(TGLPeer *)peer completion:(TGLChatsCompletion)completion
{
    TGLClient *client = [TGLClient sharedClient];
    tgl_thread t = thread.thread;
    __block NSError *failed = nil;
    _generation++;
    _openPeer = peer;
    _openThread = thread;
    _openInfo = nil;
    _messages = [NSArray array];
    _historyLoaded = NO;
    _historyComplete = NO;
    _markReadInFlight = NO;
    [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsMessagesDidChangeNotification object:self];
    [client openThreadWork:^int(struct tgl_chats *s) { return tgl_chats_thread_open(s, &t); } generation:_generation
                completion:^(NSError *error) { failed = error; }];
    [client chatOp:TGLChatOpLoadOlder peerType:peer.type peerID:peer.peerID generation:_generation text:nil localID:0
        completion:^(NSError *error) { if (completion) completion(failed ? failed : error); }];
}

- (void)closePeer
{
    BOOL had = _openPeer != nil;
    _generation++;
    _openPeer = nil;
    _openThread = nil;
    _openInfo = nil;
    _messages = [NSArray array];
    _historyLoaded = NO;
    _historyComplete = NO;
    _markReadInFlight = NO;
    if (had) [[NSNotificationCenter defaultCenter] postNotificationName:TGLChatsMessagesDidChangeNotification object:self];
    [[TGLClient sharedClient] chatOp:TGLChatOpClose peerType:0 peerID:0 generation:_generation text:nil localID:0 completion:nil];
}

- (void)loadOlderWithCompletion:(TGLChatsCompletion)completion
{
    TGLPeer *p = _openPeer;
    if (!p) {
        if (completion) dispatch_async(dispatch_get_main_queue(), ^{ completion(nil); });
        return;
    }
    [[TGLClient sharedClient] chatOp:TGLChatOpLoadOlder peerType:p.type peerID:p.peerID generation:_generation
                                text:nil localID:0 completion:completion];
}

- (void)markRead
{
    TGLPeer *p = _openPeer;
    NSUInteger gen = _generation;
    if (!p || _markReadInFlight) return;
    _markReadInFlight = YES;
    [[TGLClient sharedClient] chatOp:TGLChatOpMarkRead peerType:p.type peerID:p.peerID generation:gen text:nil localID:0
                          completion:^(NSError *error) { if (gen == _generation) _markReadInFlight = NO; }];
}

- (void)sendText:(NSString *)text { [self sendText:text replyTo:0]; }

- (void)sendText:(NSString *)text replyTo:(int32_t)replyTo
{
    TGLPeer *p = _openPeer;
    if (!p || [text length] == 0 || [text length] > TGL_MAX_CLIENT_TEXT) return;
    [[TGLClient sharedClient] sendText:text replyTo:replyTo peerType:p.type peerID:p.peerID generation:_generation];
}

- (void)sendSticker:(int64_t)docID replyTo:(int32_t)replyTo completion:(TGLChatsCompletion)completion
{
    TGLPeer *p = _openPeer;
    if (!p) return;
    [[TGLClient sharedClient] sendSticker:docID replyTo:replyTo peerType:p.type peerID:p.peerID generation:_generation
                               completion:^(id r, NSError *e) { if (completion) completion(e); }];
}

- (void)sendVoiceData:(NSMutableData *)ogg durationMs:(NSInteger)durationMs waveform:(NSData *)wave
{
    [self sendVoiceData:ogg durationMs:durationMs waveform:wave replyTo:0 ttl:0];
}

- (void)sendVoiceData:(NSMutableData *)ogg durationMs:(NSInteger)durationMs waveform:(NSData *)wave replyTo:(int32_t)replyTo ttl:(NSInteger)ttl
{
    TGLPeer *p = _openPeer;
    if (!p || [ogg length] == 0) {
        if (ogg) memset([ogg mutableBytes], 0, [ogg length]);
        return;
    }
    [[TGLClient sharedClient] sendVoice:ogg durationMs:durationMs waveform:wave replyTo:replyTo ttl:ttl peerType:p.type peerID:p.peerID generation:_generation];
}

- (void)sendPhotoJPEG:(NSMutableData *)jpeg caption:(NSString *)caption
{
    [self sendPhotoJPEG:jpeg caption:caption replyTo:0 ttl:0];
}

- (void)sendPhotoJPEG:(NSMutableData *)jpeg caption:(NSString *)caption replyTo:(int32_t)replyTo ttl:(NSInteger)ttl
{
    TGLPeer *p = _openPeer;
    if (!p || [jpeg length] == 0) {
        if (jpeg) memset([jpeg mutableBytes], 0, [jpeg length]);
        return;
    }
    [[TGLClient sharedClient] sendPhoto:jpeg caption:caption ? caption : @"" replyTo:replyTo ttl:ttl peerType:p.type peerID:p.peerID generation:_generation];
}

- (void)sendVideo:(TGLOutVideo *)video caption:(NSString *)caption replyTo:(int32_t)replyTo ttl:(NSInteger)ttl
{
    TGLPeer *p = _openPeer;
    if (!p) {
        [TGLSendFiles remove:video.path];
        return;
    }
    [[TGLClient sharedClient] sendVideo:video caption:caption ? caption : @"" replyTo:replyTo ttl:ttl peerType:p.type peerID:p.peerID generation:_generation];
}

- (void)sendAlbum:(NSArray *)items caption:(NSString *)caption replyTo:(int32_t)replyTo completion:(void (^)(NSError *))completion
{
    TGLPeer *p = _openPeer;
    if (!p) {
        for (TGLAlbumItem *item in items) [item discard];
        return;
    }
    [[TGLClient sharedClient] sendAlbum:items caption:caption ? caption : @"" replyTo:replyTo peerType:p.type peerID:p.peerID
                             generation:_generation completion:completion];
}

- (void)noteSendFailureReason:(NSString *)text forLocalID:(int64_t)localID
{
    if (!text || localID == 0) return;
    if (!_failReasons) _failReasons = [NSMutableDictionary dictionary];
    if ([_failReasons count] > 64) [_failReasons removeAllObjects];
    [_failReasons setObject:text forKey:[NSNumber numberWithLongLong:localID]];
}

- (NSString *)failureReasonForMessage:(TGLMessage *)message
{
    return message.localID ? [_failReasons objectForKey:[NSNumber numberWithLongLong:message.localID]] : nil;
}

/* The JPEG of a photo that has just been delivered is put into the sealed picture cache (so it is not downloaded again) for every message
 * that was pending in the previous snapshot. */
- (void)adoptSentPhotosIn:(NSArray *)messages
{
    NSMutableDictionary *seen = [NSMutableDictionary dictionary];
    for (TGLMessage *m in messages) {
        NSNumber *k;
        if (m.localID == 0 || !m.hasPhoto) continue;
        k = [NSNumber numberWithLongLong:m.localID];
        if (m.photoPending) {
            if ([m.photoLocalData length] && !m.sendTTL) [seen setObject:m.photoLocalData forKey:k];
        } else if (m.photoID != 0) {
            NSData *d = [_sentPhotos objectForKey:k];
            if (d) [[TGLImages sharedImages] seedPhotoID:m.photoID jpeg:d];           /* delivered: the picture is already here */
        }
    }
    _sentPhotos = seen;               /* only what is pending now is remembered; discarded ones and other chats drop out */
}

- (float)uploadFractionForMessage:(TGLMessage *)message
{
    NSNumber *f;
    if (!message || message.localID == 0 || message.sendState != TGLSendStatePending) return -1;
    f = [_progress objectForKey:[NSNumber numberWithLongLong:message.localID]];
    return f ? [f floatValue] : 0;
}

- (void)voiceListenedForMessage:(TGLMessage *)message
{
    TGLPeer *p = _openPeer;
    NSString *k;
    if (!p || !message || !message.hasVoice || !message.voiceUnread || message.messageID <= 0 || message.outgoing) return;
    if (!_listened) _listened = [NSMutableSet set];
    k = [NSString stringWithFormat:@"%ld:%lld:%d", (long)p.type, (long long)p.peerID, (int)message.messageID];
    if ([_listened containsObject:k]) return;
    if ([_listened count] > 500) [_listened removeAllObjects];
    [_listened addObject:k];
    [[TGLClient sharedClient] chatOp:TGLChatOpVoiceListened peerType:p.type peerID:p.peerID generation:_generation text:nil
                             localID:message.messageID
                          completion:^(NSError *error) { if (error) [_listened removeObject:k]; }];       /* offline: the next play asks again */
}

- (void)retryMessage:(TGLMessage *)message
{
    if (!message || message.localID == 0 || message.sendState != TGLSendStateFailed) return;
    [[TGLClient sharedClient] chatOp:TGLChatOpRetry peerType:0 peerID:0 generation:0 text:nil localID:message.localID completion:nil];
}

- (void)discardMessage:(TGLMessage *)message
{
    if (!message || message.localID == 0 || message.sendState == TGLSendStateNone) return;
    [[TGLClient sharedClient] chatOp:TGLChatOpDiscard peerType:0 peerID:0 generation:0 text:nil localID:message.localID completion:nil];
}

/* ---- message actions ---- */

- (void)finishWith:(TGLChatsCompletion)completion error:(NSError *)error
{
    if (!completion) return;
    dispatch_async(dispatch_get_main_queue(), ^{ completion(error); });
}

- (void)editMessageID:(int32_t)messageID inPeer:(TGLPeer *)peer text:(NSString *)text completion:(TGLChatsCompletion)completion
{
    if (!peer || messageID <= 0 || [text length] == 0 || [text length] > TGL_MAX_CLIENT_TEXT) {
        [self finishWith:completion error:[NSError errorWithDomain:TGLClientErrorDomain code:TGLClientErrorInternal userInfo:nil]];
        return;
    }
    [[TGLClient sharedClient] actionOp:TGLActionEdit peerType:peer.type peerID:peer.peerID
                            messageIDs:[NSArray arrayWithObject:[NSNumber numberWithInt:messageID]] text:text targetType:0 targetID:0
                                  flag:NO seconds:0 completion:^(id r, NSError *e) { if (completion) completion(e); }];
}

- (void)deleteMessageIDs:(NSArray *)ids inPeer:(TGLPeer *)peer forEveryone:(BOOL)everyone completion:(TGLChatsCompletion)completion
{
    if (!peer || [ids count] == 0 || [ids count] > 100) {
        [self finishWith:completion error:[NSError errorWithDomain:TGLClientErrorDomain code:TGLClientErrorInternal userInfo:nil]];
        return;
    }
    [[TGLClient sharedClient] actionOp:TGLActionDelete peerType:peer.type peerID:peer.peerID messageIDs:ids text:nil targetType:0
                              targetID:0 flag:everyone seconds:0 completion:^(id r, NSError *e) { if (completion) completion(e); }];
}

- (void)forwardMessageIDs:(NSArray *)ids fromPeer:(TGLPeer *)from toPeer:(TGLPeer *)to completion:(TGLChatsCompletion)completion
{
    if (!from || !to || [ids count] == 0 || [ids count] > 100) {
        [self finishWith:completion error:[NSError errorWithDomain:TGLClientErrorDomain code:TGLClientErrorInternal userInfo:nil]];
        return;
    }
    [[TGLClient sharedClient] actionOp:TGLActionForward peerType:from.type peerID:from.peerID messageIDs:ids text:nil
                            targetType:to.type targetID:to.peerID flag:NO seconds:0
                            completion:^(id r, NSError *e) { if (completion) completion(e); }];
}

- (TGLMessage *)messageWithID:(int32_t)messageID
{
    if (messageID <= 0) return nil;
    for (TGLMessage *m in _messages) if (m.messageID == messageID) return m;
    return nil;
}

/* ---- profiles ---- */

- (void)profileOp:(TGLActionOp)op peer:(TGLPeer *)peer flag:(BOOL)flag completion:(TGLProfileCompletion)completion
{
    if (!peer) {
        if (completion) dispatch_async(dispatch_get_main_queue(), ^{ completion(nil, [NSError errorWithDomain:TGLClientErrorDomain
                                                                                                 code:TGLClientErrorInternal userInfo:nil]); });
        return;
    }
    [[TGLClient sharedClient] actionOp:op peerType:peer.type peerID:peer.peerID messageIDs:nil text:nil targetType:0 targetID:0
                                  flag:flag seconds:0 completion:^(id r, NSError *e) {
        if (completion) completion([r isKindOfClass:[TGLProfile class]] ? r : nil, e);
    }];
}

- (void)profileForPeer:(TGLPeer *)peer completion:(TGLProfileCompletion)completion
{
    [self profileOp:TGLActionProfileLocal peer:peer flag:NO completion:completion];
}

- (void)loadProfileForPeer:(TGLPeer *)peer completion:(TGLProfileCompletion)completion
{
    [self profileOp:TGLActionProfileLoad peer:peer flag:NO completion:completion];
}

- (void)loadProfilePhotosForPeer:(TGLPeer *)peer more:(BOOL)more completion:(TGLProfileCompletion)completion
{
    [self profileOp:TGLActionProfilePhotos peer:peer flag:more completion:completion];
}

- (void)setMuteForPeer:(TGLPeer *)peer seconds:(NSInteger)seconds completion:(TGLChatsCompletion)completion
{
    if (!peer) {
        [self finishWith:completion error:[NSError errorWithDomain:TGLClientErrorDomain code:TGLClientErrorInternal userInfo:nil]];
        return;
    }
    [[TGLClient sharedClient] actionOp:TGLActionMute peerType:peer.type peerID:peer.peerID messageIDs:nil text:nil targetType:0
                              targetID:0 flag:NO seconds:seconds completion:^(id r, NSError *e) { if (completion) completion(e); }];
}

@end
