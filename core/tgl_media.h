/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Photo downloads (message photos and profile pictures) on top of tgl_client: a bounded queue, one network action per step.
 *
 * Threading: everything here runs on the client thread, the same one that uses tgl_client and tgl_chats, EXCEPT
 * tgl_client_interrupt() (any thread), which also stops a media transfer within 1 s.
 * Nothing is written to disk and nothing is logged: the caller receives the bytes (a JPEG) in a malloc'ed buffer it owns.
 *
 * How the app drives it (client thread loop, together with sending and polling):
 *     id = tgl_media_request(m, &ref, prio);          // any time; ref comes from tgl_chats_message_photo / _avatar_ref
 *     ...
 *     while (tgl_media_next_ms(m) == 0) {             // work is due now
 *         int rc = tgl_media_step(m, &res);           // ONE network action, then returns (never a long download)
 *         if (rc == 1) deliver(res);                  // finished or failed request: res.data owned by the caller (free())
 *         else if (rc < 0) back_off(rc);              // connection-level problem, see below
 *         // between steps: tgl_chats_send_perform, tgl_client_poll, tgl_chats_sync, ... (a step never starves them: it is
 *         // bounded by the call timeout; give sending priority simply by calling it before the next step)
 *     }
 * tgl_media_next_ms is also the poll delay to use: it is 0 when a step has work, N > 0 while waiting for a FLOOD_WAIT, and
 * -1 when the queue is empty.
 *
 * What one step does (exactly one of): hand out a finished result (no network); connect or authorize the file's DC;
 * refresh a file reference; or download one chunk of at most 64 KB with upload.getFile. Chunks are requested with the
 * "precise" flag, offset and limit multiples of 1024, a chunk never crosses a 1 MB boundary, limit never above 64 KB. A short
 * chunk is the end of the file. The file must start like a JPEG (FFD8) and either have the announced size, or no size was
 * announced, or end like a JPEG (FFD9 after optional zero padding); anything else is TGL_MEDIA_ERR_BAD_DATA.
 * The sizes announced by the server are never used to allocate: the buffer grows chunk by chunk up to the hard limit
 * (4 MB for photos, 512 KB for avatars, 8 MB for voice messages; over it: TGL_MEDIA_ERR_TOO_BIG).
 *
 * Voice messages (TGL_MREF_VOICE) use the same machinery with upload.getFile on inputDocumentFileLocation (empty thumb_size). The
 * finished file is checked with tgl_voice_dec_open (every OGG page CRC, headers, packet sizes, duration limit) instead of the JPEG
 * test: anything that is not a complete, well formed OGG/Opus file is TGL_MEDIA_ERR_BAD_DATA, and the announced size must match
 * when it is known. res->data is the OGG file (malloc'ed, the caller frees; it is the user's speech: keep it in memory or in the
 * sealed cache only, never in clear on disk). A file reference that expired is refreshed like a photo's (tgl_chats_photo_refresh).
 *
 * Videos (TGL_MREF_VIDEO) and their real thumbnails (TGL_MREF_VIDEO_THUMB) use the same chunked upload.getFile on
 * inputDocumentFileLocation (thumb_size = the size type for a thumbnail, empty for the file). Limits: TGL_MEDIA_MAX_VIDEO
 * (TGL_MEDIA_MAX_ROUND for a round video, TGL_MEDIA_MAX_VTHUMB for a thumbnail), a bigger announced size is refused at once
 * with TGL_MEDIA_ERR_TOO_BIG and the buffer never grows past the limit. A video is only checked for being non-empty and having
 * the announced size: what is inside is judged by tgl_mp4_probe (tgl_mp4.h) BEFORE the file reaches a player. A thumbnail must
 * be a complete JPEG. Both are cancelled with tgl_media_cancel; progress with tgl_media_progress; the file reference is refreshed
 * like a voice message's. The video is the user's data: memory or the sealed cache only, never in clear on disk.
 *
 * Stickers (TGL_MREF_STICKER, TGL_MREF_STICKER_THUMB): the same machinery. A sticker must start like a WebP container (RIFF....WEBP), is
 * capped at TGL_MEDIA_MAX_STICKER (its thumbnail at TGL_MEDIA_MAX_STHUMB; a bigger announced size is refused at once), and must have the
 * announced size when one is known; a thumbnail may be a complete JPEG or a WebP. Whether the WebP is decodable and small enough is judged
 * by tgl_webp_decode before anything is drawn. Lottie and WebM stickers are never requested (only their thumbnail). Sealed cache or memory only.
 *
 * Other DCs. A file on another DC than the home one is fetched through a second connection (own auth key, kept in the
 * storage as "media.dc<N>" and removed together with the login on logout/reset), authorized with auth.exportAuthorization on
 * the home connection + auth.importAuthorization on the media one. FILE_MIGRATE_X is followed (at most twice per file). The
 * home login is never changed by anything that goes wrong on a media DC; only a 401 on the HOME connection logs out, as always.
 * The media connection is closed after TGL_MEDIA_IDLE_MS without work (checked by tgl_media_step and tgl_media_next_ms), by
 * tgl_media_close_connection(), and when the login is lost. Transfers survive a closed connection and resume at the
 * same offset (the bytes received so far are kept in memory).
 *
 * FILE_REFERENCE_EXPIRED / _INVALID: the message is fetched again (messages.getMessages / channels.getMessages) through the
 * tgl_chats store given to tgl_media_new, the new reference replaces the old one (also in the store and so in the snapshot)
 * and the file is retried, once per file; then TGL_MEDIA_ERR_EXPIRED. FLOOD_WAIT_X: no request at all before X seconds
 * (tgl_media_next_ms > 0); a file that hits a flood wait of more than 60 s fails with TGL_MEDIA_ERR_FLOOD. cdn_supported is
 * never set; upload.fileCdnRedirect fails the file with TGL_ERR_UNSUPPORTED.
 *
 * tgl_media_step return value:
 *   1   a request is finished: *res is filled (res->result TGL_OK or a TGL_MEDIA_ERR_* / TGL_ERR_* code). On success
 *       res->data is a malloc'ed buffer of res->len bytes owned by the caller; on failure data is NULL.
 *   0   progress or nothing to do (see tgl_media_next_ms).
 *   <0  a problem of the connection that is NOT the fault of one file: TGL_ERR_NET / TGL_ERR_TIMEOUT (offline: call again
 *       later, with a back-off; a file fails with TGL_MEDIA_ERR_NET after 3 failed attempts in a row, progress resets the
 *       count), TGL_ERR_INTERRUPTED (tgl_client_interrupt was called: do nothing until tgl_client_clear_interrupt), TGL_ERR_LOGGED_OUT
 *       (the home login is gone: every queued request fails with this code, the queue is empty afterwards).
 *
 * Suspend / background: call tgl_client_interrupt(c) (any thread) as for the home connection, then on the client thread
 * tgl_media_close_connection(m) (idempotent). Queued requests stay queued and resume after tgl_client_clear_interrupt.
 * tgl_media_cancel_all(m) drops them instead. Free the loader before the client (and before the tgl_chats store it uses). */
#ifndef TGL_MEDIA_H
#define TGL_MEDIA_H
#include "tgl_client.h"

struct tgl_chats;                 /* tgl_chats.h */

#define TGL_MEDIA_MAX_PHOTO     (4 << 20)       /* bytes of one message photo */
#define TGL_MEDIA_MAX_AVATAR    (512 << 10)
#define TGL_MEDIA_MAX_VOICE     (8 << 20)       /* bytes of one voice message (about 45 minutes at 24 kbit/s) */
#define TGL_MEDIA_MAX_VIDEO     (24 << 20)      /* bytes of one video: it is held in memory (a 3GS has 256 MB), so the limit is low */
#define TGL_MEDIA_MAX_ROUND     (12 << 20)      /* bytes of one round video message (a minute at 640x640 stays far under it) */
#define TGL_MEDIA_MAX_IMAGE     (20 << 20)      /* bytes of one photo sent as a file (the original, held in memory while shown) */
#define TGL_MEDIA_MAX_DOC       (500 << 20)     /* a file saved to disk (tgl_media_request_file): never held in memory */
#define TGL_MEDIA_MAX_VTHUMB    (256 << 10)     /* the real thumbnail of a video */
#define TGL_MEDIA_MAX_STICKER   (512 << 10)     /* a static WebP sticker (usually a few tens of KB; bigger is refused, never decoded) */
#define TGL_MEDIA_MAX_STHUMB    (128 << 10)     /* the real thumbnail of a sticker (WebP or JPEG, at most 400 px) */
#define TGL_MEDIA_CHUNK         (64 << 10)
#define TGL_MEDIA_MAX_QUEUE     32              /* distinct files waiting or running */
#define TGL_MEDIA_MAX_MERGED    4               /* requests merged onto one file */
#define TGL_MEDIA_IDLE_MS       20000
#define TGL_MEDIA_MAX_PIXELS    1280            /* no size above this is ever picked */
#define TGL_MEDIA_MAX_FILEREF   192

enum {
    TGL_MEDIA_ERR_TOO_BIG = -30,      /* over the hard limit, or announced size over it */
    TGL_MEDIA_ERR_QUEUE_FULL = -31,   /* tgl_media_request only */
    TGL_MEDIA_ERR_EXPIRED = -32,      /* file reference expired and the refresh did not help */
    TGL_MEDIA_ERR_FLOOD = -33,
    TGL_MEDIA_ERR_BAD_DATA = -34,     /* garbage, oversized chunk, wrong size, not a complete JPEG, empty file */
    TGL_MEDIA_ERR_REJECTED = -35,     /* the server refuses this file (invalid location, not found, ...); res->detail */
    TGL_MEDIA_ERR_AUTH = -36,         /* the file's DC could not be authorized */
    TGL_MEDIA_ERR_NET = -37,          /* gave up after 3 failed attempts */
    TGL_MEDIA_ERR_DISK = -38          /* the file cannot be created or written (disk full, ...) */
};

typedef enum { TGL_MREF_NONE = 0, TGL_MREF_PHOTO, TGL_MREF_AVATAR, TGL_MREF_VOICE, TGL_MREF_VIDEO /* a video or round video document */,
               TGL_MREF_VIDEO_THUMB /* the real thumbnail (JPEG) of a video document, thumb_type = its size */,
               TGL_MREF_STICKER /* a static WebP sticker document */,
               TGL_MREF_STICKER_THUMB /* the real thumbnail (WebP or JPEG) of a sticker document, thumb_type = its size */,
               TGL_MREF_IMAGE /* a photo sent as a file: the document itself */,
               TGL_MREF_SET_THUMB /* the icon of a sticker set (tgl_stickers_set_thumb_ref): id and access_hash of the set */,
               TGL_MREF_DOC /* any file of a message, written to disk as it arrives: tgl_media_request_file */ } tgl_mref_kind;

/* The type of a photo sent as a file. OTHER: image/... that iOS 6 cannot read (HEIC, AVIF, ...): never downloaded. */
typedef enum { TGL_IMAGE_NONE = 0, TGL_IMAGE_JPEG, TGL_IMAGE_PNG, TGL_IMAGE_GIF, TGL_IMAGE_WEBP, TGL_IMAGE_OTHER,
               TGL_IMAGE_HEIC /* read by tgl_heic */, TGL_IMAGE_TIFF, TGL_IMAGE_BMP } tgl_image_kind;   /* values are stored: only add at the end */
/* Largest file of that kind that is downloaded (a WebP must fit our decoder's limit). */
int tgl_image_max_bytes(int kind);
/* May a picture of these dimensions be handed to the decoder on a 256 MB device? Ask before decoding. A JPEG is read subsampled,
 * so it may be large (less when progressive: the decoder then holds the whole picture's coefficients); PNG and GIF are decoded at
 * full size first. */
int tgl_image_decode_ok(int kind, int w, int h, int progressive);

/* Everything needed to download one picture. Plain data: copy it freely; filled by tgl_chats_message_photo /
 * tgl_chats_avatar_ref, never by hand (it holds access hashes and a file reference: do not log or persist it). */
typedef struct {
    int kind;                                       /* tgl_mref_kind; VOICE = a voice message document (tgl_chats_message_voice): id,
                                                     * access_hash, file_ref, dc_id, size_hint and the msg_* fields are used */
    int dc_id;                                      /* DC of the file */
    int64_t id, access_hash;                        /* photo id (PHOTO and AVATAR) */
    uint8_t file_ref[TGL_MEDIA_MAX_FILEREF]; int file_ref_len;
    char thumb_type[8];                             /* PHOTO: size type such as "x" */
    int size_hint;                                  /* announced bytes, 0 = unknown */
    int big;                                        /* AVATAR: full size instead of the small one */
    int thumb_version;                              /* SET_THUMB */
    int round;                                      /* VIDEO: a round video message (lower size limit) */
    int peer_type; int64_t peer_id, peer_hash;      /* AVATAR: whose picture (tgl_peer_type values) */
    int secret;                                     /* disappearing media: never merged, buffers wiped before they are freed */
    int msg_peer_type; int64_t msg_peer_id; int msg_id;   /* PHOTO, VOICE, VIDEO, VIDEO_THUMB: the message, for the file reference refresh */
} tgl_media_ref;

typedef struct {
    int64_t id;                 /* the request id */
    int result;                 /* TGL_OK or an error code */
    uint8_t *data; size_t len;  /* TGL_OK only: malloc'ed, owned by the caller (wipe is not needed, it is a picture) */
    char detail[48];            /* REJECTED / RPC: the server's error text such as "LOCATION_INVALID"; never secret */
} tgl_media_result;

typedef struct tgl_media tgl_media;

/* chats may be NULL: file references then cannot be refreshed. The loader borrows c and chats. */
tgl_media *tgl_media_new(tgl_client *c, struct tgl_chats *chats);
void tgl_media_free(tgl_media *m);          /* closes the media connection, drops every transfer */

/* Queues a download. Returns a request id > 0, or TGL_ERR_ARG (bad ref) / TGL_MEDIA_ERR_QUEUE_FULL / TGL_ERR_MEM.
 * A second request for the same picture (same kind, photo id and size/peer) is merged onto the running transfer and gets its own id
 * and its own copy of the result; more than TGL_MEDIA_MAX_MERGED at once: TGL_MEDIA_ERR_QUEUE_FULL.
 * prio: higher goes first (suggestion: 0 = prefetch, 1 = on screen, 2 = full screen). Same priority: oldest first, preferring
 * the DC already connected. */
int64_t tgl_media_request(tgl_media *m, const tgl_media_ref *ref, int prio);
/* The same transfer for a file of any size up to TGL_MEDIA_MAX_DOC (ref->kind TGL_MREF_DOC): every chunk is written to `path` as it
 * arrives (the file is created or emptied now; an existing file keeps its attributes), memory holds one chunk. The result has
 * data == NULL and len = the size of the file, which is then complete and closed. A lost connection resumes where it stopped; a
 * failed or cancelled transfer removes the file. Never merged with another request. TGL_MEDIA_ERR_DISK when `path` cannot be
 * opened. */
int64_t tgl_media_request_file(tgl_media *m, const tgl_media_ref *ref, int prio, const char *path);
/* Changes the priority of a pending request (a picture scrolled into view); the transfer takes the highest of its requests. */
int tgl_media_prioritize(tgl_media *m, int64_t id, int prio);
/* Forgets a request, no result will be delivered for it; the transfer stops when no request wants it. 1 if it was pending. */
int tgl_media_cancel(tgl_media *m, int64_t id);
void tgl_media_cancel_all(tgl_media *m);
/* Bytes received so far and the announced total (0 = unknown). 1 if the request is pending. */
int tgl_media_progress(const tgl_media *m, int64_t id, size_t *got, size_t *total);
int tgl_media_pending(const tgl_media *m);             /* requests not yet delivered */

int tgl_media_step(tgl_media *m, tgl_media_result *res);
/* 0: a step has work now; N > 0: milliseconds to wait (FLOOD_WAIT); -1: nothing queued. Also closes an idle media connection. */
int tgl_media_next_ms(tgl_media *m);
void tgl_media_close_connection(tgl_media *m);
int tgl_media_connected(const tgl_media *m);            /* 1 while a media connection (other DC) is open */
void tgl_media_set_idle_ms(tgl_media *m, int ms);       /* tests: replaces TGL_MEDIA_IDLE_MS */

/* ---- pure helpers (no network, no state) ---- */
/* Expands a photoStrippedSize (inline thumbnail, "stripped" format) into a complete JPEG. *out is malloc'ed, caller frees.
 * TGL_ERR_PROTO if the input is not a stripped thumbnail. */
int tgl_photo_expand_stripped(const uint8_t *stripped, size_t n, uint8_t **out, size_t *out_n);

typedef struct { char type[4]; int w, h, bytes; } tgl_photo_size;
/* Index of the best size for showing the picture inside a box_w x box_h pixel box (aspect fit): the smallest size that is not
 * smaller than the box in at least one dimension, never one with a side above max_px (use TGL_MEDIA_MAX_PIXELS, or less); if
 * none is big enough, the largest allowed one. A bigger box gives a bigger size. -1 if there is no usable size. */
int tgl_photo_pick_size(const tgl_photo_size *sz, size_t n, int box_w, int box_h, int max_px);
#endif
