/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* TGLChats: immutable snapshots of core/tgl_chats.h for the UI. Main thread only.
 *
 * The C store lives on TGLClient's thread; after every change that thread builds new snapshots and publishes them on the
 * main thread. The only thing written to disk is the encrypted cache (core/tgl_cache.h), by the client thread, so that the
 * chats are there at launch and without a network; it is deleted at logout and reset. Nothing is logged. */
#import <Foundation/Foundation.h>
@class TGLOutVideo;
#import "TGLClient.h"

extern NSString *const TGLChatsDialogsDidChangeNotification;      /* dialogs, dialogsLoaded, dialogsComplete, totalUnread */
extern NSString *const TGLChatsMessagesDidChangeNotification;     /* the open chat */

extern NSString *const TGLChatsContactsDidChangeNotification;
/* Upload progress of a voice message being sent changed (main thread). The state per message: -uploadFractionForMessage:. */
extern NSString *const TGLChatsVoiceProgressNotification;
extern NSString *const TGLChatsSelfPhotoDidChangeNotification;    /* selfPhotoID */     /* contacts, contactsLoaded */

typedef NS_ENUM(NSInteger, TGLPeerType) { TGLPeerTypeNone = 0, TGLPeerTypeUser, TGLPeerTypeGroup, TGLPeerTypeChannel };
typedef NS_ENUM(NSInteger, TGLSendState) { TGLSendStateNone = 0, TGLSendStatePending, TGLSendStateFailed };

@interface TGLPeer : NSObject <NSCopying>                          /* isEqual:/hash by type and id */
+ (TGLPeer *)peerWithType:(TGLPeerType)type peerID:(int64_t)peerID;
@property (nonatomic, readonly) TGLPeerType type;
@property (nonatomic, readonly) int64_t peerID;
@end

@class TGLPoll;
@class TGLThreadInfo, TGLThreadState;

@interface TGLMessage : NSObject
@property (nonatomic, readonly) int32_t messageID;                /* 0 while not confirmed */
@property (nonatomic, readonly) int64_t localID;
@property (nonatomic, readonly, strong) NSDate *date;
@property (nonatomic, readonly) BOOL outgoing, read, edited, service;
@property (nonatomic, readonly) TGLSendState sendState;
@property (nonatomic, readonly) int64_t fromID;
@property (nonatomic, readonly, copy) NSString *fromName;
/* What to show, already localized: text, "[Photo]" + caption, service sentence. Never nil. */
@property (nonatomic, readonly, copy) NSString *displayText;
/* Stable across the pending -> sent transition; used to diff the table. */
@property (nonatomic, readonly, copy) NSString *stableKey;
/* Disappearing media (see TGLSecretMedia): secret = the message is one, also after it expired. secretKind: tgl_msg_kind; secretTTL: seconds,
 * TGL_TTL_ONCE = view once, 0 = not said; secretExpired: nothing to open any more. No has* flag is ever set for these. */
@property (nonatomic, readonly) BOOL secret, secretExpired;
@property (nonatomic, readonly) NSInteger secretKind, secretTTL;
/* Photos: hasPhoto = a picture that can be downloaded (displayText then still says "[Photo]" for lists). Size in pixels of
 * the largest version (0 = unknown), caption (may be empty), blurred-placeholder JPEG (expanded stripped thumbnail, or nil). */
@property (nonatomic, readonly) BOOL hasPhoto;
@property (nonatomic, readonly) int64_t photoID;
@property (nonatomic, readonly) NSInteger photoWidth, photoHeight;
@property (nonatomic, readonly, copy) NSString *caption;
@property (nonatomic, readonly, strong) NSData *photoThumb;
/* A photo still being sent (hasPhoto is YES, photoID 0): photoLocalData is the JPEG that goes out (the very bytes, metadata free; nil
 * when the snapshot could not keep it: then the message is failed and can only be deleted). While Pending the progress comes from
 * -uploadFractionForMessage:. After delivery the same message (same localID) has photoID and no local data. */
@property (nonatomic, readonly) BOOL photoPending;
@property (nonatomic, readonly) NSInteger sendTTL;      /* pending of ours: it will disappear (view once / timer) */
@property (nonatomic, readonly, strong) NSData *photoLocalData;
/* Voice messages: hasVoice = the file can be downloaded (or is still being sent); otherwise the message is a label only.
 * Duration in seconds (0 = unknown), size in bytes as announced, the waveform exactly as Telegram sends it (packed 5 bits, may be
 * empty). voiceUnread: incoming and not listened to yet (the dot). While sending, sendState is Pending and the progress comes
 * from -uploadFractionForMessage:. */
@property (nonatomic, readonly) BOOL hasVoice, voiceUnread;
@property (nonatomic, readonly) NSInteger voiceDuration, voiceSize;
@property (nonatomic, readonly, copy) NSData *voiceWave;
/* Videos and round video messages: hasVideo = the file can be downloaded; otherwise the message is a label only. videoRound: a round
 * video message (a circle in the bubble). Duration in seconds (0 = unknown), size in bytes and pixels as announced. videoMime: 0 unknown,
 * 1 mp4, 2 quicktime, 3 another video type (very probably not playable here), 4 not a video type. videoThumb: the inline blurred
 * thumbnail as a complete JPEG, or nil; videoThumbDownload: a real thumbnail can be fetched (TGLImageKindVideoThumb). The caption is
 * `caption`. The video itself is fetched by TGLImages (Video) and played by TGLVideoPlayer. */
@property (nonatomic, readonly) BOOL hasVideo, videoRound, videoThumbDownload;
@property (nonatomic, readonly) NSInteger videoDuration, videoSize, videoWidth, videoHeight, videoMime;
@property (nonatomic, readonly, strong) NSData *videoThumb;
/* Photos sent as files: hasImage = the message is a picture document (with a server id). imageDownload: it can be opened here;
 * otherwise imageUnreadable says whether its type cannot be read (HEIC, ...) rather than being too large. Size in bytes and pixels
 * as announced (0 = unknown), fileName may be empty, the caption is `caption`, the thumbnail like a video's (imageThumbDownload:
 * TGLImageKindVideoThumb). Fetched and shown by TGLImageFile. */
@property (nonatomic, readonly) BOOL hasImage, imageDownload, imageUnreadable, imageThumbDownload;
@property (nonatomic, readonly) NSInteger imageWidth, imageHeight, imageSize;
@property (nonatomic, readonly, strong) NSData *imageThumb;
@property (nonatomic, readonly, copy) NSString *fileName;
/* Any file that can be downloaded and handed to another app (files, music, picture documents): TGLFileOpener. fileName as above
 * (may be empty), size in bytes (0 = not known), MIME type (may be empty). */
@property (nonatomic, readonly) BOOL hasFile;
@property (nonatomic, readonly) long long fileSize;
@property (nonatomic, readonly, copy) NSString *fileMime;
/* GIFs: hasGif = shown animated (TGLGifPlayer). gifImage: a real image/gif file, else a silent MP4. Such a message has neither
 * hasImage nor hasVideo. gifDownload: within the size and pixel limits. gifThumb / gifThumbDownload: as for videos. The caption is
 * in `caption`. */
@property (nonatomic, readonly) BOOL gifSavable;                  /* "Save GIF" may be offered */
@property (nonatomic, readonly) int64_t gifID;
@property (nonatomic, readonly) BOOL hasGif, gifImage, gifDownload, gifThumbDownload;
@property (nonatomic, readonly) NSInteger gifWidth, gifHeight, gifSize;
@property (nonatomic, readonly, copy) NSData *gifThumb;
/* Stickers: hasSticker = there is something to show (a static WebP to download, or at least a thumbnail); otherwise the message is a label
 * only. stickerKind: 0 other, 1 static WebP (stickerDownload: fetch it, TGLImageKindSticker), 2 Lottie, 3 video (these two are never played or
 * downloaded: only their thumbnail is, TGLImageKindStickerThumb, if stickerThumbDownload). stickerAlt: the emoji the sticker stands for (may be
 * empty), stickerSet: the set's short name when the server announced one, else empty (TGLStickerOpResolve finds the set). stickerID: the document id (cache
 * key: the same sticker in two messages is fetched once). Pixels as announced (0 = unknown). */
@property (nonatomic, readonly) BOOL hasSticker, stickerDownload, stickerThumbDownload;
@property (nonatomic, readonly) NSInteger stickerKind, stickerWidth, stickerHeight;
@property (nonatomic, readonly) int64_t stickerID;
@property (nonatomic, readonly, copy) NSString *stickerAlt, *stickerSet;
/* Forwarded messages: the name of the origin (a chat or person, or the name the sender chose to show). Never nil. */
@property (nonatomic, readonly) BOOL forwarded;
@property (nonatomic, readonly, copy) NSString *forwardName;
/* The store keeps no formatting (bold, links with a different text, ...): an edit sends plain text and the server drops it, so the
 * screen warns before editing a message for which this is YES. */
@property (nonatomic, readonly) BOOL hasEntities;
/* Formatting of the text (kind text) or of the caption (TGLEntity), nil = none. maskedText: displayText with the spoilers covered,
 * for previews; displayText itself when there is none. */
@property (nonatomic, readonly, copy) NSArray *entities;
@property (nonatomic, readonly, copy) NSArray *displayEntities;    /* the same moved to their place in displayText (after a label) */
@property (nonatomic, readonly, copy) NSString *maskedText;
@property (nonatomic, readonly, copy) NSArray *reactions;          /* TGLReaction, nil = none */
@property (nonatomic, readonly) BOOL canListReactions;
@property (nonatomic, readonly, strong) NSData *markup;           /* a tgl_markup block: bot buttons or keyboard; nil = none */
@property (nonatomic, readonly, copy) NSString *botName;          /* public name of the bot behind the markup */
@property (nonatomic, readonly, strong) TGLPoll *poll;           /* TGLPolls.h; nil: not a poll (or one the store could not read) */
@property (nonatomic, readonly, strong) TGLThreadInfo *threadInfo; /* TGLThreads.h; comments or replies, nil = none */
/* What the user may do with this message, computed by the core (limits from the server's config, rights in the chat, protected
 * content). Server refusals are still possible and are reported. */
@property (nonatomic, readonly) BOOL canCopy, canEdit, canDeleteForMe, canDeleteForAll, canForward;
/* Replies. canReply: a confirmed message of a chat we may write to. replyToID: the message of the same chat this one answers, 0 = not a
 * reply (also set on pending and failed ones). replyState: 0 the original is not loaded yet (the quote shows a placeholder, the store
 * fetches it), 1 replyName / replyText are valid, 2 the original was deleted ("Deleted message"). replyText is already the display
 * text ("Photo", "Voice message", a caption...) cut to about 200 characters; the quote draws one line of it. */
@property (nonatomic, readonly) BOOL canReply;
@property (nonatomic, readonly) int32_t replyToID;
@property (nonatomic, readonly) int64_t groupedID;                  /* != 0: part of an album */
@property (nonatomic, readonly) NSInteger replyState;
@property (nonatomic, readonly, copy) NSString *replyName, *replyText;
/* Channels and supergroups: a deletion is always for everyone (there is only one choice). */
@property (nonatomic, readonly) BOOL deleteForAllOnly;
/* Secret chats (TGLSecretChats): when the text disappears (server seconds, 0: the timer has not started), its duration (0: it
 * stays), and the mark drawn before the time, which the conversation keeps up to date. */
@property (nonatomic, readonly) int64_t expireAt;
@property (nonatomic, readonly) NSInteger timerSeconds;
@property (nonatomic, copy) NSString *timeMark;
@end

@interface TGLDialog : NSObject
@property (nonatomic, readonly, strong) TGLPeer *peer;
@property (nonatomic, readonly, copy) NSString *title;            /* localized for Saved Messages and deleted accounts */
@property (nonatomic, readonly, copy) NSString *initials;
@property (nonatomic, readonly) BOOL isSelf, bot, broadcast, verified, canWrite, pinned, muted, unreadMark, archived;
@property (nonatomic, readonly) BOOL canGifs;                     /* the same for GIFs */
@property (nonatomic, readonly) BOOL canStickers;                 /* writing is allowed and stickers are not banned */
@property (nonatomic, readonly) BOOL canVideo, canRound;          /* the same for videos and round video messages */
@property (nonatomic, readonly) BOOL canFiles;                    /* and for documents */
@property (nonatomic, readonly) BOOL canPolls;                    /* a poll may be created here */
@property (nonatomic, readonly) NSInteger members, unread;
@property (nonatomic, readonly) NSInteger mentions;                /* unread messages that mention us: the "@" badge */
@property (nonatomic, readonly) NSInteger reactions;               /* unread reactions to our messages: the heart */
@property (nonatomic, readonly, strong) TGLMessage *last;         /* may be nil */
@property (nonatomic, readonly, copy) NSString *statusText;       /* users: "online", "last seen ..."; else empty */
@property (nonatomic, readonly) BOOL online;
@property (nonatomic, readonly) int64_t photoID;                  /* profile picture id, 0 = none */
@end

@interface TGLContact : NSObject
@property (nonatomic, readonly, strong) TGLPeer *peer;
@property (nonatomic, readonly, copy) NSString *firstName, *lastName, *displayName, *username, *phone, *initials;
@property (nonatomic, readonly) BOOL online, bot, deleted;
@property (nonatomic, readonly) int64_t photoID;                  /* profile picture id, 0 = none */
@property (nonatomic, readonly, copy) NSString *statusText;       /* "online", "last seen ...", localized; may be empty */
@end

/* One profile picture (a listed one, newest first). */
@interface TGLProfilePhoto : NSObject
@property (nonatomic, readonly) int64_t photoID;
@property (nonatomic, readonly) NSInteger width, height;           /* largest version, 0 = unknown */
@end

/* What the profile screen shows: the known part at once (title, picture, status), the rest after a successful load. */
@interface TGLProfile : NSObject
@property (nonatomic, readonly, strong) TGLPeer *peer;
@property (nonatomic, readonly, strong) TGLDialog *info;           /* title, status, mute, picture id; nil: not known */
@property (nonatomic, readonly, copy) NSString *phone, *username;  /* users, as far as visible to us; may be empty */
@property (nonatomic, readonly) BOOL isContact, isBot, isDeleted, isSelf;
@property (nonatomic, readonly) BOOL loaded;                       /* the full profile arrived in this run */
@property (nonatomic, readonly, copy) NSString *about, *inviteLink; /* empty when absent, hidden or not loaded */
@property (nonatomic, readonly) NSInteger commonChats;             /* users: -1 unknown */
@property (nonatomic, readonly) NSInteger members, online;         /* groups and channels: 0 unknown */
@property (nonatomic, readonly) BOOL blocked;
@property (nonatomic, readonly) NSInteger photoTotal;              /* -1 unknown */
@property (nonatomic, readonly, copy) NSArray *photos;             /* TGLProfilePhoto, of this peer only */
@end

typedef void (^TGLProfileCompletion)(TGLProfile *profile, NSError *error);   /* main thread, exactly once */
typedef void (^TGLPeerCompletion)(TGLPeer *peer, NSError *error); /* main thread, exactly once; both nil = not found */
typedef void (^TGLChatsCompletion)(NSError *error);               /* main thread, exactly once; error as in TGLClient */

@interface TGLChats : NSObject
+ (TGLChats *)sharedChats;

@property (nonatomic, readonly, copy) NSArray *dialogs;           /* TGLDialog */
@property (nonatomic, readonly) BOOL dialogsLoaded, dialogsComplete;
@property (nonatomic, readonly) NSInteger totalUnread;            /* unread of non-muted chats: tab badge */
- (TGLDialog *)dialogForPeer:(TGLPeer *)peer;
/* Profile picture id of the own account (0 = none, or not known yet). Loaded after every connect and kept in the cache, so it is
 * there at launch without a network. */
@property (nonatomic, readonly) int64_t selfPhotoID;
- (void)loadMoreDialogsWithCompletion:(TGLChatsCompletion)completion;

/* ---- archive (folder 1) ----
 * archiveDialogs: the archived chats, same order rules as dialogs. archivePresent: an archive exists (the list shows the "Archived
 * chats" row only then). archiveUnread: total unread messages of all archived chats, muted ones included (the grey badge). */
@property (nonatomic, readonly, copy) NSArray *archiveDialogs;
@property (nonatomic, readonly) BOOL archiveLoaded, archiveComplete, archivePresent;
@property (nonatomic, readonly) NSInteger archiveUnread;
- (void)loadMoreArchiveWithCompletion:(TGLChatsCompletion)completion;
/* Moves a chat into the archive (YES) or back to the list (NO). Never queued offline; the lists change when the server answered. */
- (void)setArchived:(BOOL)archived forPeer:(TGLPeer *)peer completion:(TGLChatsCompletion)completion;

@property (nonatomic, readonly, copy) NSArray *contacts;          /* TGLContact, sorted by displayName (locale aware) */
@property (nonatomic, readonly) BOOL contactsLoaded;
- (void)loadContactsWithCompletion:(TGLChatsCompletion)completion;
- (void)addContactWithPhone:(NSString *)digits firstName:(NSString *)first lastName:(NSString *)last completion:(TGLPeerCompletion)completion;
- (void)deleteContact:(TGLContact *)contact completion:(TGLChatsCompletion)completion;
- (void)resolveUsername:(NSString *)name completion:(TGLPeerCompletion)completion;

/* Title, status, canWrite of openPeer even when it has no row in dialogs (a contact never written to). May be nil. */
@property (nonatomic, readonly, strong) TGLDialog *openInfo;
@property (nonatomic, readonly, strong) TGLPeer *openPeer;        /* nil when no chat is open */
@property (nonatomic, readonly, copy) NSArray *messages;          /* TGLMessage, oldest first; of openPeer only */
@property (nonatomic, readonly) BOOL historyLoaded, historyComplete;
/* Clears messages at once on the main thread, then loads the newest page. */
- (void)openPeer:(TGLPeer *)peer completion:(TGLChatsCompletion)completion;
- (void)closePeer;
/* Like openPeer for a discussion (TGLThreads.h): `peer` is the thread's group. openThread follows the thread's counters and rights
 * (nil until it is open). */
- (void)openThread:(TGLThreadState *)thread peer:(TGLPeer *)peer completion:(TGLChatsCompletion)completion;
@property (nonatomic, readonly, strong) TGLThreadState *openThread;
- (void)loadOlderWithCompletion:(TGLChatsCompletion)completion;
- (void)markRead;

/* The text appears at once as pending, also without a connection. */
- (void)sendText:(NSString *)text;
/* The same as an answer to message replyTo of the open chat (0: no reply). The reply survives a restart with the pending message. */
- (void)sendText:(NSString *)text replyTo:(int32_t)replyTo;
/* A recorded voice message (a complete OGG/Opus file from TGLVoiceRecorder, the 63-byte waveform): it appears at once as pending in
 * the open chat and is uploaded by the client thread, one step per loop turn. The bytes are wiped from `ogg` once the core has its
 * own copy. Without an open chat nothing happens. */
- (void)sendVoiceData:(NSMutableData *)ogg durationMs:(NSInteger)durationMs waveform:(NSData *)wave;
/* ttl: view once (TGL_TTL_ONCE) or, for photos and videos, seconds; 0 = ordinary. If it cannot be honoured nothing is sent. */
- (void)sendVoiceData:(NSMutableData *)ogg durationMs:(NSInteger)durationMs waveform:(NSData *)wave replyTo:(int32_t)replyTo ttl:(NSInteger)ttl;
/* A sticker of the library (TGLStickerPanel) into the open chat. completion: an error when it could not even be queued. */
- (void)sendSticker:(int64_t)docID replyTo:(int32_t)replyTo completion:(TGLChatsCompletion)completion;
/* A prepared photo (JPEG without metadata, see TGLPhotoPrep) with an optional caption (at most 1024 characters): it appears at once as
 * pending in the open chat and is uploaded like a voice message. `jpeg` is wiped once the core has its own copy. Without an open
 * chat nothing happens. */
- (void)sendPhotoJPEG:(NSMutableData *)jpeg caption:(NSString *)caption;
- (void)sendPhotoJPEG:(NSMutableData *)jpeg caption:(NSString *)caption replyTo:(int32_t)replyTo ttl:(NSInteger)ttl;
/* Prepared TGLAlbumItems for the open chat as one album. */
- (void)sendAlbum:(NSArray *)items caption:(NSString *)caption replyTo:(int32_t)replyTo completion:(void (^)(NSError *error))completion;

/* A video or round video message produced by TGLVideoPrep: its file is handed over (deleted once sent, on cancel, on failure to
 * queue). Shown at once as a pending bubble with progress, like a photo. */
- (void)sendVideo:(TGLOutVideo *)video caption:(NSString *)caption replyTo:(int32_t)replyTo ttl:(NSInteger)ttl;
/* The localized reason why a message failed, when the server gave one (forbidden, dimensions, ...); nil otherwise. */
- (NSString *)failureReasonForMessage:(TGLMessage *)message;
/* 0..1 for a voice message that is being uploaded, -1 for any other message. */
- (float)uploadFractionForMessage:(TGLMessage *)message;
/* The user started to listen to an incoming voice message of the open chat: tells the server (best effort, once per message). */
- (void)voiceListenedForMessage:(TGLMessage *)message;
- (void)retryMessage:(TGLMessage *)message;
- (void)discardMessage:(TGLMessage *)message;

/* ---- message actions ----
 * Never queued offline: without a connection the completion gets a network error at once. Nothing disappears from the screen
 * before the server confirmed it (the snapshot changes then). The messages are named by chat and server id, never by table
 * position, so a list that changed under an open menu or sheet cannot redirect the action. A lost answer is an error: the
 * caller must not retry a forward by itself. */
- (void)editMessageID:(int32_t)messageID inPeer:(TGLPeer *)peer text:(NSString *)text completion:(TGLChatsCompletion)completion;
- (void)deleteMessageIDs:(NSArray *)messageIDs inPeer:(TGLPeer *)peer forEveryone:(BOOL)everyone completion:(TGLChatsCompletion)completion;
- (void)forwardMessageIDs:(NSArray *)messageIDs fromPeer:(TGLPeer *)from toPeer:(TGLPeer *)to completion:(TGLChatsCompletion)completion;
/* The server ids of the open chat's messages that the user may still select (confirmed ones), for the selection mode. */
- (TGLMessage *)messageWithID:(int32_t)messageID;                 /* in the open chat, nil if gone */

/* ---- profiles ---- */
/* Immediately from the store (no network): the known part. */
- (void)profileForPeer:(TGLPeer *)peer completion:(TGLProfileCompletion)completion;
/* users.getFullUser / getFullChat / getFullChannel. On failure the error is set and the profile carries what is known. */
- (void)loadProfileForPeer:(TGLPeer *)peer completion:(TGLProfileCompletion)completion;
/* Public profile pictures, 20 per page, newest first. more = NO: the first page. */
- (void)loadProfilePhotosForPeer:(TGLPeer *)peer more:(BOOL)more completion:(TGLProfileCompletion)completion;
/* seconds > 0: mute for that long, 0: unmute, -1: forever. */
- (void)setMuteForPeer:(TGLPeer *)peer seconds:(NSInteger)seconds completion:(TGLChatsCompletion)completion;
@end
