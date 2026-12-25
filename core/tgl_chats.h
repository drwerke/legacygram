/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* In-memory chat store on top of tgl_client: dialog list, history of the open chat, sending text, live updates.
 *
 * The store itself never touches the disk: tgl_chats_export / tgl_chats_import hand a plaintext snapshot to the caller, who
 * must encrypt it (tgl_cache.h) before writing it (project rule: encrypted local database or nothing). Every function must be called from the client thread.
 * Functions marked [net] block like tgl_client_call and return its error codes; the others never touch the network.
 * Server data is untrusted: unknown constructors, missing users/chats and odd values must degrade, never crash. */
#ifndef TGL_CHATS_H
#define TGL_CHATS_H
#include "tgl_client.h"
#include "tgl_fmt.h"
#include "tgl_react.h"
#include "tgl_markup.h"
#include "tgl_poll.h"
#include "tgl_media.h"
#include "tgl_mp4.h"
#include "tgl_stickers.h"
#include "tgl_e2e.h"

typedef struct tgl_chats tgl_chats;

/* Caps; the oldest data is dropped first (devices have 256 MB of RAM). */
#define TGL_CHATS_MAX_DIALOGS   500
#define TGL_CHATS_MAX_ARCHIVED  200      /* archived chats kept on top of the 500 (folder 1 is rarely scrolled) */
#define TGL_CHATS_MAX_MESSAGES  600      /* loaded messages of the open chat */
#define TGL_CHATS_MAX_CAPTION   1024     /* characters (UTF-16 code units) of a media caption: Telegram's limit */
#define TGL_CHATS_MAX_TEXT      4096     /* characters (UTF-16 code units) accepted by tgl_chats_send_begin */

typedef enum { TGL_PEER_NONE = 0, TGL_PEER_USER, TGL_PEER_GROUP /* basic group */, TGL_PEER_CHANNEL /* channel or supergroup */ } tgl_peer_type;
typedef struct { tgl_peer_type type; int64_t id; } tgl_peer;     /* access hashes stay inside the store */

typedef enum {
    TGL_MSG_TEXT = 0,          /* includes messageMediaWebPage */
    TGL_MSG_PHOTO, TGL_MSG_VIDEO, TGL_MSG_VOICE, TGL_MSG_AUDIO, TGL_MSG_STICKER, TGL_MSG_GIF, TGL_MSG_ROUND_VIDEO,
    TGL_MSG_FILE,              /* media_name = file name */
    TGL_MSG_CONTACT,           /* media_name = contact name */
    TGL_MSG_LOCATION, TGL_MSG_POLL /* media_name = question */,
    TGL_MSG_OTHER,             /* any other or unknown media */
    TGL_MSG_SERVICE            /* see service */
} tgl_msg_kind;

typedef enum {
    TGL_SVC_OTHER = 0, TGL_SVC_GROUP_CREATED /* arg = title */, TGL_SVC_TITLE_CHANGED /* arg = title */, TGL_SVC_PHOTO_CHANGED,
    TGL_SVC_PHOTO_REMOVED, TGL_SVC_USER_ADDED /* arg = name(s) */, TGL_SVC_USER_REMOVED /* arg = name */,
    TGL_SVC_USER_LEFT, TGL_SVC_USER_JOINED, TGL_SVC_CHANNEL_CREATED /* arg = title */, TGL_SVC_UPGRADED, TGL_SVC_PINNED,
    TGL_SVC_CALL, TGL_SVC_CONTACT_JOINED, TGL_SVC_CUSTOM /* arg = text from the server */
} tgl_service_kind;

typedef enum { TGL_SEND_NONE = 0 /* a server message */, TGL_SEND_PENDING, TGL_SEND_FAILED } tgl_send_state;

/* Error code of the message actions below (continues the TGL_ERR_* list): the store already knows the action is not allowed
 * (rights, restricted chat, message gone), so nothing was sent. Server refusals come as TGL_ERR_RPC (tgl_client_last_rpc_error). */
#define TGL_CHATS_ERR_RIGHTS  (-50)
#define TGL_CHATS_ERR_DIMENSIONS (-51)   /* photo: width + height above 10000 or ratio above 20 (the server would say PHOTO_INVALID_DIMENSIONS) */
#define TGL_CHATS_ERR_CAPTION (-52)      /* photo caption longer than TGL_CHATS_MAX_CAPTION */

/* What the user may do with one message, computed by the store from the chat, the message and the server limits
 * (tgl_client_get_limits). The UI only offers what is set here; the actions check it again and the server has the last word. */
typedef struct {
    int can_copy;                  /* has text and neither the chat nor the message forbids copying (noforwards) */
    int can_edit;                  /* own text or caption, not forwarded, within edit_time_limit (Saved Messages: always) */
    int can_delete_me;             /* "delete for me" exists (never in channels and supergroups) */
    int can_delete_all;            /* "delete for everyone" exists */
    int delete_for_all_only;       /* channels and supergroups: deleting always removes the message for everyone: ONE choice */
    int can_forward;               /* neither the chat nor the message forbids forwarding */
    int can_reply;                 /* a server message of a chat we may write to (not a service message, not a pending one) */
} tgl_msg_rights;

/* Strings are UTF-8, never NULL, valid only until the next tgl_chats_* / tgl_client_* call: copy them at once. */
typedef struct {
    int id;                        /* server id; 0 while send_state != NONE */
    int64_t local_id;              /* != 0 for messages created by send_begin, kept after the server confirmed */
    int date;                      /* unix time */
    int out;                       /* sent by this account */
    int read;                      /* out: the other side read it */
    int edited;                    /* "edited" is shown: the message was edited and the server did not ask to hide it (edit_hide) */
    int edit_date;                 /* unix time of the last edit, 0 = never edited (also set when edit_hide hides the label) */
    int reply_to_id;               /* id of the message of the same chat this one replies to, 0 = not a reply (also for pending messages) */
    int64_t grouped_id;            /* != 0: part of an album with the other messages of the chat that have it */
    int forwarded;                 /* 1: forwarded message */
    const char *fwd_name;          /* origin: user, channel or chat title, or the hidden name; "" when unknown */
    int has_entities;              /* formatting that editing would drop: only for messages of an old snapshot, whose entities
                                    * were not kept */
    const tgl_fmt *fmt;            /* formatting of `text` (NULL = none), valid like the strings */
    const tgl_react *reactions;    /* NULL = none */
    const tgl_markup *markup;      /* buttons and keyboards of a bot; NULL = none, valid like the strings */
    const tgl_poll *poll;          /* kind POLL (media_name = question); NULL when unknown, valid like the strings */
    tgl_msg_rights rights;         /* open chat messages only (zeros for a dialog's last message); pending: only can_copy */
    tgl_send_state send_state;
    tgl_msg_kind kind; tgl_service_kind service;
    int64_t from_id;               /* sender's user/channel id, 0 if unknown */
    const char *from_name;         /* "" if unknown */
    const char *text;              /* message text or caption; complete, not truncated */
    const char *media_name;
    const char *service_arg;
    /* Photos (kind PHOTO). has_photo = 0 for a photo that cannot be downloaded (empty, self-destructing, unknown format): show
     * the media label. The text above is the caption. To download: tgl_chats_message_photo; for the blurred placeholder
     * shown meanwhile: tgl_photo_thumb_jpeg. */
    int has_photo;
    int64_t photo_id;
    int photo_w, photo_h;          /* pixels of the largest size, for the bubble's aspect ratio; 0 = unknown */
    int photo_pending;             /* 1: a photo still being sent (kind PHOTO, has_photo = 0): the JPEG is held by the store, see
                                    * tgl_chats_send_photo_data; photo_w / photo_h are those of that JPEG */
    const uint8_t *photo_thumb;    /* inline stripped thumbnail (not a JPEG yet) or NULL; valid until the next call */
    size_t photo_thumb_len;
    /* Voice messages (kind VOICE; the label "Voice message" is the UI's). has_voice = 0: not downloadable (self-destructing or
     * malformed): show the label only. voice_wave: the waveform exactly as the server sent it, packed 5 bits per bar (decode with
     * tgl_voice_waveform_unpack; length of the array is voice_wave_len, 0 = none); valid until the next call.
     * voice_unread: incoming voice not yet listened to (show the dot), or for our own message: the other side did not listen yet.
     * A message still being sent has has_voice = 1 too (duration and waveform of what was recorded). Download: tgl_chats_message_voice. */
    int has_voice;
    int voice_duration;            /* seconds as announced (0 = unknown) */
    int voice_size;                /* bytes as announced (0 = unknown) */
    const uint8_t *voice_wave; size_t voice_wave_len;
    int voice_unread;
    /* Videos and round videos (kind VIDEO / ROUND_VIDEO; labels are the UI's). has_video = 0: not downloadable (self-destructing or
     * malformed): label only. video_w / video_h: pixels announced (0 = unknown). video_mime: 0 unknown, 1 video/mp4, 2 video/quicktime,
     * 3 some other video type (the device very likely cannot play it), 4 not a video type. video_thumb: inline stripped thumbnail
     * (tgl_video_thumb_jpeg expands it) valid until the next call. video_thumb_dl: a real thumbnail can be downloaded
     * (tgl_chats_message_video_thumb), video_thumb_w / _h its size. Download: tgl_chats_message_video. */
    /* GIFs (kind GIF): has_gif with has_image = 1 is a real image/gif (the image_* fields, tgl_chats_message_image); with
     * has_image = 0 it is an animated MP4 without sound: the video_* fields below and tgl_chats_message_video. has_video stays 0. */
    int has_gif;
    int gif_savable;               /* a GIF of this message may be saved (tgl_gifs.h): not protected, not view-once */
    int64_t gif_id;                /* its document id (also of a pending GIF), 0 otherwise */
    int has_video;
    int video_duration;            /* seconds as announced (0 = unknown) */
    int video_size;                /* bytes as announced (0 = unknown) */
    int video_w, video_h;
    int video_mime, video_streaming;
    const uint8_t *video_thumb; size_t video_thumb_len;
    int video_thumb_dl, video_thumb_w, video_thumb_h;
    /* Stickers (kind STICKER; the alt emoji is media_name, "" when the server sent none). has_sticker = 0: nothing to show but the
     * label. sticker_kind: 0 unknown mime (thumbnail only), 1 static WebP, 2 Lottie (.tgs), 3 video (WebM): kinds 2 and 3 are never
     * downloaded or played, only their thumbnail is shown. sticker_download: kind 1 within TGL_MEDIA_MAX_STICKER, fetch it with
     * tgl_chats_message_sticker. sticker_set: the short name of the set when the server gave one, else "" (sets are never browsed).
     * Thumbnails like a video's: inline stripped JPEG (tgl_sticker_thumb_jpeg) and one real size (tgl_chats_message_sticker_thumb;
     * WebP or JPEG). sticker_w / _h: announced pixels (0 = unknown). */
    int has_sticker, sticker_kind, sticker_mask, sticker_download;
    int sticker_w, sticker_h, sticker_size;
    int64_t sticker_id;            /* the document id: the same sticker sent twice has the same id (a cache key; not a secret, not persisted by the UI) */
    const char *sticker_set;
    const uint8_t *sticker_thumb; size_t sticker_thumb_len;
    int sticker_thumb_dl, sticker_thumb_w, sticker_thumb_h;
    /* Photos sent as files: a document with an image mime type (kind FILE, or GIF for an image/gif; media_name is the file name). has_image
     * is 1 for every such document, so that the UI can say why one cannot be shown. image_kind: tgl_image_kind (OTHER: a type iOS 6
     * cannot read, such as HEIC). image_download: a readable kind within the size and pixel limits (tgl_media.h): fetch it with
     * tgl_chats_message_image. image_w / _h: announced pixels, 0 = unknown. Thumbnails like a video's (tgl_image_thumb_jpeg,
     * tgl_chats_message_image_thumb). */
    /* Disappearing media (ttl_seconds): the kind says photo, video, round video, voice (or something else). ttl = seconds, TGL_TTL_ONCE =
     * view once, 0 = not one. expired = gone (opened, expired on the server). Such a message never has has_* set and no thumbnail:
     * an incoming one is opened with tgl_chats_secret_fetch. */
    int ttl, expired;
    int send_ttl;                  /* a PENDING or FAILED message of ours: what it will be sent with (view once / timer), 0 = ordinary */
    int has_image, image_kind, image_download;
    int image_w, image_h, image_size;
    const uint8_t *image_thumb; size_t image_thumb_len;
    int image_thumb_dl, image_thumb_w, image_thumb_h;
    /* Any file that can be saved and handed to another app: kinds FILE and AUDIO and picture documents, not self-destructing.
     * media_name is its name (may be ""), file_size its bytes (0 = unknown or above 2 GB), file_mime "" when not said. Download:
     * tgl_chats_message_file. 0 also for a plain file read from the offline snapshot, until the history is read again. */
    int has_file;
    int64_t file_size;
    const char *file_mime;
} tgl_message_view;

/* Presence of a user. was_online (unix time) is meaningful for OFFLINE only; ONLINE expires by itself when viewed. */
typedef enum { TGL_STATUS_UNKNOWN = 0, TGL_STATUS_ONLINE, TGL_STATUS_OFFLINE, TGL_STATUS_RECENTLY, TGL_STATUS_WEEK,
               TGL_STATUS_MONTH } tgl_user_status;

typedef struct {
    tgl_peer peer;
    const char *title;             /* "" for a deleted account: the UI supplies the text */
    int is_self;                   /* Saved Messages */
    int is_deleted, is_bot, is_broadcast /* channel, not supergroup */, verified;
    int members;                   /* groups/channels, 0 = unknown */
    int can_stickers;              /* stickers may be sent here (can_write and no sticker or media ban) */
    int can_gifs;                  /* the same for GIFs */
    int can_video, can_round;      /* the same for videos and round video messages */
    int can_files;                 /* the same for documents */
    int can_polls;                 /* a poll may be created here (tgl_chats_poll.h) */
    int can_write;                 /* 0: kicked, left, deactivated, broadcast channel without post rights, banned, ... */
    int pinned, muted;
    int archived;                  /* the chat is in the archive (folder 1) */
    int unread;                    /* unread_mark with 0 messages is reported as unread = 0, unread_mark = 1 */
    int unread_mark;
    int mentions;                  /* unread messages that mention us (the "@" badge); 0 = none. Also in muted chats */
    int reactions_unread;          /* unread reactions to our messages (the heart badge); memory only */
    int has_last; tgl_message_view last;
    tgl_user_status status; int was_online;     /* users only */
    int64_t photo_id;              /* profile picture, 0 = none: request it with tgl_chats_avatar_ref; a new id = a new picture */
} tgl_dialog_view;

tgl_chats *tgl_chats_new(tgl_client *c);          /* does not own c; free the store before the client */
void tgl_chats_free(tgl_chats *s);
/* Forgets everything (logout, reset): wipes message texts. */
void tgl_chats_clear(tgl_chats *s);

/* ---- updates ---- */
/* Call from tgl_client_config.on_update. Applies new/edited/deleted/read updates. No network: anything that cannot be
 * applied exactly (updatesTooLong, pts/seq gap, unknown peer) only marks the affected part stale. */
void tgl_chats_on_update(tgl_chats *s, const tgl_value *updates);
/* Call after every (re)connect: updates may have been missed, so everything loaded becomes stale. */
void tgl_chats_mark_stale(tgl_chats *s);
/* Change counters, cheap to compare after each poll/command. dialogs: list or any row; messages: the open chat. */
unsigned tgl_chats_dialogs_rev(const tgl_chats *s);
unsigned tgl_chats_messages_rev(const tgl_chats *s);
/* 1 if tgl_chats_sync has work to do. */
int tgl_chats_needs_sync(const tgl_chats *s);   /* also true until the default notification settings were read */
/* [net] Reloads what is stale (updates.getState, first page of dialogs, newest page of the open chat) and merges it.
 * Existing data stays visible on failure. FLOOD_WAIT_X: no new request before X seconds (needs_sync returns 0 meanwhile). */
int tgl_chats_sync(tgl_chats *s);

/* ---- dialogs ---- */
/* Order: pinned first (server order), then by date of the last message, newest first. Archived chats are not listed. */
size_t tgl_chats_dialog_count(const tgl_chats *s);
int tgl_chats_dialog_at(const tgl_chats *s, size_t i, tgl_dialog_view *out);       /* 1 ok, 0 out of range */
int tgl_chats_dialog_find(const tgl_chats *s, tgl_peer p, tgl_dialog_view *out);
int tgl_chats_dialogs_loaded(const tgl_chats *s);       /* first page received at least once */
int tgl_chats_dialogs_complete(const tgl_chats *s);     /* nothing older on the server (or cap reached) */
int tgl_chats_load_more_dialogs(tgl_chats *s);          /* [net] next page of 40 (the first one when nothing is loaded) */

/* ---- archive (folder 1) ----
 * Archived chats are loaded with messages.getDialogs folder_id = 1 (pinned archived chats come with the first page), right after
 * the main list when its dialogFolder row says an archive exists, and kept in step by updateFolderPeers. They are never mixed into
 * the main list. tgl_chats_dialog_find / peer_info find archived chats too (dialog_view.archived). Notifications: the normal rules
 * apply unchanged (a muted chat is silent whether archived or not; an unmuted archived chat notifies, as in the official clients;
 * the server decides about auto-unarchiving with updateFolderPeers). A live message from a chat whose folder is still unknown
 * waits for the dialog answer while an archive we have not fully read exists. */
typedef struct {
    int present;                   /* an archive exists (the row is shown when pulling the list down; hidden otherwise) */
    int loaded, complete;          /* first page read at least once / nothing older on the server */
    int unread_messages;           /* total, muted chats included (grey badge); 0 = none */
    int unread_chats;              /* chats with unread messages or a manual mark */
} tgl_archive_info;
size_t tgl_chats_archive_count(const tgl_chats *s);
int tgl_chats_archive_at(const tgl_chats *s, size_t i, tgl_dialog_view *out);       /* same order rules as the main list */
int tgl_chats_archive_loaded(const tgl_chats *s);
int tgl_chats_archive_complete(const tgl_chats *s);
void tgl_chats_archive_info(const tgl_chats *s, tgl_archive_info *out);
int tgl_chats_archive_load_more(tgl_chats *s);          /* [net] next page (the first one when nothing is loaded); needs the main list loaded */
/* [net] folders.editPeerFolders: archived = 1 moves the chat to the archive, 0 back to the list. Unknown peer: TGL_ERR_ARG. */
int tgl_chats_set_archived(tgl_chats *s, tgl_peer p, int archived);

/* ---- open chat ---- */
/* Selects the chat whose history is shown. The newest messages of recently opened chats are remembered (see "snapshot"):
 * if there are any, the chat starts loaded with them and stale, so tgl_chats_sync refreshes it. Pending/failed messages of
 * every chat survive. In Saved Messages every message is out = 1 and read = 1, except forwarded ones (out = 0).
 * Unknown peer: TGL_ERR_ARG. type NONE closes the chat. */
int tgl_chats_open(tgl_chats *s, tgl_peer p);
tgl_peer tgl_chats_opened(const tgl_chats *s);
/* Oldest first; pending and failed messages at the end. */
size_t tgl_chats_message_count(const tgl_chats *s);
int tgl_chats_message_at(const tgl_chats *s, size_t i, tgl_message_view *out);
int tgl_chats_history_loaded(const tgl_chats *s);
int tgl_chats_history_complete(const tgl_chats *s);     /* beginning of the chat reached (or cap reached) */
int tgl_chats_load_older(tgl_chats *s);                 /* [net] next 40 older messages (the newest 40 when nothing is loaded) */
/* [net] Marks the open chat read up to its newest server message; no request if nothing is unread. */
int tgl_chats_mark_read(tgl_chats *s);


/* ---- notification events ----
 * A small bounded queue of "an incoming message that deserves a notification", filled from live updates and from the dialog
 * reload that follows a (re)connect (the catch-up). The UI drains it after every poll/command with tgl_chats_notify_take.
 * Rules (all enforced here, so every front end behaves the same):
 *   - only after the first complete dialog load of this run (never the initial load, never history, never a snapshot);
 *   - never our own messages, nothing in Saved Messages (except a reminder going off: from_scheduled), never service messages;
 *   - never a message that is already read (also when another device read it while the event waited: it is purged);
 *   - never twice for the same peer + message id (a ring of the last 64 ids survives take);
 *   - never in a muted chat. The chat's own mute_until wins; without one the default of its class (users, groups and
 *     supergroups, broadcast channels: account.getNotifySettings / updateNotifySettings) applies. Mentions do NOT break a
 *     mute: the schema has no per-chat "still notify on mentions" field, and the official apps silence muted chats too;
 *   - message.silent (sent without sound) still produces an event, flagged silent: show it, do not make a sound;
 *   - more than TGL_NOTIFY_SUMMARY_AFTER events taken at once collapse into one summary; the queue holds TGL_NOTIFY_QUEUE
 *     events and an overflow drops the OLDEST (they still count in a summary).
 *
 * Reactions (events with `reaction` set): somebody reacted to one of OUR messages. From updateMessageReactions, an edited message, or after a
 * reload whose unread_reactions_count grew (messages.getUnreadReactions, at most two chats). Only unread ones of others, newer
 * than the first load, never twice for the same message + person + reaction; a muted chat stays silent; the account's
 * reaction settings are obeyed (nobody / contacts / everybody, previews, sound). A changed reaction replaces the waiting
 * event, a withdrawn or read one cancels it, a deleted message too. msg_id is our message, sender who reacted, text our
 * message when known. They are never counted in a summary and never push a message out of the queue.
 * Texts are wiped from the queue as soon as they are taken, and on tgl_chats_clear. */
#define TGL_NOTIFY_QUEUE         16
#define TGL_NOTIFY_SUMMARY_AFTER 5
typedef struct {
    tgl_peer peer;                 /* TGL_PEER_NONE for a summary that spans several chats */
    int msg_id, date;
    int count;                     /* messages this event stands for (>= 1; more for a catch-up or a summary) */
    int summary;                   /* 1: collapsed catch-up, sender and text are empty */
    int ttl, expired;              /* disappearing media: text is empty */
    int silent;                    /* arrived without sound: no sound, no vibration */
    int is_group;                  /* basic group or supergroup: show "sender: text" */
    tgl_msg_kind kind;             /* TGL_MSG_TEXT or a media kind: the UI makes the label ("Photo", ...) when text is empty */
    char sender[96], title[96];    /* UTF-8, cut on a character boundary; title = chat title */
    char text[168];                /* message text or caption (cut), else the media name; may be empty */
    int reaction;                  /* 0: a message. TGL_NOTIFY_RX_* */
    int known;                     /* reaction: our message is at hand (kind and text describe it) */
    int no_preview;                /* reaction: the account asks for no names and texts */
    char emoji[32];                /* TGL_NOTIFY_RX_EMOJI */
    int actor_type; int64_t actor_id; uint64_t rx_hash;    /* who and what, to replace and cancel */
    int secret;                    /* 1: there is a new message in a secret chat, 2: somebody asks to start one. Nothing else is
                                    * said: no chat, name or text */
} tgl_notify_event;
enum { TGL_NOTIFY_RX_EMOJI = 1, TGL_NOTIFY_RX_CUSTOM = 2 };
/* The app's own "Reactions" switch: off queues nothing and asks the server for nothing. On by default. */
void tgl_chats_reactn_enable(tgl_chats *s, int on);
/* Whose reactions the ACCOUNT wants to hear of, on all its devices: 0 nobody, 1 contacts, 2 everybody, -1 not read yet. With 0 the
 * server does not even send the updates, whatever the app's own switch says. */
int tgl_chats_reactn_from(const tgl_chats *s);
int tgl_chats_reactn_load(tgl_chats *s);                 /* [net] reads it again */
int tgl_chats_reactn_set_from(tgl_chats *s, int from);   /* [net] changes only this; stories, poll votes, sound and preview stay */

/* Moves the queued events to out (room for at least TGL_NOTIFY_SUMMARY_AFTER) and wipes them here. Returns how many (0..max).
 * More than TGL_NOTIFY_SUMMARY_AFTER queued, or any overflow: ONE summary event. max too small: 0, nothing consumed. */
size_t tgl_chats_notify_take(tgl_chats *s, tgl_notify_event *out, size_t max);
size_t tgl_chats_notify_pending(const tgl_chats *s);
/* Wipes the queue (the user turned notifications off, background work ended). The ring of seen ids stays. */
void tgl_chats_notify_discard(tgl_chats *s);
/* Diagnostics: how many messages each rule above decided since the last call (the counters are reset by it). Numbers only. */
enum { TGL_NSTAT_QUEUED = 0, TGL_NSTAT_QUEUED_SILENT, TGL_NSTAT_EARLY, TGL_NSTAT_OWN, TGL_NSTAT_SERVICE, TGL_NSTAT_HIDDEN,
       TGL_NSTAT_READ, TGL_NSTAT_MUTED, TGL_NSTAT_DUPLICATE, TGL_NSTAT_RX_QUEUED,
       TGL_NSTAT_RX_SKIPPED, TGL_NSTAT_RX_UPDATES /* reaction updates received */, TGL_NSTAT_RX_MUTED,
       /* why an update announced nothing: it named no reactor; only ourselves; somebody, but marked as read; older than the start */
       TGL_NSTAT_RX_NOLIST, TGL_NSTAT_RX_MINE, TGL_NSTAT_RX_SEEN, TGL_NSTAT_RX_OLD,
       TGL_NSTAT_RX_EDITS /* our messages that came as edited, with reactions */, TGL_NSTAT_COUNT };
void tgl_chats_notify_stats_take(tgl_chats *s, unsigned out[TGL_NSTAT_COUNT]);
/* Unread messages of every chat that is not muted (Saved Messages excluded; a chat marked unread counts 1), for the icon badge. */
int tgl_chats_unread_total(const tgl_chats *s);

/* ---- sending ----
 * The composer's markers (**bold**, __italic__, `code`) become entities here, for text and for captions. */
/* The user copied the text of message msg_id of chat p: when a text sent later contains it, it gets the formatting back
 * (the system pasteboard only holds plain text). msg_id 0 forgets. */
void tgl_chats_remember_copy(tgl_chats *s, tgl_peer p, int msg_id);
/* Adds a PENDING message to the OPEN chat and returns its local_id (> 0), or a negative TGL_ERR_* (ARG: no open chat, not
 * writable, empty after trimming, invalid UTF-8 or too long). Leading/trailing white space is removed. */
int64_t tgl_chats_send_begin(tgl_chats *s, const char *utf8);
/* [net] Sends a PENDING or FAILED message. Always the same random_id for one local_id, so repeating after a timeout cannot
 * duplicate it (RANDOM_ID_DUPLICATE means it was delivered: the chat becomes stale). On any error the state becomes
 * FAILED. A message that was discarded or is already sent: TGL_ERR_ARG. Works also when its chat is no longer open. */
int tgl_chats_send_perform(tgl_chats *s, int64_t local_id);
int tgl_chats_send_discard(tgl_chats *s, int64_t local_id);     /* removes a PENDING or FAILED message */


/* ---- replies ----
 * tgl_chats_send_set_reply: the pending message local_id (text, photo or voice, just created by a send_begin) will answer message
 * reply_to_id of the same chat: messages.sendMessage / sendMedia carry inputReplyToMessage on every try, and the reply survives a
 * snapshot (version 10). TGL_ERR_ARG: unknown or finished message, reply_to_id <= 0. */
int tgl_chats_send_set_reply(tgl_chats *s, int64_t local_id, int reply_to_id);
/* View once / timed media: the pending photo, video, voice or round message local_id, just created and not yet performed, goes out
 * with ttl_seconds, on every try and after a restart. Only to a person (not oneself, not a bot), not in an album or a thread; voice
 * and round accept TGL_TTL_ONCE only, photo and video TGL_TTL_ONCE or 1..60. Otherwise TGL_ERR_ARG and nothing changes: the caller
 * must then discard the message, never send it as an ordinary one. */
int tgl_chats_send_set_ttl(tgl_chats *s, int64_t local_id, int seconds);
int tgl_chats_send_ttl(const tgl_chats *s, int64_t local_id);           /* what a pending message was given, 0 = none */
/* The next tgl_chats_send_begin is sent without sound. Not kept in the snapshot: a retry after a restart rings. */
void tgl_chats_next_silent(tgl_chats *s);

/* Preview of message `id` of chat `key` (the target of a reply header): sender, text and kind. state: READY = the fields are valid;
 * UNKNOWN = not cached yet (tgl_chats_reply_fetch asks for it); GONE = deleted or not returned by the server ("Deleted message").
 * Strings valid until the next tgl_chats_* call. text is the whole text (READY from the open history) or its first 240 bytes (fetched):
 * the UI cuts it to one line. No network. */
enum { TGL_REPLY_UNKNOWN = 0, TGL_REPLY_READY = 1, TGL_REPLY_GONE = 2 };
typedef struct {
    int state;
    int ttl, expired;             /* disappearing media: text and media_name are empty */
    int64_t from_id;
    const char *from_name, *text, *media_name;
    const tgl_fmt *fmt;           /* formatting of text when it is the whole text (spoilers), else NULL */
    tgl_msg_kind kind; tgl_service_kind service;
} tgl_reply_preview;
int tgl_chats_reply_preview(const tgl_chats *s, tgl_peer key, int id, tgl_reply_preview *out);
/* [net] Fetches (messages.getMessages / channels.getMessages, at most 40 ids in ONE call) the replied-to messages of the open chat
 * that no cache holds. Rate limited (at least 1.5 s between calls, 15 s after a failure): returns 0 when there is nothing to do or
 * it is too early, the number of ids asked, or a negative error. Messages the server does not return become GONE. */
int tgl_chats_reply_fetch(tgl_chats *s);

/* ---- message actions (edit, delete, forward) ----
 * Always [net], never queued: offline they fail at once (TGL_ERR_NET / TIMEOUT) and change nothing. A message disappears from
 * the store only after the server confirmed, or after an update told us. The messages are named by chat + server id (never by
 * position), so a list that changed meanwhile cannot make the action hit another message. Updates caused by the action are
 * applied exactly like live ones (pts boxes, dialog row, unread counter, cache).
 * RPC errors the UI should explain: MESSAGE_EDIT_TIME_EXPIRED, MESSAGE_ID_INVALID, MESSAGE_DELETE_FORBIDDEN,
 * CHAT_ADMIN_REQUIRED, CHAT_FORWARDS_RESTRICTED, CHAT_WRITE_FORBIDDEN, CHAT_SEND_PLAIN_FORBIDDEN, USER_IS_BLOCKED,
 * USER_BANNED_IN_CHANNEL, PEER_ID_INVALID, FLOOD_WAIT_X (TGL_ERR_RPC). */
/* Rights of message msg_id of chat p, from the open chat or a remembered chat. 0: the message is not in the store. */
int tgl_chats_message_rights(const tgl_chats *s, tgl_peer p, int msg_id, tgl_msg_rights *out);
/* messages.editMessage (a caption for media). The formatting of the unchanged parts is sent again (tgl_fmt_adjust) and the
 * markers of tgl_fmt_markers typed now are added. The text is trimmed; text identical to the current one is a success without
 * a request; an empty text is
 * only valid for a caption. MESSAGE_NOT_MODIFIED is a success. TGL_CHATS_ERR_RIGHTS: not editable. TGL_ERR_ARG: bad text. */
int tgl_chats_edit_message(tgl_chats *s, tgl_peer p, int msg_id, const char *utf8);
/* messages.deleteMessages (revoke != 0: for everyone) or channels.deleteMessages (always for everyone). 1..100 ids of chat p.
 * Messages of the store that the rights do not allow: TGL_CHATS_ERR_RIGHTS before any request. */
int tgl_chats_delete_messages(tgl_chats *s, tgl_peer p, const int *ids, size_t n, int revoke);
/* messages.forwardMessages of 1..100 messages of `from` into `to` (must be writable) with fresh random ids, oldest first. A
 * request is NEVER repeated by the core: if the answer is lost (timeout, connection drop) the result is unknown, the target chat
 * is marked stale (the next sync shows what arrived) and the error is returned; the caller must not retry by itself.
 * TGL_CHATS_ERR_RIGHTS: restricted chat or message, or target not writable. */
int tgl_chats_forward_messages(tgl_chats *s, tgl_peer from, const int *ids, size_t n, tgl_peer to);
/* Messages removed from the store by a delete (ours or an update), for the notification layer to cancel what it already
 * scheduled. channel_id = 0: message of the common box (users and basic groups share one id space). Bounded; the oldest are lost. */
typedef struct { int64_t channel_id; int msg_id; } tgl_deleted_event;
size_t tgl_chats_deleted_take(tgl_chats *s, tgl_deleted_event *out, size_t max);

/* ---- contacts ---- */
typedef struct {
    tgl_peer peer;                 /* always a user */
    const char *first_name, *last_name, *username, *phone;      /* "" if unknown; phone: digits only */
    tgl_user_status status; int was_online;
    int is_contact, is_mutual, is_bot, is_deleted, is_self;
    int64_t photo_id;              /* profile picture, 0 = none */
} tgl_user_view;

#define TGL_CHATS_MAX_CONTACTS  5000
unsigned tgl_chats_contacts_rev(const tgl_chats *s);       /* list, names or presence changed */
int tgl_chats_contacts_loaded(const tgl_chats *s);
/* Sorted by contact id; the UI sorts by name. The own account is not listed. */
size_t tgl_chats_contact_count(const tgl_chats *s);
int tgl_chats_contact_at(const tgl_chats *s, size_t i, tgl_user_view *out);
int tgl_chats_user_find(const tgl_chats *s, int64_t user_id, tgl_user_view *out);       /* any known user */
/* access_hash of a known user (needed by phone.requestCall). 1 = found, 0 = unknown or the hash is missing. The own account has none. */
int tgl_chats_user_access_hash(const tgl_chats *s, int64_t user_id, int64_t *hash);
int tgl_chats_load_contacts(tgl_chats *s);                                              /* [net] contacts.getContacts */
/* [net] users.getUsers(self) merged into the store: the own profile picture (tgl_chats_user_find with the own id) is known even
 * when no dialog mentions the own account. Call after connecting; failures are harmless. */
int tgl_chats_load_self(tgl_chats *s);
/* [net] contacts.importContacts with one entry. Number not on Telegram: TGL_OK and out->type = TGL_PEER_NONE. */
int tgl_chats_add_contact(tgl_chats *s, const char *phone, const char *first_name, const char *last_name, tgl_peer *out);
/* [net] contacts.addContact for a user already known to the store (add_phone_privacy_exception never set). */
int tgl_chats_add_known_contact(tgl_chats *s, int64_t user_id, const char *first_name, const char *last_name);
int tgl_chats_delete_contact(tgl_chats *s, int64_t user_id);                            /* [net] contacts.deleteContacts */
/* [net] contacts.resolveUsername ("@name", "name" or "t.me/name"). The peer (user, group or channel) becomes known to the
 * store, so it can be opened. Not found: TGL_OK and out->type = TGL_PEER_NONE. */
int tgl_chats_resolve_username(tgl_chats *s, const char *name, tgl_peer *out);
/* Title, can_write and so on for any known peer, also without a dialog row (unread and last are then empty). */
int tgl_chats_peer_info(const tgl_chats *s, tgl_peer p, tgl_dialog_view *out);

/* ---- photos (download itself: tgl_media.h) ---- */
/* Message i of the open chat (same index as tgl_chats_message_at). Picks the best size for showing the picture inside
 * box_w x box_h PIXELS (aspect fit; the small bubble size or the full screen one; never a side above 1280) and fills *ref for
 * tgl_media_request. *w, *h (optional) = pixels of the chosen size. TGL_ERR_ARG: no such message, no downloadable photo, or no
 * usable size. No network. Call again after the chat changed: the file reference inside ref may be renewed by the store. */
int tgl_chats_message_photo(const tgl_chats *s, size_t i, int box_w, int box_h, tgl_media_ref *ref, int *w, int *h);
/* Profile picture of a user, group or channel (small = 160 px class, big = full). TGL_ERR_ARG: no picture, unknown peer, or the
 * peer is only known as a "min" user/channel (no usable access hash): then try again after the store learned it. */
int tgl_chats_avatar_ref(const tgl_chats *s, tgl_peer p, int big, tgl_media_ref *ref);
/* Expands the stripped thumbnail of a message view into a complete JPEG (malloc'ed, caller frees). TGL_ERR_ARG if the view has none. */
int tgl_photo_thumb_jpeg(const tgl_message_view *v, uint8_t **jpeg, size_t *n);
/* [net] Used by tgl_media on FILE_REFERENCE_EXPIRED: fetches the message of ref again, stores the new file reference in the
 * store (so also in the snapshot) and updates *ref. TGL_ERR_ARG when the message or the photo / voice document is gone. */
int tgl_chats_photo_refresh(tgl_chats *s, tgl_media_ref *ref);


/* ---- voice messages (recording, playing and the OGG/Opus code: tgl_voice.h; downloading: tgl_media.h) ----
 * Download: tgl_chats_message_voice fills a tgl_media_ref for tgl_media_request; the result is a complete OGG/Opus file in a
 * buffer the caller owns (free it). The core never writes it to disk. */
/* Message i of the open chat (same index as tgl_chats_message_at). TGL_ERR_ARG: not a downloadable voice message. No network. */
int tgl_chats_message_voice(const tgl_chats *s, size_t i, tgl_media_ref *ref);
/* ---- videos and round videos (downloading: tgl_media.h; the file is checked with tgl_mp4.h) ----
 * Message i of the open chat (same index as tgl_chats_message_at). TGL_ERR_ARG: not a downloadable video. No network. */
int tgl_chats_message_video(const tgl_chats *s, size_t i, tgl_media_ref *ref);
/* Same for the real thumbnail of the video (a JPEG of at most 400 px): TGL_ERR_ARG when the document has none. */
int tgl_chats_message_video_thumb(const tgl_chats *s, size_t i, tgl_media_ref *ref);
/* The device whose decoder plays videos. With it set, a video message that carries smaller alternative versions of itself
 * (alt_documents) is downloaded as one the device can surely play when the original is not; video_w / _h / _size then describe that
 * version (the thumbnail stays the original's). Set it before messages are parsed. */
void tgl_chats_set_video_device(tgl_chats *s, tgl_vdev dev);
/* ---- photos sent as files ----
 * Message i of the open chat. TGL_ERR_ARG: not a downloadable image document / no real thumbnail. No network. The file is the
 * user's original: it may be tens of megapixels, so it is decoded downsampled and only after tgl_image_decode_ok. */
int tgl_chats_message_image(const tgl_chats *s, size_t i, tgl_media_ref *ref);
int tgl_chats_message_image_thumb(const tgl_chats *s, size_t i, tgl_media_ref *ref);
/* The file of message i as it is (tgl_media_request_file). TGL_ERR_ARG: the message has none (has_file = 0). No network. */
int tgl_chats_message_file(const tgl_chats *s, size_t i, tgl_media_ref *ref);
int tgl_image_thumb_jpeg(const tgl_message_view *v, uint8_t **jpeg, size_t *n);
/* The inline stripped thumbnail of a video message as a complete JPEG (*jpeg malloc'ed, caller frees). TGL_ERR_ARG without one. */
int tgl_video_thumb_jpeg(const tgl_message_view *v, uint8_t **jpeg, size_t *n);
/* ---- stickers (downloading: tgl_media.h; decoding the WebP: tgl_webp.h) ----
 * Message i of the open chat. TGL_ERR_ARG: not a downloadable static WebP sticker / no real thumbnail. No network. */
int tgl_chats_message_sticker(const tgl_chats *s, size_t i, tgl_media_ref *ref);
int tgl_chats_message_sticker_thumb(const tgl_chats *s, size_t i, tgl_media_ref *ref);
/* The inline stripped thumbnail of a sticker as a complete JPEG (*jpeg malloc'ed, caller frees). TGL_ERR_ARG without one. */
int tgl_sticker_thumb_jpeg(const tgl_message_view *v, uint8_t **jpeg, size_t *n);

/* The sticker of message i of the open chat, with the set it names. TGL_ERR_ARG: not a sticker message with a document. */
int tgl_chats_message_sticker_doc(const tgl_chats *s, size_t i, tgl_sticker_doc *out);
/* A PENDING sticker message in the OPEN chat (messages.sendMedia, inputMediaDocument); returns its local_id or a negative code
 * (TGL_CHATS_ERR_RIGHTS: stickers not allowed here). Then exactly like a text message: tgl_chats_send_set_reply, _perform, _discard;
 * the same random_id on every try. An expired file reference is renewed through the sticker library and tried once more.
 * A pending sticker lives in memory only: the snapshot does not keep it (no format change), so after a restart it is gone. */
int64_t tgl_chats_send_sticker_begin(tgl_chats *s, const tgl_sticker_doc *doc);

/* [net] "Listened": messages.readMessageContents (channels.readMessageContents in channels and supergroups) for the voice
 * message msg_id of chat p, only if it is an incoming message still marked unread (otherwise TGL_OK without a request). The
 * flag is cleared in the store (and so in the snapshot) once the server confirmed; other devices' listening arrives as an update.
 * TGL_ERR_ARG: the message is not in the store or not a voice message. */
int tgl_chats_voice_listened(tgl_chats *s, tgl_peer p, int msg_id);

/* ---- disappearing media (received) ----
 * The store never holds a reference to the content. tgl_chats_secret_fetch [net] reads the message again (getMessages) and fills a
 * reference with ref->secret set (the loader keeps it in memory only and wipes its buffers). TGL_ERR_ARG: not an incoming
 * disappearing message of the store, already shown, or gone (info->expired = 1). Fetching does not tell the sender anything.
 * tgl_chats_secret_shown: call when the content is REALLY on screen (or audible). No network: from now on the message is expired
 * here, and only its ids are kept in secure storage ("secret.seen") until messages/channels.readMessageContents went through;
 * tgl_chats_sync sends it (tgl_chats_needs_sync is true meanwhile), also after a restart. TGL_ERR_ARG: unknown chat.
 * tgl_chats_secret_forget: logout and reset. */
#define TGL_TTL_ONCE 0x7FFFFFFF
typedef struct { int kind /* tgl_msg_kind */, ttl, expired, duration, w, h; } tgl_secret_info;
int tgl_chats_secret_fetch(tgl_chats *s, tgl_peer p, int msg_id, tgl_media_ref *ref, tgl_secret_info *info);
int tgl_chats_secret_shown(tgl_chats *s, tgl_peer p, int msg_id);
void tgl_chats_secret_forget(tgl_chats *s);

/* Sending. 1) Record with tgl_voice_enc_* and call tgl_chats_send_voice_begin: the file is COPIED into a pending message of the
 * OPEN chat (memory only) and the call returns its local_id (> 0), or a negative code (TGL_ERR_ARG: no open chat, not writable,
 * not a valid OGG/Opus file as written by tgl_voice, over TGL_VOICE_MAX_FILE; TGL_ERR_MEM: too many pending). The caller keeps
 * ownership of its own buffer. duration_ms 0 = taken from the file; wave = packed waveform (TGL_VOICE_WAVE_BYTES bytes) or NULL.
 * The random_id is chosen here, BEFORE anything is sent, and reused by every retry: a lost answer can never duplicate the message.
 * 2) Send it with tgl_chats_send_perform (all steps, blocking) or tgl_chats_send_step (one network action at a time, so the UI
 * can show progress and cancel between steps; both work for text messages too). Upload: 32 KB parts with upload.saveFilePart
 * (saveBigFilePart above 10 MB), always on the HOME connection; then messages.sendMedia (inputMediaUploadedDocument audio/ogg,
 * voice attribute, duration, waveform). Any error leaves the message FAILED and keeps the parts already uploaded: calling
 * again resumes (an upload older than 15 minutes, or one the server forgot, starts again with a new file id; the random_id never
 * changes). 3) tgl_chats_send_discard cancels at any time (between steps; tgl_client_interrupt aborts a step in progress, which
 * then fails with TGL_ERR_INTERRUPTED). A message discarded after sendMedia was sent may still arrive from the server.
 * The snapshot keeps unsent voice messages (sealed, up to 1 MB of audio in total; beyond that they come back FAILED without
 * audio and can only be discarded). */
int64_t tgl_chats_send_voice_begin(tgl_chats *s, const uint8_t *ogg, size_t len, int duration_ms, const uint8_t *wave);
/* Photos use the very same pipeline (pending message, random_id fixed before sending and reused by every retry, steps, progress,
 * discard, resume): tgl_chats_send_photo_begin copies a JPEG into a pending message of the OPEN chat and returns its local_id
 * (> 0) or a negative code. The JPEG is first passed through tgl_jpeg_sanitize, so APPn / COM segments (EXIF, GPS, XMP, ICC) never
 * reach the wire or the snapshot even if the caller forgot; what is sent is the sanitized copy. Errors: TGL_ERR_ARG (no open chat,
 * not writable, not an acceptable JPEG, over TGL_PHOTO_MAX_FILE), TGL_CHATS_ERR_DIMENSIONS, TGL_CHATS_ERR_CAPTION, TGL_ERR_MEM.
 * caption: UTF-8, may be NULL or empty; trimmed like a text message. The upload is saveFilePart parts and then messages.sendMedia
 * with inputMediaUploadedPhoto (flags only; no stickers, no TTL). The server's answer is an ordinary updates object: the sent
 * message turns into a normal photo message (photo reference, sizes, caption) and keeps its local_id. Server refusals such as
 * PHOTO_INVALID_DIMENSIONS, IMAGE_PROCESS_FAILED, CHAT_SEND_MEDIA_FORBIDDEN, CHAT_SEND_PHOTOS_FORBIDDEN, MEDIA_CAPTION_TOO_LONG
 * leave the message FAILED (TGL_ERR_RPC, text in tgl_client_last_rpc_error): retry or discard.
 * Snapshot: the JPEG of an unsent photo is kept sealed up to TGL_SNAP_PHOTO_BUDGET bytes in total (first come first served);
 * beyond that the message comes back FAILED without picture (photo_pending = 1, no data: it can only be discarded), never
 * partially. */
#define TGL_PHOTO_MAX_FILE  (10 << 20)           /* Telegram's limit for a photo; the app sends about 200 to 400 KB */
#define TGL_SNAP_PHOTO_BUDGET (1 << 20)   /* with the 1 MB of voice audio and the rest, a snapshot stays far under TGL_CACHE_MAX_BYTES */
int64_t tgl_chats_send_photo_begin(tgl_chats *s, const uint8_t *jpeg, size_t len, const char *caption);
/* The JPEG of pending photo local_id (valid until the next call into the store; do not free). 1 if there is one, 0 if local_id is
 * not a pending photo or its picture was lost (snapshot beyond the budget). The UI uses it to show a photo restored after a restart. */
int tgl_chats_send_photo_data(const tgl_chats *s, int64_t local_id, const uint8_t **jpeg, size_t *len);
/* [net] ONE network action of the send: returns 1 when the message was sent, 0 when more steps are needed (call again), or a
 * negative code (the message is FAILED; same errors as tgl_chats_send_perform). */
int tgl_chats_send_step(tgl_chats *s, int64_t local_id);
/* Bytes uploaded so far / file size for a pending voice or photo message; 1 if local_id is one, else 0. total is also valid while
 * the final sendMedia is in flight (sent == total then). No network. */
int tgl_chats_send_progress(const tgl_chats *s, int64_t local_id, size_t *sent, size_t *total);

/* ---- sending videos and round video messages ----
 * The video is an MP4 file the app has produced (tgl_mp4_scrub_file applied). It is read from disk part by part, never whole.
 * The call TAKES OWNERSHIP of the file: it is deleted when the message is sent or discarded, with the store, and at once when the
 * call fails. Then exactly like a photo (same random_id on every retry, _step, _progress, _discard; _photo_data gives the
 * thumbnail); a pending video is NOT in the snapshot, its temporary file does not outlive the run. */
#define TGL_VIDEO_MAX_FILE  (100u << 20)          /* what this app sends at most */
#define TGL_VIDEO_MAX_THUMB (60 << 10)            /* one upload part */
#define TGL_ROUND_MAX_MS    60000
#define TGL_ROUND_MAX_SIDE  640
#define TGL_CHATS_ERR_TOO_BIG (-53)
typedef struct {
    const char *path;
    const uint8_t *thumb; size_t thumb_len;       /* JPEG, at most 320 px; copied */
    const char *caption;                          /* may be NULL; ignored for a round video */
    int w, h, duration_ms, round, has_audio;
} tgl_video_out;
/* local_id (> 0) or a negative code: TGL_ERR_ARG, TGL_ERR_MEM, TGL_CHATS_ERR_RIGHTS, _CAPTION, _TOO_BIG. */
int64_t tgl_chats_send_video_begin(tgl_chats *s, const tgl_video_out *v);
/* What became of a message we sent: 1 delivered (*peer and *id are where), 0 still pending or failed, -1 unknown (discarded, or
 * long ago: the last SENT_RING are remembered). The app keeps the file of a video until then and puts it in its cache. */
int tgl_chats_sent_id(const tgl_chats *s, int64_t local_id, tgl_peer *peer, int *id);
/* 1 when local_id is a pending upload read from a file (a video): the app lets other messages go first. */
int tgl_chats_send_is_file(const tgl_chats *s, int64_t local_id);

/* ---- sending files ----
 * Any file, sent as a document exactly as it is (the app removes metadata before, when asked to). Same rules as a video: the call
 * TAKES OWNERSHIP of the file (deleted when sent, discarded or refused), it is read part by part, and a pending file is not in the
 * snapshot. Unlike the other send_begin calls the chat need not be open (peer.type TGL_PEER_NONE = the open one). */
#define TGL_FILE_MAX (500u << 20)
typedef struct {
    tgl_peer peer;
    const char *path;
    const char *name;                             /* cleaned here: no path, no control characters */
    const char *mime;                             /* may be NULL or "": taken from the name's ending */
    const char *caption;                          /* may be NULL */
    const uint8_t *thumb; size_t thumb_len;       /* optional JPEG of a picture, at most TGL_VIDEO_MAX_THUMB; copied */
    int w, h;                                     /* pixels of a picture, 0 = not one */
} tgl_file_out;
/* local_id (> 0) or a negative code: TGL_ERR_ARG, TGL_ERR_MEM, TGL_CHATS_ERR_RIGHTS, _CAPTION, _TOO_BIG. */
int64_t tgl_chats_send_file_begin(tgl_chats *s, const tgl_file_out *f);

/* ---- sending albums ----
 * Photos and videos (up to TGL_ALBUM_MAX) that arrive as one group. Each is made with send_photo_begin / send_video_begin (the
 * caption goes on the first), then joined with tgl_chats_send_set_album and the same album number (> 0, any value of the
 * caller's). They are sent by the usual steps, one item after the other: an item's steps upload it (messages.uploadMedia) without
 * sending; when all are uploaded, the step that finds it so sends them together (messages.sendMultiMedia) and returns 1. A step of
 * an uploaded item whose companions are not returns TGL_CHATS_ALBUM_WAIT: nothing to do until another item is stepped. A failed
 * item holds the album: retry it (tgl_chats_send_album_retry, then step it) or leave it out (tgl_chats_send_album_discard).
 * Albums are not in the snapshot: after a restart nothing of an unsent one is sent. */
#define TGL_ALBUM_MAX 10
#define TGL_CHATS_ALBUM_WAIT 2
int tgl_chats_send_set_album(tgl_chats *s, int64_t local_id, int64_t album);
int64_t tgl_chats_send_album_of(const tgl_chats *s, int64_t local_id);      /* 0: not in an album */
int tgl_chats_send_album_retry(tgl_chats *s, int64_t local_id);
/* Removes a pending item (like tgl_chats_send_discard, which callers use for everything else). > 0: step this item now, it can
 * carry the rest; 0: nothing to do; < 0: error. A lone survivor becomes an ordinary message. */
int64_t tgl_chats_send_album_discard(tgl_chats *s, int64_t local_id);

/* ---- profiles ---- */
typedef struct {
    int loaded;                    /* a getFull answer arrived in this run (nothing of this is cached on disk) */
    const char *about;             /* bio / description; "" when empty, hidden by privacy or not loaded */
    int common_chats;              /* users: groups in common, -1 unknown */
    int members, online;           /* groups and channels: 0 = unknown / hidden */
    const char *invite_link;       /* "" unless the server sent a (non revoked) primary link */
    int blocked;
    int photo_total;               /* pictures on the server, -1 unknown; photo_count of them are listed */
    int photo_count;
} tgl_profile_view;
/* [net] users.getFullUser / messages.getFullChat / channels.getFullChannel. Also refreshes the mute setting, the picture and the
 * counters of the peer. A failure (private channel, restricted, offline) leaves what is known. Never marks anything as read. */
int tgl_chats_load_profile(tgl_chats *s, tgl_peer p);
/* 1 if the peer is known; the fields above as far as they were loaded. Strings valid until the next call. */
int tgl_chats_profile_view(const tgl_chats *s, tgl_peer p, tgl_profile_view *out);
/* [net] Profile pictures, newest first, 20 per page (photos.getUserPhotos, public ones only). more = 0: the first page
 * (replaces the list); more = 1: the next one. Groups and channels have at most the one picture of the full chat (load the
 * profile first). The list belongs to ONE peer (the last asked); another peer replaces it. */
int tgl_chats_load_profile_photos(tgl_chats *s, tgl_peer p, int more);
/* Number of pictures listed for p (0 when the list belongs to another peer); *total = server count or -1. */
size_t tgl_chats_profile_photo_count(const tgl_chats *s, tgl_peer p, int *total);
/* id and pixel size of the largest version of picture i (0 = newest); 1 if it exists. */
int tgl_chats_profile_photo_at(const tgl_chats *s, tgl_peer p, size_t i, int64_t *photo_id, int *w, int *h);
/* Reference for downloading picture photo_id of the list of p at a size fitting box_w x box_h (like tgl_chats_message_photo). The
 * reference cannot be renewed by the loader: after FILE_REFERENCE_EXPIRED load the list again. TGL_ERR_ARG: not listed. */
int tgl_chats_profile_photo_ref(const tgl_chats *s, tgl_peer p, int64_t photo_id, int box_w, int box_h, tgl_media_ref *ref, int *w, int *h);
/* [net] account.updateNotifySettings for one chat: seconds > 0 mutes for that long, 0 unmutes, -1 mutes forever. On success the
 * store changes at once (dialog rows, openInfo) and other devices learn it from the server. */
int tgl_chats_set_mute(tgl_chats *s, tgl_peer p, int seconds);

/* ---- snapshot ---- */
#define TGL_CACHE_MAX_DIALOGS   100
#define TGL_CACHE_MAX_CHATS     30       /* most recently opened chats, also remembered in memory */
#define TGL_CACHE_MAX_MESSAGES  50       /* newest messages of each */
#define TGL_CACHE_MAX_BYTES     (4 << 20)
/* Changes whenever the snapshot would differ in a way worth saving: also when a photo of a message or a profile picture id
 * arrives or changes, or a file reference is renewed. Downloaded picture BYTES are not part of the snapshot (the app may cache them
 * itself, encrypted, keyed by photo id). The snapshot format version is 11 (adds photos sent as files and the
 * alternative version of a video; 10 added replies; 5 added unsent photos: JPEG, size; 4 added voice messages: document reference, waveform, listened flag, unsent voice audio); versions 1 to 10 are still
 * imported (without what they lack). */
unsigned tgl_chats_cache_rev(const tgl_chats *s);
/* Plaintext snapshot: needed peers, dialogs, contacts, remembered chats, pending and failed messages with their random_id.
 * Bound to the user id and to the test/production environment. Wipe and free(*out) after use. TGL_ERR_ARG: not logged in. */
int tgl_chats_export(const tgl_chats *s, uint8_t **out, size_t *n);
/* Only into an empty store. Everything imported is stale; unsent messages come back as FAILED. Wrong user, environment or
 * version, or any malformed byte: error and the store stays empty. The input is hostile until proven otherwise. */
int tgl_chats_import(tgl_chats *s, const uint8_t *p, size_t n);

/* ---- call log (the Calls tab) ----
 * messages.search over all chats with the phone-call filter. Newest first, memory only. missed = incoming and not answered (missed or busy). */
typedef struct { int msg_id, date, duration; int64_t user_id; int outgoing, missed; } tgl_call_view;
int tgl_chats_calls_load(tgl_chats *s, int more);                 /* [net] more = 0: the newest page replaces the list; 1: the next older page */
size_t tgl_chats_calls_count(const tgl_chats *s);
int tgl_chats_calls_loaded(const tgl_chats *s);
int tgl_chats_calls_complete(const tgl_chats *s);
int tgl_chats_call_at(const tgl_chats *s, size_t i, tgl_call_view *out);
int tgl_chats_calls_delete(tgl_chats *s, const int *ids, size_t n);   /* [net] messages.deleteMessages (for us), and out of the list */
/* ---- shared media ----
 * Everything of one kind exchanged in ONE chat (messages.search), newest first, in lists of their own: loading them never touches
 * the open chat, its history, its unread state or the snapshot. One chat at a time: asking for another drops the lists. At most
 * TGL_SHARED_MAX entries per list. New, edited and deleted messages announced by updates change the lists without a request.
 * Self-destructing media is never listed. */
typedef enum {
    TGL_SHARED_MEDIA,        /* photos and videos */
    TGL_SHARED_FILES,
    TGL_SHARED_VOICE,        /* voice and round video messages */
    TGL_SHARED_MUSIC,
    TGL_SHARED_LINKS,
    TGL_SHARED_CATS
} tgl_shared_cat;
#define TGL_SHARED_MAX 600
#define TGL_SHARED_BASE ((size_t)1 << 30)   /* message indexes from here up name an entry of a shared list */
typedef struct {
    int total;               /* how many the server has, -1 unknown */
    int loaded, complete;    /* a first page arrived; nothing older will be asked */
    size_t count;            /* entries listed */
} tgl_shared_state;
typedef struct {
    size_t index;            /* for tgl_chats_message_at and tgl_chats_message_{photo,voice,video,image}*; valid until the lists change */
    int64_t size;            /* files: bytes, 0 unknown */
    int duration;            /* seconds, 0 unknown */
    const char *name;        /* file name, music title or link title; may be "" */
    const char *info;        /* music performer or link address; may be "" */
} tgl_shared_item;           /* strings valid until the next call that changes the store */
/* [net] messages.getSearchCounters: the totals of every list. */
int tgl_chats_shared_counters(tgl_chats *s, tgl_peer p);
/* [net] The first page of list cat, or (more) the next older one. */
int tgl_chats_shared_load(tgl_chats *s, tgl_peer p, int cat, int more);
int tgl_chats_shared_state(const tgl_chats *s, tgl_peer p, int cat, tgl_shared_state *out);    /* 0: not the listed chat */
int tgl_chats_shared_at(const tgl_chats *s, tgl_peer p, int cat, size_t i, tgl_shared_item *out);
int tgl_chats_shared_index(const tgl_chats *s, tgl_peer p, int msg_id, size_t *index);       /* 0: not listed */
unsigned tgl_chats_shared_rev(const tgl_chats *s);
void tgl_chats_shared_close(tgl_chats *s, tgl_peer p);                      /* frees the lists if they are p's */


/* ---- secret chats (tgl_e2e.h, tgl_chats_e2e.inc) ----
 * Off until tgl_chats_e2e_enable: a store that never enables them ignores requests (another device may accept them).
 * Everything is kept in one sealed file at `path`, which the caller puts where neither a cache clean-up nor the system
 * deletes it (not Caches); its key is the client's blob "e2e.key". Functions marked [net] block; the others only touch the
 * memory and that file. Network work owed (sending, answering, catching up) is done by tgl_chats_sync / _e2e_sync. */
typedef enum {
    TGL_E2E_STORE_OFF = 0,     /* not enabled */
    TGL_E2E_STORE_WAITING,     /* enabled, not loaded yet (not signed in) */
    TGL_E2E_STORE_OK,
    TGL_E2E_STORE_UNREADABLE,  /* the file does not open: it is left alone until tgl_chats_e2e_reset */
    TGL_E2E_STORE_IO           /* cannot be read or written now; tried again */
} tgl_e2e_store_state;
int tgl_chats_e2e_enable(tgl_chats *s, const char *path);    /* TGL_OK also while WAITING or UNREADABLE: see the status */
tgl_e2e_store_state tgl_chats_e2e_status(const tgl_chats *s);
void tgl_chats_e2e_reset(tgl_chats *s);       /* only after the user agreed: deletes the file and starts empty */
void tgl_chats_e2e_wipe(tgl_chats *s);        /* logout: file, key and memory. Every logout path of a front end calls it */
size_t tgl_chats_e2e_count(const tgl_chats *s);
/* Views are valid until the next tgl_chats_* / tgl_client_* call. They point into the store, keys included: copy only
 * what is shown. */
const tgl_e2e_chat *tgl_chats_e2e_at(const tgl_chats *s, size_t i);
const tgl_e2e_chat *tgl_chats_e2e_find(const tgl_chats *s, int32_t chat_id);
unsigned tgl_chats_e2e_rev(const tgl_chats *s);
int tgl_chats_e2e_request(tgl_chats *s, int64_t user_id, int32_t *chat_id);         /* [net] a known user */
int tgl_chats_e2e_accept(tgl_chats *s, int32_t chat_id);                            /* [net] only when the user agrees */
/* Refuses, cancels, ends or removes a chat; the server is told by the next sync. */
int tgl_chats_e2e_discard(tgl_chats *s, int32_t chat_id, int delete_history);
/* Markers in utf8 become formatting, as in cloud chats. Saved to disk before it returns TGL_OK; sent by sync. If saving
 * fails the message stays in the chat, unsent, and goes out once the file can be written again. */
int tgl_chats_e2e_send(tgl_chats *s, int32_t chat_id, const char *utf8, int64_t reply_to_random_id, int64_t *random_id);
int tgl_chats_e2e_set_ttl(tgl_chats *s, int32_t chat_id, int32_t seconds);
int tgl_chats_e2e_delete(tgl_chats *s, int32_t chat_id, const int64_t *random_ids, size_t n);
int tgl_chats_e2e_flush(tgl_chats *s, int32_t chat_id);
int tgl_chats_e2e_read(tgl_chats *s, int32_t chat_id);        /* the chat is on screen: timers of received texts start */
void tgl_chats_e2e_tick(tgl_chats *s);                        /* wipes expired texts (no network) */
/* Seconds until the next text has to be wiped (0: now), -1: no timer runs. */
int64_t tgl_chats_e2e_next_expiry(const tgl_chats *s);
int64_t tgl_chats_e2e_now(const tgl_chats *s);     /* the clock the message dates and timers are in */
/* The chat that is on screen with the app in use, 0 none: its new messages are not announced. */
void tgl_chats_e2e_set_shown(tgl_chats *s, int32_t chat_id);
int tgl_chats_e2e_needs_sync(const tgl_chats *s);
int tgl_chats_e2e_sync(tgl_chats *s);                         /* [net] one round; network errors only */
void tgl_chats_e2e_stats(const tgl_chats *s, unsigned out[TGL_E2E_STAT_COUNT]);     /* numbers only */
/* Tests only. */
void tgl_chats_e2e_test_clock(tgl_chats *s, int64_t offset_seconds);
void tgl_chats_e2e_test_rekey(tgl_chats *s, int32_t chat_id);
void tgl_chats_e2e_test_no_send(tgl_chats *s, int on);
#endif
