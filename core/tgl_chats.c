/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* In-memory chat store (see tgl_chats.h). C99, no logging, no persistence.
 *
 * Re-entrancy rule: tgl_chats_on_update may run INSIDE tgl_client_call issued by this file. Therefore no pointer or
 * index into peers/dialogs/history/pending survives a net call: everything is looked up again afterwards, and a page
 * received from the server is merged with the rule "what an update touched after the request started is newer".
 * s->seq is bumped by every applied update; entries carry the seq of their last update-made change (touch). */
#include "tgl_chats.h"
#include "tgl_chats_more.h"
#include "tgl_chats_int.h"
#include "tgl_chats_react.h"
#include "tgl_reactn.h"
#include "tgl_chats_bots.h"
#include "tgl_chats_poll.h"
#include "tgl_chats_thread_int.h"
#include "tgl_media.h"
#include "tgl_gifs.h"
#include "tgl_crypto.h"
#include "tgl_voice.h"
#include "tgl_jpeg.h"
#include "tgl_filename.h"
#include "tgl_outfile.h"
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

size_t tgl_client_copy_utf8(char *dst, size_t cap, const uint8_t *src, size_t n);   /* tgl_client.c (internal) */

#define END ((const char *)NULL)
#define PAGE            40
#define MAX_PEERS       20000
#define MAX_ITEMS       400        /* items taken from one server vector of dialogs/messages */
#define MAX_PEND        64
#define MAX_TOMB        256
#define MAX_TEXT_BYTES  (1 << 20)
#define MAX_FLOOD       3600
#define DIRTY_BATCH     20
#define CALL_TIMEOUT_MS 20000

enum { PTS_APPLY, PTS_OLD, PTS_GAP };

typedef struct { int pts, known, stale, gap, regap; } ptsbox;

#define PH_MAX_SIZES  8
#define PH_MAX_THUMB  384
#define PH_MAX_DIM    16384
typedef struct { char type[4]; int w, h, bytes; } phsize_t;
typedef struct {                          /* a message photo: what is needed to download it */
    int64_t id, hash;
    int dc, nsz, nref, nthumb;
    phsize_t sz[PH_MAX_SIZES];
    uint8_t ref[TGL_MEDIA_MAX_FILEREF];
    uint8_t thumb[PH_MAX_THUMB];          /* stripped thumbnail */
} photo_t;

#define VC_MAX_WAVE   128
typedef struct {                          /* a voice message document: what is needed to download and show it */
    int64_t id, hash;
    int dc, nref, size, duration, nwave;   /* size in bytes and duration in seconds as announced */
    uint8_t ref[TGL_MEDIA_MAX_FILEREF];
    uint8_t wave[VC_MAX_WAVE];             /* packed waveform exactly as sent (5 bits per bar) */
    /* Videos and round videos (a document too: the same struct keeps the file reference and is refreshed the same way). */
    int vw, vh;                            /* pixels announced by documentAttributeVideo, 0 = unknown */
    uint8_t vstream, vmime;                /* supports_streaming; mime class: 0 unknown, 1 video/mp4, 2 video/quicktime, 3 any other video type, 4 not video */
    char mime[64];                         /* the document's MIME type, "" none or too long; in memory only, not in the snapshot */
    char tthumb[4]; int ttw, tth, ttbytes; /* downloadable thumbnail size ("m", ...): type, pixels, bytes; tthumb[0] = 0: none */
    int nthumb; uint8_t thumb[PH_MAX_THUMB];   /* stripped thumbnail, like a photo's */
    /* Stickers (the same struct again: it carries file reference, size, thumbnails and is refreshed the same way). The alt emoji lives in
     * msg_t.media. vw / vh come from documentAttributeImageSize or Video. */
    uint8_t skind, smask;                  /* 0 other mime (thumbnail only), 1 static WebP (downloadable), 2 Lottie (.tgs), 3 video (WebM); mask sticker */
    int64_t sset_id, sset_hash;            /* the set as announced (inputStickerSetID); kept for a later sticker picker, never shown */
    char sset_name[48];                    /* short name when the server gave inputStickerSetShortName, else empty */
    /* Photos sent as files (the same struct once more: size, reference and thumbnails): tgl_image_kind, 0 = not an image. */
    uint8_t ikind;
    /* Videos: the alternative version to download instead of the original (aid = 0: none). Its own reference; the thumbnails above
     * stay the original's. */
    int64_t aid, ahash;
    int adc, anref, asize, aw, ah;
    uint8_t aref[TGL_MEDIA_MAX_FILEREF];
} voice_t;
#define STK_MAX_SET_NAME 47

typedef struct {
    int64_t id, hash;
    int64_t photo_id; int photo_dc;       /* profile picture, 0 = none */
    char *title;
    int members, read_in, read_out, mute_until, ban_until;
    ptsbox box;                      /* channels: own pts */
    char *first, *last, *uname, *phone;      /* users: separate names for the contact view; title is the display name */
    char *about, *invite;            /* full profile (users.getFullUser, getFullChat, getFullChannel); memory only, never in the snapshot */
    int common, online_cnt;          /* common chats (users, -1 unknown) and online members (0 unknown) from the full profile */
    int was_online;                  /* users: OFFLINE time, or the expiry of ONLINE */
    uint8_t type, status;
    unsigned contact:1, mutual:1;
    unsigned known:1, has_hash:1, min:1, self:1, deleted:1, bot:1, broadcast:1, verified:1, left:1, forbidden:1,
             hidden:1, creator:1, admin:1, admin_post:1, ban_send:1, def_ban:1, view_banned:1,
             mute_set:1,      /* mute_until comes from the chat's own settings (0 = explicitly not muted); else the class default */
             noforwards:1,    /* chat or channel with "restrict saving content": no forwarding, no copying */
             admin_del:1,     /* groups and channels: we may delete other people's messages (creator or delete_messages right) */
             has_full:1, blocked:1,
             ban_stk:1, def_ban_stk:1,      /* stickers (or all media) banned; not in the snapshot: relearned at the first sync */
             ban_gif:1, def_ban_gif:1,      /* the same for GIFs */
             ban_vid:1, def_ban_vid:1, ban_round:1, def_ban_round:1,   /* the same for sending videos and round videos */
             ban_doc:1, def_ban_doc:1,       /* sending documents; like stickers, not in the snapshot */
             mega:1, def_no_info:1, def_no_invite:1,   /* for tgl_groups.c; memory only */
             ban_poll:1, def_ban_poll:1,     /* sending polls; not in the snapshot */
             join_to_send:1;                 /* a group only members write in; not in the snapshot */
    uint32_t adm;                     /* TGL_ADM_*: our administrator rights (memory only, relearned with the chat) */
    int64_t migrated;                 /* basic group: the supergroup it became, 0 = none (memory only) */
    uint8_t pin_right, pin_all;       /* pinned messages: by admin right / allowed to every member; not in the snapshot */
} peer_t;

#define IS_VIDEO_KIND(k) ((k) == TGL_MSG_VIDEO || (k) == TGL_MSG_ROUND_VIDEO)
#define IS_STICKER_KIND(k) ((k) == TGL_MSG_STICKER)

typedef struct {
    int id, date, edited, edit_date;         /* edited: the label is shown (edit_date set and not edit_hide) */
    int reply_id;                            /* id of the message of the SAME chat this one replies to, 0 = not a reply */
    int64_t local_id, from_id;
    int64_t fwd_id; uint8_t fwd_type;         /* forward origin as a peer (fwd_type = tgl_peer_type, 0 = only a name); its title is looked up when shown */
    uint8_t out, kind, service, silent;       /* silent: sent without notification sound */
    uint8_t from_sched;                      /* it was a scheduled message (a reminder when in Saved Messages); memory only */
    uint8_t mentioned;                       /* we are mentioned; unread while media_unread (memory only) */
    uint8_t edit_hide, noforwards, has_ent, fwd, media_unread;   /* media_unread: voice not listened to yet; has_ent: entities that cannot be recreated by the server; fwd: forwarded */
    int32_t ttl; uint8_t expired;          /* disappearing media: seconds (TGL_TTL_ONCE = view once, 0 = not one) and gone. Never a ref. */
    unsigned touch;
    int64_t group;                           /* grouped_id: messages of one album share it, 0 = none */
    char *text, *media, *sarg, *fwd_name;    /* fwd_name: hidden-user name or the name sent with the header */
    photo_t *ph;                     /* TGL_MSG_PHOTO with a downloadable photo, else NULL */
    voice_t *vc;                     /* TGL_MSG_VOICE with a downloadable document, else NULL */
    tgl_fmt *fmt;                    /* formatting of `text`, NULL = none */
    tgl_react *rx;                   /* reactions, NULL = none */
    tgl_markup *mk;                  /* bot buttons or keyboard, NULL = none */
    tgl_poll *pl;                    /* TGL_MSG_POLL, NULL when the server sent no usable one */
    int top;                         /* the thread its reply header puts it in (tgl_thread_top), 0 = none; memory only */
    tgl_replies *th;                 /* comments / replies counter, NULL = none */
} msg_t;

typedef struct {
    int pidx;
    int has_last; msg_t last;
    int mentions;                              /* unread mentions of us */
    int rx_unread, rx_check, rx_since;         /* reactions to our messages (tgl_chats_reactn.inc), memory only */
    int unread, unread_mark, pinned, pin_order, dirty;
    /* archived: the chat lives in folder 1. Archived rows sort AFTER every main row (dl_cmp), so the main list is the prefix of the
     * array and the archive the rest: no second array to keep in step. unconfirmed: the row was created from a live message, its
     * folder and mute state are unknown until a dialog page or getPeerDialogs answers. held: id of a message whose notification
     * waits for that answer (see notify_live). */
    int archived, unconfirmed, held;
    unsigned touch;
} dlg_t;

#define UP_PART       (32 << 10)           /* upload part size: a divisor of 512 KB, multiple of 1 KB */
#define UP_BIG        (10 << 20)           /* above this saveBigFilePart is required */
#define UP_TTL_MS     (15 * 60 * 1000)     /* parts older than this are assumed forgotten by the server */
#define UP_FILE_PART  (64 << 10)           /* videos are read from their file in bigger parts: fewer round trips */
#define UP_HUGE       (200u << 20)         /* files above this use double parts */
#define SNAP_VOICE_BUDGET (1 << 20)        /* unsent voice audio kept in one snapshot */
#define SNAP_PHOTO_BUDGET TGL_SNAP_PHOTO_BUDGET   /* unsent photo JPEGs kept in one snapshot (separate from the voice budget) */
enum { UP_VOICE = 0, UP_PHOTO = 1, UP_VIDEO = 2, UP_FILE = 3 };
typedef struct {                          /* an unsent voice message or photo: the file lives in memory only (and sealed in the snapshot) */
    uint8_t kind;                         /* UP_*: the upload is the same, only sendMedia differs */
    uint8_t *data; size_t len;            /* len is the size of the file for a video too (data is then NULL) */
    /* video: the file stays on disk and is read part by part (a whole video does not fit the memory of the old devices) */
    FILE *f; char *path;                  /* owned: the file is deleted together with the pending message */
    uint8_t *thumb; size_t thumb_len;     /* JPEG, uploaded as a file of its own before the parts */
    int64_t thumb_id; int thumb_sent;
    uint8_t round, has_audio;
    uint8_t ready;                        /* album item: uploadMedia done, the server holds it as mid / mhash / mref */
    int64_t mid, mhash; uint8_t *mref; int mreflen;
    int32_t ttl;                          /* view once / timed (TGL_TTL_ONCE or seconds), 0 = ordinary; kept in the snapshot */
    char *name; char mime[64];            /* UP_FILE: the cleaned file name and type that go on the wire */
    int duration_ms;                      /* voice */
    int w, h;                             /* photo: pixels of the (already sanitized) JPEG */
    uint8_t wave[TGL_VOICE_WAVE_BYTES];   /* voice */
    int64_t file_id;                      /* 0 = nothing uploaded yet */
    int nparts, next_part, big;
    int64_t stamp;                        /* tgl_client_now_ms() when the upload started */
} vup_t;

typedef struct { tgl_gif_doc d; int64_t query_id; char result_id[65]; } gifp_t;   /* a pending GIF */

typedef struct {
    int64_t local_id, random_id;
    tgl_peer key;
    char *text;
    tgl_fmt *fmt;                         /* formatting of `text` as it will be sent */
    int state, date, hint, dup, done;
    int64_t album;                        /* items of one album share it (0 = not in an album); not in the snapshot */
    uint8_t silent;                       /* send without sound; not in the snapshot */
    int reply_id;                         /* message of the same chat this one answers (0 = none): kept in the snapshot, sent with every retry */
    int thread;                           /* root of the thread it was written in (0 = none): kept like reply_id */
    vup_t *vu;                            /* voice message (text is empty) or photo (text is the caption) */
    tgl_sticker_doc *stk;                 /* sticker (text is empty, vu is NULL); memory only */
    voice_t *stkv;                        /* the same document as a message holds it, for the pending bubble */
    gifp_t *gif;                          /* a GIF of the saved list or the search (tgl_chats_gifs.inc); memory only */
} pend_t;

typedef struct { int type; int64_t cid; int id; unsigned seq; } tomb_t;

#define SENT_RING 32                        /* the last delivered messages: local id -> message id (tgl_chats_sent_id); memory only */
typedef struct { int64_t local_id; tgl_peer key; int id; } sent_t;

/* Preview of a replied-to message that is in no cache we hold (fetched with getMessages). Memory only, never in the snapshot. */
#define SEC_MAX 128
typedef struct { int64_t chan, hash; int id; uint8_t sent; } seen1_t;
#define RP_MAX 96
#define RP_BATCH 40                         /* ids asked in one call */
#define RP_MIN_GAP_MS 1500                  /* rate limit between two fetches; a failed fetch waits RP_BACKOFF_MS */
#define RP_BACKOFF_MS 15000
#define RP_TEXT_MAX 240                     /* bytes of text kept: the UI shows one line */
typedef struct { tgl_peer key; int id; int state; uint8_t kind, expired; int32_t ttl; int64_t from_id; char *text, *media; } rp_t;

typedef struct { tgl_peer key; msg_t *m; size_t n; int complete; unsigned stamp; } rchat_t;     /* remembered chat */

#define NQ_SEEN 64
typedef struct { int type, msg; int64_t id; } seen_t;

typedef struct { int msg_id, date, duration; int64_t user_id; uint8_t out, missed; } calllog_t;

/* Shared media (see tgl_chats.h): lists of ONE peer, newest first, apart from the history. Memory only, never in the snapshot. */
typedef struct { msg_t m; int64_t size; int duration; char *name, *info; } sh_t;
typedef struct { sh_t *e; size_t n, cap; int total, offset_id; uint8_t loaded, complete; } shlist_t;

typedef struct { tgl_peer peer; msg_t m; } tgl_hit_t;

struct tgl_chats {
    tgl_client *c;
    tgl_more more;                           /* tgl_chats_more.h */
    tgl_hit_t hit[TGL_CHATS_MAX_HITS];       /* search results */
    tgl_sticker_hooks stk;                   /* the sticker library, when there is one */
    tgl_gif_hooks gifs;                      /* saved GIFs and search, likewise */
    tgl_react_state react;                   /* tgl_chats_react.c */
    struct { tgl_rn_settings set; tgl_rn_ring ring; int floor, pending, off; } rn;   /* tgl_chats_reactn.inc */
    tgl_sched_state sched;                   /* tgl_sched.c */
    int next_silent;
    tgl_bots_state bots;                     /* tgl_chats_bots.c */
    tgl_poll_state polls;                    /* tgl_chats_poll.c */
    char *copied; tgl_fmt *copied_fmt;       /* the last formatted text the user copied: pasting it keeps the formatting */
    tgl_seen_limits seen_cfg;                /* help.getAppConfig for tgl_seen.c; memory only */
    calllog_t *cl; size_t cln, clcap; int cl_loaded, cl_complete;     /* the call log (Calls tab): newest first, memory only */
    int timeout_ms;
    int vdev;                                /* tgl_vdev for picking a video version, -1 = none */
    size_t up_big;                           /* files above this are uploaded with saveBigFilePart (tests lower it) */
    struct e2e_ctx *e2e;                     /* secret chats (tgl_chats_e2e.inc), NULL: not enabled */
    peer_t *peers; size_t np, capp;
    uint32_t *ht; size_t hcap;
    int64_t self_id;

    dlg_t *dl; size_t nd, capd;
    ptsbox common;
    int stale_dialogs, dialogs_loaded, dialogs_complete;
    int has_off, off_date, off_id; tgl_peer off_peer;
    /* The archive (folder 1) is paged exactly like the main list; af_* is the summary of the dialogFolder row of the main list
     * (used while the archive is not completely loaded). */
    int a_stale, a_loaded, a_complete, a_fresh;
    int a_has_off, a_off_date, a_off_id; tgl_peer a_off_peer;
    int af_present, af_unread, af_chats;
    unsigned seq, drev, mrev;
    int64_t flood_until;

    tgl_peer open;
    /* comments and reply threads (tgl_chats_thread.inc): thr the open one; thf the last found root; thmap which post a found
     * thread belongs to; thrid the thread of requests that may be retried */
    struct { uint8_t on, gone; tgl_thread t; int read_out, read_tried; msg_t root; int64_t next_poll_ms; } thr;
    struct { tgl_peer group; int read_out; msg_t m; } thf;
#define THR_MAP 16
    struct { tgl_peer group, post_peer; int root, post_id; } thmap[THR_MAP]; unsigned thmap_at;
#define THR_RID 8
    struct { int64_t rid; int top; } thrid[THR_RID]; unsigned thrid_at;
    msg_t *h; size_t hn, caph;
    int hist_loaded, hist_complete, hist_stale, hist_fetch;     /* hist_fetch: the first page is on its way */

    pend_t *pd; size_t npd, cappd;
    sent_t sent[SENT_RING]; unsigned nsent;
    int64_t next_local;
    rp_t rp[RP_MAX]; size_t rp_n, rp_head; int64_t rp_next_ms;
    tomb_t tomb[MAX_TOMB]; size_t tomb_n, tomb_head;

    rchat_t rc[TGL_CACHE_MAX_CHATS]; size_t nrc; unsigned rc_stamp;
    unsigned crev, ctrev;                    /* cache_rev (snapshot worth saving), contacts_rev */
    int contacts_loaded, ct_dirty, dialogs_fresh, imported;
    size_t *ct, nct;                         /* contact peer indexes sorted by user id (lazy) */

    /* notification events (see tgl_chats.h). Texts live here only until taken. */
    tgl_notify_event nq[TGL_NOTIFY_QUEUE]; size_t nq_n; int nq_dropped;
    seen_t seen[NQ_SEEN]; size_t seen_n, seen_head;      /* ring of notified (peer, id): ids only, no text */
    unsigned nstat[TGL_NSTAT_COUNT];         /* counters of what the notification rules decided; drained by the UI (diagnostics) */
    int def_mute[3];                         /* default mute_until for users, groups, broadcast channels */
    int defaults_stale;                      /* default notification settings must be (re)read */

    /* Profile pictures of ONE peer, newest first (tgl_chats_load_profile_photos). raw = entries consumed from the server list
     * (the next page's offset: entries we could not use still count). Memory only. */
    struct { tgl_peer key; photo_t *ph; size_t n, cap; int total, raw; } pp;
    struct { tgl_peer key; shlist_t l[TGL_SHARED_CATS]; unsigned rev; } sh;
    /* disappearing media already shown: ids only, in the client's secret storage until the server was told and afterwards */
    seen1_t sec[SEC_MAX]; size_t sec_n; int sec_loaded, sec_unsaved; int64_t sec_retry_ms;
    /* Messages deleted since the notification layer last asked (ids only, no text). */
#define DQ_MAX 64
    tgl_deleted_event dq[DQ_MAX]; size_t dq_n;
};

/* ------------------------------------------------------------------ small helpers */

static void bump_d(tgl_chats *s) { s->drev++; s->crev++; }
static void bump_m(tgl_chats *s) { s->mrev++; s->crev++; }
static void bump_presence(tgl_chats *s) { s->drev++; s->ctrev++; }      /* presence: not worth saving */

static const char *cs(const char *p) { return p ? p : ""; }

static void sh_reset(tgl_chats *s);
static int thr_is(const tgl_chats *s, tgl_peer p);
static int pend_shown(const tgl_chats *s, const pend_t *p);
static int gif_savable(const msg_t *m, const peer_t *chat);
static void gif_pend_view(const pend_t *p, tgl_message_view *o);
static voice_t *vc_from_gif(const tgl_gif_doc *d);
static void thr_reset(tgl_chats *s);
static void thr_clear_all(tgl_chats *s);
static void thr_count(tgl_chats *s, tgl_peer key, const msg_t *m);
static void thr_deliver(tgl_chats *s, tgl_peer key, msg_t *m, int tracked);
static void thr_deleted(tgl_chats *s, int64_t chan, int id);
static void thr_read_update(tgl_chats *s, const tgl_value *u, int inbox);
static int thr_open_to_all(const tgl_chats *s, const peer_t *p);
static int thr_request(tgl_chats *s, int offset_id, tgl_value **res);
static size_t thr_filter(const tgl_chats *s, msg_t *pg, size_t n);
static void thr_take_root(tgl_chats *s);
static void thr_put_root(tgl_chats *s);
static void thr_newest(tgl_chats *s, const tgl_value *res, size_t raw);
static void thr_error(tgl_chats *s, int rc);
static int rpc_is(const tgl_chats *s, const char *what);
static void rn_clear(tgl_chats *s);
static int e2e_update(tgl_chats *s, const tgl_value *u, const char *n);
static void e2e_mark_gap(tgl_chats *s);
static void e2e_forget(tgl_chats *s);
static void e2e_destroy(tgl_chats *s);
static void rn_live(tgl_chats *s, tgl_peer key, int msg_id, const tgl_value *mr);
static void rn_edited(tgl_chats *s, tgl_peer key, const msg_t *m, const tgl_value *mr);
static void rn_contents(tgl_chats *s, int64_t chan, const tgl_value *ids);
static void rn_dialog(tgl_chats *s, int di, int count, int armed, int wm);
static void rn_floor(tgl_chats *s);
static int rn_fetch_settings(tgl_chats *s);
static int rn_sync(tgl_chats *s);
static int rn_read(tgl_chats *s, tgl_peer key);
static void more_clear(tgl_chats *s);
static int more_update(tgl_chats *s, const tgl_value *u, const char *n);
static void more_message(tgl_chats *s, tgl_peer chat, const msg_t *m);
static void draft_from_server(tgl_chats *s, tgl_peer p, const tgl_value *d, unsigned since);
static void draft_sent(tgl_chats *s, tgl_peer p);
static void search_free(tgl_chats *s);
static void window_drop(tgl_chats *s);
static int extra_find(const tgl_chats *s, tgl_peer p);
static int draft_pending(const tgl_chats *s);
static int draft_flush(tgl_chats *s);
static void more_seen_update(tgl_chats *s, const tgl_value *u, const char *n, tgl_peer box);
static int pins_pending(const tgl_chats *s);
static void sh_live(tgl_chats *s, const tgl_value *v, int is_new);
static void secret_strip(const tgl_value *md, msg_t *m);
static int sec_has(const tgl_chats *s, int64_t chan, int id);
static int sec_pending(const tgl_chats *s);
static int sec_flush(tgl_chats *s);
static void sh_deleted(tgl_chats *s, tgl_peer box, int id);
static sh_t *sh_find(const tgl_chats *s, int cat, int id);

static void sfree(char **p)
{
    if (*p) {
        tgl_wipe(*p, strlen(*p));
        free(*p);
        *p = NULL;
    }
}

static char *dupn(const void *p, size_t n)           /* valid UTF-8 copy (invalid bytes become '?') */
{
    char *d = (char *)malloc(n + 1);
    if (!d)
        return NULL;
    tgl_client_copy_utf8(d, n + 1, (const uint8_t *)p, n);
    return d;
}

static char *xdup(const char *s)
{
    size_t n;
    char *d;
    if (!s)
        return NULL;
    n = strlen(s);
    d = (char *)malloc(n + 1);
    if (d)
        memcpy(d, s, n + 1);
    return d;
}

static void msg_free(msg_t *m)
{
    sfree(&m->text); sfree(&m->media); sfree(&m->sarg); sfree(&m->fwd_name);
    free(m->ph);
    free(m->vc);
    free(m->fmt);
    free(m->rx);
    free(m->mk);
    free(m->pl);
    free(m->th);
    memset(m, 0, sizeof *m);
}

static void msg_copy(msg_t *d, const msg_t *s)
{
    *d = *s;
    d->text = xdup(s->text); d->media = xdup(s->media); d->sarg = xdup(s->sarg); d->fwd_name = xdup(s->fwd_name);
    d->ph = NULL; d->vc = NULL;
    d->fmt = tgl_fmt_dup(s->fmt); d->rx = tgl_react_dup(s->rx); d->mk = tgl_markup_dup(s->mk); d->pl = tgl_poll_dup(s->pl);
    d->th = tgl_replies_dup(s->th);
    if (s->ph && (d->ph = (photo_t *)malloc(sizeof *d->ph)) != NULL)
        *d->ph = *s->ph;
    if (s->vc && (d->vc = (voice_t *)malloc(sizeof *d->vc)) != NULL)
        *d->vc = *s->vc;
}

static const tgl_value *vget(const tgl_value *o, const char *path) { return tgl_get(o, path); }

static int64_t vi(const tgl_value *o, const char *path, int64_t def)
{
    const tgl_value *v = tgl_get(o, path);
    return v && (v->kind == TGL_V_INT || v->kind == TGL_V_BOOL) ? v->i : def;
}

static int vflag(const tgl_value *o, const char *path)
{
    const tgl_value *v = tgl_get(o, path);
    return v && (v->kind == TGL_V_INT || v->kind == TGL_V_BOOL) && v->i != 0;
}

static const char *vname(const tgl_value *o) { return o && o->kind == TGL_V_OBJECT && o->name ? o->name : ""; }
static int is(const tgl_value *o, const char *name) { return o && o->kind == TGL_V_OBJECT && o->name && strcmp(o->name, name) == 0; }

static size_t vcount(const tgl_value *v, size_t cap)
{
    if (!v || v->kind != TGL_V_VECTOR || !v->items)
        return 0;
    return v->count < cap ? v->count : cap;
}

static int ival(int64_t v)       /* clamp to int */
{
    return v > INT_MAX ? INT_MAX : v < INT_MIN ? INT_MIN : (int)v;
}

static int peer_of(const tgl_value *p, tgl_peer *out)
{
    const char *n = vname(p);
    int64_t id;
    if (strcmp(n, "peerUser") == 0) { out->type = TGL_PEER_USER; id = vi(p, "user_id", 0); }
    else if (strcmp(n, "peerChat") == 0) { out->type = TGL_PEER_GROUP; id = vi(p, "chat_id", 0); }
    else if (strcmp(n, "peerChannel") == 0) { out->type = TGL_PEER_CHANNEL; id = vi(p, "channel_id", 0); }
    else return 0;
    if (id <= 0)
        return 0;
    out->id = id;
    return 1;
}

static int peq(tgl_peer a, tgl_peer b) { return a.type == b.type && a.id == b.id; }

static int64_t self_id(const tgl_chats *s);
/* Saved Messages: the real server never sets `out` there. */
static int is_saved(const tgl_chats *s, tgl_peer k)
{
    int64_t me = self_id(s);
    return k.type == TGL_PEER_USER && me > 0 && k.id == me;
}

/* ------------------------------------------------------------------ pts boxes */

static int box_check(ptsbox *b, int64_t pts, int64_t cnt, int *tracked)
{
    *tracked = 0;
    if (cnt < 0 || pts < 0 || pts > INT_MAX) {
        b->stale = 1;
        return PTS_GAP;
    }
    if (!b->known)
        return PTS_APPLY;
    *tracked = 1;
    if ((int64_t)b->pts + cnt == pts) {
        b->pts = (int)pts;
        return PTS_APPLY;
    }
    if ((int64_t)b->pts + cnt > pts)
        return PTS_OLD;
    b->stale = 1;
    if (pts > b->gap)
        b->gap = (int)pts;
    return PTS_GAP;
}

/* An authoritative value arrived (getState, dialog.pts, channelMessages.pts). */
static void box_set(ptsbox *b, int64_t pts)
{
    if (pts < 0 || pts > INT_MAX)
        return;
    if (!b->known || b->stale || pts > b->pts)
        b->pts = (int)pts;
    b->known = 1;
    if (b->stale) {
        if (b->gap > b->pts && b->regap < 2)
            b->regap++;                         /* a newer update was seen while stale: try once more */
        else {
            b->stale = 0; b->gap = 0; b->regap = 0;
        }
    }
}

/* ------------------------------------------------------------------ peers */

static uint32_t hkey(int type, int64_t id)
{
    uint64_t x = (uint64_t)id * 0x9E3779B97F4A7C15ull + (uint64_t)type * 0xC2B2AE3D27D4EB4Full;
    x ^= x >> 29;
    return (uint32_t)(x >> 7);
}

static int ht_find(const tgl_chats *s, int type, int64_t id)
{
    size_t i;
    if (!s->hcap)
        return -1;
    i = hkey(type, id) & (s->hcap - 1);
    while (s->ht[i]) {
        const peer_t *p = &s->peers[s->ht[i] - 1];
        if (p->type == type && p->id == id)
            return (int)(s->ht[i] - 1);
        i = (i + 1) & (s->hcap - 1);
    }
    return -1;
}

static void ht_insert(tgl_chats *s, size_t idx)
{
    size_t i = hkey(s->peers[idx].type, s->peers[idx].id) & (s->hcap - 1);
    while (s->ht[i])
        i = (i + 1) & (s->hcap - 1);
    s->ht[i] = (uint32_t)(idx + 1);
}

static int peer_add(tgl_chats *s, int type, int64_t id)
{
    peer_t *p;
    if (s->np >= MAX_PEERS)
        return -1;
    if (s->np + 1 > s->capp) {
        size_t nc = s->capp ? s->capp * 2 : 64;
        peer_t *np = (peer_t *)realloc(s->peers, nc * sizeof *np);
        if (!np)
            return -1;
        s->peers = np; s->capp = nc;
    }
    if ((s->np + 1) * 2 > s->hcap) {
        size_t nh = s->hcap ? s->hcap * 2 : 128, i;
        uint32_t *t = (uint32_t *)calloc(nh, sizeof *t);
        if (!t)
            return -1;
        free(s->ht);
        s->ht = t; s->hcap = nh;
        for (i = 0; i < s->np; i++)
            ht_insert(s, i);
    }
    p = &s->peers[s->np];
    memset(p, 0, sizeof *p);
    p->type = (uint8_t)type; p->id = id;
    s->np++;
    ht_insert(s, s->np - 1);
    return (int)(s->np - 1);
}

static int peer_get(tgl_chats *s, int type, int64_t id)
{
    int i = ht_find(s, type, id);
    return i >= 0 ? i : peer_add(s, type, id);
}

static void set_title(peer_t *p, const tgl_value *a, const tgl_value *b)
{
    char buf[640], t1[300], t2[300];
    size_t n1 = 0, n2 = 0;
    t1[0] = t2[0] = 0;
    if (a && a->kind == TGL_V_BYTES) n1 = tgl_client_copy_utf8(t1, sizeof t1, a->bytes, a->nbytes);
    if (b && b->kind == TGL_V_BYTES) n2 = tgl_client_copy_utf8(t2, sizeof t2, b->bytes, b->nbytes);
    if (n1 && n2) { memcpy(buf, t1, n1); buf[n1] = ' '; memcpy(buf + n1 + 1, t2, n2 + 1); }
    else memcpy(buf, n1 ? t1 : t2, (n1 ? n1 : n2) + 1);
    sfree(&p->title);
    p->title = xdup(buf);
}

static int dl_find(const tgl_chats *s, int pidx);

static void set_str(char **dst, const tgl_value *v, size_t cap, int digits)
{
    char buf[512];
    size_t n = 0;
    if (!v || v->kind != TGL_V_BYTES) {
        sfree(dst);
        *dst = xdup("");
        return;
    }
    n = tgl_client_copy_utf8(buf, cap < sizeof buf ? cap + 1 : sizeof buf, v->bytes, v->nbytes);
    if (digits) {                                 /* phone: digits only */
        size_t i, k = 0;
        for (i = 0; i < n; i++)
            if (buf[i] >= '0' && buf[i] <= '9')
                buf[k++] = buf[i];
        buf[k] = 0;
    }
    sfree(dst);
    *dst = xdup(buf);
}

static int user_status(const tgl_value *st, int *when)
{
    const char *n = vname(st);
    *when = 0;
    if (strcmp(n, "userStatusOnline") == 0) { *when = ival(vi(st, "expires", 0)); return TGL_STATUS_ONLINE; }
    if (strcmp(n, "userStatusOffline") == 0) { *when = ival(vi(st, "was_online", 0)); return TGL_STATUS_OFFLINE; }
    if (strcmp(n, "userStatusRecently") == 0) return TGL_STATUS_RECENTLY;
    if (strcmp(n, "userStatusLastWeek") == 0) return TGL_STATUS_WEEK;
    if (strcmp(n, "userStatusLastMonth") == 0) return TGL_STATUS_MONTH;
    return TGL_STATUS_UNKNOWN;
}

/* Username of a User: `username`, else the first active entry of `usernames`. */
static void set_username(peer_t *p, const tgl_value *u)
{
    const tgl_value *un = vget(u, "username"), *us = vget(u, "usernames");
    size_t i, n;
    if (un && un->kind == TGL_V_BYTES && un->nbytes) {
        set_str(&p->uname, un, 64, 0);
        return;
    }
    n = vcount(us, 16);
    for (i = 0; i < n; i++)
        if (vflag(us->items[i], "active") && vget(us->items[i], "username")) {
            set_str(&p->uname, vget(us->items[i], "username"), 64, 0);
            return;
        }
    set_str(&p->uname, NULL, 64, 0);
}

static void contact_changed(tgl_chats *s) { s->ct_dirty = 1; s->ctrev++; }

/* photo: UserProfilePhoto / ChatPhoto or absent. Returns 1 if the picture changed. */
static int set_avatar(peer_t *p, const tgl_value *ph)
{
    int64_t id = 0;
    int dc = 0, ch;
    if (is(ph, "userProfilePhoto") || is(ph, "chatPhoto")) {
        id = vi(ph, "photo_id", 0);
        dc = (int)vi(ph, "dc_id", 0);
        if (id < 0 || dc < 0 || dc > 15) { id = 0; dc = 0; }
    }
    ch = id != p->photo_id || dc != p->photo_dc;
    p->photo_id = id; p->photo_dc = dc;
    return ch;
}

static void more_chat_rights(peer_t *p, const tgl_value *c);

static void reg_user(tgl_chats *s, const tgl_value *u)
{
    const char *n = vname(u);
    int64_t id = vi(u, "id", 0);
    int idx, min, was_contact, was_status, was_when;
    peer_t *p;
    if ((strcmp(n, "user") != 0 && strcmp(n, "userEmpty") != 0) || id <= 0)
        return;
    if (id == self_id(s) && strcmp(n, "user") == 0 && !vflag(u, "min"))
        s->more.premium = vflag(u, "premium") ? 1 : 0;
    idx = peer_get(s, TGL_PEER_USER, id);
    if (idx < 0)
        return;
    p = &s->peers[idx];
    if (p->self && p->min)
        p->known = 0;                             /* placeholder made by tgl_chats_open: any real data is better */
    if (strcmp(n, "userEmpty") == 0) {
        p->known = 1;
        return;
    }
    min = vflag(u, "min");
    if (min && p->known)
        return;                                   /* never degrade good data with min data */
    was_contact = p->contact; was_status = p->status; was_when = p->was_online;
    if (!min) {
        const tgl_value *h = vget(u, "access_hash");
        if (h && h->kind == TGL_V_INT) { p->hash = h->i; p->has_hash = 1; }
        p->min = 0;
        if (vflag(u, "self")) { p->self = 1; s->self_id = id; }
        /* status, phone and the contact flags are never part of a min user: they are only taken from full ones */
        p->status = (uint8_t)user_status(vget(u, "status"), &p->was_online);
        p->contact = vflag(u, "contact") ? 1 : 0;
        p->mutual = vflag(u, "mutual_contact") ? 1 : 0;
        set_str(&p->phone, vget(u, "phone"), 31, 1);
    } else {
        p->min = 1;
    }
    p->known = 1;
    if (set_avatar(p, vget(u, "photo"))) {
        if (dl_find(s, idx) >= 0)
            bump_d(s);
        if (p->contact)
            contact_changed(s);
        s->crev++;
    }
    p->deleted = vflag(u, "deleted") ? 1 : 0;
    p->bot = vflag(u, "bot") ? 1 : 0;
    p->verified = vflag(u, "verified") ? 1 : 0;
    if (p->deleted) {
        sfree(&p->title); sfree(&p->first); sfree(&p->last); sfree(&p->uname);
        p->title = xdup(""); p->first = xdup(""); p->last = xdup(""); p->uname = xdup("");
    } else {
        const tgl_value *f = vget(u, "first_name"), *l = vget(u, "last_name"), *un = vget(u, "username");
        set_str(&p->first, f, 128, 0);
        set_str(&p->last, l, 128, 0);
        set_username(p, u);
        if ((!f || !f->nbytes) && (!l || !l->nbytes) && un)
            set_title(p, un, NULL);
        else
            set_title(p, f, l);
    }
    if (p->contact != was_contact)
        contact_changed(s);
    else if (p->contact && (p->status != was_status || p->was_online != was_when))
        s->ctrev++;
    if (p->status != was_status || p->was_online != was_when) {
        if (dl_find(s, idx) >= 0)
            s->drev++;
    }
}

static int rights_ban(const tgl_value *r)
{
    return r && (vflag(r, "send_messages") || vflag(r, "send_plain"));
}

static int rights_ban_vid(const tgl_value *r)
{
    return r && (vflag(r, "send_videos") || vflag(r, "send_media"));
}

static int rights_ban_round(const tgl_value *r)
{
    return r && (vflag(r, "send_roundvideos") || vflag(r, "send_media"));
}

static int rights_ban_doc(const tgl_value *r)
{
    return r && (vflag(r, "send_docs") || vflag(r, "send_media"));
}

static int rights_ban_poll(const tgl_value *r)
{
    return r && vflag(r, "send_polls");
}

static int rights_ban_stk(const tgl_value *r)
{
    return r && (vflag(r, "send_stickers") || vflag(r, "send_media"));
}

static int rights_ban_gif(const tgl_value *r)
{
    return r && (vflag(r, "send_gifs") || vflag(r, "send_media"));
}

/* Our own administrator rights and the default restrictions that matter for managing a group. */
static void reg_rights(peer_t *p, const tgl_value *c)
{
    static const char *const names[] = { TGL_ADM_NAMES };
    size_t i;
    const tgl_value *a = vget(c, "admin_rights"), *d = vget(c, "default_banned_rights"), *b = vget(c, "banned_rights");
    p->adm = 0;
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (a && vflag(a, names[i]))
            p->adm |= 1u << i;
    p->def_no_info = (d && vflag(d, "change_info")) || (b && vflag(b, "change_info")) ? 1 : 0;
    p->def_no_invite = (d && vflag(d, "invite_users")) || (b && vflag(b, "invite_users")) ? 1 : 0;
}

static void reg_chat(tgl_chats *s, const tgl_value *c)
{
    const char *n = vname(c);
    int64_t id = vi(c, "id", 0);
    int idx;
    peer_t *p;
    if (id <= 0)
        return;
    if (strcmp(n, "chatEmpty") == 0 || strcmp(n, "chat") == 0 || strcmp(n, "chatForbidden") == 0) {
        idx = peer_get(s, TGL_PEER_GROUP, id);
        if (idx < 0)
            return;
        p = &s->peers[idx];
        p->known = 1;
        if (strcmp(n, "chatEmpty") == 0) {
            p->forbidden = 1;
            return;
        }
        set_title(p, vget(c, "title"), NULL);
        if (strcmp(n, "chatForbidden") == 0) {
            p->forbidden = 1;
            return;
        }
        p->forbidden = 0;
        if (set_avatar(p, vget(c, "photo"))) {
            if (dl_find(s, idx) >= 0)
                bump_d(s);
            s->crev++;
        }
        p->members = ival(vi(c, "participants_count", 0));
        p->left = vflag(c, "left") ? 1 : 0;
        p->creator = vflag(c, "creator") ? 1 : 0;
        p->hidden = (vflag(c, "deactivated") || vget(c, "migrated_to")) ? 1 : 0;
        p->migrated = vi(c, "migrated_to.channel_id", 0);
        reg_rights(p, c);
        p->admin = vget(c, "admin_rights") ? 1 : 0;
        p->admin_del = vflag(c, "admin_rights.delete_messages") ? 1 : 0;
        p->noforwards = vflag(c, "noforwards") ? 1 : 0;
        p->def_ban = rights_ban(vget(c, "default_banned_rights")) ? 1 : 0;
        p->def_ban_stk = rights_ban_stk(vget(c, "default_banned_rights")) ? 1 : 0;
        p->def_ban_gif = rights_ban_gif(vget(c, "default_banned_rights")) ? 1 : 0;
        p->def_ban_vid = rights_ban_vid(vget(c, "default_banned_rights")) ? 1 : 0;
        p->def_ban_doc = rights_ban_doc(vget(c, "default_banned_rights")) ? 1 : 0;
        p->def_ban_round = rights_ban_round(vget(c, "default_banned_rights")) ? 1 : 0;
        p->def_ban_poll = rights_ban_poll(vget(c, "default_banned_rights")) ? 1 : 0;
        more_chat_rights(p, c);
    } else if (strcmp(n, "channel") == 0 || strcmp(n, "channelForbidden") == 0) {
        int forb = strcmp(n, "channelForbidden") == 0;
        const tgl_value *h = vget(c, "access_hash");
        int min = !forb && vflag(c, "min");
        idx = peer_get(s, TGL_PEER_CHANNEL, id);
        if (idx < 0)
            return;
        p = &s->peers[idx];
        if (min && p->known)
            return;
        p->known = 1;
        p->min = min ? 1 : 0;
        if (!min && h && h->kind == TGL_V_INT) { p->hash = h->i; p->has_hash = 1; }
        set_title(p, vget(c, "title"), NULL);
        p->broadcast = vflag(c, "broadcast") ? 1 : 0;
        p->forbidden = forb;
        if (forb)
            return;
        if (set_avatar(p, vget(c, "photo"))) {
            if (dl_find(s, idx) >= 0)
                bump_d(s);
            s->crev++;
        }
        p->verified = vflag(c, "verified") ? 1 : 0;
        if (!min) {
            const tgl_value *br = vget(c, "banned_rights");
            p->members = ival(vi(c, "participants_count", 0));
            p->left = vflag(c, "left") ? 1 : 0;
            p->creator = vflag(c, "creator") ? 1 : 0;
            p->admin = vget(c, "admin_rights") ? 1 : 0;
            p->mega = vflag(c, "megagroup") ? 1 : 0;
            reg_rights(p, c);
            set_username(p, c);
            p->admin_post = vflag(c, "admin_rights.post_messages") ? 1 : 0;
            p->admin_del = vflag(c, "admin_rights.delete_messages") ? 1 : 0;
            p->noforwards = vflag(c, "noforwards") ? 1 : 0;
            p->join_to_send = vflag(c, "join_to_send") ? 1 : 0;
            p->ban_send = rights_ban(br) ? 1 : 0;
            p->ban_until = ival(vi(br, "until_date", 0));
            p->view_banned = vflag(br, "view_messages") ? 1 : 0;
            p->def_ban = rights_ban(vget(c, "default_banned_rights")) ? 1 : 0;
            p->ban_vid = rights_ban_vid(br) ? 1 : 0;
            p->def_ban_vid = rights_ban_vid(vget(c, "default_banned_rights")) ? 1 : 0;
            p->ban_round = rights_ban_round(br) ? 1 : 0;
            p->def_ban_round = rights_ban_round(vget(c, "default_banned_rights")) ? 1 : 0;
            p->ban_stk = rights_ban_stk(br) ? 1 : 0;
            p->def_ban_stk = rights_ban_stk(vget(c, "default_banned_rights")) ? 1 : 0;
            p->ban_gif = rights_ban_gif(br) ? 1 : 0;
            p->def_ban_gif = rights_ban_gif(vget(c, "default_banned_rights")) ? 1 : 0;
            p->ban_doc = rights_ban_doc(br) ? 1 : 0;
            p->def_ban_doc = rights_ban_doc(vget(c, "default_banned_rights")) ? 1 : 0;
            p->ban_poll = rights_ban_poll(br) ? 1 : 0;
            p->def_ban_poll = rights_ban_poll(vget(c, "default_banned_rights")) ? 1 : 0;
            if (p->ban_stk || p->ban_gif || p->ban_doc || p->ban_poll)
                p->ban_until = ival(vi(br, "until_date", 0));
            more_chat_rights(p, c);
        }
    }
}

static void reg_peers(tgl_chats *s, const tgl_value *users, const tgl_value *chats)
{
    size_t i, n = vcount(users, MAX_PEERS);
    for (i = 0; i < n; i++)
        reg_user(s, users->items[i]);
    n = vcount(chats, MAX_PEERS);
    for (i = 0; i < n; i++)
        reg_chat(s, chats->items[i]);
}

static int64_t self_id(const tgl_chats *s)
{
    const tgl_login_info *i;
    if (s->self_id)
        return s->self_id;
    i = tgl_login_get(s->c);
    return i ? i->user_id : 0;
}

static int can_write(const tgl_chats *s, const peer_t *p)
{
    int64_t now = (int64_t)time(NULL);
    if (p->forbidden)
        return 0;
    switch (p->type) {
    case TGL_PEER_USER:
        return !p->deleted && (p->has_hash || p->id == self_id(s));
    case TGL_PEER_GROUP:
        return !p->left && !p->hidden && (p->creator || p->admin || !p->def_ban);
    case TGL_PEER_CHANNEL:
        if (s->thr.gone && s->open.type == p->type && s->open.id == p->id)
            return 0;
        if ((p->left && !thr_open_to_all(s, p)) || p->view_banned || !p->has_hash)
            return 0;
        if (p->creator)
            return 1;
        if (p->broadcast)
            return p->admin_post;
        if (p->admin)
            return 1;
        if (p->ban_send && (p->ban_until == 0 || p->ban_until > now))
            return 0;
        return !p->def_ban;
    default:
        return 0;
    }
}

static int can_stickers(const tgl_chats *s, const peer_t *p)
{
    if (!can_write(s, p))
        return 0;
    if (p->type == TGL_PEER_USER || p->creator || p->admin)
        return 1;
    if (p->ban_stk && (p->ban_until == 0 || p->ban_until > (int64_t)time(NULL)))
        return 0;
    return !p->def_ban_stk;
}

static int can_gifs(const tgl_chats *s, const peer_t *p)
{
    if (!can_write(s, p))
        return 0;
    if (p->type == TGL_PEER_USER || p->creator || p->admin)
        return 1;
    if (p->ban_gif && (p->ban_until == 0 || p->ban_until > (int64_t)time(NULL)))
        return 0;
    return !p->def_ban_gif;
}

/* Polls live in groups, channels we post to, chats with bots and Saved Messages. */
static int can_poll(const tgl_chats *s, const peer_t *p)
{
    if (!can_write(s, p))
        return 0;
    if (p->type == TGL_PEER_USER)
        return p->bot || p->id == self_id(s);
    if (p->creator || p->admin)
        return 1;
    if (p->ban_poll && (p->ban_until == 0 || p->ban_until > (int64_t)time(NULL)))
        return 0;
    return !p->def_ban_poll;
}

static int can_video(const tgl_chats *s, const peer_t *p, int round)
{
    if (!can_write(s, p))
        return 0;
    if (p->type == TGL_PEER_USER || p->creator || p->admin)
        return 1;
    if ((round ? p->ban_round : p->ban_vid) && (p->ban_until == 0 || p->ban_until > (int64_t)time(NULL)))
        return 0;
    return !(round ? p->def_ban_round : p->def_ban_vid);
}

static int can_docs(const tgl_chats *s, const peer_t *p)
{
    if (!can_write(s, p))
        return 0;
    if (p->type == TGL_PEER_USER || p->creator || p->admin)
        return 1;
    if (p->ban_doc && (p->ban_until == 0 || p->ban_until > (int64_t)time(NULL)))
        return 0;
    return !p->def_ban_doc;
}

/* ------------------------------------------------------------------ messages */

static void join_names(tgl_chats *s, const tgl_value *ids, char *buf, size_t cap)
{
    size_t i, n = vcount(ids, 16), o = 0;
    buf[0] = 0;
    for (i = 0; i < n; i++) {
        const tgl_value *v = ids->items[i];
        int pi = v && v->kind == TGL_V_INT ? ht_find(s, TGL_PEER_USER, v->i) : -1;
        const char *t = pi >= 0 ? cs(s->peers[pi].title) : "";
        size_t l = strlen(t);
        if (!l)
            continue;
        if (o + l + 3 >= cap)
            break;
        if (o) { buf[o++] = ','; buf[o++] = ' '; }
        memcpy(buf + o, t, l);
        o += l;
        buf[o] = 0;
    }
}

static void text_of(const tgl_value *v, char **out)
{
    if (v && v->kind == TGL_V_OBJECT)
        v = vget(v, "text");                       /* TextWithEntities */
    if (v && v->kind == TGL_V_BYTES) {
        size_t n = v->nbytes < 1024 ? v->nbytes : 1024;
        *out = dupn(v->bytes, n);
    }
}

static int safe_type(const char *t)
{
    size_t i;
    if (!t[0])
        return 0;
    for (i = 0; i < 4 && t[i]; i++)
        if ((unsigned char)t[i] < 0x21 || (unsigned char)t[i] > 0x7e)
            return 0;
    return i < 4;
}

/* messageMediaPhoto.photo -> photo_t, or NULL (empty, no sizes, file reference too long, out of memory). */
static photo_t *parse_photo(const tgl_value *ph)
{
    const tgl_value *sz, *fr;
    photo_t *p;
    size_t i, n;
    if (!is(ph, "photo"))
        return NULL;
    fr = vget(ph, "file_reference");
    sz = vget(ph, "sizes");
    if (!fr || fr->kind != TGL_V_BYTES || fr->nbytes > TGL_MEDIA_MAX_FILEREF || vi(ph, "id", 0) == 0)
        return NULL;
    p = (photo_t *)calloc(1, sizeof *p);
    if (!p)
        return NULL;
    p->id = vi(ph, "id", 0);
    p->hash = vi(ph, "access_hash", 0);
    p->dc = (int)vi(ph, "dc_id", 0);
    if (p->dc < 0 || p->dc > 15)
        p->dc = 0;
    memcpy(p->ref, fr->bytes, fr->nbytes);
    p->nref = (int)fr->nbytes;
    n = vcount(sz, 32);
    for (i = 0; i < n; i++) {
        const tgl_value *e = sz->items[i], *t = vget(e, "type");
        const char *en = vname(e);
        char ty[4];
        int w, h, bytes = 0;
        if (!t || t->kind != TGL_V_BYTES)
            continue;
        if (strcmp(en, "photoStrippedSize") == 0) {
            const tgl_value *b = vget(e, "bytes");
            if (b && b->kind == TGL_V_BYTES && b->nbytes >= 4 && b->nbytes <= PH_MAX_THUMB && b->bytes[0] == 1) {
                memcpy(p->thumb, b->bytes, b->nbytes);
                p->nthumb = (int)b->nbytes;
            }
            continue;
        }
        if (strcmp(en, "photoSize") != 0 && strcmp(en, "photoCachedSize") != 0 && strcmp(en, "photoSizeProgressive") != 0)
            continue;
        if (t->nbytes == 0 || t->nbytes > 3)
            continue;
        memset(ty, 0, sizeof ty);
        memcpy(ty, t->bytes, t->nbytes);
        w = ival(vi(e, "w", 0)); h = ival(vi(e, "h", 0));
        if (!safe_type(ty) || w <= 0 || h <= 0 || w > PH_MAX_DIM || h > PH_MAX_DIM || p->nsz >= PH_MAX_SIZES)
            continue;
        if (strcmp(en, "photoSize") == 0) {
            bytes = ival(vi(e, "size", 0));
        } else if (strcmp(en, "photoCachedSize") == 0) {
            const tgl_value *b = vget(e, "bytes");
            bytes = b && b->kind == TGL_V_BYTES ? (int)(b->nbytes > INT_MAX ? INT_MAX : b->nbytes) : 0;
        } else {
            const tgl_value *v = vget(e, "sizes");
            size_t k = vcount(v, 16);
            bytes = k && v->items[k - 1] ? ival(v->items[k - 1]->i) : 0;
        }
        if (bytes < 0)
            bytes = 0;
        memcpy(p->sz[p->nsz].type, ty, 4);
        p->sz[p->nsz].w = w; p->sz[p->nsz].h = h; p->sz[p->nsz].bytes = bytes;
        p->nsz++;
    }
    if (p->nsz == 0 && p->nthumb == 0) {
        free(p);
        return NULL;
    }
    return p;
}

/* Document + its documentAttributeAudio -> voice_t, or NULL (no file reference, empty id, out of memory). */
static voice_t *parse_voice(const tgl_value *doc, const tgl_value *aa)
{
    const tgl_value *fr = vget(doc, "file_reference"), *wv = aa ? vget(aa, "waveform") : NULL;
    int64_t size, dur;
    voice_t *v;
    if (!fr || fr->kind != TGL_V_BYTES || fr->nbytes > TGL_MEDIA_MAX_FILEREF || vi(doc, "id", 0) == 0)
        return NULL;
    v = (voice_t *)calloc(1, sizeof *v);
    if (!v)
        return NULL;
    {
        const tgl_value *mt = vget(doc, "mime_type");
        size_t k;
        if (mt && mt->kind == TGL_V_BYTES && mt->nbytes < sizeof v->mime) {
            for (k = 0; k < mt->nbytes && mt->bytes[k] > 0x20 && mt->bytes[k] < 0x7f; k++)
                v->mime[k] = (char)mt->bytes[k];
            if (k != mt->nbytes)
                memset(v->mime, 0, sizeof v->mime);
        }
    }
    v->id = vi(doc, "id", 0);
    v->hash = vi(doc, "access_hash", 0);
    v->dc = (int)vi(doc, "dc_id", 0);
    if (v->dc < 0 || v->dc > 15)
        v->dc = 0;
    memcpy(v->ref, fr->bytes, fr->nbytes);
    v->nref = (int)fr->nbytes;
    size = vi(doc, "size", 0);
    v->size = size < 0 || size > INT_MAX ? 0 : (int)size;
    dur = aa ? vi(aa, "duration", 0) : 0;
    v->duration = dur < 0 ? 0 : dur > 86400 ? 86400 : (int)dur;
    if (wv && wv->kind == TGL_V_BYTES && wv->nbytes <= VC_MAX_WAVE) {
        memcpy(v->wave, wv->bytes, wv->nbytes);
        v->nwave = (int)wv->nbytes;
    }
    return v;
}

/* Document + its documentAttributeVideo -> voice_t with the video fields, or NULL. The thumbnails of the document are the same
 * PhotoSize constructors as a photo's: the stripped one is kept inline, one real size (at most 400 px, the largest) is kept as
 * a type to download with inputDocumentFileLocation. */
static voice_t *parse_video(const tgl_value *doc, const tgl_value *va)
{
    voice_t *v = parse_voice(doc, NULL);
    const tgl_value *th, *mt, *d;
    size_t i, n;
    int64_t best = 0;
    if (!v)
        return NULL;
    d = va ? vget(va, "duration") : NULL;
    if (d && d->kind == TGL_V_DOUBLE && d->d >= 0 && d->d <= 86400) {      /* NaN fails both tests */
        v->duration = (int)(d->d + 0.5);
        if (v->duration == 0 && d->d > 0)
            v->duration = 1;
    }
    if (va) {
        int w = ival(vi(va, "w", 0)), h = ival(vi(va, "h", 0));
        if (w > 0 && h > 0 && w <= PH_MAX_DIM && h <= PH_MAX_DIM) { v->vw = w; v->vh = h; }
        v->vstream = vflag(va, "supports_streaming") ? 1 : 0;
    }
    mt = vget(doc, "mime_type");
    if (mt && mt->kind == TGL_V_BYTES) {
        if (mt->nbytes == 9 && memcmp(mt->bytes, "video/mp4", 9) == 0) v->vmime = 1;
        else if (mt->nbytes == 15 && memcmp(mt->bytes, "video/quicktime", 15) == 0) v->vmime = 2;
        else if (mt->nbytes > 6 && memcmp(mt->bytes, "video/", 6) == 0) v->vmime = 3;
        else v->vmime = 4;
    }
    th = vget(doc, "thumbs");
    n = vcount(th, 16);
    for (i = 0; i < n; i++) {
        const tgl_value *e = th->items[i], *t = vget(e, "type");
        const char *en = vname(e);
        int w, h;
        if (!t || t->kind != TGL_V_BYTES)
            continue;
        if (strcmp(en, "photoStrippedSize") == 0) {
            const tgl_value *b = vget(e, "bytes");
            if (b && b->kind == TGL_V_BYTES && b->nbytes >= 4 && b->nbytes <= PH_MAX_THUMB && b->bytes[0] == 1) {
                memcpy(v->thumb, b->bytes, b->nbytes);
                v->nthumb = (int)b->nbytes;
            }
            continue;
        }
        if (strcmp(en, "photoSize") != 0 && strcmp(en, "photoCachedSize") != 0 && strcmp(en, "photoSizeProgressive") != 0)
            continue;
        if (t->nbytes == 0 || t->nbytes > 3)
            continue;
        w = ival(vi(e, "w", 0)); h = ival(vi(e, "h", 0));
        if (w <= 0 || h <= 0 || w > 400 || h > 400 || (int64_t)w * h <= best)
            continue;
        {
            char ty[4];
            memset(ty, 0, sizeof ty);
            memcpy(ty, t->bytes, t->nbytes);
            if (!safe_type(ty))
                continue;
            memcpy(v->tthumb, ty, 4);
            v->ttw = w; v->tth = h;
            v->ttbytes = strcmp(en, "photoSize") == 0 ? ival(vi(e, "size", 0)) : 0;
            if (v->ttbytes < 0)
                v->ttbytes = 0;
            best = (int64_t)w * h;
        }
    }
    return v;
}

/* Document + documentAttributeSticker (+ ImageSize / Video for the size) -> voice_t with the sticker fields, or NULL. Thumbnails are
 * parsed like a video's (stripped inline JPEG + one real size up to 400 px, often WebP). The mime type only decides what we may do:
 * a static image/webp can be downloaded and decoded; Lottie (application/x-tgsticker) and video (video/webm) stickers are never
 * decoded or played, their thumbnail is shown instead. */
static voice_t *parse_sticker(const tgl_value *doc, const tgl_value *sa, const tgl_value *isz, const tgl_value *va)
{
    voice_t *v = parse_video(doc, va);
    const tgl_value *mt, *ss;
    if (!v)
        return NULL;
    if (isz && v->vw == 0) {
        int w = ival(vi(isz, "w", 0)), h = ival(vi(isz, "h", 0));
        if (w > 0 && h > 0 && w <= PH_MAX_DIM && h <= PH_MAX_DIM) { v->vw = w; v->vh = h; }
    }
    v->duration = 0;
    mt = vget(doc, "mime_type");
    if (mt && mt->kind == TGL_V_BYTES) {
        if (mt->nbytes == 10 && memcmp(mt->bytes, "image/webp", 10) == 0) v->skind = 1;
        else if (mt->nbytes == 23 && memcmp(mt->bytes, "application/x-tgsticker", 23) == 0) v->skind = 2;
        else if (mt->nbytes == 10 && memcmp(mt->bytes, "video/webm", 10) == 0) v->skind = 3;
    }
    v->smask = sa && vflag(sa, "mask") ? 1 : 0;
    ss = sa ? vget(sa, "stickerset") : NULL;
    if (ss && strcmp(vname(ss), "inputStickerSetID") == 0) {
        v->sset_id = vi(ss, "id", 0); v->sset_hash = vi(ss, "access_hash", 0);
    } else if (ss && strcmp(vname(ss), "inputStickerSetShortName") == 0) {
        const tgl_value *n = vget(ss, "short_name");
        if (n && n->kind == TGL_V_BYTES)
            tgl_client_copy_utf8(v->sset_name, sizeof v->sset_name, n->bytes, n->nbytes < 200 ? n->nbytes : 200);
    }
    return v;
}

/* ---- alternative versions of a video ---- */

static const tgl_value *doc_attr(const tgl_value *doc, const char *name)
{
    const tgl_value *at = vget(doc, "attributes");
    size_t i, n = vcount(at, 64);
    for (i = 0; i < n; i++)
        if (strcmp(vname(at->items[i]), name) == 0)
            return at->items[i];
    return NULL;
}

/* An MP4 version whose codec is, as far as announced, one we may play, of a size we can hold. *w / *h: its pixels. */
static int video_candidate(const tgl_value *doc, int limit, int *w, int *h)
{
    const tgl_value *va, *mt, *co;
    int64_t size;
    *w = *h = 0;
    if (!is(doc, "document") || !(va = doc_attr(doc, "documentAttributeVideo")))
        return 0;
    *w = ival(vi(va, "w", 0)); *h = ival(vi(va, "h", 0));
    mt = vget(doc, "mime_type");
    if (!mt || mt->kind != TGL_V_BYTES || !((mt->nbytes == 9 && memcmp(mt->bytes, "video/mp4", 9) == 0) ||
                                             (mt->nbytes == 15 && memcmp(mt->bytes, "video/quicktime", 15) == 0)))
        return 0;
    co = vget(va, "video_codec");
    if (co && co->kind == TGL_V_BYTES && co->nbytes &&
        !((co->nbytes >= 4 && memcmp(co->bytes, "h264", 4) == 0) || (co->nbytes >= 3 && memcmp(co->bytes, "avc", 3) == 0)))
        return 0;
    size = vi(doc, "size", 0);
    return size >= 0 && size <= limit;
}

/* The version to download instead of the original, or NULL to keep the original: only when the original is not surely fine for
 * this device; then the largest surely fine one, else (original impossible) the smallest one worth a try. */
static const tgl_value *pick_alt(const tgl_value *doc, const tgl_value *alts, int dev, int round)
{
    int limit = round ? TGL_MEDIA_MAX_ROUND : TGL_MEDIA_MAX_VIDEO, w, h, ok, bad;
    size_t i, n = vcount(alts, 16);
    const tgl_value *best = NULL, *small = NULL;
    int64_t best_area = 0, small_area = 0;
    if (dev < 0 || !n)
        return NULL;
    ok = video_candidate(doc, limit, &w, &h);
    if (ok && tgl_video_size_ok(w, h, (tgl_vdev)dev) == TGL_VPLAY_OK)
        return NULL;
    bad = !ok || tgl_video_size_verdict(w, h, (tgl_vdev)dev) == TGL_VTRY_NEVER;
    for (i = 0; i < n; i++) {
        const tgl_value *a = alts->items[i];
        int64_t area;
        if (!video_candidate(a, limit, &w, &h) || w <= 0 || h <= 0 || w > PH_MAX_DIM || h > PH_MAX_DIM)
            continue;
        area = (int64_t)w * h;
        if (tgl_video_size_ok(w, h, (tgl_vdev)dev) == TGL_VPLAY_OK && area > best_area) {
            best = a; best_area = area;
        } else if (tgl_video_size_verdict(w, h, (tgl_vdev)dev) != TGL_VTRY_NEVER && (!small || area < small_area)) {
            small = a; small_area = area;
        }
    }
    return best ? best : bad ? small : NULL;
}

static void set_alt(voice_t *v, const tgl_value *alt)
{
    const tgl_value *fr = vget(alt, "file_reference"), *va = doc_attr(alt, "documentAttributeVideo");
    int64_t size = vi(alt, "size", 0), dc = vi(alt, "dc_id", 0);
    if (!fr || fr->kind != TGL_V_BYTES || fr->nbytes > TGL_MEDIA_MAX_FILEREF || vi(alt, "id", 0) == 0)
        return;
    v->aid = vi(alt, "id", 0);
    v->ahash = vi(alt, "access_hash", 0);
    v->adc = dc < 0 || dc > 15 ? 0 : (int)dc;
    memcpy(v->aref, fr->bytes, fr->nbytes);
    v->anref = (int)fr->nbytes;
    v->asize = size < 0 || size > INT_MAX ? 0 : (int)size;
    v->aw = ival(vi(va, "w", 0)); v->ah = ival(vi(va, "h", 0));
}

/* tgl_image_kind of a document's mime type, TGL_IMAGE_NONE when it is not image/... */
static int image_mime(const tgl_value *doc)
{
    const tgl_value *mt = vget(doc, "mime_type");
    const char *p;
    size_t n;
    if (!mt || mt->kind != TGL_V_BYTES || mt->nbytes <= 6 || memcmp(mt->bytes, "image/", 6) != 0)
        return TGL_IMAGE_NONE;
    p = (const char *)mt->bytes + 6; n = mt->nbytes - 6;
    if (n == 4 && memcmp(p, "jpeg", 4) == 0) return TGL_IMAGE_JPEG;
    if (n == 3 && memcmp(p, "png", 3) == 0) return TGL_IMAGE_PNG;
    if (n == 3 && memcmp(p, "gif", 3) == 0) return TGL_IMAGE_GIF;
    if (n == 4 && memcmp(p, "webp", 4) == 0) return TGL_IMAGE_WEBP;
    if (n == 4 && (memcmp(p, "heic", 4) == 0 || memcmp(p, "heif", 4) == 0)) return TGL_IMAGE_HEIC;
    if (n == 4 && memcmp(p, "tiff", 4) == 0) return TGL_IMAGE_TIFF;
    if ((n == 3 && memcmp(p, "bmp", 3) == 0) || (n == 8 && memcmp(p, "x-ms-bmp", 8) == 0)) return TGL_IMAGE_BMP;
    return TGL_IMAGE_OTHER;
}

/* An MP4 "GIF" (documentAttributeAnimated) is a document with video fields. It is marked with the image kind "other" so that the
 * snapshot keeps those fields in the format it already has (the image block of a GIF message); it is never offered as a picture. */
static int gif_movie(const msg_t *m)
{
    return m->kind == TGL_MSG_GIF && m->vc && m->vc->ikind == TGL_IMAGE_OTHER && m->vc->vmime == 1;
}

static voice_t *parse_image(const tgl_value *doc, const tgl_value *isz, int kind)
{
    voice_t *v = parse_video(doc, NULL);
    if (!v)
        return NULL;
    if (isz) {
        int w = ival(vi(isz, "w", 0)), h = ival(vi(isz, "h", 0));
        if (w > 0 && h > 0 && w <= PH_MAX_DIM && h <= PH_MAX_DIM) { v->vw = w; v->vh = h; }
    }
    v->ikind = (uint8_t)kind;
    return v;
}

static void doc_from_vc(const voice_t *v, const char *alt, tgl_sticker_doc *d)
{
    memset(d, 0, sizeof *d);
    d->id = v->id; d->access_hash = v->hash; d->set_id = v->sset_id; d->set_hash = v->sset_hash;
    d->dc = v->dc; d->size = v->size; d->w = v->vw; d->h = v->vh; d->kind = v->skind; d->mask = v->smask;
    d->file_ref_len = v->nref;
    memcpy(d->file_ref, v->ref, (size_t)v->nref);
    if (v->tthumb[0]) {
        memcpy(d->thumb_type, v->tthumb, sizeof d->thumb_type);
        d->thumb_type[sizeof d->thumb_type - 1] = 0;
        d->thumb_w = v->ttw; d->thumb_h = v->tth;
    }
    memcpy(d->set_name, v->sset_name, sizeof d->set_name);
    if (alt)
        tgl_client_copy_utf8(d->alt, sizeof d->alt, (const uint8_t *)alt, strlen(alt));
}

static voice_t *vc_from_doc(const tgl_sticker_doc *d)
{
    voice_t *v = (voice_t *)calloc(1, sizeof *v);
    if (!v)
        return NULL;
    v->id = d->id; v->hash = d->access_hash; v->sset_id = d->set_id; v->sset_hash = d->set_hash;
    v->dc = d->dc; v->size = d->size; v->vw = d->w; v->vh = d->h; v->skind = (uint8_t)d->kind;
    v->nref = d->file_ref_len >= 0 && d->file_ref_len <= TGL_MEDIA_MAX_FILEREF ? d->file_ref_len : 0;
    memcpy(v->ref, d->file_ref, (size_t)v->nref);
    memcpy(v->tthumb, d->thumb_type, sizeof d->thumb_type);
    v->ttw = d->thumb_w; v->tth = d->thumb_h;
    memcpy(v->sset_name, d->set_name, sizeof v->sset_name);
    return v;
}

int tgl_chats_x_sticker_doc(const tgl_value *doc, tgl_sticker_doc *out)
{
    const tgl_value *attrs = doc ? vget(doc, "attributes") : NULL, *sa = NULL, *isz = NULL, *va = NULL, *alt;
    size_t i, n;
    voice_t *v;
    if (!is(doc, "document") || !attrs || attrs->kind != TGL_V_VECTOR)
        return 0;
    n = vcount(attrs, 16);
    for (i = 0; i < n; i++) {
        const char *an = vname(attrs->items[i]);
        if (strcmp(an, "documentAttributeSticker") == 0) sa = attrs->items[i];
        else if (strcmp(an, "documentAttributeImageSize") == 0) isz = attrs->items[i];
        else if (strcmp(an, "documentAttributeVideo") == 0) va = attrs->items[i];
    }
    if (!sa || !(v = parse_sticker(doc, sa, isz, va)))
        return 0;
    doc_from_vc(v, NULL, out);
    alt = vget(sa, "alt");
    if (alt && alt->kind == TGL_V_BYTES)
        tgl_client_copy_utf8(out->alt, sizeof out->alt, alt->bytes, alt->nbytes < 100 ? alt->nbytes : 100);
    free(v);
    return out->id != 0;
}

static void parse_media(const tgl_value *md, msg_t *m, int vdev)
{
    const char *n = vname(md);
    m->kind = TGL_MSG_TEXT;
    if (!md || strcmp(n, "messageMediaEmpty") == 0 || strcmp(n, "messageMediaWebPage") == 0)
        return;
    if (strcmp(n, "messageMediaPhoto") == 0) {
        m->kind = TGL_MSG_PHOTO;
        if (!vget(md, "ttl_seconds"))                 /* self-destructing photos are not downloaded */
            m->ph = parse_photo(vget(md, "photo"));
    } else if (strcmp(n, "messageMediaGeo") == 0 || strcmp(n, "messageMediaGeoLive") == 0) {
        m->kind = TGL_MSG_LOCATION;
    } else if (strcmp(n, "messageMediaVenue") == 0) {
        m->kind = TGL_MSG_LOCATION;
        text_of(vget(md, "title"), &m->media);
    } else if (strcmp(n, "messageMediaContact") == 0) {
        char t[420], f[200], l[200];
        const tgl_value *a = vget(md, "first_name"), *b = vget(md, "last_name");
        size_t nf = a && a->kind == TGL_V_BYTES ? tgl_client_copy_utf8(f, sizeof f, a->bytes, a->nbytes) : (f[0] = 0, 0);
        size_t nl = b && b->kind == TGL_V_BYTES ? tgl_client_copy_utf8(l, sizeof l, b->bytes, b->nbytes) : (l[0] = 0, 0);
        m->kind = TGL_MSG_CONTACT;
        snprintf(t, sizeof t, "%s%s%s", f, nf && nl ? " " : "", l);
        m->media = xdup(t);
    } else if (strcmp(n, "messageMediaPoll") == 0) {
        m->kind = TGL_MSG_POLL;
        text_of(vget(md, "poll.question.text"), &m->media);      /* previews, quotes and notifications */
        m->pl = tgl_poll_parse(md);
    } else if (strcmp(n, "messageMediaDocument") == 0) {
        const tgl_value *doc = vget(md, "document"), *at = doc ? vget(doc, "attributes") : NULL;
        size_t i, na = vcount(at, 64);
        int sticker = 0, anim = 0, round = vflag(md, "round"), video = vflag(md, "video"), voice = vflag(md, "voice"), audio = 0;
        const tgl_value *fname = NULL, *aattr = NULL, *vattr = NULL, *sattr = NULL, *iattr = NULL;
        if (!is(doc, "document")) {
            m->kind = TGL_MSG_OTHER;
            return;
        }
        for (i = 0; i < na; i++) {
            const tgl_value *a = at->items[i];
            const char *an = vname(a);
            if (strcmp(an, "documentAttributeSticker") == 0) { sticker = 1; sattr = a; }
            else if (strcmp(an, "documentAttributeImageSize") == 0) iattr = a;
            else if (strcmp(an, "documentAttributeAnimated") == 0) anim = 1;
            else if (strcmp(an, "documentAttributeVideo") == 0) { video = 1; vattr = a; if (vflag(a, "round_message")) round = 1; }
            else if (strcmp(an, "documentAttributeAudio") == 0) { audio = 1; aattr = a; if (vflag(a, "voice")) voice = 1; }
            else if (strcmp(an, "documentAttributeFilename") == 0) fname = vget(a, "file_name");
        }
        m->kind = sticker ? TGL_MSG_STICKER : anim ? TGL_MSG_GIF : round ? TGL_MSG_ROUND_VIDEO : video ? TGL_MSG_VIDEO :
                  voice ? TGL_MSG_VOICE : audio ? TGL_MSG_AUDIO : TGL_MSG_FILE;
        if (m->kind == TGL_MSG_FILE && fname && fname->kind == TGL_V_BYTES)
            m->media = dupn(fname->bytes, fname->nbytes < 512 ? fname->nbytes : 512);
        if (m->kind == TGL_MSG_STICKER) {            /* media = the alt emoji (the dialog list and notifications show it); the document is optional */
            const tgl_value *alt = sattr ? vget(sattr, "alt") : NULL;
            if (alt && alt->kind == TGL_V_BYTES && alt->nbytes > 0) {
                char t[64];
                tgl_client_copy_utf8(t, sizeof t, alt->bytes, alt->nbytes < 60 ? alt->nbytes : 60);
                m->media = xdup(t);
            }
            m->vc = parse_sticker(doc, sattr, iattr, vattr);
        }
        if (m->kind == TGL_MSG_VOICE && !vget(md, "ttl_seconds"))      /* self-destructing voice messages are not downloaded */
            m->vc = parse_voice(doc, aattr);
        else if ((m->kind == TGL_MSG_VIDEO || m->kind == TGL_MSG_ROUND_VIDEO) && !vget(md, "ttl_seconds")) {
            const tgl_value *alt = pick_alt(doc, vget(md, "alt_documents"), vdev, m->kind == TGL_MSG_ROUND_VIDEO);
            m->vc = parse_video(doc, vattr);
            if (m->vc && alt)
                set_alt(m->vc, alt);
        } else if ((m->kind == TGL_MSG_FILE || m->kind == TGL_MSG_GIF) && !vget(md, "ttl_seconds")) {
            int ik = image_mime(doc);
            if (ik && (m->kind == TGL_MSG_FILE || ik == TGL_IMAGE_GIF)) {
                m->vc = parse_image(doc, iattr, ik);
                if (!m->media && fname && fname->kind == TGL_V_BYTES)
                    m->media = dupn(fname->bytes, fname->nbytes < 512 ? fname->nbytes : 512);
                if (ik == TGL_IMAGE_GIF)
                    m->kind = TGL_MSG_GIF;               /* also one sent as a file: shown animated */
            } else if (m->kind == TGL_MSG_GIF) {
                m->vc = parse_video(doc, vattr);
                if (m->vc && m->vc->vmime == 1)
                    m->vc->ikind = TGL_IMAGE_OTHER;      /* see gif_movie() */
                else { free(m->vc); m->vc = NULL; }
            }
        }
        /* Every other file and music document keeps what is needed to download it (tgl_chats_message_file). */
        if ((m->kind == TGL_MSG_FILE || m->kind == TGL_MSG_AUDIO) && !m->vc && !vget(md, "ttl_seconds"))
            m->vc = parse_video(doc, NULL);
        if (m->kind == TGL_MSG_AUDIO && !m->media && fname && fname->kind == TGL_V_BYTES)
            m->media = dupn(fname->bytes, fname->nbytes < 512 ? fname->nbytes : 512);
    } else {
        m->kind = TGL_MSG_OTHER;
    }
}

static void parse_action(tgl_chats *s, const tgl_value *a, int64_t from, msg_t *m)
{
    const char *n = vname(a);
    char buf[640];
    m->service = TGL_SVC_OTHER;
    if (strcmp(n, "messageActionChatCreate") == 0) { m->service = TGL_SVC_GROUP_CREATED; text_of(vget(a, "title"), &m->sarg); }
    else if (strcmp(n, "messageActionChatEditTitle") == 0) { m->service = TGL_SVC_TITLE_CHANGED; text_of(vget(a, "title"), &m->sarg); }
    else if (strcmp(n, "messageActionChatEditPhoto") == 0) m->service = TGL_SVC_PHOTO_CHANGED;
    else if (strcmp(n, "messageActionChatDeletePhoto") == 0) m->service = TGL_SVC_PHOTO_REMOVED;
    else if (strcmp(n, "messageActionChatAddUser") == 0) {
        const tgl_value *us = vget(a, "users");
        if (vcount(us, 2) == 1 && us->items[0] && us->items[0]->i == from && from) {
            m->service = TGL_SVC_USER_JOINED;
        } else {
            m->service = TGL_SVC_USER_ADDED;
            join_names(s, us, buf, sizeof buf);
            m->sarg = xdup(buf);
        }
    } else if (strcmp(n, "messageActionChatDeleteUser") == 0) {
        int64_t u = vi(a, "user_id", 0);
        int pi;
        if (u == from && from) m->service = TGL_SVC_USER_LEFT;
        else {
            m->service = TGL_SVC_USER_REMOVED;
            pi = ht_find(s, TGL_PEER_USER, u);
            m->sarg = xdup(pi >= 0 ? cs(s->peers[pi].title) : "");
        }
    } else if (strcmp(n, "messageActionChatJoinedByLink") == 0 || strcmp(n, "messageActionChatJoinedByRequest") == 0)
        m->service = TGL_SVC_USER_JOINED;
    else if (strcmp(n, "messageActionChannelCreate") == 0) { m->service = TGL_SVC_CHANNEL_CREATED; text_of(vget(a, "title"), &m->sarg); }
    else if (strcmp(n, "messageActionChatMigrateTo") == 0 || strcmp(n, "messageActionChannelMigrateFrom") == 0)
        m->service = TGL_SVC_UPGRADED;
    else if (strcmp(n, "messageActionPinMessage") == 0) m->service = TGL_SVC_PINNED;
    else if (strcmp(n, "messageActionPhoneCall") == 0) {
        /* arg = one letter for why it ended (m missed, b busy, d connection lost, h hung up, - not said) and the talking time in seconds */
        const char *rn = vname(vget(a, "reason"));
        char buf[40];
        char c = strcmp(rn, "phoneCallDiscardReasonMissed") == 0 ? 'm' : strcmp(rn, "phoneCallDiscardReasonBusy") == 0 ? 'b' :
                 strcmp(rn, "phoneCallDiscardReasonDisconnect") == 0 ? 'd' : strcmp(rn, "phoneCallDiscardReasonHangup") == 0 ? 'h' : '-';
        int64_t dur = vi(a, "duration", 0);
        m->service = TGL_SVC_CALL;
        if (c != '-' || dur > 0) {                              /* nothing known: no arg, the plain "Call" line */
            snprintf(buf, sizeof buf, "%c%d", c, dur < 0 ? 0 : dur > 86400 ? 86400 : (int)dur);
            m->sarg = xdup(buf);
        }
    }
    else if (strcmp(n, "messageActionContactSignUp") == 0) m->service = TGL_SVC_CONTACT_JOINED;
    else if (strcmp(n, "messageActionCustomAction") == 0) { m->service = TGL_SVC_CUSTOM; text_of(vget(a, "message"), &m->sarg); }
}

/* Entities the server cannot recreate from plain text. Links, mentions, hashtags, e-mails and the like are detected again by
 * the server when a message is edited with plain text; bold, italic, code, hidden links, spoilers and so on are not. */
static int entities_need_keeping(const tgl_value *ents)
{
    size_t i, n = vcount(ents, 256);
    for (i = 0; i < n; i++) {
        const char *e = vname(ents->items[i]);
        if (strcmp(e, "messageEntityBold") == 0 || strcmp(e, "messageEntityItalic") == 0 || strcmp(e, "messageEntityCode") == 0 ||
            strcmp(e, "messageEntityPre") == 0 || strcmp(e, "messageEntityTextUrl") == 0 ||
            strcmp(e, "messageEntityMentionName") == 0 || strcmp(e, "messageEntityUnderline") == 0 ||
            strcmp(e, "messageEntityStrike") == 0 || strcmp(e, "messageEntitySpoiler") == 0 ||
            strcmp(e, "messageEntityBlockquote") == 0 || strcmp(e, "messageEntityCustomEmoji") == 0)
            return 1;
    }
    return 0;
}

/* messageFwdHeader: the origin as a peer (title looked up when shown, so it follows renames) and/or the name the header carries
 * (users who hide their account send only a name). */
static void parse_fwd(const tgl_value *f, msg_t *m)
{
    tgl_peer fp;
    const tgl_value *n;
    if (!is(f, "messageFwdHeader"))
        return;
    m->fwd = 1;
    if (peer_of(vget(f, "from_id"), &fp)) {
        m->fwd_type = (uint8_t)fp.type;
        m->fwd_id = fp.id;
    }
    n = vget(f, "from_name");
    if (n && n->kind == TGL_V_BYTES && n->nbytes)
        m->fwd_name = dupn(n->bytes, n->nbytes < 300 ? n->nbytes : 300);
}

/* messageReplyHeader -> m->reply_id. Only a reply inside the same chat is kept: a reply to another chat (reply_to_peer_id naming a
 * different peer) cannot be previewed or scrolled to, and a forum topic's own root (forum_topic, no real parent) is not a reply.
 * quote_text / quote_offset are ignored: the whole original is shown, as the 2013 client did. messageReplyStoryHeader: no id. */
static void parse_reply(const tgl_value *h, tgl_peer chat, msg_t *m)
{
    tgl_peer rp;
    int64_t id;
    m->reply_id = 0;
    if (!is(h, "messageReplyHeader") || !vget(h, "reply_to_msg_id"))
        return;
    id = vi(h, "reply_to_msg_id", 0);
    if (id <= 0 || id > INT_MAX)
        return;
    if (vget(h, "reply_to_peer_id") && peer_of(vget(h, "reply_to_peer_id"), &rp) && !peq(rp, chat))
        return;
    if (vflag(h, "forum_topic") && (!vget(h, "reply_to_top_id") || vi(h, "reply_to_top_id", 0) == id))
        return;
    m->reply_id = (int)id;
}

/* Parses Message into m (owned strings). *key = the dialog it belongs to. 0 = skip (empty, invalid). */
static int msg_parse(tgl_chats *s, const tgl_value *v, msg_t *m, tgl_peer *key)
{
    const char *nm = vname(v);
    int svc = strcmp(nm, "messageService") == 0;
    int64_t id, date, me = self_id(s);
    tgl_peer pp, fr;
    int has_from, out;
    memset(m, 0, sizeof *m);
    if (!svc && strcmp(nm, "message") != 0)
        return 0;
    id = vi(v, "id", 0);
    if (id <= 0 || id > INT_MAX || !peer_of(vget(v, "peer_id"), &pp))
        return 0;
    date = vi(v, "date", 0);
    out = vflag(v, "out");
    has_from = peer_of(vget(v, "from_id"), &fr) && fr.type != TGL_PEER_GROUP;
    *key = pp;
    if (pp.type == TGL_PEER_USER && !out && me && pp.id == me && has_from && fr.type == TGL_PEER_USER && fr.id != me)
        *key = fr;                                /* legacy form: incoming private message addressed to us */
    m->id = (int)id;
    m->date = date < 0 ? 0 : ival(date);
    m->out = out ? 1 : 0;
    m->silent = vflag(v, "silent") ? 1 : 0;
    m->from_sched = vflag(v, "from_scheduled") ? 1 : 0;
    if (is_saved(s, *key))
        m->out = vget(v, "fwd_from") ? 0 : 1;      /* own messages, except forwarded ones */
    if (has_from) m->from_id = fr.id;
    else if (out || (m->out && is_saved(s, *key))) m->from_id = me;
    else if (pp.type == TGL_PEER_USER) m->from_id = key->id;
    else if (pp.type == TGL_PEER_CHANNEL && vflag(v, "post")) m->from_id = pp.id;
    m->noforwards = vflag(v, "noforwards") ? 1 : 0;
    m->group = vi(v, "grouped_id", 0);
    parse_reply(vget(v, "reply_to"), *key, m);
    m->top = tgl_thread_top(vget(v, "reply_to"), *key);
    if (svc) {
        m->kind = TGL_MSG_SERVICE;
        parse_action(s, vget(v, "action"), m->from_id, m);
    } else {
        const tgl_value *t = vget(v, "message");
        parse_media(vget(v, "media"), m, s->vdev);
        m->mentioned = vflag(v, "mentioned") && !m->out ? 1 : 0;
        secret_strip(vget(v, "media"), m);
        m->media_unread = vflag(v, "media_unread") ? 1 : 0;
        if (t && t->kind == TGL_V_BYTES)
            m->text = dupn(t->bytes, t->nbytes < MAX_TEXT_BYTES ? t->nbytes : MAX_TEXT_BYTES);
        m->edit_date = vget(v, "edit_date") ? ival(vi(v, "edit_date", 0)) : 0;
        if (m->edit_date < 0)
            m->edit_date = 0;
        m->edit_hide = vflag(v, "edit_hide") ? 1 : 0;
        m->edited = vget(v, "edit_date") && !m->edit_hide ? 1 : 0;       /* edit_hide: the server asks not to show it */
        m->has_ent = entities_need_keeping(vget(v, "entities"));
        if (!m->ttl && !m->expired)
            m->fmt = tgl_fmt_parse(vget(v, "entities"), m->text);
        m->rx = tgl_react_parse(vget(v, "reactions"));
        if (!m->ttl && !m->expired)
            m->mk = tgl_markup_parse(vget(v, "reply_markup"), vget(v, "via_bot_id") ? vi(v, "via_bot_id", 0) : m->from_id,
                                     vflag(v, "mentioned"));
        parse_fwd(vget(v, "fwd_from"), m);
        m->th = tgl_replies_parse(vget(v, "replies"));
    }
    return 1;
}

static int msg_cmp_id(const void *a, const void *b)
{
    int x = ((const msg_t *)a)->id, y = ((const msg_t *)b)->id;
    return x < y ? -1 : x > y;
}

/* Parses a vector of Message belonging to `want` (or any when want==NULL) into a sorted, unique array. */
static size_t parse_msgs(tgl_chats *s, const tgl_value *vec, const tgl_peer *want, msg_t **out, size_t *raw)
{
    size_t i, n = vcount(vec, MAX_ITEMS), k = 0, j;
    msg_t *a = (msg_t *)calloc(n ? n : 1, sizeof *a);
    *out = a;
    *raw = n;
    if (!a)
        return 0;
    for (i = 0; i < n; i++) {
        tgl_peer key;
        msg_t m;
        if (!msg_parse(s, vec->items[i], &m, &key))
            continue;
        if (want && !peq(*want, key)) {
            msg_free(&m);
            continue;
        }
        a[k++] = m;
    }
    qsort(a, k, sizeof *a, msg_cmp_id);
    for (i = j = 0; i < k; i++) {                 /* drop duplicate ids */
        if (j && a[j - 1].id == a[i].id)
            msg_free(&a[i]);
        else
            a[j++] = a[i];
    }
    return j;
}

/* ------------------------------------------------------------------ tombstones (deletions seen by updates) */

static void tomb_add(tgl_chats *s, int type, int64_t cid, int id)
{
    tomb_t *t;
    size_t i;
    if (s->tomb_n < MAX_TOMB) {
        i = (s->tomb_head + s->tomb_n) % MAX_TOMB;
        s->tomb_n++;
    } else {
        i = s->tomb_head;
        s->tomb_head = (s->tomb_head + 1) % MAX_TOMB;
    }
    t = &s->tomb[i];
    t->type = type; t->cid = cid; t->id = id; t->seq = s->seq;
}

static int tomb_has(const tgl_chats *s, tgl_peer key, int id, unsigned since)
{
    size_t i;
    int type = key.type == TGL_PEER_CHANNEL ? TGL_PEER_CHANNEL : 0;
    int64_t cid = type ? key.id : 0;
    for (i = 0; i < s->tomb_n; i++) {
        const tomb_t *t = &s->tomb[(s->tomb_head + i) % MAX_TOMB];
        if (t->id == id && t->type == type && t->cid == cid && t->seq > since)
            return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ store lifecycle */

static void h_clear(tgl_chats *s)
{
    size_t i;
    for (i = 0; i < s->hn; i++)
        msg_free(&s->h[i]);
    s->hn = 0;
    s->hist_loaded = s->hist_complete = s->hist_stale = 0;
    s->more.detached = 0;
    thr_reset(s);
}

static void rc_free(rchat_t *r)
{
    size_t i;
    for (i = 0; i < r->n; i++)
        msg_free(&r->m[i]);
    free(r->m);
    memset(r, 0, sizeof *r);
}

static void vup_free(vup_t *v)
{
    if (!v)
        return;
    if (v->data) {
        tgl_wipe(v->data, v->len);                 /* the user's speech */
        free(v->data);
    }
    free(v->name);
    free(v->mref);
    if (v->f)
        fclose(v->f);
    if (v->path) {
        remove(v->path);
        free(v->path);
    }
    if (v->thumb) {
        tgl_wipe(v->thumb, v->thumb_len);
        free(v->thumb);
    }
    free(v);
}

static void pend_free(pend_t *p)
{
    sfree(&p->text);
    free(p->fmt);
    vup_free(p->vu);
    free(p->stk);
    free(p->stkv);
    free(p->gif);
    memset(p, 0, sizeof *p);
}

tgl_chats *tgl_chats_new(tgl_client *c)
{
    tgl_chats *s;
    if (!c)
        return NULL;
    s = (tgl_chats *)calloc(1, sizeof *s);
    if (!s)
        return NULL;
    s->c = c;
    s->vdev = -1;
    s->timeout_ms = CALL_TIMEOUT_MS;
    s->up_big = UP_BIG;
    s->next_local = 1;
    s->defaults_stale = 1;
    tgl_reactn_settings_default(&s->rn.set);
    return s;
}

void tgl_chats_set_video_device(tgl_chats *s, tgl_vdev dev)
{
    if (s)
        s->vdev = (int)dev;
}

void tgl_chats_clear(tgl_chats *s)
{
    size_t i;
    if (!s)
        return;
    if (s->stk.clear)
        s->stk.clear(s->stk.ctx);
    if (s->gifs.clear)
        s->gifs.clear(s->gifs.ctx);
    e2e_forget(s);
    h_clear(s);
    thr_clear_all(s);
    tgl_react_state_clear(&s->react);
    rn_clear(s);
    tgl_sched_state_clear(&s->sched);
    s->next_silent = 0;
    tgl_bots_state_clear(&s->bots);
    tgl_poll_state_clear(&s->polls);
    sfree(&s->copied);
    free(s->copied_fmt);
    s->copied_fmt = NULL;
    for (i = 0; i < s->nd; i++)
        msg_free(&s->dl[i].last);
    s->nd = 0;
    for (i = 0; i < s->npd; i++)
        pend_free(&s->pd[i]);
    s->npd = 0;
    for (i = 0; i < s->np; i++) {
        sfree(&s->peers[i].title); sfree(&s->peers[i].first); sfree(&s->peers[i].last);
        sfree(&s->peers[i].uname); sfree(&s->peers[i].phone); sfree(&s->peers[i].about); sfree(&s->peers[i].invite);
    }
    s->np = 0;
    free(s->pp.ph);
    memset(&s->pp, 0, sizeof s->pp);
    sh_reset(s);
    more_clear(s);
    s->dq_n = 0;
    for (i = 0; i < s->nrc; i++)
        rc_free(&s->rc[i]);
    s->nrc = 0;
    s->contacts_loaded = s->ct_dirty = s->dialogs_fresh = s->imported = 0;
    s->nct = 0;
    if (s->ht)
        memset(s->ht, 0, s->hcap * sizeof *s->ht);
    memset(&s->common, 0, sizeof s->common);
    s->stale_dialogs = s->dialogs_loaded = s->dialogs_complete = 0;
    s->has_off = s->off_date = s->off_id = 0;
    memset(&s->off_peer, 0, sizeof s->off_peer);
    s->a_stale = s->a_loaded = s->a_complete = s->a_fresh = 0;
    s->a_has_off = s->a_off_date = s->a_off_id = 0;
    memset(&s->a_off_peer, 0, sizeof s->a_off_peer);
    s->af_present = s->af_unread = s->af_chats = 0;
    s->flood_until = 0;
    s->cln = 0; s->cl_loaded = s->cl_complete = 0;
    memset(&s->open, 0, sizeof s->open);
    for (i = 0; i < s->rp_n; i++) { sfree(&s->rp[i].text); sfree(&s->rp[i].media); }
    s->rp_n = s->rp_head = 0; s->rp_next_ms = 0;
    s->tomb_n = s->tomb_head = 0;
    s->self_id = 0;
    tgl_chats_notify_discard(s);
    s->seen_n = s->seen_head = 0;
    memset(s->def_mute, 0, sizeof s->def_mute);
    s->defaults_stale = 1;
    memset(s->sec, 0, sizeof s->sec);           /* the stored blob stays: tgl_chats_secret_forget removes it */
    s->sec_n = 0; s->sec_loaded = s->sec_unsaved = 0; s->sec_retry_ms = 0;
    bump_d(s); bump_m(s);
}

void tgl_chats_free(tgl_chats *s)
{
    if (!s)
        return;
    tgl_chats_clear(s);
    e2e_destroy(s);
    free(s->peers); free(s->ht); free(s->dl); free(s->h); free(s->pd); free(s->ct); free(s->cl);
    free(s);
}

void tgl_chats_test_arm(tgl_chats *s)                     /* tests: behave as after the first complete dialog load */
{
    if (s)
        s->dialogs_loaded = s->dialogs_fresh = 1;
}

void tgl_chats_set_upload_big(tgl_chats *s, size_t n)      /* tests: lowers the saveBigFilePart threshold */
{
    if (s && n > 0)
        s->up_big = n;
}

void tgl_chats_set_timeout_ms(tgl_chats *s, int ms)      /* tests */
{
    if (s && ms > 0)
        s->timeout_ms = ms;
}

unsigned tgl_chats_dialogs_rev(const tgl_chats *s) { return s ? s->drev : 0; }
unsigned tgl_chats_messages_rev(const tgl_chats *s) { return s ? s->mrev : 0; }

/* ------------------------------------------------------------------ dialogs array */

static int dl_find(const tgl_chats *s, int pidx)
{
    size_t i;
    for (i = 0; i < s->nd; i++)
        if (s->dl[i].pidx == pidx)
            return (int)i;
    return -1;
}

static int dl_cmp(const dlg_t *a, const dlg_t *b)
{
    int da = a->has_last ? a->last.date : 0, db = b->has_last ? b->last.date : 0;
    if (a->archived != b->archived)
        return a->archived ? 1 : -1;
    if (a->pinned != b->pinned)
        return a->pinned ? -1 : 1;
    if (a->pinned && a->pin_order != b->pin_order)
        return a->pin_order < b->pin_order ? -1 : 1;
    if (da != db)
        return da > db ? -1 : 1;
    if (a->has_last && b->has_last && a->last.id != b->last.id)
        return a->last.id > b->last.id ? -1 : 1;
    return a->pidx < b->pidx ? -1 : a->pidx > b->pidx;
}

static int dl_qcmp(const void *a, const void *b) { return dl_cmp((const dlg_t *)a, (const dlg_t *)b); }

/* Index of the first archived row = number of main rows (the array is sorted with archived rows last). */
static size_t dl_nmain(const tgl_chats *s)
{
    size_t lo = 0, hi = s->nd;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (s->dl[mid].archived) hi = mid; else lo = mid + 1;
    }
    return lo;
}

static void dl_trim(tgl_chats *s)
{
    while (s->nd - dl_nmain(s) > TGL_CHATS_MAX_ARCHIVED) {       /* the oldest archived rows go first */
        msg_free(&s->dl[s->nd - 1].last);
        s->nd--;
    }
    while (dl_nmain(s) > TGL_CHATS_MAX_DIALOGS) {
        size_t m = dl_nmain(s) - 1;
        msg_free(&s->dl[m].last);
        memmove(&s->dl[m], &s->dl[m + 1], (s->nd - 1 - m) * sizeof s->dl[0]);
        s->nd--;
    }
}

static void dl_resort(tgl_chats *s)
{
    if (s->nd > 1)
        qsort(s->dl, s->nd, sizeof *s->dl, dl_qcmp);
    dl_trim(s);
}

static void dl_reposition(tgl_chats *s, size_t i)
{
    dlg_t d = s->dl[i];
    size_t lo = 0, hi = s->nd - 1;
    memmove(&s->dl[i], &s->dl[i + 1], (s->nd - 1 - i) * sizeof d);
    while (lo < hi) {                                  /* first position whose element sorts after d */
        size_t mid = (lo + hi) / 2;
        if (dl_cmp(&s->dl[mid], &d) <= 0) lo = mid + 1; else hi = mid;
    }
    memmove(&s->dl[lo + 1], &s->dl[lo], (s->nd - 1 - lo) * sizeof d);
    s->dl[lo] = d;
}

static int dl_add(tgl_chats *s, int pidx)
{
    dlg_t *d;
    if (s->nd + 1 > s->capd) {
        size_t nc = s->capd ? s->capd * 2 : 64;
        dlg_t *n = (dlg_t *)realloc(s->dl, nc * sizeof *n);
        if (!n)
            return -1;
        s->dl = n; s->capd = nc;
    }
    d = &s->dl[s->nd];
    memset(d, 0, sizeof *d);
    d->pidx = pidx;
    s->nd++;
    return (int)(s->nd - 1);
}

static void dl_remove(tgl_chats *s, size_t i)
{
    msg_free(&s->dl[i].last);
    memmove(&s->dl[i], &s->dl[i + 1], (s->nd - 1 - i) * sizeof s->dl[0]);
    s->nd--;
}

/* ------------------------------------------------------------------ history array */

static size_t h_pos(const tgl_chats *s, int id, int *found)
{
    size_t lo = 0, hi = s->hn;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (s->h[mid].id < id) lo = mid + 1; else hi = mid;
    }
    *found = lo < s->hn && s->h[lo].id == id;
    return lo;
}

static int h_reserve(tgl_chats *s, size_t n)
{
    if (n > s->caph) {
        size_t nc = s->caph ? s->caph * 2 : 64;
        msg_t *p;
        while (nc < n)
            nc *= 2;
        p = (msg_t *)realloc(s->h, nc * sizeof *p);
        if (!p)
            return 0;
        s->h = p; s->caph = nc;
    }
    return 1;
}

static void h_cap(tgl_chats *s)
{
    size_t over;
    if (s->hn <= TGL_CHATS_MAX_MESSAGES)
        return;
    over = s->hn - TGL_CHATS_MAX_MESSAGES;
    {
        size_t i;
        for (i = 0; i < over; i++)
            msg_free(&s->h[i]);
    }
    memmove(s->h, s->h + over, (s->hn - over) * sizeof *s->h);
    s->hn -= over;
    s->hist_complete = 0;
}

/* Inserts or replaces by id; takes ownership of *m. Keeps the local_id of the message it replaces. */
static void h_put(tgl_chats *s, msg_t *m)
{
    int found;
    size_t i = h_pos(s, m->id, &found);
    if (found) {
        if (!m->local_id)
            m->local_id = s->h[i].local_id;
        m->pl = tgl_poll_keep_mine(m->pl, s->h[i].pl);
        tgl_replies_keep(m->th, s->h[i].th);
        msg_free(&s->h[i]);
        s->h[i] = *m;
    } else {
        if (!h_reserve(s, s->hn + 1)) {
            msg_free(m);
            return;
        }
        memmove(&s->h[i + 1], &s->h[i], (s->hn - i) * sizeof *s->h);
        s->h[i] = *m;
        s->hn++;
        h_cap(s);
    }
    memset(m, 0, sizeof *m);
}

static void h_remove(tgl_chats *s, size_t i)
{
    msg_free(&s->h[i]);
    memmove(&s->h[i], &s->h[i + 1], (s->hn - 1 - i) * sizeof *s->h);
    s->hn--;
}

/* ------------------------------------------------------------------ remembered chats (LRU) */

static int rc_find(const tgl_chats *s, tgl_peer key)
{
    size_t i;
    for (i = 0; i < s->nrc; i++)
        if (peq(s->rc[i].key, key))
            return (int)i;
    return -1;
}

static void rc_drop(tgl_chats *s, size_t i)
{
    rc_free(&s->rc[i]);
    memmove(&s->rc[i], &s->rc[i + 1], (s->nrc - 1 - i) * sizeof s->rc[0]);
    s->nrc--;
    memset(&s->rc[s->nrc], 0, sizeof s->rc[0]);
    s->crev++;
}

/* The open chat is going away: keeps its newest messages (moved out of the history array). */
static void rc_remember(tgl_chats *s)
{
    size_t k, i, oldest = 0;
    rchat_t *r;
    int ri;
    if (s->open.type == TGL_PEER_NONE || !s->hist_loaded || s->hn == 0 || s->more.detached || s->thr.on)
        return;
    ri = rc_find(s, s->open);
    if (ri >= 0)
        rc_drop(s, (size_t)ri);
    if (s->nrc >= TGL_CACHE_MAX_CHATS) {                 /* evict the least recently used */
        for (i = 1; i < s->nrc; i++)
            if ((int)(s->rc[i].stamp - s->rc[oldest].stamp) < 0)
                oldest = i;
        rc_drop(s, oldest);
    }
    k = s->hn < TGL_CACHE_MAX_MESSAGES ? s->hn : TGL_CACHE_MAX_MESSAGES;
    r = &s->rc[s->nrc];
    memset(r, 0, sizeof *r);
    r->m = (msg_t *)calloc(k, sizeof *r->m);
    if (!r->m)
        return;
    memcpy(r->m, s->h + (s->hn - k), k * sizeof *r->m);
    memset(s->h + (s->hn - k), 0, k * sizeof *r->m);    /* ownership moved */
    for (i = 0; i < k; i++)
        r->m[i].touch = 0;
    r->n = k;
    r->key = s->open;
    r->complete = s->hist_complete && s->hn <= TGL_CACHE_MAX_MESSAGES;
    r->stamp = ++s->rc_stamp;
    s->nrc++;
    s->crev++;
}

/* Opening a remembered chat: its messages become the (stale) history again. */
static void rc_restore(tgl_chats *s, tgl_peer key)
{
    int ri = rc_find(s, key);
    rchat_t *r;
    if (ri < 0)
        return;
    r = &s->rc[ri];
    if (!h_reserve(s, r->n + 1))
        return;
    memcpy(s->h, r->m, r->n * sizeof *r->m);
    s->hn = r->n;
    memset(r->m, 0, r->n * sizeof *r->m);
    s->hist_loaded = 1; s->hist_stale = 1; s->hist_complete = r->complete;
    rc_drop(s, (size_t)ri);
}

static void rc_put(tgl_chats *s, size_t ri, msg_t *m)            /* inserts or replaces by id; takes ownership */
{
    rchat_t *r = &s->rc[ri];
    size_t lo = 0, hi = r->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (r->m[mid].id < m->id) lo = mid + 1; else hi = mid;
    }
    if (lo < r->n && r->m[lo].id == m->id) {
        if (!m->local_id)
            m->local_id = r->m[lo].local_id;
        tgl_replies_keep(m->th, r->m[lo].th);
        msg_free(&r->m[lo]);
        r->m[lo] = *m;
    } else {
        msg_t *np;
        if (r->n >= TGL_CACHE_MAX_MESSAGES) {              /* trimmed: the beginning is no longer in the list */
            if (lo == 0) {
                msg_free(m);
                return;
            }
            msg_free(&r->m[0]);
            memmove(&r->m[0], &r->m[1], (r->n - 1) * sizeof r->m[0]);
            r->n--; lo--;
            r->complete = 0;
        }
        np = (msg_t *)realloc(r->m, (r->n + 1) * sizeof *np);
        if (!np) {
            msg_free(m);
            return;
        }
        r->m = np;
        memmove(&r->m[lo + 1], &r->m[lo], (r->n - lo) * sizeof r->m[0]);
        r->m[lo] = *m;
        r->n++;
    }
    memset(m, 0, sizeof *m);
    r->m[lo].touch = 0;
    s->crev++;
}

/* A box delivered a message while the chat is not open: appended when the pts were exact, else the chat is forgotten. */
static void rc_new(tgl_chats *s, tgl_peer key, const msg_t *m, int tracked)
{
    int ri = rc_find(s, key);
    msg_t c;
    if (ri < 0)
        return;
    if (!tracked) {
        rc_drop(s, (size_t)ri);
        return;
    }
    msg_copy(&c, m);
    rc_put(s, (size_t)ri, &c);
    msg_free(&c);
}

static void rc_edit(tgl_chats *s, tgl_peer key, const msg_t *m)
{
    int ri = rc_find(s, key);
    size_t i;
    msg_t c;
    if (ri < 0)
        return;
    for (i = 0; i < s->rc[ri].n; i++)
        if (s->rc[ri].m[i].id == m->id) {
            msg_copy(&c, m);
            if (!c.edit_hide)
                c.edited = 1;
            rc_put(s, (size_t)ri, &c);
            msg_free(&c);
            return;
        }
}

/* Returns 1 if a remembered chat held the message (its unread counter is then corrected exactly). */
static int rc_delete(tgl_chats *s, tgl_peer box, int id)
{
    size_t k, i;
    int found = 0;
    for (k = 0; k < s->nrc; k++) {
        rchat_t *r = &s->rc[k];
        if ((box.type == TGL_PEER_CHANNEL) != (r->key.type == TGL_PEER_CHANNEL))
            continue;
        if (box.type == TGL_PEER_CHANNEL && box.id != r->key.id)
            continue;
        for (i = 0; i < r->n; i++)
            if (r->m[i].id == id) {
                int pi = ht_find(s, r->key.type, r->key.id), di = pi >= 0 ? dl_find(s, pi) : -1;
                if (di >= 0 && !r->m[i].out && id > s->peers[pi].read_in && s->dl[di].unread > 0) {
                    s->dl[di].unread--;
                    s->dl[di].touch = s->seq;
                    bump_d(s);
                }
                msg_free(&r->m[i]);
                memmove(&r->m[i], &r->m[i + 1], (r->n - 1 - i) * sizeof r->m[0]);
                r->n--;
                s->crev++;
                found = 1;
                break;
            }
    }
    return found;
}

/* ------------------------------------------------------------------ pending messages */

static int pend_find(const tgl_chats *s, int64_t local_id)
{
    size_t i;
    for (i = 0; i < s->npd; i++)
        if (s->pd[i].local_id == local_id)
            return (int)i;
    return -1;
}

static void pend_purge(tgl_chats *s)
{
    size_t i = 0;
    while (i < s->npd) {
        if (s->pd[i].done) {
            sent_t *t = &s->sent[s->nsent++ % SENT_RING];
            t->local_id = s->pd[i].local_id; t->key = s->pd[i].key; t->id = s->pd[i].hint;
            pend_free(&s->pd[i]);
            memmove(&s->pd[i], &s->pd[i + 1], (s->npd - 1 - i) * sizeof s->pd[0]);
            s->npd--;
            memset(&s->pd[s->npd], 0, sizeof s->pd[0]);
            bump_m(s);
        } else {
            i++;
        }
    }
}

int tgl_chats_sent_id(const tgl_chats *s, int64_t local_id, tgl_peer *peer, int *id)
{
    size_t i;
    int pi;
    if (!s || local_id <= 0)
        return -1;
    pi = pend_find(s, local_id);
    if (pi >= 0 && (!s->pd[pi].done || !s->pd[pi].hint))
        return s->pd[pi].done ? -1 : 0;
    if (pi >= 0) {
        *peer = s->pd[pi].key; *id = s->pd[pi].hint;
        return 1;
    }
    for (i = 0; i < SENT_RING; i++)
        if (s->sent[i].local_id == local_id && s->sent[i].id > 0) {
            *peer = s->sent[i].key; *id = s->sent[i].id;
            return 1;
        }
    return -1;
}

static void mark_hist_stale(tgl_chats *s) { s->hist_stale = 1; bump_m(s); }

/* ------------------------------------------------------------------ applying new/edited/deleted messages */

static void dialogs_stale(tgl_chats *s)
{
    if (s->dialogs_loaded)
        s->stale_dialogs = 1;
    if (s->a_loaded)                              /* a chat may have moved into or out of the archive while we were blind */
        s->a_stale = 1;
}

static void dlg_dirty(tgl_chats *s, tgl_peer key)
{
    int pi = ht_find(s, key.type, key.id), di;
    if (pi < 0 || (di = dl_find(s, pi)) < 0) {
        dialogs_stale(s);
        return;
    }
    s->dl[di].dirty = 1;
    bump_d(s);
}

/* ------------------------------------------------------------------ notification events */

/* Class of a peer for the default notification settings: 0 users, 1 groups and supergroups, 2 broadcast channels. */
static int notify_class(const peer_t *p)
{
    return p->type == TGL_PEER_USER ? 0 : (p->type == TGL_PEER_CHANNEL && p->broadcast) ? 2 : 1;
}

/* The chat's own setting wins (also "not muted"); without one the default of its class applies. */
static int peer_muted(const tgl_chats *s, const peer_t *p)
{
    int64_t now = (int64_t)time(NULL);
    return (p->mute_set ? p->mute_until : s->def_mute[notify_class(p)]) > now;
}

static int seen_has(const tgl_chats *s, int type, int64_t id, int msg)
{
    size_t i;
    for (i = 0; i < s->seen_n; i++)
        if (s->seen[i].type == type && s->seen[i].id == id && s->seen[i].msg == msg)
            return 1;
    return 0;
}

static void seen_add(tgl_chats *s, int type, int64_t id, int msg)
{
    seen_t *e;
    if (s->seen_n < NQ_SEEN)
        e = &s->seen[s->seen_n++];
    else {
        e = &s->seen[s->seen_head];
        s->seen_head = (s->seen_head + 1) % NQ_SEEN;
    }
    e->type = type; e->id = id; e->msg = msg;
}

static void nq_copy(char *dst, size_t cap, const char *src)
{
    tgl_client_copy_utf8(dst, cap, (const uint8_t *)cs(src), strlen(cs(src)));
}

/* Everything that must hold before a message of chat p may produce an event. Each refusal is counted by reason, so that the app
 * can tell "nothing arrived" from "everything was refused" (counters only, no ids, no texts). */
static int notify_eligible(tgl_chats *s, const peer_t *p, const msg_t *m)
{
    int64_t me = self_id(s);
    if (!s->dialogs_fresh) {                     /* initial load, or only a snapshot so far: mute state may be wrong */
        s->nstat[TGL_NSTAT_EARLY]++;
        return 0;
    }
    /* a reminder going off: ours and in Saved Messages, yet it is the one thing there that must ring */
    int reminder = m->from_sched && me && p->type == TGL_PEER_USER && p->id == me;
    if ((m->out && !reminder) || m->kind == TGL_MSG_SERVICE || m->id <= 0) {
        s->nstat[m->kind == TGL_MSG_SERVICE ? TGL_NSTAT_SERVICE : TGL_NSTAT_OWN]++;
        return 0;
    }
    if (!reminder && me && (m->from_id == me || (p->type == TGL_PEER_USER && p->id == me))) {
        s->nstat[TGL_NSTAT_OWN]++;               /* own message, or Saved Messages */
        return 0;
    }
    if (p->hidden || p->deleted) {
        s->nstat[TGL_NSTAT_HIDDEN]++;
        return 0;
    }
    if (m->id <= p->read_in) {
        s->nstat[TGL_NSTAT_READ]++;
        return 0;
    }
    if (peer_muted(s, p)) {
        s->nstat[TGL_NSTAT_MUTED]++;
        return 0;
    }
    return 1;
}

static void nq_push(tgl_chats *s, const peer_t *p, const msg_t *m, int count)
{
    tgl_notify_event *e;
    int pi;
    if (seen_has(s, p->type, p->id, m->id)) {
        s->nstat[TGL_NSTAT_DUPLICATE]++;
        return;
    }
    s->nstat[m->silent ? TGL_NSTAT_QUEUED_SILENT : TGL_NSTAT_QUEUED]++;
    seen_add(s, p->type, p->id, m->id);
    if (s->nq_n == TGL_NOTIFY_QUEUE) {           /* overflow: the oldest goes, but it still counts in a summary */
        s->nq_dropped += s->nq[0].count;
        memmove(&s->nq[0], &s->nq[1], (TGL_NOTIFY_QUEUE - 1) * sizeof s->nq[0]);
        s->nq_n--;
    }
    e = &s->nq[s->nq_n++];
    memset(e, 0, sizeof *e);
    e->peer.type = (tgl_peer_type)p->type; e->peer.id = p->id;
    e->msg_id = m->id; e->date = m->date;
    e->count = count < 1 ? 1 : count > 9999 ? 9999 : count;
    e->silent = m->silent;
    e->is_group = p->type == TGL_PEER_GROUP || (p->type == TGL_PEER_CHANNEL && !p->broadcast);
    e->kind = (tgl_msg_kind)m->kind;
    nq_copy(e->title, sizeof e->title, p->title);
    if (p->type == TGL_PEER_USER || !m->from_id)
        nq_copy(e->sender, sizeof e->sender, p->title);
    else {
        pi = ht_find(s, TGL_PEER_USER, m->from_id);
        if (pi < 0)
            pi = ht_find(s, TGL_PEER_CHANNEL, m->from_id);
        nq_copy(e->sender, sizeof e->sender, pi >= 0 ? s->peers[pi].title : p->title);
    }
    e->ttl = m->ttl; e->expired = m->expired;
    if (!m->ttl && !m->expired)                  /* disappearing media: the words only, no caption */
    {
        char *hidden = tgl_fmt_mask(m->text, m->fmt);       /* a spoiler stays covered on the lock screen */
        nq_copy(e->text, sizeof e->text, hidden ? hidden : m->text && m->text[0] ? m->text : m->media);
        sfree(&hidden);
    }
}

/* A live message of dialog `key` (updates). */
static void notify_live(tgl_chats *s, tgl_peer key, const msg_t *m)
{
    int pi = ht_find(s, key.type, key.id);
    if (pi < 0 || !s->dialogs_loaded) {
        s->nstat[TGL_NSTAT_EARLY]++;
        return;
    }
    if (s->af_present && !tgl_chats_archive_complete(s)) {
        /* An archive exists and we have not seen all of it: a chat we know nothing about may be an archived, muted one, and its
         * mute state is not in the update. Wait for the dialog answer (dlg_merge releases the event) instead of buzzing wrongly. */
        int di = dl_find(s, pi);
        if (di < 0 || s->dl[di].unconfirmed) {
            if (di >= 0 && !m->out && m->id > 0)
                s->dl[di].held = m->id;
            return;
        }
    }
    if (s->peers[pi].type == TGL_PEER_CHANNEL && s->peers[pi].left && dl_find(s, pi) < 0)
        return;
    if (!notify_eligible(s, &s->peers[pi], m))
        return;
    nq_push(s, &s->peers[pi], m, 1);
}

/* Removes queued events of a chat whose messages were read (id <= max_id) or deleted (max_id = id, exact = 1). */
static void nq_purge(tgl_chats *s, int type, int64_t id, int max_id, int exact)
{
    size_t i = 0;
    while (i < s->nq_n) {
        tgl_notify_event *e = &s->nq[i];
        if ((int)e->peer.type == type && e->peer.id == id && (exact ? e->msg_id == max_id : !e->reaction && e->msg_id <= max_id)) {
            tgl_wipe(e, sizeof *e);
            memmove(e, e + 1, (s->nq_n - i - 1) * sizeof *e);
            tgl_wipe(&s->nq[s->nq_n - 1], sizeof s->nq[0]);
            s->nq_n--;
        } else {
            i++;
        }
    }
}

size_t tgl_chats_notify_pending(const tgl_chats *s) { return s ? s->nq_n : 0; }

void tgl_chats_notify_stats_take(tgl_chats *s, unsigned out[TGL_NSTAT_COUNT])
{
    memset(out, 0, TGL_NSTAT_COUNT * sizeof out[0]);
    if (!s)
        return;
    memcpy(out, s->nstat, sizeof s->nstat);
    memset(s->nstat, 0, sizeof s->nstat);
}

void tgl_chats_notify_discard(tgl_chats *s)
{
    if (!s)
        return;
    tgl_wipe(s->nq, sizeof s->nq);
    s->nq_n = 0; s->nq_dropped = 0;
}

size_t tgl_chats_notify_take(tgl_chats *s, tgl_notify_event *out, size_t max)
{
    size_t i, n, msgs = 0, k = 0;
    if (!s || !out || max < TGL_NOTIFY_SUMMARY_AFTER)
        return 0;
    n = s->nq_n;
    if (n == 0 && s->nq_dropped == 0)
        return 0;
    for (i = 0; i < n; i++)
        msgs += !s->nq[i].reaction;
    if (msgs > TGL_NOTIFY_SUMMARY_AFTER || s->nq_dropped > 0) {
        long total = s->nq_dropped;
        int same = 1, silent = 1;
        const tgl_notify_event *first = NULL, *last = NULL;
        tgl_notify_event *e = &out[0];
        for (i = 0; i < n; i++) {
            const tgl_notify_event *q = &s->nq[i];
            if (q->reaction)
                continue;
            if (!first)
                first = q;
            last = q;
            total += q->count;
            same = same && q->peer.type == first->peer.type && q->peer.id == first->peer.id;
            silent = silent && q->silent;
        }
        memset(e, 0, sizeof *e);
        e->summary = 1;
        e->count = total > 99999 ? 99999 : (int)total;
        e->silent = msgs ? silent : 0;
        if (msgs && same) {                       /* all from one chat: keep it so that a tap can open it */
            e->peer = last->peer; e->msg_id = last->msg_id; e->date = last->date;
            e->is_group = last->is_group;
            memcpy(e->title, last->title, sizeof e->title);
        } else if (msgs) {
            e->date = last->date;
        }
        k = 1;
    } else {
        for (i = 0; i < n; i++)
            if (!s->nq[i].reaction)
                out[k++] = s->nq[i];
    }
    /* the newest reactions take the room that is left; a summary never counts them as messages */
    {
        size_t rx = n - msgs, room = TGL_NOTIFY_SUMMARY_AFTER - k, skip = rx > room ? rx - room : 0;
        for (i = 0; i < n; i++)
            if (s->nq[i].reaction) {
                if (skip)
                    skip--;
                else
                    out[k++] = s->nq[i];
            }
    }
    tgl_chats_notify_discard(s);
    return k;
}

int tgl_chats_unread_total(const tgl_chats *s)
{
    size_t i;
    long total = 0;
    if (!s)
        return 0;
    for (i = 0; i < s->nd; i++) {
        const dlg_t *d = &s->dl[i];
        const peer_t *p = &s->peers[d->pidx];
        if (p->hidden || p->self || (p->type == TGL_PEER_USER && p->id == self_id(s)) || peer_muted(s, p))
            continue;
        total += d->unread > 0 ? d->unread : (d->unread_mark ? 1 : 0);
    }
    return total > 99999 ? 99999 : (int)total;
}

/* A message that belongs to dialog `key` was created: updates the dialog row (m is not consumed). */
static void note_new(tgl_chats *s, tgl_peer key, const msg_t *m)
{
    int pi = ht_find(s, key.type, key.id), di;
    dlg_t *d;
    if (!s->dialogs_loaded)
        return;
    if (pi < 0) {
        dialogs_stale(s);
        return;
    }
    if (s->peers[pi].hidden)
        return;
    di = dl_find(s, pi);
    if (di < 0) {
        if (s->peers[pi].type == TGL_PEER_CHANNEL && s->peers[pi].left)
            return;                               /* comments in a group we are not in: no chat of ours */
        di = dl_add(s, pi);
        if (di < 0)
            return;
        s->dl[di].dirty = 1;                       /* pin/mute/read state unknown until a reload */
        s->dl[di].unconfirmed = 1;                 /* ... and whether the chat is archived (see notify_live) */
    }
    d = &s->dl[di];
    d->touch = s->seq;
    if (!d->has_last || m->id >= d->last.id) {
        int dup = d->has_last && m->id == d->last.id;
        msg_free(&d->last);
        msg_copy(&d->last, m);
        d->last.touch = s->seq;
        d->has_last = 1;
        if (!dup && !m->out && m->id > s->peers[pi].read_in && !is_saved(s, key)) {
            d->unread++;
            if (m->mentioned && m->media_unread)
                d->mentions++;
        }
    }
    dl_reposition(s, (size_t)di);
    dl_trim(s);
    bump_d(s);
}

/* A new server message (from an update or from a confirmed send). m is consumed. */
static void deliver_new(tgl_chats *s, tgl_peer key, msg_t *m, int tracked)
{
    size_t i;
    m->touch = s->seq;
    if (m->out) {                                   /* is it the echo of a pending message? */
        for (i = 0; i < s->npd; i++)
            if (!s->pd[i].done && s->pd[i].hint == m->id && peq(s->pd[i].key, key)) {
                m->local_id = s->pd[i].local_id;
                s->pd[i].done = 1;
                break;
            }
    }
    more_message(s, key, m);
    thr_count(s, key, m);
    note_new(s, key, m);
    notify_live(s, key, m);
    if (thr_is(s, key)) {
        thr_deliver(s, key, m, tracked);
    } else if (peq(s->open, key) && s->more.detached) {
        bump_m(s);                               /* a window into the past: nothing is appended to it */
    } else if (peq(s->open, key) && (s->hist_loaded || s->hist_fetch) && (tracked || !s->hist_stale)) {
        h_put(s, m);
        bump_m(s);
    } else if (!peq(s->open, key)) {
        rc_new(s, key, m, tracked);
        if (m->local_id)
            bump_m(s);
    } else if (m->local_id) {
        bump_m(s);
    }
    msg_free(m);
}

static msg_t *msg_lookup(tgl_chats *s, tgl_peer p, int id);

static void apply_edit(tgl_chats *s, tgl_peer key, msg_t *m)
{
    int pi = ht_find(s, key.type, key.id), di, found;
    const msg_t *old = msg_lookup(s, key, m->id);
    if (old && (old->ttl || old->expired)) {        /* an expired message stays one and keeps its wording */
        if (m->expired && !m->ttl) m->ttl = old->ttl;
        if (m->expired && m->kind == TGL_MSG_OTHER) m->kind = old->kind;
        if (old->expired && (m->ttl || m->expired)) m->expired = 1;
    }
    if (old) {
        tgl_react_keep_mine(m->rx, old->rx);
        m->pl = tgl_poll_keep_mine(m->pl, old->pl);
        tgl_replies_keep(m->th, old->th);
    }
    m->touch = s->seq;
    if (pi >= 0 && (di = dl_find(s, pi)) >= 0 && s->dl[di].has_last && s->dl[di].last.id == m->id) {
        msg_free(&s->dl[di].last);
        msg_copy(&s->dl[di].last, m);
        if (!m->edit_hide)
            s->dl[di].last.edited = 1;
        s->dl[di].last.touch = s->seq;
        s->dl[di].touch = s->seq;
        bump_d(s);
    }
    if (thr_is(s, key)) {                       /* the chat's own remembered history follows too */
        rc_edit(s, key, m);
        if (m->id == s->thr.t.root && s->thr.root.id == m->id) {
            msg_free(&s->thr.root);
            msg_copy(&s->thr.root, m);
        }
    }
    if (peq(s->open, key) && (s->hist_loaded || s->hist_fetch)) {
        h_pos(s, m->id, &found);
        if (found) {
            if (!m->edit_hide)
                m->edited = 1;
            h_put(s, m);
            bump_m(s);
        }
    } else if (!peq(s->open, key)) {
        rc_edit(s, key, m);
    }
    msg_free(m);
}

static void dq_add(tgl_chats *s, tgl_peer box, int id)
{
    tgl_deleted_event *e;
    if (s->dq_n == DQ_MAX) {                      /* the oldest is lost: cancelling a notification is best effort */
        memmove(&s->dq[0], &s->dq[1], (DQ_MAX - 1) * sizeof s->dq[0]);
        s->dq_n--;
    }
    e = &s->dq[s->dq_n++];
    e->channel_id = box.type == TGL_PEER_CHANNEL ? box.id : 0;
    e->msg_id = id;
}

size_t tgl_chats_deleted_take(tgl_chats *s, tgl_deleted_event *out, size_t max)
{
    size_t n;
    if (!s || !out)
        return 0;
    n = s->dq_n < max ? s->dq_n : max;
    memcpy(out, s->dq, n * sizeof *out);
    memmove(s->dq, s->dq + n, (s->dq_n - n) * sizeof s->dq[0]);
    s->dq_n -= n;
    return n;
}

static void apply_delete(tgl_chats *s, tgl_peer box, const tgl_value *ids)
{
    size_t k, n = vcount(ids, 4096);
    for (k = 0; k < n; k++) {
        const tgl_value *iv = ids->items[k];
        int64_t id = iv && iv->kind == TGL_V_INT ? iv->i : 0;
        int found = 0, handled = 0;
        size_t i;
        if (id <= 0 || id > INT_MAX)
            continue;
        tomb_add(s, box.type == TGL_PEER_CHANNEL ? TGL_PEER_CHANNEL : 0, box.type == TGL_PEER_CHANNEL ? box.id : 0, (int)id);
        dq_add(s, box, (int)id);
        sh_deleted(s, box, (int)id);
        if (box.type == TGL_PEER_CHANNEL)
            thr_deleted(s, box.id, (int)id);
        if (box.type == TGL_PEER_CHANNEL) {
            nq_purge(s, TGL_PEER_CHANNEL, box.id, (int)id, 1);
        } else {                                  /* ids of users and basic groups share one box: any such chat */
            for (i = 0; i < s->nq_n;) {
                if (s->nq[i].peer.type != TGL_PEER_CHANNEL && s->nq[i].msg_id == (int)id)
                    nq_purge(s, s->nq[i].peer.type, s->nq[i].peer.id, (int)id, 1);
                else
                    i++;
            }
        }
        if (rc_delete(s, box, (int)id))
            handled = 4;
        /* dialog rows whose last message is this one */
        for (i = 0; i < s->nd; i++) {
            dlg_t *d = &s->dl[i];
            const peer_t *p = &s->peers[d->pidx];
            int same_box = box.type == TGL_PEER_CHANNEL ? (p->type == TGL_PEER_CHANNEL && p->id == box.id) : p->type != TGL_PEER_CHANNEL;
            if (same_box && d->has_last && d->last.id == (int)id) {
                tgl_peer k2;
                d->touch = s->seq;
                k2.type = (tgl_peer_type)p->type; k2.id = p->id;
                if (peq(k2, s->open) && !s->thr.on && s->hist_loaded && s->hn > 1) {
                    /* the open history knows the new last message */
                    int f2;
                    size_t at = h_pos(s, (int)id, &f2);
                    const msg_t *nl = f2 ? (at > 0 ? &s->h[at - 1] : NULL) : NULL;
                    if (nl) {
                        msg_free(&d->last);
                        msg_copy(&d->last, nl);
                        handled = 2;
                        bump_d(s);
                        continue;
                    }
                }
                d->dirty = 1;
                handled = 1;
                bump_d(s);
            }
        }
        if (box.type == TGL_PEER_CHANNEL ? (s->open.type == TGL_PEER_CHANNEL && s->open.id == box.id)
                                         : (s->open.type == TGL_PEER_USER || s->open.type == TGL_PEER_GROUP)) {
            size_t at = h_pos(s, (int)id, &found);
            if (found && (s->hist_loaded || s->hist_fetch)) {
                int pi = ht_find(s, s->open.type, s->open.id);
                if (pi >= 0 && !s->thr.on && !s->h[at].out && s->h[at].id > s->peers[pi].read_in) {
                    int di = dl_find(s, pi);
                    if (di >= 0 && s->dl[di].unread > 0) { s->dl[di].unread--; s->dl[di].touch = s->seq; bump_d(s); }
                }
                h_remove(s, at);
                bump_m(s);
                if (!s->thr.on)                   /* a thread's history says nothing about the chat's row */
                    handled = handled ? handled : 3;
            }
        }
        if (!handled)
            dialogs_stale(s);                     /* location unknown: unread counters may be off */
    }
}

static void apply_read(tgl_chats *s, tgl_peer key, int max_id, int unread, int inbox)
{
    int pi = ht_find(s, key.type, key.id), di;
    peer_t *p;
    if (pi < 0 || (inbox && dl_find(s, pi) < 0)) {
        /* Not a chat we hold: it may be an archived one outside the loaded part. Its unread count is in the archive's total
         * badge, which only the main list's dialogFolder row can refresh. */
        if (inbox && s->af_present && s->dialogs_loaded && !tgl_chats_archive_complete(s))
            s->stale_dialogs = 1;
        if (pi < 0)
            return;
    }
    p = &s->peers[pi];
    if (inbox) {
        if (max_id > p->read_in)
            p->read_in = max_id;
        nq_purge(s, p->type, p->id, max_id, 0);        /* read elsewhere: no notification for it any more */
        di = dl_find(s, pi);
        if (di >= 0 && unread >= 0) {
            s->dl[di].unread = unread;
            s->dl[di].touch = s->seq;
            if (s->dl[di].archived && !tgl_chats_archive_complete(s) && s->dialogs_loaded)
                s->stale_dialogs = 1;             /* the archive's total badge comes from the main list's dialogFolder row */
            bump_d(s);
        }
    } else if (max_id > p->read_out) {
        p->read_out = max_id;
        di = dl_find(s, pi);
        if (di >= 0)
            bump_d(s);
    }
    if (peq(key, s->open))
        bump_m(s);
}

static int adopt_existing(tgl_chats *s, pend_t *p)       /* updateMessageID after the message itself */
{
    int found;
    size_t i;
    if (!p->hint || !peq(p->key, s->open) || !(s->hist_loaded || s->hist_fetch))
        return 0;
    i = h_pos(s, p->hint, &found);
    if (!found)
        return 0;
    if (!s->h[i].local_id)
        s->h[i].local_id = p->local_id;
    p->done = 1;
    bump_m(s);
    return 1;
}

/* Presence, names and contact flags: unsequenced, never touch pts. */
static void apply_user_update(tgl_chats *s, const tgl_value *u, const char *n)
{
    size_t i;
    int pi, was;
    peer_t *p;
    if (strcmp(n, "updateContactsReset") == 0) {
        for (i = 0; i < s->np; i++)
            if (s->peers[i].contact) { s->peers[i].contact = 0; s->peers[i].mutual = 0; }
        contact_changed(s);
        s->crev++;
        return;
    }
    if (strcmp(n, "updatePeerSettings") == 0) {
        tgl_peer pp;
        if (peer_of(vget(u, "peer"), &pp) && pp.type == TGL_PEER_USER && vflag(u, "settings.add_contact") &&
            (pi = ht_find(s, TGL_PEER_USER, pp.id)) >= 0 && s->peers[pi].contact) {
            s->peers[pi].contact = 0; s->peers[pi].mutual = 0;     /* the server offers "add" only for non-contacts */
            contact_changed(s);
            s->crev++;
        }
        return;
    }
    pi = ht_find(s, TGL_PEER_USER, vi(u, "user_id", 0));
    if (pi < 0)
        return;
    p = &s->peers[pi];
    if (strcmp(n, "updateUserStatus") == 0) {
        int when, st = user_status(vget(u, "status"), &when);
        if (st == p->status && when == p->was_online)
            return;
        p->status = (uint8_t)st; p->was_online = when;
        if (dl_find(s, pi) >= 0)
            bump_presence(s);
        if (p->contact)
            s->ctrev++;
        return;
    }
    if (p->deleted)
        return;
    was = p->contact;
    set_str(&p->first, vget(u, "first_name"), 128, 0);
    set_str(&p->last, vget(u, "last_name"), 128, 0);
    set_username(p, u);
    if (!(p->first && p->first[0]) && !(p->last && p->last[0]) && p->uname && p->uname[0])
        set_title(p, vget(u, "usernames.0.username") ? vget(u, "usernames.0.username") : NULL, NULL);
    else
        set_title(p, vget(u, "first_name"), vget(u, "last_name"));
    if (dl_find(s, pi) >= 0)
        bump_d(s);
    else
        s->crev++;
    if (was)
        s->ctrev++;
}

/* One Update (not Updates). ctx_local: local_id of the send in progress, 0 otherwise. */
/* updateNotifySettings: a chat's own mute, or the default of a class (users / groups / broadcast channels). */
static void apply_notify_settings(tgl_chats *s, const tgl_value *u)
{
    const tgl_value *np = vget(u, "peer"), *st = vget(u, "notify_settings");
    const char *nn = vname(np);
    int mute = ival(vi(st, "mute_until", 0)), set = vget(st, "mute_until") != NULL;
    if (!st)
        return;
    if (strcmp(nn, "notifyUsers") == 0 || strcmp(nn, "notifyChats") == 0 || strcmp(nn, "notifyBroadcasts") == 0) {
        s->def_mute[strcmp(nn, "notifyUsers") == 0 ? 0 : strcmp(nn, "notifyChats") == 0 ? 1 : 2] = mute;
        bump_d(s);
    } else if (strcmp(nn, "notifyPeer") == 0) {
        tgl_peer pp;
        int pi;
        if (peer_of(vget(np, "peer"), &pp) && (pi = ht_find(s, pp.type, pp.id)) >= 0) {
            s->peers[pi].mute_until = mute;
            s->peers[pi].mute_set = set ? 1 : 0;
            bump_d(s);
        }
    }
}

static void contents_read(tgl_chats *s, int64_t chan, const tgl_value *ids, int one);

/* Moves a row between the list and the archive. Returns 1 if the row exists. Sorting puts archived rows last, so re-sort. */
static int dl_set_archived(tgl_chats *s, tgl_peer k, int archived)
{
    int pi = ht_find(s, k.type, k.id), di;
    dlg_t *d;
    if (pi < 0 || (di = dl_find(s, pi)) < 0)
        return 0;
    d = &s->dl[di];
    if (d->archived == (archived ? 1 : 0))
        return 1;
    d->archived = archived ? 1 : 0;
    d->touch = s->seq;
    if (!tgl_chats_archive_complete(s)) {             /* the dialogFolder counters do not know about the move: keep them in step */
        long u = d->unread > 0 ? d->unread : 0;
        s->af_unread = (int)((long)s->af_unread + (archived ? u : -u) < 0 ? 0 : (long)s->af_unread + (archived ? u : -u));
        s->af_chats = s->af_chats + (d->unread > 0 || d->unread_mark ? (archived ? 1 : -1) : 0);
        if (s->af_chats < 0) s->af_chats = 0;
        if (archived) s->af_present = 1;
    }
    dl_resort(s);
    bump_d(s);
    return 1;
}

/* updateFolderPeers: chats moved between folder 0 and 1 (on another device, or the server auto-unarchiving a chat that got a
 * message). Chats we do not hold are fetched by the reload this schedules. Other folders do not exist for us. */
static void apply_folder_peers(tgl_chats *s, const tgl_value *vec)
{
    size_t i, n = vcount(vec, 256);
    for (i = 0; i < n; i++) {
        const tgl_value *fp = vec->items[i];
        tgl_peer k;
        int64_t fid = vi(fp, "folder_id", -1);
        if ((fid != 0 && fid != 1) || !peer_of(vget(fp, "peer"), &k))
            continue;
        if (!dl_set_archived(s, k, (int)fid)) {
            dialogs_stale(s);
            if (fid == 1)
                s->a_stale = 1;
            if (s->dialogs_loaded)
                s->stale_dialogs = 1;
        } else if (s->dialogs_loaded && !tgl_chats_archive_complete(s)) {
            s->stale_dialogs = 1;                     /* refresh the archive's counters */
        }
    }
}

static void apply_update(tgl_chats *s, const tgl_value *u, int64_t ctx_local)
{
    const char *n = vname(u);
    ptsbox *box = NULL;
    tgl_peer key, box_peer;
    int tracked = 0, res = PTS_APPLY;
    msg_t m;
    int is_chan_msg;

    s->seq++;
    if (strcmp(n, "updateSavedGifs") == 0) {
        if (s->gifs.changed)
            s->gifs.changed(s->gifs.ctx);
        return;
    }
    if (e2e_update(s, u, n) || tgl_sched_update(s, u) || more_update(s, u, n))
        return;
    if (strcmp(n, "updateMessageID") == 0) {
        int64_t rid = vi(u, "random_id", 0), id = vi(u, "id", 0);
        size_t i;
        for (i = 0; i < s->npd; i++)
            if (!s->pd[i].done && s->pd[i].random_id == rid && id > 0 && id <= INT_MAX) {
                s->pd[i].hint = (int)id;
                adopt_existing(s, &s->pd[i]);
                break;
            }
        return;
    }
    if (strcmp(n, "updateReadChannelInbox") == 0 || strcmp(n, "updateReadChannelOutbox") == 0) {
        key.type = TGL_PEER_CHANNEL; key.id = vi(u, "channel_id", 0);
        if (key.id > 0)
            apply_read(s, key, ival(vi(u, "max_id", 0)), strstr(n, "Inbox") != NULL ? ival(vi(u, "still_unread_count", -1)) : -1, strstr(n, "Inbox") != NULL);
        return;
    }
    if (strcmp(n, "updateReadChannelDiscussionInbox") == 0 || strcmp(n, "updateReadChannelDiscussionOutbox") == 0) {
        thr_read_update(s, u, strstr(n, "Inbox") != NULL);
        return;
    }
    if (strcmp(n, "updateChannelReadMessagesContents") == 0) {
        int64_t cid = vi(u, "channel_id", 0);
        if (cid > 0 && !vget(u, "top_msg_id"))
            contents_read(s, cid, vget(u, "messages"), 0), rn_contents(s, cid, vget(u, "messages"));
        return;
    }
    if (strcmp(n, "updateChannelTooLong") == 0) {
        int pi;
        key.type = TGL_PEER_CHANNEL; key.id = vi(u, "channel_id", 0);
        if (key.id <= 0 || (pi = ht_find(s, key.type, key.id)) < 0)
            return;
        box = &s->peers[pi].box;
        if (!box->known || vget(u, "pts") == NULL || vi(u, "pts", 0) > box->pts) {
            box->stale = 1;
            if (vi(u, "pts", 0) > box->gap) box->gap = ival(vi(u, "pts", 0));
            dlg_dirty(s, key);
            if (peq(key, s->open))
                mark_hist_stale(s);
        }
        return;
    }

    if (strcmp(n, "updateMessageReactions") == 0) {
        const tgl_react *old;
        tgl_react *fresh;
        if (!peer_of(vget(u, "peer"), &key) || vi(u, "msg_id", 0) <= 0 || vi(u, "msg_id", 0) > INT_MAX)
            return;
        old = tgl_chats_x_reactions(s, key, ival(vi(u, "msg_id", 0)));
        fresh = tgl_react_parse(vget(u, "reactions"));
        tgl_react_keep_mine(fresh, old);
        tgl_chats_x_set_reactions(s, key, ival(vi(u, "msg_id", 0)), fresh);
        free(fresh);
        rn_live(s, key, ival(vi(u, "msg_id", 0)), vget(u, "reactions"));
        return;
    }
    if (strcmp(n, "updateMessagePoll") == 0) {
        tgl_chats_poll_on_update(s, u);
        return;
    }
    if (strcmp(n, "updateNotifySettings") == 0) {
        apply_notify_settings(s, u);
        return;
    }
    if (strcmp(n, "updateUserStatus") == 0 || strcmp(n, "updateUserName") == 0 || strcmp(n, "updateContactsReset") == 0 ||
        strcmp(n, "updatePeerSettings") == 0) {
        apply_user_update(s, u, n);
        return;
    }

    /* which pts box does the update belong to? */
    is_chan_msg = strcmp(n, "updateNewChannelMessage") == 0 || strcmp(n, "updateEditChannelMessage") == 0;
    memset(&box_peer, 0, sizeof box_peer);
    if (is_chan_msg) {
        tgl_peer pp;
        if (!peer_of(vget(u, "message.peer_id"), &pp) || pp.type != TGL_PEER_CHANNEL)
            return;
        box_peer = pp;
    } else if (vget(u, "pts") && vget(u, "pts_count") && vget(u, "channel_id")) {
        box_peer.type = TGL_PEER_CHANNEL; box_peer.id = vi(u, "channel_id", 0);
    } else if (vget(u, "pts") && vget(u, "pts_count")) {
        tgl_peer pp;
        if (strstr(n, "updateReadHistory") == n && peer_of(vget(u, "peer"), &pp) && pp.type == TGL_PEER_CHANNEL)
            return;
        box_peer.type = TGL_PEER_NONE;
    } else {
        return;                                   /* unsequenced and not handled: ignore */
    }
    if (box_peer.type == TGL_PEER_CHANNEL) {
        int pi;
        if (box_peer.id <= 0)
            return;
        pi = peer_get(s, TGL_PEER_CHANNEL, box_peer.id);
        if (pi < 0)
            return;
        box = &s->peers[pi].box;
    } else {
        box = &s->common;
    }
    res = box_check(box, vi(u, "pts", -1), vi(u, "pts_count", -1), &tracked);
    if (res == PTS_OLD)
        return;
    if (res == PTS_GAP) {
        if (box_peer.type == TGL_PEER_CHANNEL) {
            dlg_dirty(s, box_peer);
            if (peq(box_peer, s->open))
                mark_hist_stale(s);
        } else {
            dialogs_stale(s);
            if (s->open.type == TGL_PEER_USER || s->open.type == TGL_PEER_GROUP)
                mark_hist_stale(s);
        }
        return;
    }

    more_seen_update(s, u, n, box_peer);
    if (strcmp(n, "updateNewMessage") == 0 || strcmp(n, "updateNewChannelMessage") == 0) {
        if (!msg_parse(s, vget(u, "message"), &m, &key)) {
            if (vname(vget(u, "message"))[0] && strcmp(vname(vget(u, "message")), "messageEmpty") != 0)
                dialogs_stale(s);
            return;
        }
        sh_live(s, vget(u, "message"), 1);
        deliver_new(s, key, &m, tracked);
    } else if (strcmp(n, "updateEditMessage") == 0 || strcmp(n, "updateEditChannelMessage") == 0) {
        sh_live(s, vget(u, "message"), 0);
        if (msg_parse(s, vget(u, "message"), &m, &key)) {
            rn_edited(s, key, &m, vget(u, "message.reactions"));      /* before: apply_edit consumes m */
            apply_edit(s, key, &m);
        }
    } else if (strcmp(n, "updateDeleteMessages") == 0) {
        tgl_peer b; b.type = TGL_PEER_USER; b.id = 0;
        apply_delete(s, b, vget(u, "messages"));
    } else if (strcmp(n, "updateDeleteChannelMessages") == 0) {
        apply_delete(s, box_peer, vget(u, "messages"));
    } else if (strcmp(n, "updateReadMessagesContents") == 0) {
        contents_read(s, 0, vget(u, "messages"), 0), rn_contents(s, 0, vget(u, "messages"));
    } else if (strcmp(n, "updateFolderPeers") == 0) {
        apply_folder_peers(s, vget(u, "folder_peers"));
    } else if (strcmp(n, "updateReadHistoryInbox") == 0 || strcmp(n, "updateReadHistoryOutbox") == 0) {
        tgl_peer pp;
        if (peer_of(vget(u, "peer"), &pp) && !vget(u, "top_msg_id"))
            apply_read(s, pp, ival(vi(u, "max_id", 0)), strstr(n, "Inbox") != NULL ? ival(vi(u, "still_unread_count", -1)) : -1, strstr(n, "Inbox") != NULL);
    }
    (void)ctx_local;
}

/* Updates (the envelope). ctx_local: send in progress, see updateShortSentMessage. */
static void apply_updates(tgl_chats *s, const tgl_value *v, int64_t ctx_local)
{
    const char *n = vname(v);
    if (strcmp(n, "updates") == 0 || strcmp(n, "updatesCombined") == 0) {
        const tgl_value *ups = vget(v, "updates");
        size_t i, k = vcount(ups, 4096);
        reg_peers(s, vget(v, "users"), vget(v, "chats"));
        for (i = 0; i < k; i++)
            apply_update(s, ups->items[i], ctx_local);
    } else if (strcmp(n, "updateShort") == 0) {
        apply_update(s, vget(v, "update"), ctx_local);
    } else if (strcmp(n, "updateShortMessage") == 0 || strcmp(n, "updateShortChatMessage") == 0) {
        int chat = strcmp(n, "updateShortChatMessage") == 0, tracked = 0, pi;
        int64_t id = vi(v, "id", 0), me = self_id(s);
        int out = vflag(v, "out");
        msg_t m;
        tgl_peer key;
        const tgl_value *t = vget(v, "message");
        s->seq++;
        if (id <= 0 || id > INT_MAX)
            return;
        if (box_check(&s->common, vi(v, "pts", -1), vi(v, "pts_count", -1), &tracked) != PTS_APPLY) {
            if (s->common.stale) {
                dialogs_stale(s);
                if (s->open.type == TGL_PEER_USER || s->open.type == TGL_PEER_GROUP)
                    mark_hist_stale(s);
            }
            return;
        }
        memset(&m, 0, sizeof m);
        key.type = chat ? TGL_PEER_GROUP : TGL_PEER_USER;
        key.id = vi(v, chat ? "chat_id" : "user_id", 0);
        if (key.id <= 0)
            return;
        if (!chat && is_saved(s, key))
            out = vget(v, "fwd_from") ? 0 : 1;
        m.id = (int)id; m.date = ival(vi(v, "date", 0)); m.out = out ? 1 : 0;
        m.silent = vflag(v, "silent") ? 1 : 0;
        m.from_id = chat ? vi(v, "from_id", 0) : (out ? me : key.id);
        m.kind = TGL_MSG_TEXT;
        if (t && t->kind == TGL_V_BYTES)
            m.text = dupn(t->bytes, t->nbytes < MAX_TEXT_BYTES ? t->nbytes : MAX_TEXT_BYTES);
        parse_reply(vget(v, "reply_to"), key, &m);
        m.fmt = tgl_fmt_parse(vget(v, "entities"), m.text);
        pi = ht_find(s, key.type, key.id);
        if (pi < 0)
            dialogs_stale(s);                     /* unknown peer: nothing sensible to show, a reload will bring it */
        deliver_new(s, key, &m, tracked);
        msg_free(&m);
    } else if (strcmp(n, "updateShortSentMessage") == 0) {
        int tracked = 0, res;
        s->seq++;
        res = box_check(&s->common, vi(v, "pts", -1), vi(v, "pts_count", -1), &tracked);
        if (res == PTS_GAP) {
            dialogs_stale(s);
            if (s->open.type == TGL_PEER_USER || s->open.type == TGL_PEER_GROUP)
                mark_hist_stale(s);
        }
        if (res != PTS_GAP && ctx_local) {
            int pi = pend_find(s, ctx_local);
            int64_t id = vi(v, "id", 0);
            if (pi >= 0 && !s->pd[pi].done && id > 0 && id <= INT_MAX) {
                msg_t m;
                pend_t *p = &s->pd[pi];
                memset(&m, 0, sizeof m);
                m.id = (int)id; m.date = ival(vi(v, "date", 0)); m.out = 1; m.local_id = p->local_id;
                m.from_id = self_id(s); m.kind = TGL_MSG_TEXT;
                m.text = xdup(cs(p->text));
                m.fmt = vget(v, "entities") ? tgl_fmt_parse(vget(v, "entities"), m.text) : tgl_fmt_dup(p->fmt);
                if (p->vu && p->vu->ttl) {         /* a disappearing one stays one, whatever the short answer leaves out */
                    m.kind = p->vu->kind == UP_PHOTO ? TGL_MSG_PHOTO : p->vu->kind == UP_VOICE ? TGL_MSG_VOICE :
                             p->vu->round ? TGL_MSG_ROUND_VIDEO : TGL_MSG_VIDEO;
                    m.ttl = p->vu->ttl;
                }
                m.reply_id = p->reply_id ? p->reply_id : p->thread;
                m.top = p->thread ? p->thread : p->reply_id;
                if (p->stk) {
                    m.kind = TGL_MSG_STICKER; m.media = xdup(p->stk->alt); m.vc = vc_from_doc(p->stk);
                }
                if (p->gif) {
                    m.kind = TGL_MSG_GIF; m.vc = vc_from_gif(&p->gif->d);
                }
                p->hint = (int)id;
                p->done = 1;
                deliver_new(s, p->key, &m, tracked);
                msg_free(&m);
            }
        } else if (res != PTS_GAP && !ctx_local) {
            /* not ours: only the pts mattered */
        }
    } else if (strcmp(n, "updatesTooLong") == 0) {
        s->seq++;
        e2e_mark_gap(s);
        s->common.stale = 1;
        dialogs_stale(s);
        if (s->hist_loaded)
            mark_hist_stale(s);
    }
}

void tgl_chats_on_update(tgl_chats *s, const tgl_value *updates)
{
    if (!s || !updates)
        return;
    apply_updates(s, updates, 0);
}

void tgl_chats_mark_stale(tgl_chats *s)
{
    if (!s)
        return;
    s->common.stale = 1;
    e2e_mark_gap(s);
    tgl_sched_mark_stale(&s->sched);
    s->defaults_stale = 1;                       /* a default may have changed while we were away */
    dialogs_stale(s);
    if (s->hist_loaded)
        mark_hist_stale(s);
    bump_d(s);
}

/* ------------------------------------------------------------------ requests */

static tgl_value *vobj(const tgl_chats *s, const char *name, ...)
{
    va_list ap;
    tgl_value *o = tgl_v_object(tgl_client_schema(s->c), name);
    int bad = o == NULL;
    const char *k;
    va_start(ap, name);
    while ((k = va_arg(ap, const char *)) != NULL) {
        tgl_value *v = va_arg(ap, tgl_value *);
        if (bad)
            tgl_value_free(v);
        else if (!v)
            bad = 1;
        else if (tgl_v_set(o, k, v) != TGL_OK)
            bad = 1;
    }
    va_end(ap);
    if (bad) {
        tgl_value_free(o);
        return NULL;
    }
    return o;
}

static tgl_value *input_peer(const tgl_chats *s, tgl_peer k)
{
    int pi = ht_find(s, k.type, k.id);
    const peer_t *p = pi >= 0 ? &s->peers[pi] : NULL;
    if (k.type == TGL_PEER_USER && k.id == self_id(s))
        return vobj(s, "inputPeerSelf", END);
    if (k.type == TGL_PEER_GROUP)
        return vobj(s, "inputPeerChat", "chat_id", tgl_v_int(k.id), END);
    if (!p || !p->has_hash)
        return NULL;
    if (k.type == TGL_PEER_USER)
        return vobj(s, "inputPeerUser", "user_id", tgl_v_int(k.id), "access_hash", tgl_v_int(p->hash), END);
    if (k.type == TGL_PEER_CHANNEL)
        return vobj(s, "inputPeerChannel", "channel_id", tgl_v_int(k.id), "access_hash", tgl_v_int(p->hash), END);
    return NULL;
}

static void note_flood(tgl_chats *s)
{
    const tgl_rpc_error *e = tgl_client_last_rpc_error(s->c);
    const char *m, *us;
    long x;
    if (!e || strncmp(e->message, "FLOOD_", 6) != 0)
        return;
    m = e->message;
    us = strrchr(m, '_');
    if (!us || !us[1])
        return;
    x = strtol(us + 1, NULL, 10);
    if (x <= 0)
        return;
    if (x > MAX_FLOOD)
        x = MAX_FLOOD;
    s->flood_until = (int64_t)time(NULL) + x;
}

/* Takes q. A LOGGED_OUT answer clears the store: the caller must return at once. */
static int call(tgl_chats *s, tgl_value *q, tgl_value **out)
{
    int rc;
    *out = NULL;
    if (!q)
        return TGL_ERR_MEM;
    rc = tgl_client_call(s->c, q, s->timeout_ms, out);
    tgl_value_free(q);
    if (rc == TGL_ERR_RPC)
        note_flood(s);
    else if (rc == TGL_ERR_LOGGED_OUT)
        tgl_chats_clear(s);
    return rc;
}

/* ---- dialogs page ---- */

typedef struct {
    tgl_peer key;
    msg_t top; int has_top, top_id;
    int read_in, read_out, unread, mentions, rx, mark, pinned, pin_order, mute, mute_set, pts, has_pts, skip, folder;
} dent_t;

typedef struct { msg_t m; tgl_peer key; int used; } pmsg_t;

typedef struct {
    size_t raw, fresh;                 /* raw dialogs in the page, dialogs that were not known */
    int nonslice, total;
    int last_ok, last_date, last_id; tgl_peer last_peer;
} pageinfo;

/* mode 1: first page / reload (upsert + removal of rows that vanished from the head), else upsert only. mode 2 (getPeerDialogs)
 * takes the folder from each dialog; modes 0 and 1 are a page of `folder` (0 main list, 1 archive). */
static void dlg_merge(tgl_chats *s, const tgl_value *res, unsigned S, int mode, int folder, pageinfo *pgi)
{
    const tgl_value *dvec = vget(res, "dialogs"), *mvec = vget(res, "messages");
    size_t nd = vcount(dvec, MAX_ITEMS), nm = vcount(mvec, MAX_ITEMS), i, j, k = 0, nkept;
    dent_t *de = (dent_t *)calloc(nd ? nd : 1, sizeof *de);
    pmsg_t *pm = (pmsg_t *)calloc(nm ? nm : 1, sizeof *pm);
    int oldest_date = INT_MAX, first_load = !(folder ? s->a_loaded : s->dialogs_loaded), po = 0;
    int af_seen = 0;
    size_t npm = 0, cnt_main = dl_nmain(s), cnt_arch = s->nd - dl_nmain(s);   /* counted now: rows added below are not sorted yet */
    /* Catch-up events: only for a reload (mode 1) or peerDialogs (mode 2), and only once a complete load of this run exists
     * (dialogs_fresh is set AFTER the first merge). wm = newest message date known before this merge: a chat that was not in
     * the list and whose top message is not newer than that is old unread, not news. */
    int armed = (folder ? s->a_fresh : s->dialogs_fresh) && mode != 0, wm = 0;
    for (i = 0; armed && i < s->nd; i++)
        if (s->dl[i].has_last && s->dl[i].last.date > wm)
            wm = s->dl[i].last.date;
    memset(pgi, 0, sizeof *pgi);
    pgi->nonslice = is(res, "messages.dialogs");
    pgi->total = ival(vi(res, "count", -1));
    if (!de || !pm) {
        free(de); free(pm);
        return;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    for (i = 0; i < nm; i++)
        if (msg_parse(s, mvec->items[i], &pm[npm].m, &pm[npm].key))
            npm++;
    for (i = 0; i < nd; i++) {
        const tgl_value *dv = dvec->items[i];
        dent_t *e = &de[k];
        int is_folder = is(dv, "dialogFolder");
        tgl_peer pk;
        int64_t top;
        pgi->raw++;
        if ((!is(dv, "dialog") && !is_folder) || !peer_of(vget(dv, "peer"), &pk))
            continue;
        top = vi(dv, "top_message", 0);
        e->top_id = ival(top);
        for (j = 0; j < npm; j++)
            if (!pm[j].used && pm[j].m.id == top && peq(pm[j].key, pk)) {
                e->top = pm[j].m; e->has_top = 1; pm[j].used = 1;
                break;
            }
        if (is_folder) {                              /* the "Archived chats" row of the main list: only its counters matter */
            if (folder == 0 && mode != 2) {
                int64_t um = vi(dv, "unread_muted_messages_count", 0), uu = vi(dv, "unread_unmuted_messages_count", 0);
                int64_t pm_ = vi(dv, "unread_muted_peers_count", 0), pu = vi(dv, "unread_unmuted_peers_count", 0);
                s->af_present = 1;
                s->af_unread = ival(um < 0 || uu < 0 ? 0 : um + uu > 99999 ? 99999 : um + uu);
                s->af_chats = ival(pm_ < 0 || pu < 0 ? 0 : pm_ + pu > 99999 ? 99999 : pm_ + pu);
                af_seen = 1;
            }
            msg_free(&e->top);
            memset(e, 0, sizeof *e);
            continue;
        }
        {
            /* Which folder is this row in? A page of folder N holds only folder N; getPeerDialogs says it per dialog. A dialog
             * of another folder inside a page, or a folder we do not know, is not ours to list. */
            /* folder_id is present only for a dialog that is in a folder: no flag = folder 0, even inside a folder_id = 1 answer (the
             * real server puts the main list's pinned chats at the head of the archive's first page). Never default to the request. */
            int64_t fid = vget(dv, "folder_id") ? vi(dv, "folder_id", 0) : 0;
            if ((fid != 0 && fid != 1) || (mode != 2 && fid != folder)) {
                msg_free(&e->top);
                memset(e, 0, sizeof *e);
                continue;
            }
            e->folder = (int)fid;
        }
        pgi->last_ok = e->has_top && e->top.date > 0;      /* the paging offset: only rows that are really ours */
        pgi->last_date = e->has_top ? e->top.date : 0;
        pgi->last_id = e->top_id;
        pgi->last_peer = pk;
        e->key = pk;
        if (ht_find(s, pk.type, pk.id) >= 0)
            draft_from_server(s, pk, vget(dv, "draft"), S);
        e->read_in = ival(vi(dv, "read_inbox_max_id", 0));
        e->read_out = ival(vi(dv, "read_outbox_max_id", 0));
        e->unread = ival(vi(dv, "unread_count", 0));
        if (e->unread < 0 || is_saved(s, pk))
            e->unread = 0;
        e->mark = vflag(dv, "unread_mark");
        e->mentions = ival(vi(dv, "unread_mentions_count", 0));
        e->rx = ival(vi(dv, "unread_reactions_count", 0));
        if (e->mentions < 0 || is_saved(s, pk))
            e->mentions = 0;
        e->pinned = vflag(dv, "pinned");
        e->mute = ival(vi(dv, "notify_settings.mute_until", 0));
        e->mute_set = vget(dv, "notify_settings.mute_until") != NULL;
        e->has_pts = vget(dv, "pts") != NULL;
        e->pts = ival(vi(dv, "pts", 0));
        if (e->pinned)
            e->pin_order = po++;
        k++;
    }
    for (j = 0; j < npm; j++)
        if (!pm[j].used)
            msg_free(&pm[j].m);
    free(pm);
    nkept = k;
    if (mode == 1 && folder == 0 && !af_seen) {       /* a fresh first page without the archive row: there is no archive */
        s->af_present = 0; s->af_unread = 0; s->af_chats = 0;
    }
    for (i = 0; i < nkept; i++) {
        dent_t *e = &de[i];
        int pidx = peer_get(s, e->key.type, e->key.id), di, prev_last, prev_unread, was_known;
        peer_t *p;
        dlg_t *d;
        if (pidx < 0) {
            e->skip = 1;
            continue;
        }
        p = &s->peers[pidx];
        if (p->hidden) {                              /* migrated / deactivated group: its supergroup is listed instead */
            e->skip = 1;
            continue;
        }
        if (!e->pinned && e->has_top && e->top.date < oldest_date)
            oldest_date = e->top.date;
        if (!e->pinned && !e->has_top)
            oldest_date = 0;
        if (e->read_in > p->read_in) p->read_in = e->read_in;
        if (e->read_out > p->read_out) p->read_out = e->read_out;
        p->mute_until = e->mute;
        if (e->has_pts && p->type == TGL_PEER_CHANNEL)
            box_set(&p->box, e->pts);
        p->mute_set = e->mute_set ? 1 : 0;
        di = dl_find(s, pidx);
        prev_last = di >= 0 && s->dl[di].has_last ? s->dl[di].last.id : 0;
        prev_unread = di >= 0 ? s->dl[di].unread : 0;
        was_known = di >= 0;
        if (di < 0) {
            if ((e->folder ? cnt_arch >= TGL_CHATS_MAX_ARCHIVED : cnt_main >= TGL_CHATS_MAX_DIALOGS)) {
                e->skip = 1;
                continue;
            }
            di = dl_add(s, pidx);
            if (di < 0) {
                e->skip = 1;
                continue;
            }
            if (e->folder) cnt_arch++; else cnt_main++;
            pgi->fresh++;
            d = &s->dl[di];
            d->unread = e->unread; d->unread_mark = e->mark; d->mentions = e->mentions;
            if (e->has_top && !tomb_has(s, e->key, e->top.id, S)) {
                msg_copy(&d->last, &e->top);
                d->has_last = 1;
            }
        } else {
            d = &s->dl[di];
            if (d->touch <= S) {
                if (e->has_top && !tomb_has(s, e->key, e->top.id, S)) {
                    msg_free(&d->last);
                    msg_copy(&d->last, &e->top);
                    d->has_last = 1;
                    d->dirty = 0;
                } else if (!e->has_top && e->top_id == 0) {
                    msg_free(&d->last);
                    d->has_last = 0;
                    d->dirty = 0;
                }
                d->unread = e->unread; d->unread_mark = e->mark; d->mentions = e->mentions;
            } else if (e->has_top && (!d->has_last || e->top.id >= d->last.id) && !tomb_has(s, e->key, e->top.id, S)) {
                msg_free(&d->last);
                msg_copy(&d->last, &e->top);
                d->has_last = 1;
                d->unread = e->unread; d->unread_mark = e->mark; d->mentions = e->mentions;
                d->dirty = 0;
            } else {                                  /* an update was newer than the page */
                if (e->unread > d->unread)
                    d->unread = e->unread;
                d->unread_mark = e->mark;
            }
        }
        if (was_known && d->archived != e->folder) {      /* moved between the list and the archive (here or on another device) */
            if (e->folder) { cnt_arch++; cnt_main--; } else { cnt_arch--; cnt_main++; }
        }
        d->archived = e->folder;
        d->pinned = e->pinned;
        d->pin_order = e->pin_order;
        if (d->held && d->has_last && d->last.id == d->held) {
            /* A live message arrived for a chat whose folder and mute state were unknown (notify_live held it back): now they are.
             * Archived and muted stays silent; an unmuted archived chat notifies, like the official clients. */
            if (d->unread > 0 && notify_eligible(s, p, &d->last))
                nq_push(s, p, &d->last, 1);
        }
        d->held = 0;
        d->unconfirmed = 0;
        rn_dialog(s, di, e->rx, armed && was_known, wm);
        /* Catch-up for the archive only for chats we already knew: one that just appeared there may simply have been moved. */
        if (armed && (folder == 0 || was_known) && e->has_top && e->unread > 0 && e->top.id > prev_last &&
            !(!was_known && e->top.date <= wm) && notify_eligible(s, p, &e->top))
            nq_push(s, p, &e->top, e->unread - (was_known ? prev_unread : 0));
    }
    if (mode == 1 && !first_load) {                   /* rows that vanished from the head of the list */
        int full = !pgi->nonslice && pgi->raw >= PAGE;
        size_t m_ = s->nd;
        while (m_ > 0) {
            const dlg_t *d = &s->dl[--m_];
            const peer_t *p = &s->peers[d->pidx];
            int seen = 0, date = d->has_last ? d->last.date : 0;
            if (d->archived != folder || (d->touch > S && !p->hidden))
                continue;
            for (i = 0; i < nkept && !seen; i++)
                seen = !de[i].skip && de[i].key.type == p->type && de[i].key.id == p->id;
            if (!seen && (p->hidden || d->pinned || !full || date > oldest_date))
                dl_remove(s, m_);
        }
    }
    for (i = 0; i < nkept; i++)
        msg_free(&de[i].top);
    free(de);
    dl_resort(s);
    bump_d(s);
}

static void dl_set_offset(int *has, int *date, int *id, tgl_peer *peer, const pageinfo *pg)
{
    *has = pg->last_ok;
    *date = pg->last_date;
    *id = pg->last_id;
    *peer = pg->last_peer;
}

/* One page of folder 0 (main list) or 1 (archive). The archive keeps its own paging state (a_*): same rules, same code. */
static int fetch_dialogs(tgl_chats *s, int folder, int first_page)
{
    tgl_value *q, *res = NULL, *op;
    unsigned S = s->seq;
    int *stale = folder ? &s->a_stale : &s->stale_dialogs, *loaded_p = folder ? &s->a_loaded : &s->dialogs_loaded,
        *complete = folder ? &s->a_complete : &s->dialogs_complete, *fresh = folder ? &s->a_fresh : &s->dialogs_fresh;
    int *has_off = folder ? &s->a_has_off : &s->has_off, *off_date = folder ? &s->a_off_date : &s->off_date,
        *off_id = folder ? &s->a_off_id : &s->off_id;
    tgl_peer *off_peer = folder ? &s->a_off_peer : &s->off_peer;
    int was_stale = *stale, was_loaded = *loaded_p, rc;
    size_t cap = folder ? TGL_CHATS_MAX_ARCHIVED : TGL_CHATS_MAX_DIALOGS, have;
    pageinfo pg;
    if (first_page) {
        *stale = 0;
        op = vobj(s, "inputPeerEmpty", END);
        q = vobj(s, "messages.getDialogs", "offset_date", tgl_v_int(0), "offset_id", tgl_v_int(0), "offset_peer", op,
                 "limit", tgl_v_int(PAGE), "hash", tgl_v_int(0), END);
    } else {
        op = *has_off ? input_peer(s, *off_peer) : NULL;
        if (!op)
            op = vobj(s, "inputPeerEmpty", END);
        q = vobj(s, "messages.getDialogs", "exclude_pinned", tgl_v_bool(1), "offset_date", tgl_v_int(*off_date),
                 "offset_id", tgl_v_int(*off_id), "offset_peer", op, "limit", tgl_v_int(PAGE), "hash", tgl_v_int(0), END);
    }
    if (q && folder && tgl_v_set(q, "folder_id", tgl_v_int(1)) != TGL_OK) {     /* flags.1: the archive. Pinned archived chats come with page 1 */
        tgl_value_free(q);
        q = NULL;
    }
    rc = call(s, q, &res);
    if (rc != TGL_OK) {
        *stale |= was_stale && first_page;
        return rc;
    }
    if (is(res, "messages.dialogsNotModified")) {
        if (!*loaded_p) { *loaded_p = 1; *complete = 1; }
        tgl_value_free(res);
        return TGL_OK;
    }
    if (!is(res, "messages.dialogs") && !is(res, "messages.dialogsSlice")) {
        *stale |= was_stale && first_page;
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    dlg_merge(s, res, S, first_page ? 1 : 0, folder, &pg);
    if (first_page && (!was_loaded || !*fresh)) {
        *loaded_p = 1;
        *fresh = 1;
        if (!folder)
            rn_floor(s);
        dl_set_offset(has_off, off_date, off_id, off_peer, &pg);
        if (pg.raw == 0 || pg.nonslice || !pg.last_ok || (pg.total >= 0 && (size_t)pg.total <= pg.raw))
            *complete = 1;
    } else if (!first_page) {
        dl_set_offset(has_off, off_date, off_id, off_peer, &pg);
        if (pg.raw == 0 || pg.nonslice || pg.fresh == 0 || !pg.last_ok)
            *complete = 1;
    }
    have = folder ? s->nd - dl_nmain(s) : dl_nmain(s);
    if (have >= cap)
        *complete = 1;
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_load_more_dialogs(tgl_chats *s)
{
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    if (s->dialogs_loaded && (s->dialogs_complete || dl_nmain(s) >= TGL_CHATS_MAX_DIALOGS)) {
        s->dialogs_complete = 1;
        return TGL_OK;
    }
    rc = fetch_dialogs(s, 0, !s->dialogs_loaded || !s->dialogs_fresh);
    if (rc == TGL_OK && s->af_present && (!s->a_loaded || !s->a_fresh))
        (void)fetch_dialogs(s, 1, 1);             /* the archive's first page right behind the list: it says which chats are archived and muted;
                                                   * if it fails, tgl_chats_sync retries (needs_sync stays set) */
    return rc;
}

int tgl_chats_archive_load_more(tgl_chats *s)
{
    if (!s || !s->dialogs_loaded)
        return TGL_ERR_ARG;
    if (s->a_loaded && (s->a_complete || s->nd - dl_nmain(s) >= TGL_CHATS_MAX_ARCHIVED)) {
        s->a_complete = 1;
        return TGL_OK;
    }
    return fetch_dialogs(s, 1, !s->a_loaded || !s->a_fresh);
}

/* ---- history ---- */

static int hist_request(tgl_chats *s, tgl_peer key, int offset_id, tgl_value **res)
{
    tgl_value *ip = input_peer(s, key), *q;
    if (!ip)
        return TGL_ERR_ARG;
    q = vobj(s, "messages.getHistory", "peer", ip, "offset_id", tgl_v_int(offset_id), "offset_date", tgl_v_int(0),
             "add_offset", tgl_v_int(0), "limit", tgl_v_int(PAGE), "max_id", tgl_v_int(0), "min_id", tgl_v_int(0),
             "hash", tgl_v_int(0), END);
    return call(s, q, res);
}

static int hist_complete_hint(const tgl_value *res, size_t raw_n)
{
    int total;
    if (is(res, "messages.messages"))
        return 1;
    total = ival(vi(res, "count", -1));
    return total >= 0 && (size_t)total <= raw_n;
}

/* Merges the newest page (ascending, unique, consumed) into the open history. */
static void hist_merge_newest(tgl_chats *s, msg_t *pg, size_t n, unsigned S, int beginning)
{
    size_t j, a, b, no = 0;
    int min_new = n ? pg[0].id : INT_MAX, overlap = 0, was_complete = s->hist_complete;
    msg_t *out;
    unsigned char *keep;
    if (n) {
        for (j = 0; j < s->hn && !overlap; j++) {
            size_t lo = 0, hi = n;
            if (s->h[j].touch > S)
                continue;
            while (lo < hi) {
                size_t mid = (lo + hi) / 2;
                if (pg[mid].id < s->h[j].id) lo = mid + 1; else hi = mid;
            }
            overlap = lo < n && pg[lo].id == s->h[j].id;
        }
    }
    keep = (unsigned char *)calloc(s->hn ? s->hn : 1, 1);
    out = (msg_t *)calloc(s->hn + n + 1, sizeof *out);
    if (!keep || !out) {
        free(keep); free(out);
        for (j = 0; j < n; j++) msg_free(&pg[j]);
        return;
    }
    for (j = 0; j < s->hn; j++) {
        const msg_t *m = &s->h[j];
        int below = n && m->id < min_new && overlap && !beginning;     /* older part that is provably contiguous */
        if (m->touch > S)
            keep[j] = n == 0 || m->id >= min_new || below;
        else
            keep[j] = below;
    }
    /* adopt messages delivered although their RPC failed: same text, outgoing, not matched yet */
    for (j = 0; j < s->npd; j++) {
        pend_t *p = &s->pd[j];
        size_t q;
        if (!p->dup || p->done || !pend_shown(s, p))
            continue;
        for (q = n; q > 0; q--) {
            msg_t *m = &pg[q - 1];
            if (m->out && !m->local_id && m->date >= p->date - 120 &&
                !(p->vu && p->vu->ttl) == !(m->ttl || m->expired) &&      /* a disappearing one only matches its like */
                (p->vu ? (p->vu->kind == UP_FILE ? m->kind != TGL_MSG_TEXT : m->kind == (p->vu->kind == UP_PHOTO ? TGL_MSG_PHOTO : TGL_MSG_VOICE)) : (p->gif ? m->kind == TGL_MSG_GIF && m->vc && m->vc->id == p->gif->d.doc.id : p->stk ? m->kind == TGL_MSG_STICKER && m->vc && m->vc->id == p->stk->id :
                        m->kind == TGL_MSG_TEXT && strcmp(cs(m->text), cs(p->text)) == 0))) {
                m->local_id = p->local_id;
                p->hint = m->id;
                p->done = 1;
                break;
            }
        }
    }
    a = b = 0;
    while (a < s->hn || b < n) {
        if (a < s->hn && !keep[a]) {
            a++;
            continue;
        }
        if (a < s->hn && (b >= n || s->h[a].id < pg[b].id)) {
            out[no++] = s->h[a++];
        } else if (b < n && (a >= s->hn || pg[b].id < s->h[a].id)) {
            out[no++] = pg[b++];
        } else {                                 /* same id: the local (newer) version wins */
            if (!s->h[a].local_id) s->h[a].local_id = pg[b].local_id;
            msg_free(&pg[b++]);
            out[no++] = s->h[a++];
        }
    }
    for (j = 0; j < s->hn; j++)
        if (!keep[j])
            msg_free(&s->h[j]);
    free(s->h);
    s->h = out; s->caph = s->hn + n + 1; s->hn = no;
    free(keep);
    s->hist_complete = beginning ? 1 : (overlap ? was_complete : 0);
    h_cap(s);
    s->hist_loaded = 1;
    bump_m(s);
}

static void hist_merge_older(tgl_chats *s, msg_t *pg, size_t n, int complete_hint)
{
    size_t j, w = 0, room, drop = 0;
    int oldest = s->hn ? s->h[0].id : INT_MAX;
    for (j = 0; j < n; j++) {
        if (pg[j].id < oldest)
            pg[w++] = pg[j];
        else
            msg_free(&pg[j]);
    }
    if (w == 0 || complete_hint)
        s->hist_complete = 1;
    room = TGL_CHATS_MAX_MESSAGES > s->hn ? TGL_CHATS_MAX_MESSAGES - s->hn : 0;
    if (w > room) {
        drop = w - room;                         /* the cap is reached: the oldest ones are dropped */
        for (j = 0; j < drop; j++)
            msg_free(&pg[j]);
        s->hist_complete = 1;
    }
    if (w > drop) {
        size_t cnt = w - drop;
        if (!h_reserve(s, s->hn + cnt)) {
            for (j = drop; j < w; j++)
                msg_free(&pg[j]);
            return;
        }
        memmove(s->h + cnt, s->h, s->hn * sizeof *s->h);
        memcpy(s->h, pg + drop, cnt * sizeof *pg);
        s->hn += cnt;
    }
    s->hist_loaded = 1;
    bump_m(s);
}

/* newest page of the open chat; first load or reload */
static int fetch_newest_inner(tgl_chats *s)
{
    tgl_value *res = NULL;
    tgl_peer key = s->open;
    unsigned S = s->seq;
    msg_t *pg;
    size_t n, raw, i, j;
    int rc, was_stale = s->hist_stale, pi;
    if (s->more.detached)
        return TGL_OK;                               /* tgl_chats_load_newer and tgl_chats_latest move the window */
    s->hist_stale = 0;
    if (s->thr.gone) {
        s->hist_loaded = s->hist_complete = 1;
        return TGL_OK;
    }
    rc = s->thr.on ? thr_request(s, 0, &res) : hist_request(s, key, 0, &res);
    if (rc != TGL_OK) {
        s->hist_stale |= was_stale;
        thr_error(s, rc);
        return rc;
    }
    if (!peq(key, s->open)) {
        tgl_value_free(res);
        return TGL_OK;
    }
    if (!is(res, "messages.messages") && !is(res, "messages.messagesSlice") && !is(res, "messages.channelMessages")) {
        s->hist_stale |= was_stale;
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    n = parse_msgs(s, vget(res, "messages"), &key, &pg, &raw);
    if (n == 0 && raw > 0) {                         /* nothing usable in a non-empty answer: do not wipe the history */
        free(pg);
        s->hist_stale |= was_stale;
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    for (i = j = 0; i < n; i++) {                    /* messages deleted by an update during the call stay deleted */
        if (tomb_has(s, key, pg[i].id, S))
            msg_free(&pg[i]);
        else
            pg[j++] = pg[i];
    }
    n = j;
    pi = ht_find(s, key.type, key.id);
    if (s->thr.on) {                      /* a thread's page says nothing about the rest of the group: its pts is not taken */
        n = thr_filter(s, pg, n);
        thr_take_root(s);
    } else if (pi >= 0 && is(res, "messages.channelMessages")) {
        box_set(&s->peers[pi].box, vi(res, "pts", -1));
    }
    hist_merge_newest(s, pg, n, S, hist_complete_hint(res, raw));
    free(pg);
    if (s->thr.on) {
        thr_newest(s, res, raw);
        thr_put_root(s);
    } else if (was_stale && (key.type == TGL_PEER_CHANNEL ? (pi >= 0 && s->peers[pi].box.stale) : s->common.stale))
        s->hist_stale = 1;
    pend_purge(s);
    tgl_value_free(res);
    return TGL_OK;
}

static int fetch_newest(tgl_chats *s)
{
    int rc;
    s->hist_fetch = 1;
    rc = fetch_newest_inner(s);
    s->hist_fetch = 0;
    if (rc != TGL_OK && !s->hist_loaded) {            /* only messages that raced the failed request: do not show them */
        size_t i;
        for (i = 0; i < s->hn; i++)
            msg_free(&s->h[i]);
        s->hn = 0;
    }
    return rc;
}

int tgl_chats_load_older(tgl_chats *s)
{
    tgl_value *res = NULL;
    tgl_peer key;
    unsigned S;
    msg_t *pg;
    size_t n, raw, i, j;
    int rc, off;
    if (!s || s->open.type == TGL_PEER_NONE)
        return TGL_ERR_ARG;
    if (!s->hist_loaded)
        return fetch_newest(s);
    if (s->hist_complete || s->hn >= TGL_CHATS_MAX_MESSAGES) {
        s->hist_complete = 1;
        return TGL_OK;
    }
    key = s->open;
    S = s->seq;
    off = s->hn ? s->h[0].id : 0;
    rc = s->thr.on ? thr_request(s, off, &res) : hist_request(s, key, off, &res);
    if (rc != TGL_OK) {
        thr_error(s, rc);
        return rc;
    }
    if (!peq(key, s->open)) {
        tgl_value_free(res);
        return TGL_OK;
    }
    if (!is(res, "messages.messages") && !is(res, "messages.messagesSlice") && !is(res, "messages.channelMessages")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    n = parse_msgs(s, vget(res, "messages"), &key, &pg, &raw);
    for (i = j = 0; i < n; i++) {
        if (tomb_has(s, key, pg[i].id, S))
            msg_free(&pg[i]);
        else
            pg[j++] = pg[i];
    }
    n = j;
    if (s->thr.on)
        n = thr_filter(s, pg, n);
    hist_merge_older(s, pg, n, is(res, "messages.messages"));
    free(pg);
    thr_put_root(s);
    tgl_value_free(res);
    return TGL_OK;
}

/* ---- open / read / views ---- */

int tgl_chats_open(tgl_chats *s, tgl_peer p)
{
    int pi;
    if (!s)
        return TGL_ERR_ARG;
    if (p.type == TGL_PEER_NONE) {
        rc_remember(s);
        h_clear(s);
        memset(&s->open, 0, sizeof s->open);
        bump_m(s);
        return TGL_OK;
    }
    if (p.type > TGL_PEER_CHANNEL || p.id <= 0)
        return TGL_ERR_ARG;
    pi = ht_find(s, p.type, p.id);
    if (pi < 0 && p.type == TGL_PEER_USER && p.id == self_id(s)) {     /* Saved Messages before any dialog mentions us */
        pi = peer_add(s, p.type, p.id);
        if (pi < 0)
            return TGL_ERR_MEM;
        s->peers[pi].known = 1;
        s->peers[pi].self = 1;
        s->peers[pi].min = 1;
    }
    if (pi < 0)
        return TGL_ERR_ARG;
    if (peq(p, s->open) && !s->thr.on)
        return TGL_OK;
    {
        tgl_value *ip = input_peer(s, p);
        if (!ip)
            return TGL_ERR_ARG;
        tgl_value_free(ip);
    }
    rc_remember(s);
    h_clear(s);
    s->open = p;
    rc_restore(s, p);
    bump_m(s);
    return TGL_OK;
}

tgl_peer tgl_chats_opened(const tgl_chats *s)
{
    tgl_peer none = { TGL_PEER_NONE, 0 };
    return s ? s->open : none;
}

/* What the user may do with m in chat `chat` (NULL: no chat context, nothing is allowed). Pure function of the store, the limits
 * announced by the server and the clock. The server still decides: these only choose what to offer. */
static int msg_editable_kind(int kind)
{
    return kind == TGL_MSG_TEXT || kind == TGL_MSG_PHOTO || kind == TGL_MSG_VIDEO || kind == TGL_MSG_AUDIO ||
           kind == TGL_MSG_FILE || kind == TGL_MSG_GIF;                 /* text or caption */
}

static void compute_rights(const tgl_chats *s, const peer_t *chat, const msg_t *m, tgl_msg_rights *r)
{
    tgl_client_limits L;
    int64_t now = (int64_t)time(NULL), age = now - (int64_t)m->date;
    int restricted, saved, del_right;
    tgl_peer k;
    memset(r, 0, sizeof *r);
    if (!chat || m->id <= 0 || m->kind == TGL_MSG_SERVICE)
        return;
    if (age < 0)
        age = 0;                                  /* a clock behind the server's must not take rights away */
    tgl_client_get_limits(s->c, &L);
    k.type = (tgl_peer_type)chat->type; k.id = chat->id;
    saved = is_saved(s, k);
    restricted = chat->noforwards || m->noforwards;
    r->can_copy = (((m->text && m->text[0]) || m->pl) && !restricted) ? 1 : 0;     /* a poll copies as its question and options */
    r->can_forward = restricted ? 0 : 1;
    r->can_reply = can_write(s, chat) ? 1 : 0;      /* any server message of a chat we may write to (service messages returned above) */
    del_right = chat->creator || chat->admin_del;
    switch (chat->type) {
    case TGL_PEER_CHANNEL:                        /* channels and supergroups: only "for everyone" exists */
        r->delete_for_all_only = 1;
        if (!chat->left && !chat->view_banned)
            r->can_delete_all = (m->out && !chat->broadcast) || del_right;
        break;
    case TGL_PEER_GROUP:
        r->can_delete_me = 1;
        r->can_delete_all = (m->out && age <= L.revoke_time) || del_right;
        break;
    default:                                      /* private chat */
        r->can_delete_me = 1;
        if (!saved)                               /* Saved Messages: there is nobody else to delete it for */
            r->can_delete_all = (m->out || L.revoke_pm_inbox) && age <= L.revoke_pm_time;
        break;
    }
    if (m->out && !m->fwd && msg_editable_kind(m->kind) && can_write(s, chat)) {
        int in_time = saved || (chat->type == TGL_PEER_CHANNEL && chat->broadcast) || age <= L.edit_time;
        r->can_edit = in_time;
    }
    if (m->ttl || m->expired)                       /* disappearing media: never copied, forwarded or edited */
        r->can_copy = r->can_forward = r->can_edit = 0;
}

static void view_sticker(const voice_t *v, tgl_message_view *o)
{
    o->has_sticker = 1;
    o->sticker_kind = v->skind; o->sticker_mask = v->smask;
    o->sticker_w = v->vw; o->sticker_h = v->vh; o->sticker_size = v->size; o->sticker_id = v->id;
    o->sticker_set = v->sset_name;
    o->sticker_download = v->skind == 1 && (v->size == 0 || v->size <= TGL_MEDIA_MAX_STICKER);
    if (v->nthumb >= 4) { o->sticker_thumb = v->thumb; o->sticker_thumb_len = (size_t)v->nthumb; }
    if (v->tthumb[0]) { o->sticker_thumb_dl = 1; o->sticker_thumb_w = v->ttw; o->sticker_thumb_h = v->tth; }
}

static void view_msg(const tgl_chats *s, const msg_t *m, int read, const peer_t *chat, tgl_message_view *o)
{
    int pi = -1;
    memset(o, 0, sizeof *o);
    o->id = m->id; o->local_id = m->local_id; o->date = m->date; o->out = m->out; o->read = read;
    o->edited = m->edited; o->edit_date = m->edit_date; o->send_state = TGL_SEND_NONE; o->kind = (tgl_msg_kind)m->kind;
    o->grouped_id = m->group;
    o->forwarded = m->fwd; o->has_entities = m->has_ent && !m->fmt; o->reply_to_id = m->reply_id;
    o->fmt = m->fmt; o->reactions = m->rx; o->markup = m->mk; o->poll = m->pl;
    o->fwd_name = cs(m->fwd_name);
    if (m->fwd && m->fwd_id) {
        int fi = ht_find(s, m->fwd_type, m->fwd_id);
        if (fi >= 0 && s->peers[fi].title && s->peers[fi].title[0])
            o->fwd_name = s->peers[fi].title;
    }
    compute_rights(s, chat, m, &o->rights);
    o->ttl = m->ttl;
    o->expired = m->expired || (m->ttl && !m->out && chat && sec_has(s, chat->type == TGL_PEER_CHANNEL ? chat->id : 0, m->id));
    o->service = (tgl_service_kind)m->service; o->from_id = m->from_id;
    if (m->from_id) {
        pi = ht_find(s, TGL_PEER_USER, m->from_id);
        if (pi < 0)
            pi = ht_find(s, TGL_PEER_CHANNEL, m->from_id);
    }
    o->from_name = pi >= 0 ? cs(s->peers[pi].title) : "";
    o->text = cs(m->text); o->media_name = cs(m->media); o->service_arg = cs(m->sarg);
    o->sticker_set = ""; o->file_mime = "";
    if (m->ph) {
        int i;
        o->has_photo = 1;
        o->photo_id = m->ph->id;
        for (i = 0; i < m->ph->nsz; i++)
            if ((int64_t)m->ph->sz[i].w * m->ph->sz[i].h > (int64_t)o->photo_w * o->photo_h) {
                o->photo_w = m->ph->sz[i].w; o->photo_h = m->ph->sz[i].h;
            }
        if (!o->photo_w && m->ph->nthumb >= 4) { o->photo_w = m->ph->thumb[2]; o->photo_h = m->ph->thumb[1]; }
        if (m->ph->nthumb >= 4) { o->photo_thumb = m->ph->thumb; o->photo_thumb_len = (size_t)m->ph->nthumb; }
    }
    if (m->vc && m->kind == TGL_MSG_VOICE) {
        o->has_voice = 1;
        o->voice_duration = m->vc->duration; o->voice_size = m->vc->size;
        o->voice_wave = m->vc->nwave ? m->vc->wave : NULL; o->voice_wave_len = (size_t)m->vc->nwave;
    }
    if (m->kind == TGL_MSG_VOICE)
        o->voice_unread = m->media_unread;
    if (m->vc && (m->kind == TGL_MSG_VIDEO || m->kind == TGL_MSG_ROUND_VIDEO)) {
        const voice_t *v = m->vc;
        o->has_video = 1;
        o->video_duration = v->duration; o->video_size = v->aid ? v->asize : v->size;
        o->video_w = v->aid ? v->aw : v->vw; o->video_h = v->aid ? v->ah : v->vh;
        o->video_mime = v->aid ? 1 : v->vmime; o->video_streaming = v->vstream;
        if (v->nthumb >= 4) { o->video_thumb = v->thumb; o->video_thumb_len = (size_t)v->nthumb; }
        if (v->tthumb[0]) { o->video_thumb_dl = 1; o->video_thumb_w = v->ttw; o->video_thumb_h = v->tth; }
    }
    /* A GIF, also one sent as a file, is played by the GIF player, not handed to another app. */
    if (m->vc && m->kind != TGL_MSG_GIF && (m->kind == TGL_MSG_FILE || m->kind == TGL_MSG_AUDIO || m->vc->ikind)) {
        o->has_file = 1;
        o->file_size = m->vc->size;
        o->file_mime = m->vc->mime;
    }
    if (gif_savable(m, chat)) { o->gif_savable = 1; o->gif_id = m->vc->id; }
    if (gif_movie(m)) {
        const voice_t *v = m->vc;
        o->has_gif = 1;
        o->video_duration = v->duration; o->video_size = v->size;
        o->video_w = v->vw; o->video_h = v->vh; o->video_mime = v->vmime;
        if (v->nthumb >= 4) { o->video_thumb = v->thumb; o->video_thumb_len = (size_t)v->nthumb; }
        if (v->tthumb[0]) { o->video_thumb_dl = 1; o->video_thumb_w = v->ttw; o->video_thumb_h = v->tth; }
    } else if (m->vc && m->vc->ikind) {
        const voice_t *v = m->vc;
        o->has_gif = v->ikind == TGL_IMAGE_GIF;
        o->has_image = 1;
        o->image_kind = v->ikind;
        o->image_w = v->vw; o->image_h = v->vh; o->image_size = v->size;
        o->image_download = v->ikind != TGL_IMAGE_OTHER && v->size <= tgl_image_max_bytes(v->ikind) &&
                            (!v->vw || tgl_image_decode_ok(v->ikind, v->vw, v->vh, 0));
        if (v->nthumb >= 4) { o->image_thumb = v->thumb; o->image_thumb_len = (size_t)v->nthumb; }
        if (v->tthumb[0]) { o->image_thumb_dl = 1; o->image_thumb_w = v->ttw; o->image_thumb_h = v->tth; }
    }
    if (m->vc && m->kind == TGL_MSG_STICKER)
        view_sticker(m->vc, o);
}

size_t tgl_chats_message_count(const tgl_chats *s)
{
    size_t i, n;
    if (!s || s->open.type == TGL_PEER_NONE)
        return 0;
    n = s->hn;
    for (i = 0; i < s->npd; i++)
        if (!s->pd[i].done && pend_shown(s, &s->pd[i]))
            n++;
    return n;
}

/* Index i of the open history, or (TGL_SHARED_BASE and up, see tgl_chats_shared_index) of a shared list; *key = its chat. */
static const msg_t *ref_msg(const tgl_chats *s, size_t i, tgl_peer *key)
{
    if (i >= TGL_SHARED_BASE) {
        size_t cat = (i - TGL_SHARED_BASE) / TGL_SHARED_MAX, at = (i - TGL_SHARED_BASE) % TGL_SHARED_MAX;
        if (s->sh.key.type == TGL_PEER_NONE || cat >= TGL_SHARED_CATS || at >= s->sh.l[cat].n)
            return NULL;
        *key = s->sh.key;
        return &s->sh.l[cat].e[at].m;
    }
    if (s->open.type == TGL_PEER_NONE || i >= s->hn)
        return NULL;
    *key = s->open;
    return &s->h[i];
}

int tgl_chats_message_at(const tgl_chats *s, size_t i, tgl_message_view *out)
{
    size_t k;
    if (s && out && i >= TGL_SHARED_BASE) {          /* an entry of the shared lists: no read state, no rights */
        tgl_peer key;
        const msg_t *m = ref_msg(s, i, &key);
        if (!m)
            return 0;
        view_msg(s, m, 0, NULL, out);
        return 1;
    }
    if (!s || !out || i >= tgl_chats_message_count(s))
        return 0;
    if (i < s->hn) {
        const msg_t *m = &s->h[i];
        int pi = ht_find(s, s->open.type, s->open.id);
        view_msg(s, m, is_saved(s, s->open) || (m->out && pi >= 0 && m->id <= (s->thr.on ? s->thr.read_out : s->peers[pi].read_out)),
                 pi >= 0 ? &s->peers[pi] : NULL, out);
        return 1;
    }
    i -= s->hn;
    for (k = 0; k < s->npd; k++) {
        const pend_t *p = &s->pd[k];
        if (p->done || !pend_shown(s, p))
            continue;
        if (i-- == 0) {
            int pi = ht_find(s, TGL_PEER_USER, self_id(s));
            memset(out, 0, sizeof *out);
            out->local_id = p->local_id; out->date = p->date; out->out = 1; out->send_state = (tgl_send_state)p->state;
            out->reply_to_id = p->reply_id;
            out->grouped_id = p->album;
            out->fmt = p->fmt;
            out->kind = p->vu ? (p->vu->kind == UP_PHOTO ? TGL_MSG_PHOTO : TGL_MSG_VOICE) : TGL_MSG_TEXT; out->from_id = self_id(s);
            if (p->vu && p->vu->kind == UP_VIDEO) {
                /* shown like a pending photo (its thumbnail, ring and cross) plus the length */
                out->kind = p->vu->round ? TGL_MSG_ROUND_VIDEO : TGL_MSG_VIDEO;
                out->photo_pending = 1; out->photo_w = p->vu->w; out->photo_h = p->vu->h;
                out->video_duration = (p->vu->duration_ms + 500) / 1000;
            } else if (p->vu && p->vu->kind == UP_FILE) {
                out->kind = TGL_MSG_FILE;
            } else if (p->vu && p->vu->kind == UP_PHOTO) {
                out->photo_pending = 1; out->photo_w = p->vu->w; out->photo_h = p->vu->h;
            } else if (p->vu) {
                out->has_voice = 1; out->voice_duration = (p->vu->duration_ms + 500) / 1000;
                if (out->voice_duration < 1) out->voice_duration = 1;
                out->voice_size = p->vu->len > INT_MAX ? INT_MAX : (int)p->vu->len;
                out->voice_wave = p->vu->wave; out->voice_wave_len = sizeof p->vu->wave;
            }
            out->from_name = pi >= 0 ? cs(s->peers[pi].title) : "";
            out->text = cs(p->text); out->media_name = ""; out->service_arg = ""; out->fwd_name = ""; out->sticker_set = ""; out->file_mime = "";
            out->send_ttl = p->vu ? p->vu->ttl : 0;
            out->rights.can_copy = p->text && p->text[0] && !out->send_ttl;
            if (p->vu && p->vu->kind == UP_FILE) {
                out->has_file = 1; out->media_name = p->vu->name; out->file_mime = p->vu->mime;
                out->file_size = (int64_t)p->vu->len;
            }
            if (p->stk) {
                /* A pending sticker: there is no message yet, the picture is asked for by document id. */
                if (p->stkv)
                    view_sticker(p->stkv, out);
                out->kind = TGL_MSG_STICKER; out->media_name = p->stk->alt;
            }
            if (p->gif)
                gif_pend_view(p, out);
            return 1;
        }
    }
    return 0;
}

int tgl_chats_history_loaded(const tgl_chats *s) { return s && s->hist_loaded; }
int tgl_chats_history_complete(const tgl_chats *s)
{
    return s && s->hist_loaded && (s->hist_complete || s->hn >= TGL_CHATS_MAX_MESSAGES);
}

int tgl_chats_mark_read(tgl_chats *s)
{
    tgl_peer key;
    int pi, di, max_id = 0, u0;
    unsigned S;
    tgl_value *ip, *q, *res = NULL;
    int rc;
    if (!s || s->open.type == TGL_PEER_NONE)
        return TGL_ERR_ARG;
    if (s->thr.on)
        return tgl_chats_thread_read(s);          /* never the group's read mark */
    key = s->open;
    pi = ht_find(s, key.type, key.id);
    if (pi < 0 || s->more.detached)
        return TGL_OK;
    di = dl_find(s, pi);
    {
        size_t i;
        for (i = s->hn; i > 0; i--)
            if (s->h[i - 1].id > 0) { max_id = s->h[i - 1].id; break; }
    }
    if (di >= 0 && s->dl[di].has_last && s->dl[di].last.id > max_id)
        max_id = s->dl[di].last.id;
    if (is_saved(s, key))
        return TGL_OK;                         /* never unread */
    if ((rc = rn_read(s, key)) != TGL_OK)
        return rc;
    if (di >= 0)
        u0 = s->dl[di].unread;
    else                                       /* no row: unread if the newest message is incoming and newer than the marker */
        u0 = s->hn && !s->h[s->hn - 1].out && s->h[s->hn - 1].id > s->peers[pi].read_in ? 1 : 0;
    if (u0 <= 0 || max_id <= 0)
        return TGL_OK;
    ip = input_peer(s, key);
    if (!ip)
        return TGL_ERR_ARG;
    S = s->seq;
    if (key.type == TGL_PEER_CHANNEL) {
        tgl_value *ch = vobj(s, "inputChannel", "channel_id", tgl_v_int(key.id),
                             "access_hash", tgl_v_int(s->peers[pi].hash), END);
        tgl_value_free(ip);
        q = vobj(s, "channels.readHistory", "channel", ch, "max_id", tgl_v_int(max_id), END);
    } else {
        q = vobj(s, "messages.readHistory", "peer", ip, "max_id", tgl_v_int(max_id), END);
    }
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    (void)S;
    if (key.type != TGL_PEER_CHANNEL && is(res, "messages.affectedMessages")) {
        int tracked;
        int r = box_check(&s->common, vi(res, "pts", -1), vi(res, "pts_count", -1), &tracked);
        if (r == PTS_GAP) {
            dialogs_stale(s);
            if (s->open.type == TGL_PEER_USER || s->open.type == TGL_PEER_GROUP)
                mark_hist_stale(s);
        }
    }
    tgl_value_free(res);
    pi = ht_find(s, key.type, key.id);
    if (pi >= 0) {
        if (max_id > s->peers[pi].read_in)
            s->peers[pi].read_in = max_id;
        di = dl_find(s, pi);
        if (di >= 0) {
            dlg_t *d = &s->dl[di];
            int cur = d->unread;
            d->unread = cur > u0 ? cur - u0 : 0;      /* arrivals during the call stay unread */
            d->touch = s->seq;
            bump_d(s);
        }
    }
    bump_m(s);
    return TGL_OK;
}

/* ---- dialog views ---- */

size_t tgl_chats_dialog_count(const tgl_chats *s) { return s ? dl_nmain(s) : 0; }
size_t tgl_chats_archive_count(const tgl_chats *s) { return s ? s->nd - dl_nmain(s) : 0; }

static tgl_user_status pstatus(const peer_t *p, int *when);

static void dview(const tgl_chats *s, const dlg_t *d, tgl_dialog_view *o)
{
    const peer_t *p = &s->peers[d->pidx];
    memset(o, 0, sizeof *o);
    o->peer.type = (tgl_peer_type)p->type; o->peer.id = p->id;
    o->title = cs(p->title);
    o->photo_id = p->photo_id;
    o->is_self = p->self || (p->type == TGL_PEER_USER && p->id == self_id(s));
    o->is_deleted = p->deleted; o->is_bot = p->bot; o->is_broadcast = p->type == TGL_PEER_CHANNEL && p->broadcast;
    o->verified = p->verified;
    o->members = p->members;
    o->can_write = can_write(s, p);
    o->can_stickers = can_stickers(s, p);
    o->can_gifs = can_gifs(s, p);
    o->can_video = can_video(s, p, 0);
    o->can_round = can_video(s, p, 1);
    o->can_files = can_docs(s, p);
    o->can_polls = can_poll(s, p);
    o->pinned = d->pinned;
    o->archived = d->archived;
    o->muted = peer_muted(s, p);
    if (p->type == TGL_PEER_USER) {
        int when;
        o->status = pstatus(p, &when);
        o->was_online = when;
    }
    o->unread = o->is_self ? 0 : d->unread;
    o->unread_mark = d->unread_mark;
    o->mentions = o->is_self ? 0 : d->mentions;
    o->reactions_unread = o->is_self ? 0 : d->rx_unread;
    o->has_last = d->has_last;
    if (d->has_last)
        view_msg(s, &d->last, d->last.out && (d->last.id <= p->read_out || o->is_self), NULL, &o->last);
}

int tgl_chats_dialog_at(const tgl_chats *s, size_t i, tgl_dialog_view *out)
{
    if (!s || !out || i >= dl_nmain(s))
        return 0;
    dview(s, &s->dl[i], out);
    return 1;
}

int tgl_chats_archive_at(const tgl_chats *s, size_t i, tgl_dialog_view *out)
{
    size_t m;
    if (!s || !out)
        return 0;
    m = dl_nmain(s);
    if (i >= s->nd - m)
        return 0;
    dview(s, &s->dl[m + i], out);
    return 1;
}

int tgl_chats_archive_loaded(const tgl_chats *s) { return s && s->a_loaded; }
int tgl_chats_archive_complete(const tgl_chats *s)
{
    return s && s->a_loaded && (s->a_complete || s->nd - dl_nmain(s) >= TGL_CHATS_MAX_ARCHIVED);
}

/* The "Archived chats" row. Fully loaded archive: the numbers come from the rows, so they follow live updates. Otherwise the
 * counters of the server's dialogFolder row (refreshed with every main list reload) are all we know. Muted chats count too
 * (the official clients show them in the same grey badge). */
void tgl_chats_archive_info(const tgl_chats *s, tgl_archive_info *out)
{
    size_t i, m;
    if (!out)
        return;
    memset(out, 0, sizeof *out);
    if (!s)
        return;
    m = dl_nmain(s);
    out->present = s->af_present || s->nd > m;
    out->loaded = s->a_loaded;
    out->complete = tgl_chats_archive_complete(s);
    if (out->complete) {
        long um = 0, uc = 0;
        for (i = m; i < s->nd; i++) {
            const dlg_t *d = &s->dl[i];
            const peer_t *p = &s->peers[d->pidx];
            if (p->hidden || p->self || (p->type == TGL_PEER_USER && p->id == self_id(s)))
                continue;
            if (d->unread > 0 || d->unread_mark) {
                uc++;
                um += d->unread > 0 ? d->unread : 0;
            }
        }
        out->unread_messages = um > 99999 ? 99999 : (int)um;
        out->unread_chats = uc > 99999 ? 99999 : (int)uc;
    } else {
        out->unread_messages = s->af_unread;
        out->unread_chats = s->af_chats;
    }
}
int tgl_chats_dialog_find(const tgl_chats *s, tgl_peer p, tgl_dialog_view *out)
{
    int pi, di;
    if (!s || !out || (pi = ht_find(s, p.type, p.id)) < 0 || (di = dl_find(s, pi)) < 0)
        return 0;
    dview(s, &s->dl[di], out);
    return 1;
}

int tgl_chats_dialogs_loaded(const tgl_chats *s) { return s && s->dialogs_loaded; }
int tgl_chats_dialogs_complete(const tgl_chats *s)
{
    return s && s->dialogs_loaded && (s->dialogs_complete || dl_nmain(s) >= TGL_CHATS_MAX_DIALOGS);
}

/* ------------------------------------------------------------------ sync */

static size_t dirty_count(const tgl_chats *s)
{
    size_t i, n = 0;
    for (i = 0; i < s->nd; i++)
        n += s->dl[i].dirty != 0;
    return n;
}

int tgl_chats_needs_sync(const tgl_chats *s)
{
    if (!s || (int64_t)time(NULL) < s->flood_until)
        return 0;
    if (tgl_chats_e2e_needs_sync(s))
        return 1;
    return sec_pending(s) || draft_pending(s) || pins_pending(s) || !s->common.known || s->common.stale || s->stale_dialogs || s->defaults_stale ||
           (s->dialogs_loaded && ((s->af_present && (!s->a_loaded || !s->a_fresh)) || (s->a_loaded && s->a_stale))) ||
           (s->open.type != TGL_PEER_NONE && s->hist_loaded && s->hist_stale && !s->more.detached) || dirty_count(s) > 0 || s->rn.pending;
}

static int fetch_state(tgl_chats *s)
{
    tgl_value *q = vobj(s, "updates.getState", END), *res = NULL;
    int rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!is(res, "updates.state")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    box_set(&s->common, vi(res, "pts", -1));
    tgl_value_free(res);
    return TGL_OK;
}

/* Default notification settings of the three classes. An RPC error is not worth blocking the sync for: the defaults stay
 * "not muted" (the chats' own settings still apply). Network errors keep the flag so the next sync tries again. */
static int fetch_defaults(tgl_chats *s)
{
    static const char *const nm[3] = { "inputNotifyUsers", "inputNotifyChats", "inputNotifyBroadcasts" };
    int i;
    for (i = 0; i < 3; i++) {
        tgl_value *res = NULL, *q = vobj(s, "account.getNotifySettings", "peer", vobj(s, nm[i], END), END);
        int rc = call(s, q, &res);
        if (rc == TGL_ERR_RPC) {
            s->def_mute[i] = 0;
            continue;
        }
        if (rc != TGL_OK)
            return rc;
        s->def_mute[i] = is(res, "peerNotifySettings") ? ival(vi(res, "mute_until", 0)) : 0;
        tgl_value_free(res);
    }
    {
        int rc = rn_fetch_settings(s);
        if (rc != TGL_OK)
            return rc;
    }
    s->defaults_stale = 0;
    bump_d(s);
    return TGL_OK;
}

static int fetch_dirty(tgl_chats *s)
{
    tgl_value *vec = tgl_v_vector(), *q, *res = NULL;
    size_t i, n = 0;
    unsigned S = s->seq;
    int rc;
    pageinfo pg;
    int64_t sent[DIRTY_BATCH];
    int sent_t[DIRTY_BATCH];
    if (!vec)
        return TGL_ERR_MEM;
    for (i = 0; i < s->nd && n < DIRTY_BATCH; i++) {
        const peer_t *p = &s->peers[s->dl[i].pidx];
        tgl_peer k;
        tgl_value *ip;
        if (!s->dl[i].dirty)
            continue;
        k.type = (tgl_peer_type)p->type; k.id = p->id;
        ip = input_peer(s, k);
        if (!ip) {
            s->dl[i].dirty = 0;                      /* cannot be addressed: nothing to ask */
            continue;
        }
        if (tgl_v_push(vec, vobj(s, "inputDialogPeer", "peer", ip, END)) != TGL_OK) {
            tgl_value_free(vec);
            return TGL_ERR_MEM;
        }
        sent[n] = p->id; sent_t[n] = p->type;
        n++;
    }
    if (n == 0) {
        tgl_value_free(vec);
        return TGL_OK;
    }
    q = vobj(s, "messages.getPeerDialogs", "peers", vec, END);
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!is(res, "messages.peerDialogs")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    dlg_merge(s, res, S, 2, 0, &pg);
    for (i = 0; i < n; i++) {                        /* asked but not answered: stop asking */
        int pi = ht_find(s, sent_t[i], sent[i]), di = pi >= 0 ? dl_find(s, pi) : -1;
        if (di >= 0 && s->dl[di].touch <= S)
            s->dl[di].dirty = 0;
    }
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_sync(tgl_chats *s)
{
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    if ((int64_t)time(NULL) < s->flood_until)
        return TGL_OK;
    if (!s->common.known || s->common.stale) {
        rc = fetch_state(s);
        if (rc != TGL_OK)
            return rc;
    }
    rc = tgl_chats_e2e_sync(s);
    if (rc != TGL_OK)
        return rc;
    rc = sec_flush(s);                           /* "seen" marks of disappearing media that did not get through */
    if (rc != TGL_OK)
        return rc;
    rc = draft_flush(s);
    if (rc != TGL_OK)
        return rc;
    if (pins_pending(s)) {
        rc = tgl_chats_pins_load(s);
        if (rc != TGL_OK)
            return rc;
    }
    if (s->defaults_stale) {                     /* before the dialogs: their catch-up events need the defaults */
        rc = fetch_defaults(s);
        if (rc != TGL_OK)
            return rc;
    }
    if (s->stale_dialogs) {
        rc = fetch_dialogs(s, 0, 1);
        if (rc != TGL_OK)
            return rc;
    }
    /* The archive follows the main list: its first page tells us which chats are archived (and silent), so the first load is done
     * as soon as the main list says an archive exists (dialogFolder). An archive that was loaded once is reloaded when stale. */
    if (s->dialogs_loaded && !s->stale_dialogs && ((s->af_present && (!s->a_loaded || !s->a_fresh)) || (s->a_loaded && s->a_stale))) {
        rc = fetch_dialogs(s, 1, 1);
        if (rc != TGL_OK)
            return rc;
    }
    if (s->rn.pending && !s->stale_dialogs) {
        rc = rn_sync(s);
        if (rc != TGL_OK)
            return rc;
    }
    if (s->open.type != TGL_PEER_NONE && s->hist_loaded && s->hist_stale) {
        rc = fetch_newest(s);
        if (rc != TGL_OK)
            return rc;
    }
    if (dirty_count(s) > 0) {
        rc = fetch_dirty(s);
        if (rc != TGL_OK)
            return rc;
    }
    pend_purge(s);
    return TGL_OK;
}

/* ------------------------------------------------------------------ sending */

/* Strict UTF-8; *units = UTF-16 code units. -1 if invalid (also NUL). */
static int utf8_units(const char *s, size_t n, size_t *units)
{
    size_t i = 0, u = 0;
    const uint8_t *p = (const uint8_t *)s;
    while (i < n) {
        uint8_t b = p[i];
        size_t len, k;
        uint32_t cp;
        if (b == 0) return -1;
        if (b < 0x80) { len = 1; cp = b; }
        else if (b >= 0xc2 && b <= 0xdf) { len = 2; cp = b & 0x1f; }
        else if (b >= 0xe0 && b <= 0xef) { len = 3; cp = b & 0x0f; }
        else if (b >= 0xf0 && b <= 0xf4) { len = 4; cp = b & 0x07; }
        else return -1;
        if (i + len > n) return -1;
        for (k = 1; k < len; k++) {
            if ((p[i + k] & 0xc0) != 0x80) return -1;
            cp = (cp << 6) | (p[i + k] & 0x3f);
        }
        if ((len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10ffff)) || (cp >= 0xd800 && cp <= 0xdfff))
            return -1;
        u += cp >= 0x10000 ? 2 : 1;
        i += len;
    }
    *units = u;
    return 0;
}

static tgl_value *input_user(const tgl_chats *s, int64_t id);

static const msg_t *msg_find(const tgl_chats *s, tgl_peer key, int id);

static tgl_value *fmt_user(void *ctx, int64_t id) { return input_user((const tgl_chats *)ctx, id); }

/* Adds `entities` to a built sendMessage / sendMedia / editMessage when the server cannot find them by itself. */
static tgl_value *add_entities(tgl_chats *s, tgl_value *q, const tgl_fmt *f)
{
    tgl_value *v;
    if (!q || !(v = tgl_fmt_to_tl(f, tgl_client_schema(s->c), fmt_user, s)))
        return q;
    if (tgl_v_set(q, "entities", v) != TGL_OK) {
        tgl_value_free(q);
        return NULL;
    }
    return q;
}

/* *text loses its markers, *f gets their entities; a pasted copy of a formatted message gets its own back. 0 = done. */
static int apply_markers(tgl_chats *s, char **text, tgl_fmt **f)
{
    char *plain = tgl_fmt_markers(*text, f);
    const char *at;
    if (!plain)
        return TGL_ERR_MEM;
    sfree(text);
    *text = plain;
    /* a short word typed by chance must not turn bold: the whole text, or a fair piece of it */
    if (s->copied && s->copied_fmt && (at = strstr(plain, s->copied)) != NULL &&
        (strcmp(plain, s->copied) == 0 || strlen(s->copied) >= 12)) {
        tgl_fmt *both = tgl_fmt_merge(*f, s->copied_fmt, tgl_fmt_units(plain, (size_t)(at - plain)), plain);
        if (both) {
            free(*f);
            *f = both;
        }
    }
    return 0;
}

void tgl_chats_remember_copy(tgl_chats *s, tgl_peer p, int msg_id)
{
    const msg_t *m;
    if (!s)
        return;
    sfree(&s->copied);
    free(s->copied_fmt);
    s->copied_fmt = NULL;
    m = msg_find(s, p, msg_id);
    if (m && m->fmt && (s->copied = xdup(cs(m->text))) != NULL)
        s->copied_fmt = tgl_fmt_dup(m->fmt);
}

int64_t tgl_chats_send_begin(tgl_chats *s, const char *utf8)
{
    size_t a = 0, b, units = 0, i;
    int pi;
    pend_t *p;
    int64_t rid = 0;
    if (!s || !utf8 || s->open.type == TGL_PEER_NONE)
        return TGL_ERR_ARG;
    pi = ht_find(s, s->open.type, s->open.id);
    if (pi < 0 || !can_write(s, &s->peers[pi]))
        return TGL_ERR_ARG;
    b = strlen(utf8);
    while (a < b && (utf8[a] == ' ' || (utf8[a] >= 9 && utf8[a] <= 13)))
        a++;
    while (b > a && (utf8[b - 1] == ' ' || (utf8[b - 1] >= 9 && utf8[b - 1] <= 13)))
        b--;
    if (a == b || b - a > (size_t)TGL_CHATS_MAX_TEXT * 4 || utf8_units(utf8 + a, b - a, &units) != 0 ||
        units > TGL_CHATS_MAX_TEXT)
        return TGL_ERR_ARG;
    pend_purge(s);
    if (s->npd >= MAX_PEND)
        return TGL_ERR_MEM;
    if (s->npd + 1 > s->cappd) {
        size_t nc = s->cappd ? s->cappd * 2 : 8;
        pend_t *n = (pend_t *)realloc(s->pd, nc * sizeof *n);
        if (!n)
            return TGL_ERR_MEM;
        s->pd = n; s->cappd = nc;
    }
    for (;;) {                                     /* unique non-zero random_id */
        if (tgl_random(&rid, sizeof rid) != TGL_OK)
            return TGL_ERR_CRYPTO;
        if (rid == 0)
            continue;
        for (i = 0; i < s->npd && s->pd[i].random_id != rid; i++)
            ;
        if (i == s->npd)
            break;
    }
    p = &s->pd[s->npd];
    memset(p, 0, sizeof *p);
    p->text = (char *)malloc(b - a + 1);
    if (!p->text)
        return TGL_ERR_MEM;
    memcpy(p->text, utf8 + a, b - a);
    p->text[b - a] = 0;
    if (apply_markers(s, &p->text, &p->fmt) != 0) {
        sfree(&p->text);
        return TGL_ERR_MEM;
    }
    p->local_id = s->next_local++;
    p->random_id = rid;
    p->key = s->open;
    p->thread = s->thr.on ? s->thr.t.root : 0;
    p->state = TGL_SEND_PENDING;
    p->date = (int)time(NULL);
    p->silent = s->next_silent ? 1 : 0;
    s->next_silent = 0;
    s->npd++;
    if (!s->thr.on)
        draft_sent(s, s->open);
    if (s->more.detached)
        window_drop(s);                          /* what we send belongs to the present */
    bump_m(s);
    return p->local_id;
}

static int send_fail(tgl_chats *s, int64_t local_id, int rc)
{
    int pi = pend_find(s, local_id);
    if (pi >= 0 && !s->pd[pi].done) {
        s->pd[pi].state = TGL_SEND_FAILED;
        bump_m(s);
    }
    return rc;
}

/* What follows the answer (or the failure) of messages.sendMessage / sendMedia for pending message local_id. Shared by text and
 * voice so that the duplicate rules are the same: the same random_id is sent again on every retry. */
static int send_result(tgl_chats *s, int64_t local_id, tgl_peer key, int rc, tgl_value *res)
{
    int pi;
    if (rc == TGL_ERR_LOGGED_OUT)
        return rc;
    if (rc == TGL_ERR_RPC) {
        const tgl_rpc_error *e = tgl_client_last_rpc_error(s->c);
        if (e && strcmp(e->message, "RANDOM_ID_DUPLICATE") == 0) {
            int p2 = pend_find(s, local_id);
            if (p2 >= 0) {
                s->pd[p2].dup = 1;
                if (peq(s->open, s->pd[p2].key) && s->hist_loaded)
                    mark_hist_stale(s);
                dialogs_stale(s);
            }
        }
        return send_fail(s, local_id, rc);
    }
    if (rc != TGL_OK)
        return send_fail(s, local_id, rc);
    apply_updates(s, res, local_id);
    tgl_value_free(res);
    pi = pend_find(s, local_id);
    if (pi >= 0 && !s->pd[pi].done && s->pd[pi].hint)
        s->pd[pi].done = 1;                           /* delivered, the message itself comes with the updates */
    pi = pend_find(s, local_id);
    if (pi < 0 || s->pd[pi].done) {
        pend_purge(s);
        return TGL_OK;
    }
    s->pd[pi].dup = 1;                                /* answered, but we cannot tell what happened */
    dialogs_stale(s);
    if (peq(s->open, key) && s->hist_loaded)
        mark_hist_stale(s);
    return send_fail(s, local_id, TGL_ERR_PROTO);
}

static int media_step(tgl_chats *s, int pi);
static int sticker_send(tgl_chats *s, int64_t local_id);
static int gif_send(tgl_chats *s, int64_t local_id);

/* Adds reply_to = inputReplyToMessage(reply_id) to a built sendMessage / sendMedia (the flag bit is set by the serializer). The
 * same reply is sent again on every retry, like the random_id, so a resumed upload still answers the right message.
 * top > 0: written in a thread; a message that answers nothing in particular answers the root. */
static tgl_value *add_reply(const tgl_chats *s, tgl_value *q, int reply_id, int top)
{
    tgl_value *r;
    if (reply_id <= 0)
        reply_id = top;
    if (!q || reply_id <= 0)
        return q;
    r = vobj(s, "inputReplyToMessage", "reply_to_msg_id", tgl_v_int(reply_id), END);
    if (r && top > 0 && tgl_v_set(r, "top_msg_id", tgl_v_int(top)) != TGL_OK) {
        tgl_value_free(r);
        r = NULL;
    }
    if (!r || tgl_v_set(q, "reply_to", r) != TGL_OK) {
        tgl_value_free(q);                          /* NULL query: the call fails with an argument error, nothing is sent without the reply */
        return NULL;
    }
    return q;
}

int tgl_chats_send_set_reply(tgl_chats *s, int64_t local_id, int reply_to_id)
{
    int pi;
    if (!s || reply_to_id <= 0)
        return TGL_ERR_ARG;
    pi = pend_find(s, local_id);
    if (pi < 0 || s->pd[pi].done)
        return TGL_ERR_ARG;
    s->pd[pi].reply_id = reply_to_id;
    bump_m(s);
    return TGL_OK;
}

void tgl_chats_next_silent(tgl_chats *s)
{
    if (s)
        s->next_silent = 1;
}

/* ---- the door of tgl_sched.c ---- */

tgl_sched_state *tgl_chats_x_sched_state(tgl_chats *s) { return &s->sched; }
int tgl_chats_x_peer(const tgl_value *peer, tgl_peer *out) { return peer_of(peer, out); }

int tgl_chats_x_parse_message(tgl_chats *s, const tgl_value *v, tgl_peer *p, tgl_sched_item *out)
{
    msg_t m;
    if (!msg_parse(s, v, &m, p))
        return 0;
    if (m.kind == TGL_MSG_SERVICE) {
        msg_free(&m);
        return 0;
    }
    out->id = m.id; out->date = m.date; out->edit_date = m.edit_date; out->kind = m.kind;
    out->text = m.text; out->media = m.media; out->fmt = m.fmt;       /* ownership moves */
    m.text = NULL; m.media = NULL; m.fmt = NULL;
    msg_free(&m);
    return 1;
}

void tgl_chats_x_touch_open(tgl_chats *s, tgl_peer p)
{
    if (peq(s->open, p))
        bump_m(s);
}

int tgl_chats_x_compose(const char *utf8, size_t max_units, int may_be_empty, char **text, tgl_fmt **fmt)
{
    size_t a = 0, b = strlen(utf8), units = 0;
    char *t, *plain;
    while (a < b && (utf8[a] == ' ' || (utf8[a] >= 9 && utf8[a] <= 13)))
        a++;
    while (b > a && (utf8[b - 1] == ' ' || (utf8[b - 1] >= 9 && utf8[b - 1] <= 13)))
        b--;
    if ((a == b && !may_be_empty) || b - a > max_units * 4 || utf8_units(utf8 + a, b - a, &units) != 0 || units > max_units)
        return TGL_ERR_ARG;
    if (!(t = (char *)malloc(b - a + 1)))
        return TGL_ERR_MEM;
    memcpy(t, utf8 + a, b - a);
    t[b - a] = 0;
    plain = tgl_fmt_markers(t, fmt);
    sfree(&t);
    if (!plain)
        return TGL_ERR_MEM;
    *text = plain;
    return 0;
}

tgl_value *tgl_chats_x_add_entities(tgl_chats *s, tgl_value *q, const tgl_fmt *f) { return add_entities(s, q, f); }
void tgl_chats_x_draft_sent(tgl_chats *s, tgl_peer p) { draft_sent(s, p); }

int tgl_chats_send_perform(tgl_chats *s, int64_t local_id)
{
    int pi, rc;
    tgl_peer key;
    tgl_value *ip, *q, *res = NULL;
    int64_t rid;
    char *text;
    if (!s)
        return TGL_ERR_ARG;
    pi = pend_find(s, local_id);
    if (pi < 0 || s->pd[pi].done)
        return TGL_ERR_ARG;
    if (s->pd[pi].vu) {                               /* voice or photo: all the steps, one after the other */
        do
            rc = tgl_chats_send_step(s, local_id);
        while (rc == 0);
        return rc == 1 ? TGL_OK : rc;                 /* an album item: TGL_CHATS_ALBUM_WAIT while others are not there */
    }
    if (s->pd[pi].stk)
        return sticker_send(s, local_id);
    if (s->pd[pi].gif)
        return gif_send(s, local_id);
    key = s->pd[pi].key;
    rid = s->pd[pi].random_id;
    ip = input_peer(s, key);
    if (!ip)
        return send_fail(s, local_id, TGL_ERR_ARG);
    text = xdup(s->pd[pi].text);
    if (!text) {
        tgl_value_free(ip);
        return TGL_ERR_MEM;
    }
    s->pd[pi].state = TGL_SEND_PENDING;
    bump_m(s);
    q = vobj(s, "messages.sendMessage", "clear_draft", tgl_v_bool(1), "peer", ip, "message", tgl_v_str(text),
             "random_id", tgl_v_int(rid), END);
    q = add_reply(s, q, s->pd[pi].reply_id, s->pd[pi].thread);
    if (q && s->pd[pi].silent && tgl_v_set(q, "silent", tgl_v_bool(1)) != TGL_OK) {
        tgl_value_free(q);
        q = NULL;
    }
    q = add_entities(s, q, s->pd[pi].fmt);
    sfree(&text);
    rc = call(s, q, &res);
    return send_result(s, local_id, key, rc, res);
}

int tgl_chats_send_step(tgl_chats *s, int64_t local_id)
{
    int pi, rc;
    if (!s)
        return TGL_ERR_ARG;
    pi = pend_find(s, local_id);
    if (pi < 0 || s->pd[pi].done)
        return TGL_ERR_ARG;
    if (s->pd[pi].vu)
        return media_step(s, pi);
    rc = tgl_chats_send_perform(s, local_id);
    return rc == TGL_OK ? 1 : rc;
}

/* The durations the sender may choose: voice and round messages only once, photos and videos also 1 to 60 seconds. */
static int ttl_fits(int once_only, int64_t seconds)
{
    return seconds == TGL_TTL_ONCE || (!once_only && seconds >= 1 && seconds <= 60);
}

int tgl_chats_send_set_ttl(tgl_chats *s, int64_t local_id, int seconds)
{
    int pi, peer;
    pend_t *p;
    vup_t *v;
    if (!s || (pi = pend_find(s, local_id)) < 0)
        return TGL_ERR_ARG;
    p = &s->pd[pi];
    v = p->vu;
    /* only before anything of it has left: afterwards the server may already hold an ordinary one */
    if (p->done || !v || p->album || p->thread || p->dup || p->state != TGL_SEND_PENDING || v->file_id || v->ready)
        return TGL_ERR_ARG;
    if (v->kind != UP_PHOTO && v->kind != UP_VIDEO && v->kind != UP_VOICE)
        return TGL_ERR_ARG;
    peer = p->key.type == TGL_PEER_USER ? ht_find(s, TGL_PEER_USER, p->key.id) : -1;
    if (peer < 0 || s->peers[peer].self || s->peers[peer].bot || p->key.id == self_id(s))
        return TGL_ERR_ARG;
    if (!ttl_fits(v->kind == UP_VOICE || v->round, seconds))
        return TGL_ERR_ARG;
    v->ttl = seconds;
    bump_m(s);
    return TGL_OK;
}

int tgl_chats_send_ttl(const tgl_chats *s, int64_t local_id)
{
    int pi;
    return s && (pi = pend_find(s, local_id)) >= 0 && !s->pd[pi].done && s->pd[pi].vu ? s->pd[pi].vu->ttl : 0;
}

int tgl_chats_send_progress(const tgl_chats *s, int64_t local_id, size_t *sent, size_t *total)
{
    int pi;
    const vup_t *v;
    if (sent) *sent = 0;
    if (total) *total = 0;
    if (!s || (pi = pend_find(s, local_id)) < 0 || s->pd[pi].done || !s->pd[pi].vu)
        return 0;
    v = s->pd[pi].vu;
    if (total) *total = v->len;
    if (sent) {
        size_t b = (size_t)v->next_part * (v->path ? UP_FILE_PART : UP_PART);
        *sent = b > v->len ? v->len : b;
    }
    return 1;
}

/* ---- stickers ---- */

static int64_t pend_add_media(tgl_chats *s, vup_t *v, char *caption, int64_t rid);
static int pend_reserve(tgl_chats *s, int64_t *rid_out);

int64_t tgl_chats_send_sticker_begin(tgl_chats *s, const tgl_sticker_doc *doc)
{
    int pi, rc;
    int64_t rid = 0, local;
    tgl_sticker_doc *d;
    if (!s || !doc || !doc->id || s->open.type == TGL_PEER_NONE)
        return TGL_ERR_ARG;
    pi = ht_find(s, s->open.type, s->open.id);
    if (pi < 0 || !can_stickers(s, &s->peers[pi]))
        return TGL_CHATS_ERR_RIGHTS;
    rc = pend_reserve(s, &rid);
    if (rc != TGL_OK)
        return rc;
    d = (tgl_sticker_doc *)malloc(sizeof *d);
    if (!d)
        return TGL_ERR_MEM;
    *d = *doc;
    d->alt[sizeof d->alt - 1] = 0;
    local = pend_add_media(s, NULL, NULL, rid);
    if (local > 0) {
        s->pd[s->npd - 1].stk = d;
        s->pd[s->npd - 1].stkv = vc_from_doc(d);
    } else
        free(d);
    return local;
}

/* messages.sendMedia with inputMediaDocument. A refused (expired) file reference means nothing was delivered: it is renewed once
 * and the same random_id is sent again. */
static int sticker_send(tgl_chats *s, int64_t local_id)
{
    int pi = pend_find(s, local_id), rc, tries;
    tgl_sticker_doc doc;
    tgl_peer key = s->pd[pi].key;
    for (tries = 0; ; tries++) {
        tgl_value *ip, *q, *res = NULL, *id, *media;
        const tgl_rpc_error *e;
        pi = pend_find(s, local_id);
        if (pi < 0 || s->pd[pi].done || !s->pd[pi].stk)
            return TGL_ERR_ARG;
        doc = *s->pd[pi].stk;
        ip = input_peer(s, key);
        if (!ip)
            return send_fail(s, local_id, TGL_ERR_ARG);
        s->pd[pi].state = TGL_SEND_PENDING;
        bump_m(s);
        id = vobj(s, "inputDocument", "id", tgl_v_int(doc.id), "access_hash", tgl_v_int(doc.access_hash),
                  "file_reference", tgl_v_bytes(doc.file_ref, (size_t)doc.file_ref_len), END);
        media = vobj(s, "inputMediaDocument", "id", id, END);
        q = vobj(s, "messages.sendMedia", "clear_draft", tgl_v_bool(0), "peer", ip, "media", media, "message", tgl_v_str(""),
                 "random_id", tgl_v_int(s->pd[pi].random_id), END);
        q = add_reply(s, q, s->pd[pi].reply_id, s->pd[pi].thread);
        rc = call(s, q, &res);
        e = rc == TGL_ERR_RPC ? tgl_client_last_rpc_error(s->c) : NULL;
        if (tries == 0 && e && strncmp(e->message, "FILE_REFERENCE_", 15) == 0 && s->stk.refresh) {
            int r2 = s->stk.refresh(s->stk.ctx, &doc);
            if (r2 == TGL_ERR_LOGGED_OUT)
                return r2;
            pi = pend_find(s, local_id);
            if (pi < 0 || !s->pd[pi].stk)
                return TGL_ERR_ARG;
            if (r2 != TGL_OK)
                return send_fail(s, local_id, r2);
            *s->pd[pi].stk = doc;
            continue;
        }
        rc = send_result(s, local_id, key, rc, res);
        if (rc == TGL_OK && s->stk.sent)
            s->stk.sent(s->stk.ctx, &doc);
        return rc;
    }
}

int tgl_chats_message_sticker_doc(const tgl_chats *s, size_t i, tgl_sticker_doc *out)
{
    const msg_t *m;
    if (!s || !out || i >= s->hn)
        return TGL_ERR_ARG;
    m = &s->h[i];
    if (!m->vc || m->kind != TGL_MSG_STICKER)
        return TGL_ERR_ARG;
    doc_from_vc(m->vc, m->media, out);
    return TGL_OK;
}

void tgl_chats_x_set_sticker_hooks(tgl_chats *s, const tgl_sticker_hooks *h)
{
    if (!s)
        return;
    if (h)
        s->stk = *h;
    else
        memset(&s->stk, 0, sizeof s->stk);
}

#include "tgl_chats_gifs.inc"

/* ---- voice messages and photos: unsent ones ---- */

/* Room for one more pending message and a fresh non-zero random_id that no other pending message uses. The random_id is chosen
 * now, BEFORE anything is sent, and is reused by every retry: a lost answer can never duplicate the message. */
static int pend_reserve(tgl_chats *s, int64_t *rid_out)
{
    int64_t rid = 0;
    size_t i;
    pend_purge(s);
    if (s->npd >= MAX_PEND)
        return TGL_ERR_MEM;
    if (s->npd + 1 > s->cappd) {
        size_t nc = s->cappd ? s->cappd * 2 : 8;
        pend_t *n = (pend_t *)realloc(s->pd, nc * sizeof *n);
        if (!n)
            return TGL_ERR_MEM;
        s->pd = n; s->cappd = nc;
    }
    for (;;) {
        if (tgl_random(&rid, sizeof rid) != TGL_OK)
            return TGL_ERR_CRYPTO;
        if (rid == 0)
            continue;
        for (i = 0; i < s->npd && s->pd[i].random_id != rid; i++)
            ;
        if (i == s->npd)
            break;
    }
    *rid_out = rid;
    return TGL_OK;
}

static int open_writable(tgl_chats *s)
{
    int pi;
    if (s->open.type == TGL_PEER_NONE)
        return 0;
    pi = ht_find(s, s->open.type, s->open.id);
    return pi >= 0 && can_write(s, &s->peers[pi]);
}

/* Takes ownership of v and of caption (may be NULL = ""); on failure frees them. */
static int64_t pend_add_media(tgl_chats *s, vup_t *v, char *caption, int64_t rid)
{
    pend_t *p = &s->pd[s->npd];
    memset(p, 0, sizeof *p);
    p->text = caption ? caption : xdup("");
    if (!p->text || apply_markers(s, &p->text, &p->fmt) != 0) {
        sfree(&p->text);
        vup_free(v);
        return TGL_ERR_MEM;
    }
    p->vu = v;
    p->local_id = s->next_local++;
    p->random_id = rid;
    p->key = s->open;
    p->thread = s->thr.on ? s->thr.t.root : 0;
    p->state = TGL_SEND_PENDING;
    p->date = (int)time(NULL);
    s->npd++;
    if (s->more.detached && peq(p->key, s->open))
        window_drop(s);                          /* what we send belongs to the present */
    bump_m(s);
    return p->local_id;
}

int64_t tgl_chats_send_voice_begin(tgl_chats *s, const uint8_t *ogg, size_t len, int duration_ms, const uint8_t *wave)
{
    int rc;
    vup_t *v;
    tgl_voice_dec *d = NULL;
    int64_t rid = 0;
    if (!s || !ogg || len == 0 || len > (size_t)TGL_VOICE_MAX_FILE || !open_writable(s))
        return TGL_ERR_ARG;
    rc = tgl_voice_dec_open(ogg, len, 8000, &d);          /* only well formed files of ours go out; also gives the length */
    if (rc != TGL_OK)
        return rc == TGL_ERR_MEM ? TGL_ERR_MEM : TGL_ERR_ARG;
    if (duration_ms <= 0)
        duration_ms = tgl_voice_dec_duration_ms(d);
    tgl_voice_dec_free(d);
    if (duration_ms <= 0 || duration_ms > TGL_VOICE_MAX_MS)
        return TGL_ERR_ARG;
    rc = pend_reserve(s, &rid);
    if (rc != TGL_OK)
        return rc;
    v = (vup_t *)calloc(1, sizeof *v);
    if (!v)
        return TGL_ERR_MEM;
    v->data = (uint8_t *)malloc(len);
    if (!v->data) {
        free(v);
        return TGL_ERR_MEM;
    }
    memcpy(v->data, ogg, len);
    v->kind = UP_VOICE;
    v->len = len; v->duration_ms = duration_ms;
    if (wave)
        memcpy(v->wave, wave, sizeof v->wave);
    return pend_add_media(s, v, NULL, rid);
}

/* Telegram refuses photos whose sides add up to more than 10000 pixels or whose ratio is above 20 (PHOTO_INVALID_DIMENSIONS). */
static int photo_dims_ok(int w, int h)
{
    int lo = w < h ? w : h, hi = w < h ? h : w;
    return w > 0 && h > 0 && w + h <= 10000 && hi <= 20 * lo;
}

int64_t tgl_chats_send_photo_begin(tgl_chats *s, const uint8_t *jpeg, size_t len, const char *caption)
{
    int rc, w = 0, h = 0;
    vup_t *v;
    char *cap = NULL;
    int64_t rid = 0;
    size_t a = 0, b = 0, units = 0;
    if (!s || !jpeg || len == 0 || len > (size_t)TGL_PHOTO_MAX_FILE || !open_writable(s))
        return TGL_ERR_ARG;
    if (caption) {
        b = strlen(caption);
        while (a < b && (caption[a] == ' ' || (caption[a] >= 9 && caption[a] <= 13)))
            a++;
        while (b > a && (caption[b - 1] == ' ' || (caption[b - 1] >= 9 && caption[b - 1] <= 13)))
            b--;
        if (b - a > (size_t)TGL_CHATS_MAX_CAPTION * 4)
            return TGL_CHATS_ERR_CAPTION;
        if (utf8_units(caption + a, b - a, &units) != 0)
            return TGL_ERR_ARG;
        if (units > TGL_CHATS_MAX_CAPTION)
            return TGL_CHATS_ERR_CAPTION;
    }
    v = (vup_t *)calloc(1, sizeof *v);
    if (!v)
        return TGL_ERR_MEM;
    rc = tgl_jpeg_sanitize(jpeg, len, &v->data, &v->len, &w, &h);   /* what goes out is always the stripped copy */
    if (rc != TGL_OK) {
        free(v);
        return rc == TGL_ERR_MEM ? TGL_ERR_MEM : TGL_ERR_ARG;
    }
    if (!photo_dims_ok(w, h)) {
        vup_free(v);
        return TGL_CHATS_ERR_DIMENSIONS;
    }
    v->kind = UP_PHOTO; v->w = w; v->h = h;
    rc = pend_reserve(s, &rid);
    if (rc != TGL_OK) {
        vup_free(v);
        return rc;
    }
    cap = (char *)malloc(b - a + 1);
    if (!cap) {
        vup_free(v);
        return TGL_ERR_MEM;
    }
    if (b > a)
        memcpy(cap, caption + a, b - a);
    cap[b - a] = 0;
    return pend_add_media(s, v, cap, rid);
}

int tgl_chats_send_photo_data(const tgl_chats *s, int64_t local_id, const uint8_t **jpeg, size_t *len)
{
    int pi;
    const vup_t *v;
    const uint8_t *p;
    size_t n;
    if (jpeg) *jpeg = NULL;
    if (len) *len = 0;
    if (!s || (pi = pend_find(s, local_id)) < 0 || s->pd[pi].done || !(v = s->pd[pi].vu) || v->kind == UP_VOICE)
        return 0;
    p = v->kind == UP_VIDEO ? v->thumb : v->data;
    n = v->kind == UP_VIDEO ? v->thumb_len : v->len;
    if (!p)
        return 0;
    if (jpeg) *jpeg = p;
    if (len) *len = n;
    return 1;
}

/* Trimmed copy of a media caption (NULL = ""), or a negative code in *rc. */
static char *caption_dup(const char *caption, int *rc)
{
    size_t a = 0, b = 0, units = 0;
    char *cap;
    *rc = TGL_OK;
    if (caption) {
        b = strlen(caption);
        while (a < b && (caption[a] == ' ' || (caption[a] >= 9 && caption[a] <= 13)))
            a++;
        while (b > a && (caption[b - 1] == ' ' || (caption[b - 1] >= 9 && caption[b - 1] <= 13)))
            b--;
        if (b - a > (size_t)TGL_CHATS_MAX_CAPTION * 4) {
            *rc = TGL_CHATS_ERR_CAPTION;
            return NULL;
        }
        if (utf8_units(caption + a, b - a, &units) != 0) {
            *rc = TGL_ERR_ARG;
            return NULL;
        }
        if (units > TGL_CHATS_MAX_CAPTION) {
            *rc = TGL_CHATS_ERR_CAPTION;
            return NULL;
        }
    }
    cap = (char *)malloc(b - a + 1);
    if (!cap) {
        *rc = TGL_ERR_MEM;
        return NULL;
    }
    if (b > a)
        memcpy(cap, caption + a, b - a);
    cap[b - a] = 0;
    return cap;
}

int64_t tgl_chats_send_video_begin(tgl_chats *s, const tgl_video_out *o)
{
    int rc = TGL_ERR_ARG, pi, tw = 0, th = 0;
    long size = 0;
    vup_t *v = NULL;
    char *cap = NULL;
    int64_t rid = 0, local;
    if (!o || !o->path)
        return TGL_ERR_ARG;
    v = (vup_t *)calloc(1, sizeof *v);
    if (!v || !(v->path = xdup(o->path))) {
        free(v);
        remove(o->path);
        return TGL_ERR_MEM;
    }
    v->kind = UP_VIDEO;                                    /* from here vup_free deletes the file */
    if (!s || s->open.type == TGL_PEER_NONE || (pi = ht_find(s, s->open.type, s->open.id)) < 0 || o->w <= 0 || o->h <= 0 ||
        o->duration_ms < 0 || !o->thumb || o->thumb_len == 0 || o->thumb_len > TGL_VIDEO_MAX_THUMB ||
        (o->round && (o->w != o->h || o->w > TGL_ROUND_MAX_SIDE || o->duration_ms > TGL_ROUND_MAX_MS + 1000)))
        goto fail;
    if (!can_video(s, &s->peers[pi], o->round)) {
        rc = TGL_CHATS_ERR_RIGHTS;
        goto fail;
    }
    v->f = fopen(v->path, "rb");
    if (!v->f || fseek(v->f, 0, SEEK_END) != 0 || (size = ftell(v->f)) <= 0)
        goto fail;
    if ((unsigned long)size > TGL_VIDEO_MAX_FILE) {
        rc = TGL_CHATS_ERR_TOO_BIG;
        goto fail;
    }
    v->len = (size_t)size;
    rc = tgl_jpeg_sanitize(o->thumb, o->thumb_len, &v->thumb, &v->thumb_len, &tw, &th);
    if (rc != TGL_OK) {
        rc = rc == TGL_ERR_MEM ? TGL_ERR_MEM : TGL_ERR_ARG;
        goto fail;
    }
    v->w = o->w; v->h = o->h; v->duration_ms = o->duration_ms;
    v->round = o->round != 0; v->has_audio = o->has_audio != 0;
    cap = caption_dup(o->round ? NULL : o->caption, &rc);
    if (!cap)
        goto fail;
    rc = pend_reserve(s, &rid);
    if (rc != TGL_OK)
        goto fail;
    local = pend_add_media(s, v, cap, rid);
    return local;
fail:
    free(cap);
    vup_free(v);
    return rc;
}

int64_t tgl_chats_send_file_begin(tgl_chats *s, const tgl_file_out *o)
{
    int rc = TGL_ERR_ARG, pi, tw = 0, th = 0;
    long size = 0;
    vup_t *v = NULL;
    char *cap = NULL, name[TGL_FILENAME_MAX + 8];
    int64_t rid = 0, local;
    tgl_peer key;
    if (!o || !o->path)
        return TGL_ERR_ARG;
    v = (vup_t *)calloc(1, sizeof *v);
    if (!v || !(v->path = xdup(o->path))) {
        free(v);
        remove(o->path);
        return TGL_ERR_MEM;
    }
    v->kind = UP_FILE;                                     /* from here vup_free deletes the file */
    if (!s)
        goto fail;
    key = o->peer.type == TGL_PEER_NONE ? s->open : o->peer;
    if (key.type == TGL_PEER_NONE || (pi = ht_find(s, key.type, key.id)) < 0)
        goto fail;
    if (!can_docs(s, &s->peers[pi])) {
        rc = TGL_CHATS_ERR_RIGHTS;
        goto fail;
    }
    v->f = fopen(v->path, "rb");
    if (!v->f || fseek(v->f, 0, SEEK_END) != 0 || (size = ftell(v->f)) <= 0)
        goto fail;
    if ((unsigned long)size > TGL_FILE_MAX) {
        rc = TGL_CHATS_ERR_TOO_BIG;
        goto fail;
    }
    v->len = (size_t)size;
    tgl_filename_sanitize(o->name, name, sizeof name);
    if (!(v->name = xdup(name))) {
        rc = TGL_ERR_MEM;
        goto fail;
    }
    tgl_mime_for_file(o->mime, name, v->mime, sizeof v->mime);
    if (o->thumb && o->thumb_len && o->thumb_len <= TGL_VIDEO_MAX_THUMB &&
        tgl_jpeg_sanitize(o->thumb, o->thumb_len, &v->thumb, &v->thumb_len, &tw, &th) != TGL_OK)
        v->thumb = NULL, v->thumb_len = 0;                 /* a thumbnail is a nicety: the file goes without */
    if (o->w > 0 && o->h > 0) {
        v->w = o->w;
        v->h = o->h;
    }
    cap = caption_dup(o->caption, &rc);
    if (!cap)
        goto fail;
    rc = pend_reserve(s, &rid);
    if (rc != TGL_OK)
        goto fail;
    local = pend_add_media(s, v, cap, rid);
    if (local > 0)
        s->pd[s->npd - 1].key = key;
    return local;
fail:
    free(cap);
    vup_free(v);
    return rc;
}

int tgl_chats_send_is_file(const tgl_chats *s, int64_t local_id)
{
    int pi;
    return s && (pi = pend_find(s, local_id)) >= 0 && s->pd[pi].vu && (s->pd[pi].vu->path || s->pd[pi].album);
}

/* One part of a file of pending message local (the video itself, or its thumbnail). 0: stored; else the message is FAILED (or
 * gone) and the code to return. */
static int send_part(tgl_chats *s, int64_t local, int64_t file_id, int big, int part, int nparts, const uint8_t *p, size_t n)
{
    tgl_value *q, *res = NULL;
    int rc, pi;
    if (big)
        q = vobj(s, "upload.saveBigFilePart", "file_id", tgl_v_int(file_id), "file_part", tgl_v_int(part),
                 "file_total_parts", tgl_v_int(nparts), "bytes", tgl_v_bytes(p, n), END);
    else
        q = vobj(s, "upload.saveFilePart", "file_id", tgl_v_int(file_id), "file_part", tgl_v_int(part),
                 "bytes", tgl_v_bytes(p, n), END);
    rc = call(s, q, &res);
    if (rc == TGL_ERR_LOGGED_OUT)
        return rc;
    pi = pend_find(s, local);
    if (pi < 0 || s->pd[pi].done || !s->pd[pi].vu) {      /* discarded or replaced while the call was running */
        tgl_value_free(res);
        return rc == TGL_OK ? TGL_ERR_ARG : rc;
    }
    if (rc == TGL_ERR_RPC) {
        const tgl_rpc_error *e = tgl_client_last_rpc_error(s->c);
        if (e && (strncmp(e->message, "FILE_PART_", 10) == 0 || strncmp(e->message, "FILE_PARTS_", 11) == 0 ||
                  strncmp(e->message, "FILE_ID_", 8) == 0))
            s->pd[pi].vu->file_id = 0;                     /* the server wants it from the beginning */
        return send_fail(s, local, rc);
    }
    if (rc != TGL_OK)
        return send_fail(s, local, rc);
    if (!res || res->kind != TGL_V_BOOL || !res->i) {      /* anything but boolTrue: the part was not stored */
        tgl_value_free(res);
        return send_fail(s, local, TGL_ERR_PROTO);
    }
    tgl_value_free(res);
    s->pd[pi].vu->stamp = tgl_client_now_ms();             /* the TTL counts from the last part that went through */
    return 0;
}

/* inputMediaUploadedDocument of a file sent as it is (consumes file). force_file: the server must not turn it into a player or a
 * photo. */
static tgl_value *file_media(const tgl_chats *s, const vup_t *v, tgl_value *file)
{
    tgl_value *attrs = tgl_v_vector(), *media, *thumb = NULL;
    if (!attrs || tgl_v_push(attrs, vobj(s, "documentAttributeFilename", "file_name", tgl_v_str(v->name), END)) != TGL_OK ||
        (v->w > 0 && v->h > 0 &&
         tgl_v_push(attrs, vobj(s, "documentAttributeImageSize", "w", tgl_v_int(v->w), "h", tgl_v_int(v->h), END)) != TGL_OK)) {
        tgl_value_free(attrs); tgl_value_free(file);
        return NULL;
    }
    media = vobj(s, "inputMediaUploadedDocument", "force_file", tgl_v_bool(1), "file", file, "mime_type", tgl_v_str(v->mime),
                 "attributes", attrs, END);
    if (media && v->thumb) {
        thumb = vobj(s, "inputFile", "id", tgl_v_int(v->thumb_id), "parts", tgl_v_int(1), "name", tgl_v_str("thumb.jpg"),
                     "md5_checksum", tgl_v_str(""), END);
        if (!thumb || tgl_v_set(media, "thumb", thumb) != TGL_OK) {
            tgl_value_free(media);
            media = NULL;
        }
    }
    return media;
}

static int album_send(tgl_chats *s, int64_t local_id);
static int album_keep(vup_t *v, const tgl_value *res);

/* One network action for a pending voice message or photo: an upload part, or the final messages.sendMedia. Pointers into s->pd do
 * not survive a call (updates may arrive inside it), so the message is found again by local_id afterwards. */
static int media_step(tgl_chats *s, int pi)
{
    pend_t *p = &s->pd[pi];
    vup_t *v = p->vu;
    int64_t local = p->local_id, now = tgl_client_now_ms();
    tgl_peer key = p->key;
    tgl_value *q, *res = NULL;
    /* files past 200 MB need bigger parts to stay under the server's part count */
    size_t psize = !v->path ? UP_PART : v->len > UP_HUGE ? 2 * UP_FILE_PART : UP_FILE_PART;
    int rc;
    if (v->path ? !v->f : !v->data || v->len == 0)            /* restored from the snapshot without its audio / picture */
        return send_fail(s, local, TGL_ERR_ARG);
    if (v->ttl && (p->album || v->kind == UP_FILE))             /* there is no way to say it there: nothing leaves */
        return send_fail(s, local, TGL_ERR_ARG);
    if (p->state != TGL_SEND_PENDING) {
        p->state = TGL_SEND_PENDING;
        bump_m(s);
    }
    if (p->album && v->ready)                                 /* on the server already: the album goes when all of it is */
        return album_send(s, local);
    if (v->file_id == 0 || now - v->stamp > UP_TTL_MS) {      /* (re)start: a new file id, nothing is assumed about old parts */
        int64_t fid = 0, tid = 0;
        while (fid == 0 || tid == 0 || fid == tid)
            if (tgl_random(&fid, sizeof fid) != TGL_OK || tgl_random(&tid, sizeof tid) != TGL_OK)
                return send_fail(s, local, TGL_ERR_CRYPTO);
        v->file_id = fid; v->next_part = 0; v->stamp = now;
        v->thumb_id = tid; v->thumb_sent = 0;
        v->big = v->len > s->up_big;
        v->nparts = (int)((v->len + psize - 1) / psize);
    }
    if (v->thumb && !v->thumb_sent) {                         /* one small part */
        rc = send_part(s, local, v->thumb_id, 0, 0, 1, v->thumb, v->thumb_len);
        if (rc != 0)
            return rc;
        if ((pi = pend_find(s, local)) >= 0 && s->pd[pi].vu)
            s->pd[pi].vu->thumb_sent = 1;
        return 0;
    }
    if (v->next_part < v->nparts) {
        size_t off = (size_t)v->next_part * psize, n = v->len - off < psize ? v->len - off : psize;
        int part = v->next_part;
        uint8_t *buf = NULL;
        if (v->path) {
            buf = (uint8_t *)malloc(n);
            if (!buf)
                return send_fail(s, local, TGL_ERR_MEM);
            if (fseek(v->f, (long)off, SEEK_SET) != 0 || fread(buf, 1, n, v->f) != n) {
                free(buf);                                    /* the file is gone or shorter: it cannot be sent */
                return send_fail(s, local, TGL_ERR_ARG);
            }
        }
        rc = send_part(s, local, v->file_id, v->big, part, v->nparts, buf ? buf : v->data + off, n);
        if (buf) {
            tgl_wipe(buf, n);
            free(buf);
        }
        if (rc != 0)
            return rc;
        if ((pi = pend_find(s, local)) >= 0 && s->pd[pi].vu && s->pd[pi].vu->next_part == part)
            s->pd[pi].vu->next_part++;
        return 0;
    }
    /* every part is on the server: sendMedia, with the random_id that was fixed at begin */
    {
        tgl_value *ip = input_peer(s, key), *file, *media = NULL;
        int64_t rid = p->random_id;
        int photo = v->kind == UP_PHOTO;
        const char *fname = photo ? "photo.jpg" : v->kind == UP_VIDEO ? "video.mp4" : v->kind == UP_FILE ? v->name : "voice.ogg";
        if (!ip) 
            return send_fail(s, local, TGL_ERR_ARG);
        if (v->big)
            file = vobj(s, "inputFileBig", "id", tgl_v_int(v->file_id), "parts", tgl_v_int(v->nparts),
                        "name", tgl_v_str(fname), END);
        else
            file = vobj(s, "inputFile", "id", tgl_v_int(v->file_id), "parts", tgl_v_int(v->nparts),
                        "name", tgl_v_str(fname), "md5_checksum", tgl_v_str(""), END);
        if (photo) {
            media = vobj(s, "inputMediaUploadedPhoto", "file", file, END);
        } else if (v->kind == UP_FILE) {
            media = file_media(s, v, file);
        } else if (v->kind == UP_VIDEO) {
            tgl_value *attrs = tgl_v_vector(), *thumb, *a;
            thumb = vobj(s, "inputFile", "id", tgl_v_int(v->thumb_id), "parts", tgl_v_int(1),
                         "name", tgl_v_str("thumb.jpg"), "md5_checksum", tgl_v_str(""), END);
            a = vobj(s, "documentAttributeVideo", "duration", tgl_v_double(v->duration_ms / 1000.0),
                     "w", tgl_v_int(v->w), "h", tgl_v_int(v->h), END);
            if (a && tgl_v_set(a, v->round ? "round_message" : "supports_streaming", tgl_v_bool(1)) != TGL_OK) {
                tgl_value_free(a);
                a = NULL;
            }
            if (!attrs || tgl_v_push(attrs, a) != TGL_OK) {
                tgl_value_free(ip); tgl_value_free(attrs); tgl_value_free(file); tgl_value_free(thumb);
                return send_fail(s, local, TGL_ERR_MEM);
            }
            media = vobj(s, "inputMediaUploadedDocument", "file", file, "thumb", thumb, "mime_type", tgl_v_str("video/mp4"),
                         "attributes", attrs, END);
            /* without this a clip with no sound is turned into an animation */
            if (media && !v->round && !v->has_audio && tgl_v_set(media, "nosound_video", tgl_v_bool(1)) != TGL_OK) {
                tgl_value_free(media);
                media = NULL;
            }
        } else {
            tgl_value *attrs = tgl_v_vector();
            int dur = (v->duration_ms + 500) / 1000;
            if (dur < 1) dur = 1;
            if (!attrs || tgl_v_push(attrs, vobj(s, "documentAttributeAudio", "voice", tgl_v_bool(1), "duration", tgl_v_int(dur),
                                                 "waveform", tgl_v_bytes(v->wave, sizeof v->wave), END)) != TGL_OK) {
                tgl_value_free(ip); tgl_value_free(attrs); tgl_value_free(file);
                return send_fail(s, local, TGL_ERR_MEM);
            }
            media = vobj(s, "inputMediaUploadedDocument", "file", file, "mime_type", tgl_v_str("audio/ogg"), "attributes", attrs, END);
        }
        /* Every try builds the media here, so this one place keeps the message disappearing. If it cannot be said, the media is
         * dropped and the call fails: never sent without it. */
        if (media && v->ttl && tgl_v_set(media, "ttl_seconds", tgl_v_int(v->ttl)) != TGL_OK) {
            tgl_value_free(media);
            media = NULL;
        }
        if (p->album) {                                       /* leave it on the server, send nothing yet */
            q = vobj(s, "messages.uploadMedia", "peer", ip, "media", media, END);
            rc = call(s, q, &res);
            if (rc == TGL_ERR_LOGGED_OUT)
                return rc;
            pi = pend_find(s, local);
            if (pi < 0 || !s->pd[pi].vu) {
                tgl_value_free(res);
                return rc == TGL_OK ? TGL_ERR_ARG : rc;
            }
            if (rc == TGL_OK) {
                rc = album_keep(s->pd[pi].vu, res);
                tgl_value_free(res);
            } else if (rc == TGL_ERR_RPC) {
                s->pd[pi].vu->file_id = 0;
            }
            return rc == TGL_OK ? 0 : send_fail(s, local, rc);
        }
        q = vobj(s, "messages.sendMedia", "peer", ip, "media", media, "message", tgl_v_str(v->kind == UP_VOICE ? "" : cs(p->text)),
                 "random_id", tgl_v_int(rid), END);
        q = add_reply(s, q, p->reply_id, p->thread);
        q = add_entities(s, q, v->kind == UP_VOICE ? NULL : p->fmt);
        bump_m(s);
        rc = call(s, q, &res);
        rc = send_result(s, local, key, rc, res);
        if (rc == TGL_OK)
            return 1;
        pi = pend_find(s, local);                              /* a stale or expired upload must not be reused */
        if (rc == TGL_ERR_RPC && pi >= 0 && s->pd[pi].vu) {
            const tgl_rpc_error *e = tgl_client_last_rpc_error(s->c);
            if (e && (strncmp(e->message, "FILE_PART_", 10) == 0 || strncmp(e->message, "FILE_PARTS_", 11) == 0 ||
                      strncmp(e->message, "FILE_ID_", 8) == 0 || strcmp(e->message, "MEDIA_INVALID") == 0 ||
                      strcmp(e->message, "PHOTO_SAVE_FILE_INVALID") == 0))
                s->pd[pi].vu->file_id = 0;
        }
        return rc;
    }
}

int tgl_chats_send_discard(tgl_chats *s, int64_t local_id)
{
    int pi;
    if (!s)
        return TGL_ERR_ARG;
    pi = pend_find(s, local_id);
    if (pi < 0 || s->pd[pi].done)
        return TGL_ERR_ARG;
    pend_free(&s->pd[pi]);
    memmove(&s->pd[pi], &s->pd[pi + 1], (s->npd - 1 - (size_t)pi) * sizeof s->pd[0]);
    s->npd--;
    memset(&s->pd[s->npd], 0, sizeof s->pd[0]);
    bump_m(s);
    return TGL_OK;
}

#include "tgl_chats_album_inc.h"

/* ------------------------------------------------------------------ message actions */

/* The message of chat key in the open history or a remembered chat; NULL if the store does not hold it. Pointers are valid until
 * the next call that may touch the store (any net call): callers copy what they need first. */
static const msg_t *msg_find(const tgl_chats *s, tgl_peer key, int id)
{
    int found, ri;
    size_t i;
    if (id <= 0)
        return NULL;
    if (peq(s->open, key)) {
        size_t at = h_pos(s, id, &found);
        if (found || !s->thr.on)
            return found ? &s->h[at] : NULL;
    }
    ri = rc_find(s, key);
    if (ri >= 0)
        for (i = 0; i < s->rc[ri].n; i++)
            if (s->rc[ri].m[i].id == id)
                return &s->rc[ri].m[i];
    return NULL;
}

int tgl_chats_message_rights(const tgl_chats *s, tgl_peer p, int msg_id, tgl_msg_rights *out)
{
    const msg_t *m;
    int pi;
    if (out)
        memset(out, 0, sizeof *out);
    if (!s || !out || (pi = ht_find(s, p.type, p.id)) < 0 || !(m = msg_find(s, p, msg_id)))
        return 0;
    compute_rights(s, &s->peers[pi], m, out);
    return 1;
}

static tgl_value *input_channel(const tgl_chats *s, tgl_peer p)
{
    int pi = ht_find(s, p.type, p.id);
    if (p.type != TGL_PEER_CHANNEL || pi < 0 || !s->peers[pi].has_hash)
        return NULL;
    return vobj(s, "inputChannel", "channel_id", tgl_v_int(p.id), "access_hash", tgl_v_int(s->peers[pi].hash), END);
}

/* The error text of the last RPC error equals `what`. */
static int rpc_is(const tgl_chats *s, const char *what)
{
    const tgl_rpc_error *e = tgl_client_last_rpc_error(s->c);
    return e && strcmp(e->message, what) == 0;
}

int tgl_chats_edit_message(tgl_chats *s, tgl_peer p, int msg_id, const char *utf8)
{
    const msg_t *m;
    tgl_msg_rights r;
    size_t a = 0, b, units = 0;
    int pi, rc, caption, limit;
    tgl_value *ip, *q, *res = NULL;
    char *text, *old;
    tgl_fmt *fmt = NULL;
    if (!s || !utf8 || msg_id <= 0 || (pi = ht_find(s, p.type, p.id)) < 0)
        return TGL_ERR_ARG;
    m = msg_find(s, p, msg_id);
    if (!m)
        return TGL_ERR_ARG;                       /* only messages the store shows can be edited (peer + id, never a position) */
    compute_rights(s, &s->peers[pi], m, &r);
    if (!r.can_edit)
        return TGL_CHATS_ERR_RIGHTS;
    caption = m->kind != TGL_MSG_TEXT;
    limit = caption ? 1024 : TGL_CHATS_MAX_TEXT;
    b = strlen(utf8);
    while (a < b && (utf8[a] == ' ' || (utf8[a] >= 9 && utf8[a] <= 13)))
        a++;
    while (b > a && (utf8[b - 1] == ' ' || (utf8[b - 1] >= 9 && utf8[b - 1] <= 13)))
        b--;
    if ((a == b && !caption) || b - a > (size_t)limit * 4 || utf8_units(utf8 + a, b - a, &units) != 0 || (int)units > limit)
        return TGL_ERR_ARG;
    text = (char *)malloc(b - a + 1);
    if (!text)
        return TGL_ERR_MEM;
    memcpy(text, utf8 + a, b - a);
    text[b - a] = 0;
    {
        /* Markers are read only when the old text had none of its own: a literal **x** must survive an edit. */
        tgl_fmt *marks = NULL, *had = NULL;
        char *o = tgl_fmt_markers(cs(m->text), &had), *plain;
        if (!had) {
            plain = tgl_fmt_markers(text, &marks);
            if (!plain) {
                free(o);
                sfree(&text);
                return TGL_ERR_MEM;
            }
            sfree(&text);
            text = plain;
        }
        sfree(&o);
        free(had);
        if (!marks && strcmp(text, cs(m->text)) == 0) {      /* nothing to change: no request, the formatting stays */
            sfree(&text);
            return TGL_OK;
        }
        {
            tgl_fmt *kept = tgl_fmt_adjust(m->fmt, cs(m->text), text);
            fmt = tgl_fmt_merge(kept, marks, 0, text);
            free(kept);
            free(marks);
        }
    }
    ip = input_peer(s, p);
    if (!ip) {
        sfree(&text);
        free(fmt);
        return TGL_ERR_ARG;
    }
    q = vobj(s, "messages.editMessage", "peer", ip, "id", tgl_v_int(msg_id), "message", tgl_v_str(text), END);
    q = add_entities(s, q, fmt);
    free(fmt);
    rc = call(s, q, &res);
    if (rc == TGL_ERR_RPC && rpc_is(s, "MESSAGE_NOT_MODIFIED"))
        rc = TGL_OK, res = NULL;                  /* the server already has this text */
    if (rc != TGL_OK) {
        sfree(&text);
        return rc;
    }
    if (res) {
        apply_updates(s, res, 0);
        tgl_value_free(res);
    }
    /* The answer should have carried the edit. If the store still shows the old text (a pts gap, an answer without the update),
     * the chat is refreshed rather than left showing something the server no longer has. */
    m = msg_find(s, p, msg_id);
    old = m ? xdup(cs(m->text)) : NULL;
    if (m && strcmp(cs(old), text) != 0) {
        if (peq(s->open, p))
            mark_hist_stale(s);
        else {
            int ri = rc_find(s, p);
            if (ri >= 0)
                rc_drop(s, (size_t)ri);
        }
        dialogs_stale(s);
    }
    sfree(&old);
    sfree(&text);
    return TGL_OK;
}

/* Ids of a request: 1..100, positive, no duplicates, ascending. 0 on success. */
static int collect_ids(const int *ids, size_t n, size_t max, int *out)
{
    size_t i, j;
    if (!ids || n == 0 || n > max || n > 100)
        return TGL_ERR_ARG;
    for (i = 0; i < n; i++) {
        if (ids[i] <= 0)
            return TGL_ERR_ARG;
        out[i] = ids[i];
    }
    for (i = 1; i < n; i++) {                     /* insertion sort: at most 100 */
        int v = out[i];
        for (j = i; j > 0 && out[j - 1] > v; j--)
            out[j] = out[j - 1];
        out[j] = v;
    }
    for (i = 1; i < n; i++)
        if (out[i] == out[i - 1])
            return TGL_ERR_ARG;
    return 0;
}

int tgl_chats_delete_messages(tgl_chats *s, tgl_peer p, const int *ids, size_t n, int revoke)
{
    int sorted[100], pi, rc, chan, tracked = 0;
    size_t i;
    tgl_value *q, *vec, *res = NULL, *idv;
    ptsbox *box;
    tgl_peer bp;
    if (!s || (pi = ht_find(s, p.type, p.id)) < 0)
        return TGL_ERR_ARG;
    if (collect_ids(ids, n, 100, sorted) != 0)
        return TGL_ERR_ARG;
    chan = p.type == TGL_PEER_CHANNEL;
    for (i = 0; i < n; i++) {                     /* what the store knows about must be allowed */
        const msg_t *m = msg_find(s, p, sorted[i]);
        tgl_msg_rights r;
        if (!m)
            continue;
        compute_rights(s, &s->peers[pi], m, &r);
        if (chan ? !r.can_delete_all : (revoke ? !r.can_delete_all : !r.can_delete_me))
            return TGL_CHATS_ERR_RIGHTS;
    }
    vec = tgl_v_vector();
    idv = tgl_v_vector();
    if (!vec || !idv) {
        tgl_value_free(vec); tgl_value_free(idv);
        return TGL_ERR_MEM;
    }
    for (i = 0; i < n; i++)
        if (tgl_v_push(vec, tgl_v_int(sorted[i])) != TGL_OK || tgl_v_push(idv, tgl_v_int(sorted[i])) != TGL_OK) {
            tgl_value_free(vec); tgl_value_free(idv);
            return TGL_ERR_MEM;
        }
    if (chan) {
        tgl_value *ic = input_channel(s, p);
        if (!ic) {
            tgl_value_free(vec); tgl_value_free(idv);
            return TGL_ERR_ARG;
        }
        q = vobj(s, "channels.deleteMessages", "channel", ic, "id", vec, END);
    } else if (revoke) {
        q = vobj(s, "messages.deleteMessages", "revoke", tgl_v_bool(1), "id", vec, END);
    } else {
        q = vobj(s, "messages.deleteMessages", "id", vec, END);
    }
    rc = call(s, q, &res);
    if (rc != TGL_OK) {
        tgl_value_free(idv);
        return rc;
    }
    if (!is(res, "messages.affectedMessages")) {
        tgl_value_free(res); tgl_value_free(idv);
        return TGL_ERR_PROTO;
    }
    /* The server does not echo this deletion as an update to the device that asked: apply it here, with the same pts rules.
     * Confirmed is confirmed: even on a pts gap the messages go (and the gap marks the rest stale). A pts the live update
     * already delivered (OLD) means the deletion was applied by it. */
    box = chan ? &s->peers[ht_find(s, p.type, p.id)].box : &s->common;
    bp.type = chan ? TGL_PEER_CHANNEL : TGL_PEER_USER; bp.id = chan ? p.id : 0;
    s->seq++;
    rc = box_check(box, vi(res, "pts", -1), vi(res, "pts_count", -1), &tracked);
    if (rc != PTS_OLD) {
        apply_delete(s, bp, idv);
        if (rc == PTS_GAP) {
            if (chan)
                dlg_dirty(s, p);
            else
                dialogs_stale(s);
            if (peq(s->open, p))
                mark_hist_stale(s);
        }
    }
    tgl_value_free(res);
    tgl_value_free(idv);
    return TGL_OK;
}

int tgl_chats_forward_messages(tgl_chats *s, tgl_peer from, const int *ids, size_t n, tgl_peer to)
{
    int sorted[100], fi, ti, rc, ri;
    size_t i;
    tgl_client_limits L;
    tgl_value *ipf, *ipt, *idv, *rv, *q, *res = NULL;
    int64_t rid, rids[100];
    if (!s || (fi = ht_find(s, from.type, from.id)) < 0 || (ti = ht_find(s, to.type, to.id)) < 0)
        return TGL_ERR_ARG;
    tgl_client_get_limits(s->c, &L);
    if (collect_ids(ids, n, (size_t)L.forwarded_max, sorted) != 0)
        return TGL_ERR_ARG;
    if (!can_write(s, &s->peers[ti]) || s->peers[fi].noforwards)
        return TGL_CHATS_ERR_RIGHTS;
    for (i = 0; i < n; i++) {
        const msg_t *m = msg_find(s, from, sorted[i]);
        tgl_msg_rights r;
        if (!m)
            continue;
        compute_rights(s, &s->peers[fi], m, &r);
        if (!r.can_forward)
            return TGL_CHATS_ERR_RIGHTS;
    }
    for (i = 0; i < n; i++) {                     /* fresh, unique, non-zero random ids: one per message, never reused */
        size_t j;
        for (;;) {
            if (tgl_random(&rid, sizeof rid) != TGL_OK)
                return TGL_ERR_CRYPTO;
            if (rid == 0)
                continue;
            for (j = 0; j < i && rids[j] != rid; j++)
                ;
            if (j == i)
                break;
        }
        rids[i] = rid;
    }
    ipf = input_peer(s, from);
    ipt = input_peer(s, to);
    idv = tgl_v_vector();
    rv = tgl_v_vector();
    if (!ipf || !ipt || !idv || !rv) {
        tgl_value_free(ipf); tgl_value_free(ipt); tgl_value_free(idv); tgl_value_free(rv);
        return ipf && ipt ? TGL_ERR_MEM : TGL_ERR_ARG;
    }
    for (i = 0; i < n; i++)
        if (tgl_v_push(idv, tgl_v_int(sorted[i])) != TGL_OK || tgl_v_push(rv, tgl_v_int(rids[i])) != TGL_OK) {
            tgl_value_free(ipf); tgl_value_free(ipt); tgl_value_free(idv); tgl_value_free(rv);
            return TGL_ERR_MEM;
        }
    q = vobj(s, "messages.forwardMessages", "from_peer", ipf, "id", idv, "random_id", rv, "to_peer", ipt, END);
    rc = call(s, q, &res);
    memset(rids, 0, sizeof rids);
    if (rc == TGL_ERR_LOGGED_OUT)
        return rc;
    if (rc != TGL_OK) {
        if (rc != TGL_ERR_RPC) {
            /* No answer: the messages may or may not be there. Never repeated by us; the target is reloaded so the user sees the truth. */
            dialogs_stale(s);
            if (peq(s->open, to))
                mark_hist_stale(s);
            else if ((ri = rc_find(s, to)) >= 0)
                rc_drop(s, (size_t)ri);
        }
        return rc;
    }
    apply_updates(s, res, 0);
    tgl_value_free(res);
    return TGL_OK;
}

/* ------------------------------------------------------------------ profiles */

#define PP_MAX       100
#define PP_PAGE      20

static tgl_value *input_user(const tgl_chats *s, int64_t id);

/* The list of profile pictures belongs to one peer; asking for another replaces it. */
static void pp_select(tgl_chats *s, tgl_peer p)
{
    if (s->pp.key.type == p.type && s->pp.key.id == p.id && s->pp.key.type != TGL_PEER_NONE)
        return;
    free(s->pp.ph);
    memset(&s->pp, 0, sizeof s->pp);
    s->pp.key = p;
    s->pp.total = -1;
}

/* Parses one Photo and appends it; entries that cannot be used (empty, no sizes) are skipped but still counted by the caller. */
static int pp_add(tgl_chats *s, const tgl_value *ph)
{
    photo_t *np;
    size_t i;
    photo_t *x = parse_photo(ph);
    if (!x)
        return 0;
    for (i = 0; i < s->pp.n; i++)
        if (s->pp.ph[i].id == x->id) {
            free(x);
            return 0;
        }
    if (s->pp.n >= PP_MAX) {
        free(x);
        return 0;
    }
    if (s->pp.n + 1 > s->pp.cap) {
        size_t nc = s->pp.cap ? s->pp.cap * 2 : 8;
        np = (photo_t *)realloc(s->pp.ph, nc * sizeof *np);
        if (!np) {
            free(x);
            return 0;
        }
        s->pp.ph = np; s->pp.cap = nc;
    }
    s->pp.ph[s->pp.n++] = *x;
    free(x);
    return 1;
}

static void text_dup_cap(char **dst, const tgl_value *v, size_t cap)
{
    sfree(dst);
    if (v && v->kind == TGL_V_BYTES)
        *dst = dupn(v->bytes, v->nbytes < cap ? v->nbytes : cap);
}

static void apply_notify_obj(peer_t *p, const tgl_value *ns)
{
    if (!is(ns, "peerNotifySettings"))
        return;
    p->mute_until = ival(vi(ns, "mute_until", 0));
    p->mute_set = vget(ns, "mute_until") != NULL ? 1 : 0;
}

int tgl_chats_load_profile(tgl_chats *s, tgl_peer p)
{
    tgl_value *q = NULL, *res = NULL;
    const tgl_value *fu, *inv;
    peer_t *pr;
    int pi, rc;
    if (!s || (pi = ht_find(s, p.type, p.id)) < 0 || !s->peers[pi].known)
        return TGL_ERR_ARG;
    if (p.type == TGL_PEER_USER) {
        tgl_value *iu = input_user(s, p.id);
        if (!iu)
            return TGL_ERR_ARG;
        q = vobj(s, "users.getFullUser", "id", iu, END);
    } else if (p.type == TGL_PEER_GROUP) {
        q = vobj(s, "messages.getFullChat", "chat_id", tgl_v_int(p.id), END);
    } else if (p.type == TGL_PEER_CHANNEL) {
        tgl_value *ic = input_channel(s, p);
        if (!ic)
            return TGL_ERR_ARG;
        q = vobj(s, "channels.getFullChannel", "channel", ic, END);
    } else {
        return TGL_ERR_ARG;
    }
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    fu = p.type == TGL_PEER_USER ? (is(res, "users.userFull") ? vget(res, "full_user") : NULL)
                                 : (is(res, "messages.chatFull") ? vget(res, "full_chat") : NULL);
    if (!fu) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    pi = ht_find(s, p.type, p.id);                /* the table may have grown: look it up again */
    if (pi < 0) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    pr = &s->peers[pi];
    text_dup_cap(&pr->about, vget(fu, "about"), 2048);
    pr->has_full = 1;
    pr->common = -1;
    pr->online_cnt = 0;
    sfree(&pr->invite);
    apply_notify_obj(pr, vget(fu, "notify_settings"));
    if (p.type == TGL_PEER_USER) {
        pr->common = ival(vi(fu, "common_chats_count", -1));
        pr->blocked = vflag(fu, "blocked") ? 1 : 0;
        pp_select(s, p);
        if (s->pp.n == 0 && s->pp.raw == 0)       /* something to show before the list arrives */
            pp_add(s, vget(fu, "profile_photo"));
    } else {
        int n = p.type == TGL_PEER_CHANNEL ? ival(vi(fu, "participants_count", 0))
                                           : (int)vcount(vget(fu, "participants.participants"), 100000);
        if (n > 0)
            pr->members = n;
        pr->online_cnt = ival(vi(fu, "online_count", 0));
        if (pr->online_cnt < 0)
            pr->online_cnt = 0;
        inv = vget(fu, "exported_invite");
        if (is(inv, "chatInviteExported") && !vflag(inv, "revoked"))
            text_dup_cap(&pr->invite, vget(inv, "link"), 300);
        pp_select(s, p);
        free(s->pp.ph);
        s->pp.ph = NULL; s->pp.n = s->pp.cap = 0;
        pp_add(s, vget(fu, "chat_photo"));
        s->pp.total = (int)s->pp.n;
        s->pp.raw = (int)s->pp.n;
    }
    s->drev++;
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_profile_view(const tgl_chats *s, tgl_peer p, tgl_profile_view *out)
{
    int pi;
    const peer_t *pr;
    int same;
    if (out)
        memset(out, 0, sizeof *out);
    if (!s || !out || (pi = ht_find(s, p.type, p.id)) < 0 || !s->peers[pi].known)
        return 0;
    pr = &s->peers[pi];
    same = peq(s->pp.key, p);
    out->loaded = pr->has_full;
    out->about = cs(pr->about);
    out->common_chats = pr->has_full && p.type == TGL_PEER_USER ? pr->common : -1;
    out->members = pr->members;
    out->online = pr->online_cnt;
    out->invite_link = cs(pr->invite);
    out->blocked = pr->blocked;
    out->photo_total = same ? s->pp.total : -1;
    out->photo_count = same ? (int)s->pp.n : 0;
    return 1;
}

int tgl_chats_load_profile_photos(tgl_chats *s, tgl_peer p, int more)
{
    tgl_value *iu, *q, *res = NULL;
    const tgl_value *vec;
    size_t i, n, before;
    int rc, offset, pi;
    if (!s || (pi = ht_find(s, p.type, p.id)) < 0 || !s->peers[pi].known)
        return TGL_ERR_ARG;
    if (p.type != TGL_PEER_USER)
        return peq(s->pp.key, p) ? TGL_OK : TGL_ERR_ARG;     /* one picture, from the full chat */
    iu = input_user(s, p.id);
    if (!iu)
        return TGL_ERR_ARG;
    offset = more && peq(s->pp.key, p) ? s->pp.raw : 0;
    if (more && offset >= 10000)
        return TGL_OK;
    q = vobj(s, "photos.getUserPhotos", "user_id", iu, "offset", tgl_v_int(offset), "max_id", tgl_v_int(0),
             "limit", tgl_v_int(PP_PAGE), END);
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!is(res, "photos.photos") && !is(res, "photos.photosSlice")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), NULL);
    vec = vget(res, "photos");
    n = vcount(vec, PP_PAGE * 2);
    pp_select(s, p);
    if (!more && n == 0 && s->pp.n > 0) {         /* privacy hides the list but the full profile gave one: keep it */
        tgl_value_free(res);
        return TGL_OK;
    }
    if (!more) {                                  /* a first page replaces what the full profile prefilled */
        free(s->pp.ph);
        s->pp.ph = NULL; s->pp.n = s->pp.cap = 0; s->pp.raw = 0;
    }
    before = s->pp.n;
    for (i = 0; i < n; i++)
        (void)pp_add(s, vec->items[i]);
    (void)before;
    s->pp.raw += (int)n;
    s->pp.total = is(res, "photos.photosSlice") ? ival(vi(res, "count", -1)) : s->pp.raw;
    if (n == 0 && s->pp.total > s->pp.raw)
        s->pp.total = s->pp.raw;                  /* the server stopped: do not promise more */
    s->drev++;
    tgl_value_free(res);
    return TGL_OK;
}

size_t tgl_chats_profile_photo_count(const tgl_chats *s, tgl_peer p, int *total)
{
    if (total)
        *total = -1;
    if (!s || !peq(s->pp.key, p) || p.type == TGL_PEER_NONE)
        return 0;
    if (total)
        *total = s->pp.total;
    return s->pp.n;
}

int tgl_chats_profile_photo_at(const tgl_chats *s, tgl_peer p, size_t i, int64_t *photo_id, int *w, int *h)
{
    const photo_t *x;
    int k, bw = 0, bh = 0;
    if (!s || !peq(s->pp.key, p) || i >= s->pp.n)
        return 0;
    x = &s->pp.ph[i];
    for (k = 0; k < x->nsz; k++)
        if ((int64_t)x->sz[k].w * x->sz[k].h > (int64_t)bw * bh) {
            bw = x->sz[k].w; bh = x->sz[k].h;
        }
    if (photo_id) *photo_id = x->id;
    if (w) *w = bw;
    if (h) *h = bh;
    return 1;
}

int tgl_chats_profile_photo_ref(const tgl_chats *s, tgl_peer p, int64_t photo_id, int box_w, int box_h, tgl_media_ref *ref, int *w, int *h)
{
    const photo_t *x = NULL;
    tgl_photo_size sz[PH_MAX_SIZES];
    size_t i;
    int k, pick;
    if (ref) memset(ref, 0, sizeof *ref);
    if (!s || !ref || !peq(s->pp.key, p))
        return TGL_ERR_ARG;
    for (i = 0; i < s->pp.n; i++)
        if (s->pp.ph[i].id == photo_id)
            x = &s->pp.ph[i];
    if (!x || x->nsz == 0)
        return TGL_ERR_ARG;
    for (k = 0; k < x->nsz; k++) {
        memcpy(sz[k].type, x->sz[k].type, 4);
        sz[k].w = x->sz[k].w; sz[k].h = x->sz[k].h; sz[k].bytes = x->sz[k].bytes;
    }
    pick = tgl_photo_pick_size(sz, (size_t)x->nsz, box_w, box_h, TGL_MEDIA_MAX_PIXELS);
    if (pick < 0)
        return TGL_ERR_ARG;
    ref->kind = TGL_MREF_PHOTO;
    ref->dc_id = x->dc;
    ref->id = x->id; ref->access_hash = x->hash;
    memcpy(ref->file_ref, x->ref, (size_t)x->nref); ref->file_ref_len = x->nref;
    memcpy(ref->thumb_type, x->sz[pick].type, 4);
    ref->size_hint = x->sz[pick].bytes;                       /* msg_id stays 0: the loader cannot renew this reference */
    if (w) *w = x->sz[pick].w;
    if (h) *h = x->sz[pick].h;
    return TGL_OK;
}

int tgl_chats_set_mute(tgl_chats *s, tgl_peer p, int seconds)
{
    tgl_value *ip, *q, *res = NULL;
    int64_t until;
    int rc, pi;
    if (!s || (pi = ht_find(s, p.type, p.id)) < 0 || !s->peers[pi].known)
        return TGL_ERR_ARG;
    until = seconds < 0 ? INT_MAX : seconds == 0 ? 0 : (int64_t)time(NULL) + seconds;
    if (until > INT_MAX)
        until = INT_MAX;
    ip = input_peer(s, p);
    if (!ip)
        return TGL_ERR_ARG;
    q = vobj(s, "account.updateNotifySettings", "peer", vobj(s, "inputNotifyPeer", "peer", ip, END),
             "settings", vobj(s, "inputPeerNotifySettings", "mute_until", tgl_v_int(until), END), END);
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!res || res->kind != TGL_V_BOOL || !res->i) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    tgl_value_free(res);
    pi = ht_find(s, p.type, p.id);
    if (pi >= 0) {
        s->peers[pi].mute_until = (int)until;
        s->peers[pi].mute_set = 1;
        if (until > 0)
            nq_purge(s, p.type, p.id, INT_MAX, 0);   /* muted now: nothing queued for it may still be shown */
        bump_d(s);
    }
    return TGL_OK;
}

int tgl_chats_set_archived(tgl_chats *s, tgl_peer p, int archived)
{
    tgl_value *ip, *vec, *q, *res = NULL;
    int rc, pi;
    if (!s || (pi = ht_find(s, p.type, p.id)) < 0 || !s->peers[pi].known)
        return TGL_ERR_ARG;
    ip = input_peer(s, p);
    if (!ip)
        return TGL_ERR_ARG;
    vec = tgl_v_vector();
    if (!vec || tgl_v_push(vec, vobj(s, "inputFolderPeer", "peer", ip, "folder_id", tgl_v_int(archived ? 1 : 0), END)) != TGL_OK) {
        tgl_value_free(vec);
        return TGL_ERR_MEM;
    }
    q = vobj(s, "folders.editPeerFolders", "folder_peers", vec, END);
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    apply_updates(s, res, 0);                     /* normally carries updateFolderPeers (and its pts) */
    tgl_value_free(res);
    s->seq++;
    dl_set_archived(s, p, archived);              /* in case the answer carried nothing usable: the call itself succeeded */
    if (archived)
        nq_purge(s, p.type, p.id, INT_MAX, 0);    /* the chat left the list: do not buzz for what was queued before */
    return TGL_OK;
}

/* ------------------------------------------------------------------ contacts and users */

static tgl_user_status pstatus(const peer_t *p, int *when)
{
    *when = p->was_online;
    if (p->status == TGL_STATUS_ONLINE && p->was_online <= (int64_t)time(NULL))
        return TGL_STATUS_OFFLINE;                 /* the online status has expired: last seen at its expiry */
    if (p->status != TGL_STATUS_ONLINE && p->status != TGL_STATUS_OFFLINE)
        *when = 0;
    return (tgl_user_status)p->status;
}

static void uview(const tgl_chats *s, const peer_t *p, tgl_user_view *o)
{
    int when;
    memset(o, 0, sizeof *o);
    o->peer.type = TGL_PEER_USER; o->peer.id = p->id;
    o->photo_id = p->photo_id;
    o->first_name = cs(p->first); o->last_name = cs(p->last); o->username = cs(p->uname); o->phone = cs(p->phone);
    o->status = pstatus(p, &when); o->was_online = when;
    o->is_contact = p->contact; o->is_mutual = p->contact && p->mutual; o->is_bot = p->bot; o->is_deleted = p->deleted;
    o->is_self = p->self || p->id == self_id(s);
    if (!p->first && !p->last)
        o->first_name = cs(p->title);
}

static int ct_cmp(const void *a, const void *b)
{
    const peer_t *pa = a, *pb = b;
    return pa->id < pb->id ? -1 : pa->id > pb->id;
}

static void ct_rebuild(tgl_chats *s)
{
    size_t i, n = 0;
    s->ct_dirty = 0;
    s->nct = 0;
    for (i = 0; i < s->np; i++)
        if (s->peers[i].type == TGL_PEER_USER && s->peers[i].contact && !s->peers[i].self && s->peers[i].id != self_id(s))
            n++;
    if (n > TGL_CHATS_MAX_CONTACTS)
        n = TGL_CHATS_MAX_CONTACTS;
    if (n > 0) {
        size_t *a = (size_t *)realloc(s->ct, n * sizeof *a), k = 0, j;
        if (!a)
            return;
        s->ct = a;
        for (i = 0; i < s->np && k < n; i++)
            if (s->peers[i].type == TGL_PEER_USER && s->peers[i].contact && !s->peers[i].self && s->peers[i].id != self_id(s))
                a[k++] = i;
        /* insertion by id (peers are mostly in arrival order: sort the index array) */
        for (i = 1; i < k; i++) {
            size_t v = a[i];
            j = i;
            while (j > 0 && ct_cmp(&s->peers[a[j - 1]], &s->peers[v]) > 0) { a[j] = a[j - 1]; j--; }
            a[j] = v;
        }
        s->nct = k;
    }
}

unsigned tgl_chats_contacts_rev(const tgl_chats *s) { return s ? s->ctrev : 0; }
int tgl_chats_contacts_loaded(const tgl_chats *s) { return s && s->contacts_loaded; }

size_t tgl_chats_contact_count(const tgl_chats *s)
{
    if (!s)
        return 0;
    if (s->ct_dirty)
        ct_rebuild((tgl_chats *)s);                 /* lazy cache, not observable state */
    return s->nct;
}

int tgl_chats_contact_at(const tgl_chats *s, size_t i, tgl_user_view *out)
{
    if (!s || !out || i >= tgl_chats_contact_count(s))
        return 0;
    uview(s, &s->peers[s->ct[i]], out);
    return 1;
}

int tgl_chats_user_find(const tgl_chats *s, int64_t user_id, tgl_user_view *out)
{
    int pi;
    if (!s || !out || (pi = ht_find(s, TGL_PEER_USER, user_id)) < 0 || !s->peers[pi].known)
        return 0;
    uview(s, &s->peers[pi], out);
    return 1;
}

static tgl_value *input_user(const tgl_chats *s, int64_t id)
{
    int pi = ht_find(s, TGL_PEER_USER, id);
    if (id > 0 && id == self_id(s))
        return vobj(s, "inputUserSelf", END);
    if (pi < 0 || !s->peers[pi].has_hash)
        return NULL;
    return vobj(s, "inputUser", "user_id", tgl_v_int(id), "access_hash", tgl_v_int(s->peers[pi].hash), END);
}

int tgl_chats_user_access_hash(const tgl_chats *s, int64_t user_id, int64_t *hash)
{
    int pi;
    if (!s || !hash || user_id <= 0) return 0;
    pi = ht_find(s, TGL_PEER_USER, user_id);
    if (pi < 0 || !s->peers[pi].has_hash) return 0;
    *hash = s->peers[pi].hash;
    return 1;
}

int tgl_chats_load_contacts(tgl_chats *s)
{
    tgl_value *res = NULL;
    size_t i, n;
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    rc = call(s, vobj(s, "contacts.getContacts", "hash", tgl_v_int(0), END), &res);
    if (rc != TGL_OK)
        return rc;
    if (is(res, "contacts.contactsNotModified")) {
        s->contacts_loaded = 1;
    } else if (is(res, "contacts.contacts")) {
        const tgl_value *cs_ = vget(res, "contacts");
        reg_peers(s, vget(res, "users"), NULL);
        for (i = 0; i < s->np; i++)
            if (s->peers[i].contact) { s->peers[i].contact = 0; s->peers[i].mutual = 0; }
        n = vcount(cs_, TGL_CHATS_MAX_CONTACTS);
        for (i = 0; i < n; i++) {
            int64_t id = vi(cs_->items[i], "user_id", 0);
            int pi = id > 0 ? ht_find(s, TGL_PEER_USER, id) : -1;
            if (pi < 0)
                continue;                         /* no user object for it: cannot show it */
            s->peers[pi].contact = 1;
            s->peers[pi].mutual = vflag(cs_->items[i], "mutual") ? 1 : 0;
        }
        s->contacts_loaded = 1;
        contact_changed(s);
        s->crev++;
    } else {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    tgl_value_free(res);
    return TGL_OK;
}

/* Trims, checks strict UTF-8 and the length; 0 on success. */
static int clean_name(const char *in, char *out, size_t cap)
{
    size_t a = 0, b = in ? strlen(in) : 0, units;
    while (a < b && (in[a] == ' ' || (in[a] >= 9 && in[a] <= 13))) a++;
    while (b > a && (in[b - 1] == ' ' || (in[b - 1] >= 9 && in[b - 1] <= 13))) b--;
    if (b - a >= cap || utf8_units(in + a, b - a, &units) != 0 || units > 64)
        return -1;
    memcpy(out, in + a, b - a);
    out[b - a] = 0;
    return 0;
}

/* Digits, plus a leading '+' when typed: the server needs it to tell an international number from a local one. */
static int clean_phone(const char *in, char *out, size_t cap)
{
    size_t i, k = 0, plus = 0;
    for (i = 0; in && in[i]; i++) {
        if (in[i] >= '0' && in[i] <= '9') {
            if (k + 1 >= cap)
                return -1;
            out[k++] = in[i];
        } else if (in[i] == '+' && k == 0 && cap > 1) {
            out[k++] = '+';
            plus = 1;
        } else if (in[i] != ' ' && in[i] != '-' && in[i] != '(' && in[i] != ')') {
            return -1;
        }
    }
    out[k] = 0;
    return k - plus >= 5 && k - plus <= 15 ? 0 : -1;
}

int tgl_chats_add_contact(tgl_chats *s, const char *phone, const char *first_name, const char *last_name, tgl_peer *out)
{
    char ph[24], fn[300], ln[300];
    int64_t cid = 0;
    tgl_value *res = NULL, *vec, *ic;
    const tgl_value *imp;
    int rc;
    if (out) { out->type = TGL_PEER_NONE; out->id = 0; }
    if (!s || clean_phone(phone, ph, sizeof ph) != 0 || clean_name(first_name, fn, sizeof fn) != 0 ||
        clean_name(last_name ? last_name : "", ln, sizeof ln) != 0 || (!fn[0] && !ln[0]))
        return TGL_ERR_ARG;
    do {
        if (tgl_random(&cid, sizeof cid) != TGL_OK)
            return TGL_ERR_CRYPTO;
        cid &= 0x7fffffffffffffffll;
    } while (cid == 0);
    vec = tgl_v_vector();
    ic = vobj(s, "inputPhoneContact", "client_id", tgl_v_int(cid), "phone", tgl_v_str(ph), "first_name", tgl_v_str(fn),
              "last_name", tgl_v_str(ln), END);
    if (!vec || !ic || tgl_v_push(vec, ic) != TGL_OK) {
        tgl_value_free(vec);
        return TGL_ERR_MEM;
    }
    rc = call(s, vobj(s, "contacts.importContacts", "contacts", vec, END), &res);
    if (rc != TGL_OK)
        return rc;
    if (!is(res, "contacts.importedContacts")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), NULL);
    imp = vget(res, "imported");
    if (vcount(imp, 8) > 0) {
        int64_t id = vi(imp->items[0], "user_id", 0);
        int pi = id > 0 ? ht_find(s, TGL_PEER_USER, id) : -1;
        if (pi >= 0) {
            if (!s->peers[pi].contact) { s->peers[pi].contact = 1; contact_changed(s); }
            s->crev++;
            if (out) { out->type = TGL_PEER_USER; out->id = id; }
        }
    }
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_add_known_contact(tgl_chats *s, int64_t user_id, const char *first_name, const char *last_name)
{
    char fn[300], ln[300];
    tgl_value *iu, *res = NULL;
    int pi, rc;
    if (!s || user_id <= 0 || clean_name(first_name, fn, sizeof fn) != 0 ||
        clean_name(last_name ? last_name : "", ln, sizeof ln) != 0 || (!fn[0] && !ln[0]) || user_id == self_id(s))
        return TGL_ERR_ARG;
    pi = ht_find(s, TGL_PEER_USER, user_id);
    iu = input_user(s, user_id);
    if (pi < 0 || !iu)
        return TGL_ERR_ARG;
    rc = call(s, vobj(s, "contacts.addContact", "id", iu, "first_name", tgl_v_str(fn), "last_name", tgl_v_str(ln),
                      "phone", tgl_v_str(cs(s->peers[pi].phone)), END), &res);
    if (rc != TGL_OK)
        return rc;
    apply_updates(s, res, 0);
    tgl_value_free(res);
    pi = ht_find(s, TGL_PEER_USER, user_id);
    if (pi >= 0) {
        peer_t *p = &s->peers[pi];
        tgl_value *f = tgl_v_str(fn), *l = tgl_v_str(ln);
        set_str(&p->first, f, 128, 0);
        set_str(&p->last, l, 128, 0);
        set_title(p, f, l);
        tgl_value_free(f); tgl_value_free(l);
        p->contact = 1;
        contact_changed(s);
        bump_d(s);
    }
    return TGL_OK;
}

int tgl_chats_delete_contact(tgl_chats *s, int64_t user_id)
{
    tgl_value *iu, *vec, *res = NULL;
    int rc, pi;
    if (!s || user_id <= 0 || user_id == self_id(s))
        return TGL_ERR_ARG;
    iu = input_user(s, user_id);
    vec = tgl_v_vector();
    if (!iu || !vec || tgl_v_push(vec, iu) != TGL_OK) {
        if (!iu)
            tgl_value_free(vec);
        return iu ? TGL_ERR_MEM : TGL_ERR_ARG;
    }
    rc = call(s, vobj(s, "contacts.deleteContacts", "id", vec, END), &res);
    if (rc != TGL_OK)
        return rc;
    apply_updates(s, res, 0);
    tgl_value_free(res);
    pi = ht_find(s, TGL_PEER_USER, user_id);
    if (pi >= 0 && s->peers[pi].contact) {
        s->peers[pi].contact = 0; s->peers[pi].mutual = 0;
        contact_changed(s);
        s->crev++;
    }
    return TGL_OK;
}

int tgl_chats_resolve_username(tgl_chats *s, const char *name, tgl_peer *out)
{
    char u[80];
    size_t a = 0, b, i, k = 0;
    tgl_value *res = NULL;
    int rc;
    if (out) { out->type = TGL_PEER_NONE; out->id = 0; }
    if (!s || !name)
        return TGL_ERR_ARG;
    b = strlen(name);
    while (a < b && (name[a] == ' ' || (name[a] >= 9 && name[a] <= 13))) a++;
    while (b > a && (name[b - 1] == ' ' || (name[b - 1] >= 9 && name[b - 1] <= 13))) b--;
    {
        static const char *pre[] = { "https://t.me/", "http://t.me/", "t.me/", "@" };
        for (i = 0; i < 4; i++) {
            size_t l = strlen(pre[i]);
            if (b - a >= l && strncmp(name + a, pre[i], l) == 0) { a += l; break; }
        }
    }
    if (a >= b)
        return TGL_ERR_ARG;
    for (i = a; i < b; i++) {
        char ch = name[i];
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_') || k >= 64)
            return TGL_OK;                           /* cannot be a username: not found, no request */
        u[k++] = ch;
    }
    u[k] = 0;
    rc = call(s, vobj(s, "contacts.resolveUsername", "username", tgl_v_str(u), END), &res);
    if (rc == TGL_ERR_RPC) {
        const tgl_rpc_error *e = tgl_client_last_rpc_error(s->c);
        if (e && (strcmp(e->message, "USERNAME_NOT_OCCUPIED") == 0 || strcmp(e->message, "USERNAME_INVALID") == 0))
            return TGL_OK;
    }
    if (rc != TGL_OK)
        return rc;
    if (!is(res, "contacts.resolvedPeer")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    {
        tgl_peer pp;
        if (peer_of(vget(res, "peer"), &pp) && ht_find(s, pp.type, pp.id) >= 0 && out)
            *out = pp;
    }
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_peer_info(const tgl_chats *s, tgl_peer p, tgl_dialog_view *out)
{
    dlg_t d;
    int pi;
    if (!s || !out || (pi = ht_find(s, p.type, p.id)) < 0 || !s->peers[pi].known)
        return 0;
    memset(&d, 0, sizeof d);
    d.pidx = pi;
    dview(s, &d, out);
    return 1;
}

/* ------------------------------------------------------------------ snapshot (export / import) */

int tgl_client_is_test(const tgl_client *c);          /* tgl_client.c (internal) */

/* ---- photos ---- */

int tgl_chats_message_photo(const tgl_chats *s, size_t i, int box_w, int box_h, tgl_media_ref *ref, int *w, int *h)
{
    const msg_t *m;
    tgl_peer key;
    const photo_t *p;
    tgl_photo_size sz[PH_MAX_SIZES];
    int k, pick;
    if (ref) memset(ref, 0, sizeof *ref);
    if (!s || !ref || !(m = ref_msg(s, i, &key)))
        return TGL_ERR_ARG;
    p = m->ph;
    if (!p || p->nsz == 0)
        return TGL_ERR_ARG;
    for (k = 0; k < p->nsz; k++) {
        memcpy(sz[k].type, p->sz[k].type, 4);
        sz[k].w = p->sz[k].w; sz[k].h = p->sz[k].h; sz[k].bytes = p->sz[k].bytes;
    }
    pick = tgl_photo_pick_size(sz, (size_t)p->nsz, box_w, box_h, TGL_MEDIA_MAX_PIXELS);
    if (pick < 0)
        return TGL_ERR_ARG;
    ref->kind = TGL_MREF_PHOTO;
    ref->dc_id = p->dc;
    ref->id = p->id; ref->access_hash = p->hash;
    memcpy(ref->file_ref, p->ref, (size_t)p->nref); ref->file_ref_len = p->nref;
    memcpy(ref->thumb_type, p->sz[pick].type, 4);
    ref->size_hint = p->sz[pick].bytes;
    ref->msg_peer_type = (int)key.type; ref->msg_peer_id = key.id; ref->msg_id = m->id;
    if (w) *w = p->sz[pick].w;
    if (h) *h = p->sz[pick].h;
    return TGL_OK;
}

int tgl_chats_message_voice(const tgl_chats *s, size_t i, tgl_media_ref *ref)
{
    const msg_t *m;
    tgl_peer key;
    const voice_t *v;
    if (ref) memset(ref, 0, sizeof *ref);
    if (!s || !ref || !(m = ref_msg(s, i, &key)))
        return TGL_ERR_ARG;
    v = m->vc;
    if (!v || m->kind != TGL_MSG_VOICE)
        return TGL_ERR_ARG;
    ref->kind = TGL_MREF_VOICE;
    ref->dc_id = v->dc;
    ref->id = v->id; ref->access_hash = v->hash;
    memcpy(ref->file_ref, v->ref, (size_t)v->nref); ref->file_ref_len = v->nref;
    ref->size_hint = v->size;
    ref->msg_peer_type = (int)key.type; ref->msg_peer_id = key.id; ref->msg_id = m->id;
    return TGL_OK;
}

int tgl_chats_message_video(const tgl_chats *s, size_t i, tgl_media_ref *ref)
{
    const msg_t *m;
    tgl_peer key;
    const voice_t *v;
    if (ref) memset(ref, 0, sizeof *ref);
    if (!s || !ref || !(m = ref_msg(s, i, &key)))
        return TGL_ERR_ARG;
    v = m->vc;
    if (!v || (m->kind != TGL_MSG_VIDEO && m->kind != TGL_MSG_ROUND_VIDEO && !gif_movie(m)))
        return TGL_ERR_ARG;
    ref->kind = TGL_MREF_VIDEO;
    ref->round = m->kind == TGL_MSG_ROUND_VIDEO;
    if (v->aid) {
        ref->dc_id = v->adc;
        ref->id = v->aid; ref->access_hash = v->ahash;
        memcpy(ref->file_ref, v->aref, (size_t)v->anref); ref->file_ref_len = v->anref;
        ref->size_hint = v->asize;
    } else {
        ref->dc_id = v->dc;
        ref->id = v->id; ref->access_hash = v->hash;
        memcpy(ref->file_ref, v->ref, (size_t)v->nref); ref->file_ref_len = v->nref;
        ref->size_hint = v->size;
    }
    ref->msg_peer_type = (int)key.type; ref->msg_peer_id = key.id; ref->msg_id = m->id;
    return TGL_OK;
}

int tgl_chats_message_video_thumb(const tgl_chats *s, size_t i, tgl_media_ref *ref)
{
    const voice_t *v;
    tgl_peer key;
    if (tgl_chats_message_video(s, i, ref) != TGL_OK)
        return TGL_ERR_ARG;
    v = ref_msg(s, i, &key)->vc;
    if (!v->tthumb[0]) {
        memset(ref, 0, sizeof *ref);
        return TGL_ERR_ARG;
    }
    ref->kind = TGL_MREF_VIDEO_THUMB;
    ref->dc_id = v->dc;                              /* the thumbnail is the original's, also when an alternative is played */
    ref->id = v->id; ref->access_hash = v->hash;
    memcpy(ref->file_ref, v->ref, (size_t)v->nref); ref->file_ref_len = v->nref;
    memcpy(ref->thumb_type, v->tthumb, 4);
    ref->thumb_type[4] = 0;
    ref->size_hint = v->ttbytes;
    return TGL_OK;
}

int tgl_chats_message_image(const tgl_chats *s, size_t i, tgl_media_ref *ref)
{
    const msg_t *m;
    tgl_peer key;
    const voice_t *v;
    if (ref) memset(ref, 0, sizeof *ref);
    if (!s || !ref || !(m = ref_msg(s, i, &key)))
        return TGL_ERR_ARG;
    v = m->vc;
    if (!v || !v->ikind || v->ikind == TGL_IMAGE_OTHER)
        return TGL_ERR_ARG;
    ref->kind = TGL_MREF_IMAGE;
    ref->dc_id = v->dc;
    ref->id = v->id; ref->access_hash = v->hash;
    memcpy(ref->file_ref, v->ref, (size_t)v->nref); ref->file_ref_len = v->nref;
    ref->size_hint = v->size;
    ref->msg_peer_type = (int)key.type; ref->msg_peer_id = key.id; ref->msg_id = m->id;
    return TGL_OK;
}

int tgl_chats_message_file(const tgl_chats *s, size_t i, tgl_media_ref *ref)
{
    const msg_t *m;
    tgl_peer key;
    const voice_t *v;
    if (ref) memset(ref, 0, sizeof *ref);
    if (!s || !ref || !(m = ref_msg(s, i, &key)))
        return TGL_ERR_ARG;
    v = m->vc;
    if (!v || !(m->kind == TGL_MSG_FILE || m->kind == TGL_MSG_AUDIO || v->ikind))
        return TGL_ERR_ARG;
    ref->kind = TGL_MREF_DOC;
    ref->dc_id = v->dc;
    ref->id = v->id; ref->access_hash = v->hash;
    memcpy(ref->file_ref, v->ref, (size_t)v->nref); ref->file_ref_len = v->nref;
    ref->size_hint = v->size;
    ref->msg_peer_type = (int)key.type; ref->msg_peer_id = key.id; ref->msg_id = m->id;
    return TGL_OK;
}

int tgl_chats_message_image_thumb(const tgl_chats *s, size_t i, tgl_media_ref *ref)
{
    const msg_t *m;
    tgl_peer key;
    const voice_t *v;
    if (ref) memset(ref, 0, sizeof *ref);
    if (!s || !ref || !(m = ref_msg(s, i, &key)))
        return TGL_ERR_ARG;
    v = m->vc;
    if (!v || !v->ikind || !v->tthumb[0])
        return TGL_ERR_ARG;
    ref->kind = TGL_MREF_VIDEO_THUMB;                 /* any document thumbnail downloads the same way */
    ref->dc_id = v->dc;
    ref->id = v->id; ref->access_hash = v->hash;
    memcpy(ref->file_ref, v->ref, (size_t)v->nref); ref->file_ref_len = v->nref;
    memcpy(ref->thumb_type, v->tthumb, 4);
    ref->thumb_type[4] = 0;
    ref->size_hint = v->ttbytes;
    ref->msg_peer_type = (int)key.type; ref->msg_peer_id = key.id; ref->msg_id = m->id;
    return TGL_OK;
}

int tgl_image_thumb_jpeg(const tgl_message_view *v, uint8_t **jpeg, size_t *n)
{
    if (jpeg) *jpeg = NULL;
    if (n) *n = 0;
    if (!v || !jpeg || !n || !v->image_thumb)
        return TGL_ERR_ARG;
    return tgl_photo_expand_stripped(v->image_thumb, v->image_thumb_len, jpeg, n);
}

/* Sticker document -> ref (kind STICKER: the static WebP itself). Only a static WebP within the size cap is downloadable: Lottie and
 * video stickers are never fetched (their thumbnail is, see _sticker_thumb). */
int tgl_chats_message_sticker(const tgl_chats *s, size_t i, tgl_media_ref *ref)
{
    const msg_t *m;
    tgl_peer key;
    const voice_t *v;
    if (ref) memset(ref, 0, sizeof *ref);
    if (!s || !ref || !(m = ref_msg(s, i, &key)))
        return TGL_ERR_ARG;
    v = m->vc;
    if (!v || m->kind != TGL_MSG_STICKER || v->skind != 1 || v->size > TGL_MEDIA_MAX_STICKER)
        return TGL_ERR_ARG;
    ref->kind = TGL_MREF_STICKER;
    ref->dc_id = v->dc;
    ref->id = v->id; ref->access_hash = v->hash;
    memcpy(ref->file_ref, v->ref, (size_t)v->nref); ref->file_ref_len = v->nref;
    ref->size_hint = v->size;
    ref->msg_peer_type = (int)key.type; ref->msg_peer_id = key.id; ref->msg_id = m->id;
    return TGL_OK;
}

int tgl_chats_message_sticker_thumb(const tgl_chats *s, size_t i, tgl_media_ref *ref)
{
    const msg_t *m;
    tgl_peer key;
    const voice_t *v;
    if (ref) memset(ref, 0, sizeof *ref);
    if (!s || !ref || !(m = ref_msg(s, i, &key)))
        return TGL_ERR_ARG;
    v = m->vc;
    if (!v || m->kind != TGL_MSG_STICKER || !v->tthumb[0])
        return TGL_ERR_ARG;
    ref->kind = TGL_MREF_STICKER_THUMB;
    ref->dc_id = v->dc;
    ref->id = v->id; ref->access_hash = v->hash;
    memcpy(ref->file_ref, v->ref, (size_t)v->nref); ref->file_ref_len = v->nref;
    memcpy(ref->thumb_type, v->tthumb, 4);
    ref->thumb_type[4] = 0;
    ref->size_hint = v->ttbytes;
    ref->msg_peer_type = (int)key.type; ref->msg_peer_id = key.id; ref->msg_id = m->id;
    return TGL_OK;
}

int tgl_sticker_thumb_jpeg(const tgl_message_view *v, uint8_t **jpeg, size_t *n)
{
    if (jpeg) *jpeg = NULL;
    if (n) *n = 0;
    if (!v || !jpeg || !n || !v->sticker_thumb)
        return TGL_ERR_ARG;
    return tgl_photo_expand_stripped(v->sticker_thumb, v->sticker_thumb_len, jpeg, n);
}

int tgl_video_thumb_jpeg(const tgl_message_view *v, uint8_t **jpeg, size_t *n)
{
    if (jpeg) *jpeg = NULL;
    if (n) *n = 0;
    if (!v || !jpeg || !n || !v->video_thumb)
        return TGL_ERR_ARG;
    return tgl_photo_expand_stripped(v->video_thumb, v->video_thumb_len, jpeg, n);
}

int tgl_chats_avatar_ref(const tgl_chats *s, tgl_peer pr, int big, tgl_media_ref *ref)
{
    int pi;
    const peer_t *p;
    if (ref) memset(ref, 0, sizeof *ref);
    if (!s || !ref || (pi = ht_find(s, pr.type, pr.id)) < 0)
        return TGL_ERR_ARG;
    p = &s->peers[pi];
    if (p->photo_id == 0)
        return TGL_ERR_ARG;
    if (p->type == TGL_PEER_USER && (p->self || p->id == self_id(s))) {
        ref->peer_type = -1;
    } else if (p->type == TGL_PEER_GROUP) {
        ref->peer_type = TGL_PEER_GROUP;
    } else {
        if (!p->has_hash || p->min)
            return TGL_ERR_ARG;
        ref->peer_type = p->type; ref->peer_hash = p->hash;
    }
    ref->kind = TGL_MREF_AVATAR;
    ref->dc_id = p->photo_dc;
    ref->id = p->photo_id;
    ref->peer_id = p->id;
    ref->big = big ? 1 : 0;
    return TGL_OK;
}

int tgl_photo_thumb_jpeg(const tgl_message_view *v, uint8_t **jpeg, size_t *n)
{
    if (jpeg) *jpeg = NULL;
    if (n) *n = 0;
    if (!v || !jpeg || !n || !v->photo_thumb)
        return TGL_ERR_ARG;
    return tgl_photo_expand_stripped(v->photo_thumb, v->photo_thumb_len, jpeg, n);
}

static void media_put(msg_t *t, const photo_t *p, const voice_t *v)
{
    if (p) {
        if (!t->ph)
            t->ph = (photo_t *)malloc(sizeof *t->ph);
        if (t->ph)
            *t->ph = *p;
    }
    if (v) {
        if (!t->vc)
            t->vc = (voice_t *)malloc(sizeof *t->vc);
        if (t->vc)
            *t->vc = *v;
    }
}

/* Puts the photo p and / or the voice document v (NULL = leave as is) on message `id` of chat `key` wherever the store keeps it. */
static void photo_put(tgl_chats *s, tgl_peer key, int id, const photo_t *p, const voice_t *v)
{
    int pi = ht_find(s, key.type, key.id), di, found, ri;
    size_t i;
    msg_t *targets[3] = { NULL, NULL, NULL };
    int nt = 0;
    if (pi >= 0 && (di = dl_find(s, pi)) >= 0 && s->dl[di].has_last && s->dl[di].last.id == id)
        targets[nt++] = &s->dl[di].last;
    if (peq(s->open, key)) {
        size_t at = h_pos(s, id, &found);
        if (found)
            targets[nt++] = &s->h[at];
    } else if ((ri = rc_find(s, key)) >= 0) {
        for (i = 0; i < s->rc[ri].n; i++)
            if (s->rc[ri].m[i].id == id)
                targets[nt++] = &s->rc[ri].m[i];
    }
    for (i = 0; i < (size_t)nt; i++)
        media_put(targets[i], p, v);
    if (peq(s->sh.key, key))
        for (i = 0; i < TGL_SHARED_CATS; i++) {
            sh_t *e = sh_find(s, (int)i, id);
            if (e)
                media_put(&e->m, p, v);
        }
    s->crev++;
}

int tgl_chats_photo_refresh(tgl_chats *s, tgl_media_ref *ref)
{
    tgl_peer key;
    tgl_value *res = NULL, *ids, *q;
    msg_t *arr = NULL;
    size_t n, raw, i;
    int rc, found = 0, k;
    if (!s || !ref || (ref->kind != TGL_MREF_PHOTO && ref->kind != TGL_MREF_VOICE && ref->kind != TGL_MREF_VIDEO &&
         ref->kind != TGL_MREF_VIDEO_THUMB && ref->kind != TGL_MREF_STICKER && ref->kind != TGL_MREF_STICKER_THUMB &&
         ref->kind != TGL_MREF_IMAGE && ref->kind != TGL_MREF_DOC))
        return TGL_ERR_ARG;
    if (ref->msg_id == 0 && (ref->kind == TGL_MREF_STICKER || ref->kind == TGL_MREF_STICKER_THUMB)) {   /* a sticker of the library */
        tgl_sticker_doc doc;
        memset(&doc, 0, sizeof doc);
        doc.id = ref->id;
        rc = s->gifs.refresh && ref->kind == TGL_MREF_STICKER_THUMB ? s->gifs.refresh(s->gifs.ctx, &doc) : TGL_ERR_ARG;
        if (rc == TGL_ERR_ARG && s->stk.refresh)          /* not a GIF's thumbnail */
            rc = s->stk.refresh(s->stk.ctx, &doc);
        if (rc != TGL_OK)
            return rc;
        memcpy(ref->file_ref, doc.file_ref, (size_t)doc.file_ref_len);
        ref->file_ref_len = doc.file_ref_len;
        ref->access_hash = doc.access_hash;
        ref->dc_id = doc.dc;
        return TGL_OK;
    }
    if (ref->msg_id <= 0 || ref->msg_peer_type < TGL_PEER_USER ||
        ref->msg_peer_type > TGL_PEER_CHANNEL)
        return TGL_ERR_ARG;
    key.type = (tgl_peer_type)ref->msg_peer_type; key.id = ref->msg_peer_id;
    ids = tgl_v_vector();
    if (!ids)
        return TGL_ERR_MEM;
    if (tgl_v_push(ids, vobj(s, "inputMessageID", "id", tgl_v_int(ref->msg_id), END)) != TGL_OK) {
        tgl_value_free(ids);
        return TGL_ERR_MEM;
    }
    if (key.type == TGL_PEER_CHANNEL) {
        int pi = ht_find(s, key.type, key.id);
        if (pi < 0 || !s->peers[pi].has_hash) {
            tgl_value_free(ids);
            return TGL_ERR_ARG;
        }
        q = vobj(s, "channels.getMessages", "channel", vobj(s, "inputChannel", "channel_id", tgl_v_int(key.id),
                 "access_hash", tgl_v_int(s->peers[pi].hash), END), "id", ids, END);
    } else {
        q = vobj(s, "messages.getMessages", "id", ids, END);
    }
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!is(res, "messages.messages") && !is(res, "messages.messagesSlice") && !is(res, "messages.channelMessages")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    n = parse_msgs(s, vget(res, "messages"), &key, &arr, &raw);
    for (i = 0; i < n; i++) {
        const photo_t *p = arr[i].ph;
        const voice_t *vc = arr[i].vc;
        if (arr[i].id != ref->msg_id)
            continue;
        if (ref->kind == TGL_MREF_VOICE || ref->kind == TGL_MREF_VIDEO || ref->kind == TGL_MREF_VIDEO_THUMB ||
            ref->kind == TGL_MREF_STICKER || ref->kind == TGL_MREF_STICKER_THUMB || ref->kind == TGL_MREF_IMAGE ||
            ref->kind == TGL_MREF_DOC) {
            if (vc && ref->kind == TGL_MREF_VIDEO && vc->aid == ref->id) {       /* the alternative version of a video */
                photo_put(s, key, ref->msg_id, NULL, vc);
                memcpy(ref->file_ref, vc->aref, (size_t)vc->anref);
                ref->file_ref_len = vc->anref;
                ref->access_hash = vc->ahash;
                ref->dc_id = vc->adc;
                found = 1;
                continue;
            }
            if (!vc || vc->id != ref->id)
                continue;
            photo_put(s, key, ref->msg_id, NULL, vc);
            memcpy(ref->file_ref, vc->ref, (size_t)vc->nref);
            ref->file_ref_len = vc->nref;
            ref->access_hash = vc->hash;
            ref->dc_id = vc->dc;
            found = 1;
            continue;
        }
        if (!p || p->id != ref->id)
            continue;
        for (k = 0; k < p->nsz; k++)
            if (strncmp(p->sz[k].type, ref->thumb_type, 4) == 0) {
                photo_put(s, key, ref->msg_id, p, NULL);
                memcpy(ref->file_ref, p->ref, (size_t)p->nref);
                ref->file_ref_len = p->nref;
                ref->access_hash = p->hash;
                ref->dc_id = p->dc;
                found = 1;
                break;
            }
    }
    for (i = 0; i < n; i++)
        msg_free(&arr[i]);
    free(arr);
    tgl_value_free(res);
    return found ? TGL_OK : TGL_ERR_ARG;
}

/* ---- replies: previews of the replied-to message ---- */

/* The message `id` of chat `key` if some cache of ours holds it: the open history, a dialog's last message, a remembered chat. */
static const msg_t *find_cached(const tgl_chats *s, tgl_peer key, int id)
{
    int pi = ht_find(s, key.type, key.id), di, found, ri;
    size_t i;
    if (peq(s->open, key)) {
        size_t at = h_pos(s, id, &found);
        if (found)
            return &s->h[at];
    }
    if (pi >= 0 && (di = dl_find(s, pi)) >= 0 && s->dl[di].has_last && s->dl[di].last.id == id)
        return &s->dl[di].last;
    if ((ri = rc_find(s, key)) >= 0)
        for (i = 0; i < s->rc[ri].n; i++)
            if (s->rc[ri].m[i].id == id)
                return &s->rc[ri].m[i];
    return NULL;
}

static const rp_t *rp_find(const tgl_chats *s, tgl_peer key, int id)
{
    size_t i;
    for (i = 0; i < s->rp_n; i++)
        if (s->rp[i].id == id && peq(s->rp[i].key, key))
            return &s->rp[i];
    return NULL;
}

static const char *sender_name(const tgl_chats *s, int64_t from_id)
{
    int pi = -1;
    if (from_id) {
        pi = ht_find(s, TGL_PEER_USER, from_id);
        if (pi < 0)
            pi = ht_find(s, TGL_PEER_CHANNEL, from_id);
    }
    return pi >= 0 ? cs(s->peers[pi].title) : "";
}

int tgl_chats_reply_preview(const tgl_chats *s, tgl_peer key, int id, tgl_reply_preview *o)
{
    const msg_t *m;
    const rp_t *r;
    if (!o)
        return TGL_REPLY_UNKNOWN;
    memset(o, 0, sizeof *o);
    o->text = ""; o->media_name = ""; o->from_name = "";
    if (!s || id <= 0 || key.type == TGL_PEER_NONE)
        return o->state = TGL_REPLY_GONE;
    if (tomb_has(s, key, id, 0))                 /* we saw it deleted */
        return o->state = TGL_REPLY_GONE;
    if ((m = find_cached(s, key, id)) != NULL) {
        o->from_id = m->from_id; o->from_name = sender_name(s, m->from_id);
        o->text = cs(m->text); o->media_name = cs(m->media); o->kind = (tgl_msg_kind)m->kind; o->service = (tgl_service_kind)m->service;
        o->ttl = m->ttl; o->expired = m->expired || (m->ttl && !m->out && sec_has(s, key.type == TGL_PEER_CHANNEL ? key.id : 0, id));
        o->fmt = m->fmt;
        if (o->ttl || o->expired) o->text = o->media_name = "", o->fmt = NULL;
        return o->state = TGL_REPLY_READY;
    }
    if ((r = rp_find(s, key, id)) != NULL) {
        if (r->state == TGL_REPLY_READY) {
            o->from_id = r->from_id; o->from_name = sender_name(s, r->from_id);
            o->text = cs(r->text); o->media_name = cs(r->media); o->kind = (tgl_msg_kind)r->kind;
            o->ttl = r->ttl; o->expired = r->expired;
        }
        return o->state = r->state;
    }
    return o->state = TGL_REPLY_UNKNOWN;
}

static void rp_put(tgl_chats *s, tgl_peer key, int id, const msg_t *m)
{
    rp_t *e = NULL;
    size_t i;
    for (i = 0; i < s->rp_n; i++)
        if (s->rp[i].id == id && peq(s->rp[i].key, key))
            e = &s->rp[i];
    if (!e) {
        if (s->rp_n < RP_MAX) {
            e = &s->rp[s->rp_n++];
        } else {                                   /* ring: the oldest preview goes */
            e = &s->rp[s->rp_head];
            s->rp_head = (s->rp_head + 1) % RP_MAX;
        }
    }
    sfree(&e->text); sfree(&e->media);
    memset(e, 0, sizeof *e);
    e->key = key; e->id = id;
    if (m) {
        size_t n = m->text ? strlen(m->text) : 0;
        e->state = TGL_REPLY_READY; e->kind = m->kind; e->from_id = m->from_id; e->ttl = m->ttl; e->expired = m->expired;
        if (m->ttl || m->expired)
            n = 0;
        if (n > RP_TEXT_MAX)
            n = RP_TEXT_MAX;
        if (m->text && !m->ttl && !m->expired) {
            char *hidden = tgl_fmt_mask(m->text, m->fmt);
            if (hidden) {
                n = strlen(hidden) > RP_TEXT_MAX ? RP_TEXT_MAX : strlen(hidden);
                e->text = dupn(hidden, n);
                sfree(&hidden);
            } else
                e->text = dupn(m->text, n);               /* dupn turns a cut multi-byte character into '?', which the UI never sees at the end of a line */
        }
        e->media = xdup(m->media);
    } else {
        e->state = TGL_REPLY_GONE;
    }
}

int tgl_chats_reply_fetch(tgl_chats *s)
{
    int ids[RP_BATCH], n = 0, rc, k;
    size_t i, j, an, raw;
    tgl_peer key;
    tgl_value *vec, *q, *res = NULL;
    msg_t *arr = NULL;
    int pi;
    if (!s || s->open.type == TGL_PEER_NONE || !s->hist_loaded)
        return 0;
    if (tgl_client_now_ms() < s->rp_next_ms)
        return 0;
    key = s->open;
    for (i = 0; i < s->hn && n < RP_BATCH; i++) {
        int rid = s->h[i].reply_id, dup = 0;
        tgl_reply_preview pv;
        if (rid <= 0)
            continue;
        for (k = 0; k < n; k++)
            dup |= ids[k] == rid;
        if (!dup && tgl_chats_reply_preview(s, key, rid, &pv) == TGL_REPLY_UNKNOWN)
            ids[n++] = rid;
    }
    if (n == 0)
        return 0;
    pi = ht_find(s, key.type, key.id);
    if (key.type == TGL_PEER_CHANNEL && (pi < 0 || !s->peers[pi].has_hash))
        return 0;
    vec = tgl_v_vector();
    if (!vec)
        return TGL_ERR_MEM;
    for (k = 0; k < n; k++)
        if (tgl_v_push(vec, vobj(s, "inputMessageID", "id", tgl_v_int(ids[k]), END)) != TGL_OK) {
            tgl_value_free(vec);
            return TGL_ERR_MEM;
        }
    if (key.type == TGL_PEER_CHANNEL)
        q = vobj(s, "channels.getMessages", "channel", vobj(s, "inputChannel", "channel_id", tgl_v_int(key.id),
                 "access_hash", tgl_v_int(s->peers[pi].hash), END), "id", vec, END);
    else
        q = vobj(s, "messages.getMessages", "id", vec, END);
    s->rp_next_ms = tgl_client_now_ms() + RP_MIN_GAP_MS;
    rc = call(s, q, &res);
    if (rc != TGL_OK) {
        s->rp_next_ms = tgl_client_now_ms() + RP_BACKOFF_MS;       /* do not hammer a failing or flood-waiting server */
        return rc;
    }
    if (!is(res, "messages.messages") && !is(res, "messages.messagesSlice") && !is(res, "messages.channelMessages")) {
        tgl_value_free(res);
        s->rp_next_ms = tgl_client_now_ms() + RP_BACKOFF_MS;
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    an = parse_msgs(s, vget(res, "messages"), &key, &arr, &raw);
    for (k = 0; k < n; k++) {                      /* anything the server did not return (messageEmpty) is deleted */
        const msg_t *hit = NULL;
        for (j = 0; j < an; j++)
            if (arr[j].id == ids[k])
                hit = &arr[j];
        rp_put(s, key, ids[k], hit);
    }
    for (j = 0; j < an; j++)
        msg_free(&arr[j]);
    free(arr);
    tgl_value_free(res);
    s->mrev++;                                      /* the UI redraws the quoted blocks; nothing worth saving changed */
    return n;
}

/* ---- voice messages: listened ---- */

static int unread_clear_msg(msg_t *m, const tgl_value *ids, int one)
{
    size_t i, n = ids ? vcount(ids, MAX_ITEMS) : 0;
    int hidden = m->ttl && !m->out && !m->expired;          /* disappearing media opened on another device */
    if (!m->media_unread && !hidden)
        return 0;
    if (!ids) {
        if (m->id != one)
            return 0;
    } else {
        for (i = 0; i < n && !(ids->items[i] && ids->items[i]->i == m->id); i++)
            ;
        if (i == n)
            return 0;
    }
    m->media_unread = 0;
    if (hidden && ids)                                      /* only the server's update, not our own "listened" */
        m->expired = 1;
    return 1;
}

static msg_t *msg_lookup(tgl_chats *s, tgl_peer p, int id);

/* The server says messages were read (here or elsewhere): known mentions leave the counter; a chat that still counts mentions
 * and got an id we do not hold is asked again. */
static void mentions_read(tgl_chats *s, int64_t chan, const tgl_value *ids)
{
    size_t i, j, n = vcount(ids, MAX_ITEMS);
    for (i = 0; i < s->nd; i++) {
        const peer_t *pr = &s->peers[s->dl[i].pidx];
        tgl_peer k;
        if (s->dl[i].mentions <= 0 || (pr->type == TGL_PEER_CHANNEL) != (chan > 0) || (chan > 0 && pr->id != chan))
            continue;
        k.type = (tgl_peer_type)pr->type; k.id = pr->id;
        for (j = 0; j < n; j++) {
            const msg_t *m = ids->items[j] ? msg_lookup(s, k, ids->items[j]->i > INT_MAX ? 0 : (int)ids->items[j]->i) : NULL;
            if (m && m->mentioned && m->media_unread) {
                if (s->dl[i].mentions > 0)
                    s->dl[i].mentions--;
                bump_d(s);
            } else if (!m) {
                dlg_dirty(s, k);
            }
        }
    }
}

/* The listened flag of messages `ids` (a vector) or message `one` (ids NULL) of the channel `chan` (channel_id > 0) or of the
 * common box (chan 0: users and basic groups) goes off wherever the store keeps the message. */
static void contents_read(tgl_chats *s, int64_t chan, const tgl_value *ids, int one)
{
    size_t i, j;
    int ch = 0, any = 0;
    if (ids)
        mentions_read(s, chan, ids);             /* before the flags below are cleared */
    for (i = 0; i < s->nd; i++) {
        const peer_t *pr = &s->peers[s->dl[i].pidx];
        if (s->dl[i].has_last && ((pr->type == TGL_PEER_CHANNEL) == (chan > 0)) && (chan == 0 || pr->id == chan))
            ch |= unread_clear_msg(&s->dl[i].last, ids, one) ? 1 : 0;
    }
    if (s->open.type != TGL_PEER_NONE && ((s->open.type == TGL_PEER_CHANNEL) == (chan > 0)) && (chan == 0 || s->open.id == chan))
        for (i = 0; i < s->hn; i++)
            if (unread_clear_msg(&s->h[i], ids, one)) { ch = 1; any = 1; }
    for (j = 0; j < s->nrc; j++) {
        if (((s->rc[j].key.type == TGL_PEER_CHANNEL) != (chan > 0)) || (chan > 0 && s->rc[j].key.id != chan))
            continue;
        for (i = 0; i < s->rc[j].n; i++)
            ch |= unread_clear_msg(&s->rc[j].m[i], ids, one) ? 1 : 0;
    }
    if (ch)
        s->crev++;
    if (any)
        s->mrev++;
    if (ch)
        s->drev++;
}

static msg_t *msg_lookup(tgl_chats *s, tgl_peer p, int id)
{
    size_t i;
    int pi, di, ri;
    if (peq(s->open, p)) {
        int found;
        size_t at = h_pos(s, id, &found);
        if (found)
            return &s->h[at];
    }
    if ((ri = rc_find(s, p)) >= 0)
        for (i = 0; i < s->rc[ri].n; i++)
            if (s->rc[ri].m[i].id == id)
                return &s->rc[ri].m[i];
    if ((pi = ht_find(s, p.type, p.id)) >= 0 && (di = dl_find(s, pi)) >= 0 && s->dl[di].has_last && s->dl[di].last.id == id)
        return &s->dl[di].last;
    return NULL;
}

int tgl_chats_voice_listened(tgl_chats *s, tgl_peer p, int msg_id)
{
    msg_t *m;
    tgl_value *q, *idv, *res = NULL;
    int rc, pi;
    if (!s || msg_id <= 0)
        return TGL_ERR_ARG;
    m = msg_lookup(s, p, msg_id);
    if (!m || m->kind != TGL_MSG_VOICE)
        return TGL_ERR_ARG;
    if (!m->media_unread || m->out)
        return TGL_OK;
    idv = tgl_v_vector();
    if (!idv || tgl_v_push(idv, tgl_v_int(msg_id)) != TGL_OK) {
        tgl_value_free(idv);
        return TGL_ERR_MEM;
    }
    if (p.type == TGL_PEER_CHANNEL) {
        pi = ht_find(s, p.type, p.id);
        if (pi < 0 || !s->peers[pi].has_hash) {
            tgl_value_free(idv);
            return TGL_ERR_ARG;
        }
        q = vobj(s, "channels.readMessageContents", "channel", vobj(s, "inputChannel", "channel_id", tgl_v_int(p.id),
                 "access_hash", tgl_v_int(s->peers[pi].hash), END), "id", idv, END);
    } else {
        q = vobj(s, "messages.readMessageContents", "id", idv, END);
    }
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (p.type == TGL_PEER_CHANNEL) {
        if (!res || res->kind != TGL_V_BOOL) {
            tgl_value_free(res);
            return TGL_ERR_PROTO;
        }
    } else {
        int tracked, r;
        if (!is(res, "messages.affectedMessages")) {
            tgl_value_free(res);
            return TGL_ERR_PROTO;
        }
        r = box_check(&s->common, vi(res, "pts", -1), vi(res, "pts_count", -1), &tracked);
        if (r == PTS_GAP) {
            dialogs_stale(s);
            if (s->open.type == TGL_PEER_USER || s->open.type == TGL_PEER_GROUP)
                mark_hist_stale(s);
        }
    }
    tgl_value_free(res);
    contents_read(s, p.type == TGL_PEER_CHANNEL ? p.id : 0, NULL, msg_id);
    return TGL_OK;
}

#define SNAP_MAGIC "LGS1"
#define SNAP_VERSION 20               /* 13 to 15 were never released and are refused.
                                      * 17 adds, at the end of every message, its bot buttons, 18 after them its poll, 19 after that its comments counter (each a length and a flat block, 0 = none) and, on an unsent message, the thread it was written in. 1 to 4 are still read: 1 has no photos or profile pictures, 2 no edit date, forward origin or
                                      * noforwards / delete-right bits (their messages come back as never edited and not forwarded),
                                      * 3 no voice messages (listened flag, document, unsent voice audio), 4 no unsent photos
                                      * (pending kind 2 is refused when the file says version 4 or less); 6 adds the video fields of video and round video
                                      * messages (versions 1 to 5 never stored a video document: those messages show their label only until the
                                      * server sends the message again); 7 adds the sticker document (kind, set, thumbnails; before it a sticker message had only its label);
                                      * 8 adds the archive: a flag per dialog, then (after the dialogs) archive loaded, row present, unread counters
                                      * (older files have no archived chats: they are fetched again after the first sync);
                                      * 9 same layout: version 8 files may carry main-list pinned chats wrongly flagged as archived, so their archived rows are dropped
                                      * on import and the archive is fetched again;
                                      * 10 adds the reply: one int32 at the end of every message (id of the replied-to message, 0 = none) and of every unsent
                                      * message (older files: no replies);
                                      * 11 adds two blocks after the document of a message: bit 16 = photo sent as a file (one byte, its
                                      * tgl_image_kind; the video fields precede it), bit 32 = the alternative version of a video;
                                      * 14 adds, at the end of every message, its formatting and its reactions (each a length and a
                                      * flat block, 0 = none) and, at the end of every unsent message, its formatting;
                                      * 17 adds, after the reactions, the bot markup (length and flat block, 0 = none);
                                      * 20 adds one int32 at the end of every unsent message: its view once / timer choice (0 = none), so an older
                                      * app refuses the snapshot instead of sending such a message as an ordinary one */
#define SNAP_MAX_TEXT 16384            /* bytes of one message text in a snapshot */
#define SNAP_MAX_SMALL 1024
#define SNAP_MAX_LOCAL ((int64_t)1 << 40)       /* local ids stay far from overflow */
#define SNAP_PEER_MIN 60               /* smallest possible encoded peer / dialog / message: bounds checked before looping */
#define SNAP_MSG_MIN 38

typedef struct { uint8_t *p; size_t n, cap; int err; } wbuf;

static void wput(wbuf *w, const void *d, size_t n)
{
    if (w->err)
        return;
    if (w->n + n > w->cap) {
        size_t nc = w->cap ? w->cap * 2 : 1024;
        uint8_t *np;
        while (nc < w->n + n)
            nc *= 2;
        np = (uint8_t *)realloc(w->p, nc);
        if (!np) { w->err = 1; return; }
        w->p = np; w->cap = nc;
    }
    if (n)
        memcpy(w->p + w->n, d, n);
    w->n += n;
}
static void w8(wbuf *w, unsigned v) { uint8_t b = (uint8_t)v; wput(w, &b, 1); }
static void w32(wbuf *w, uint32_t v) { uint8_t b[4]; int i; for (i = 0; i < 4; i++) b[i] = (uint8_t)(v >> (8 * i)); wput(w, b, 4); }
static void w64(wbuf *w, uint64_t v) { uint8_t b[8]; int i; for (i = 0; i < 8; i++) b[i] = (uint8_t)(v >> (8 * i)); wput(w, b, 8); }
static void wstr(wbuf *w, const char *t, size_t cap)
{
    size_t n = t ? strlen(t) : 0;
    if (n > cap) {
        n = cap;
        while (n > 0 && ((uint8_t)t[n] & 0xc0) == 0x80)      /* do not cut a character */
            n--;
    }
    w32(w, (uint32_t)n);
    wput(w, t, n);
}
static void wfree(wbuf *w)
{
    if (w->p)
        tgl_wipe(w->p, w->cap);
    free(w->p);
    memset(w, 0, sizeof *w);
}

typedef struct { const tgl_chats *s; int *pmap; size_t *plist; size_t np; } pset;

static int pref(pset *ps, int idx)
{
    if (idx < 0)
        return -1;
    if (ps->pmap[idx] < 0) {
        ps->pmap[idx] = (int)ps->np;
        ps->plist[ps->np++] = (size_t)idx;
    }
    return ps->pmap[idx];
}

static void wfmt(wbuf *w, const tgl_fmt *f)
{
    size_t n = tgl_fmt_pack(f, NULL);
    uint8_t *b = n ? (uint8_t *)malloc(n) : NULL;
    if (n && !b)
        w->err = 1;
    w32(w, b ? (uint32_t)n : 0);
    if (b) {
        tgl_fmt_pack(f, b);
        wput(w, b, n);
        tgl_wipe(b, n);
        free(b);
    }
}

static void wmsg(wbuf *w, pset *ps, const msg_t *m)
{
    int pi;
    w32(w, (uint32_t)m->id); w32(w, (uint32_t)m->date);
    w8(w, m->edited ? 1 : 0); w8(w, m->out ? 1 : 0); w8(w, m->kind); w8(w, m->service);
    w64(w, (uint64_t)m->from_id); w64(w, (uint64_t)m->local_id);
    wstr(w, m->text, SNAP_MAX_TEXT); wstr(w, m->media, SNAP_MAX_SMALL); wstr(w, m->sarg, SNAP_MAX_SMALL);
    w8(w, m->ph ? 1 : 0);
    if (m->ph) {
        const photo_t *p = m->ph;
        int i;
        w64(w, (uint64_t)p->id); w64(w, (uint64_t)p->hash); w32(w, (uint32_t)p->dc);
        w8(w, (unsigned)p->nsz);
        for (i = 0; i < p->nsz; i++) {
            wput(w, p->sz[i].type, 4);
            w32(w, (uint32_t)p->sz[i].w); w32(w, (uint32_t)p->sz[i].h); w32(w, (uint32_t)p->sz[i].bytes);
        }
        w8(w, (unsigned)p->nref); wput(w, p->ref, (size_t)p->nref);
        w32(w, (uint32_t)p->nthumb); wput(w, p->thumb, (size_t)p->nthumb);
    }
    /* version 3: edit date, flags, forward origin */
    w32(w, (uint32_t)m->edit_date);
    w8(w, (m->edit_hide ? 1u : 0) | (m->noforwards ? 2u : 0) | (m->has_ent ? 4u : 0) | (m->fwd ? 8u : 0));
    w8(w, m->fwd_type); w64(w, (uint64_t)m->fwd_id);
    wstr(w, m->fwd_name, 300);
    /* version 4: listened flag and the voice document. A plain file's or music document is not kept (the history is read again
     * from the server before anything can be downloaded), so that the format does not change. */
    {
    const voice_t *sv = m->vc && !((m->kind == TGL_MSG_FILE || m->kind == TGL_MSG_AUDIO) && !m->vc->ikind) ? m->vc : NULL;
    w8(w, (m->media_unread ? 1u : 0) | (sv ? 2u : 0) |
       (sv && (IS_VIDEO_KIND(m->kind) || IS_STICKER_KIND(m->kind) || sv->ikind) ? 4u : 0) |
       (sv && IS_STICKER_KIND(m->kind) ? 8u : 0) | (sv && sv->ikind ? 16u : 0) | (sv && sv->aid ? 32u : 0));   /* version 6: bit 4 = video fields follow (stickers use the same block); version 7: bit 8 = sticker fields */
    if (sv) {
        const voice_t *v = sv;
        w64(w, (uint64_t)v->id); w64(w, (uint64_t)v->hash); w32(w, (uint32_t)v->dc);
        w32(w, (uint32_t)v->size); w32(w, (uint32_t)v->duration);
        w8(w, (unsigned)v->nref); wput(w, v->ref, (size_t)v->nref);
        w8(w, (unsigned)v->nwave); wput(w, v->wave, (size_t)v->nwave);
        if (IS_VIDEO_KIND(m->kind) || IS_STICKER_KIND(m->kind) || v->ikind) {
            /* version 6: size, flags, mime class, the downloadable thumbnail size and the stripped thumbnail */
            w32(w, (uint32_t)v->vw); w32(w, (uint32_t)v->vh);
            w8(w, v->vstream); w8(w, v->vmime);
            w8(w, v->tthumb[0] ? (unsigned)strlen(v->tthumb) : 0); wput(w, v->tthumb, v->tthumb[0] ? strlen(v->tthumb) : 0);
            w32(w, (uint32_t)v->ttw); w32(w, (uint32_t)v->tth); w32(w, (uint32_t)v->ttbytes);
            w32(w, (uint32_t)v->nthumb); wput(w, v->thumb, (size_t)v->nthumb);
        }
        if (IS_STICKER_KIND(m->kind)) {
            /* version 7: kind, mask flag, the set (id and hash, short name) */
            size_t nn = strlen(v->sset_name);
            w8(w, v->skind); w8(w, v->smask); w64(w, (uint64_t)v->sset_id); w64(w, (uint64_t)v->sset_hash);
            w8(w, (unsigned)nn); wput(w, v->sset_name, nn);
        }
        if (v->ikind)                                       /* version 11: photo sent as a file */
            w8(w, v->ikind);
        if (v->aid) {                                       /* version 11: the alternative version of a video */
            w64(w, (uint64_t)v->aid); w64(w, (uint64_t)v->ahash); w32(w, (uint32_t)v->adc);
            w32(w, (uint32_t)v->asize); w32(w, (uint32_t)v->aw); w32(w, (uint32_t)v->ah);
            w8(w, (unsigned)v->anref); wput(w, v->aref, (size_t)v->anref);
        }
    }
    }
    w32(w, (uint32_t)m->reply_id);                          /* version 10 */
    w32(w, (uint32_t)m->ttl); w8(w, m->expired);           /* version 12: disappearing media (never its ref) */
    w64(w, (uint64_t)m->group);                            /* version 16 */
    wfmt(w, m->text && strlen(m->text) <= SNAP_MAX_TEXT ? m->fmt : NULL);      /* version 16 */
    {
        size_t rn = tgl_react_pack(m->rx, NULL);
        uint8_t *rb = rn ? (uint8_t *)malloc(rn) : NULL;
        if (rn && !rb)
            w->err = 1;
        w32(w, rb ? (uint32_t)rn : 0);
        if (rb) {
            tgl_react_pack(m->rx, rb);
            wput(w, rb, rn);
            free(rb);
        }
    }
    w32(w, m->mk ? m->mk->len : 0);                            /* version 17 */
    if (m->mk)
        wput(w, m->mk->d, m->mk->len);
    {                                                       /* version 18 */
        size_t pn = tgl_poll_pack(m->pl, NULL);
        uint8_t *pb = pn ? (uint8_t *)malloc(pn) : NULL;
        if (pn && !pb)
            w->err = 1;
        w32(w, pb ? (uint32_t)pn : 0);
        if (pb) {
            tgl_poll_pack(m->pl, pb);
            wput(w, pb, pn);
            free(pb);
        }
    }
    {                                                       /* version 19: the comments counter */
        uint8_t tb[64];
        size_t tn = tgl_replies_pack(m->th, tb);
        w32(w, (uint32_t)tn);
        wput(w, tb, tn);
    }
    if (m->fwd_id > 0)
        pref(ps, ht_find(ps->s, m->fwd_type, m->fwd_id));            /* the origin's name must be available */
    if (m->from_id > 0) {                                  /* the sender's name must be available */
        pi = ht_find(ps->s, TGL_PEER_USER, m->from_id);
        if (pi < 0)
            pi = ht_find(ps->s, TGL_PEER_CHANNEL, m->from_id);
        pref(ps, pi);
    }
}

static int msg_fits(const msg_t *m)
{
    return (!m->text || strlen(m->text) <= SNAP_MAX_TEXT) && (!m->media || strlen(m->media) <= SNAP_MAX_SMALL) &&
           (!m->sarg || strlen(m->sarg) <= SNAP_MAX_SMALL);
}

static unsigned peer_bits(const peer_t *p)
{
    return (p->known ? 1u : 0) | (p->has_hash ? 2u : 0) | (p->min ? 4u : 0) | (p->self ? 8u : 0) | (p->deleted ? 16u : 0) |
           (p->bot ? 32u : 0) | (p->broadcast ? 64u : 0) | (p->verified ? 128u : 0) | (p->left ? 256u : 0) |
           (p->forbidden ? 512u : 0) | (p->hidden ? 1024u : 0) | (p->creator ? 2048u : 0) | (p->admin ? 4096u : 0) |
           (p->admin_post ? 8192u : 0) | (p->ban_send ? 16384u : 0) | (p->def_ban ? 32768u : 0) |
           (p->view_banned ? 65536u : 0) | (p->contact ? 131072u : 0) | (p->mutual ? 262144u : 0) |
           (p->noforwards ? 524288u : 0) | (p->admin_del ? 1048576u : 0);
}
#define PEER_BITS_ALL 0x1fffffu

static void wpeer(wbuf *w, const peer_t *p)
{
    w8(w, p->type); w64(w, (uint64_t)p->id); w64(w, (uint64_t)p->hash); w32(w, peer_bits(p));
    w32(w, (uint32_t)p->members); w32(w, (uint32_t)p->read_in); w32(w, (uint32_t)p->read_out);
    w32(w, (uint32_t)p->mute_until); w32(w, (uint32_t)p->ban_until);
    w8(w, p->status); w32(w, (uint32_t)p->was_online);
    w64(w, (uint64_t)p->photo_id); w32(w, (uint32_t)p->photo_dc);
    wstr(w, p->title, 700); wstr(w, p->first, 300); wstr(w, p->last, 300); wstr(w, p->uname, 70); wstr(w, p->phone, 40);
}

/* One attempt with the given limits. */
static int snap_build(const tgl_chats *s, size_t nchats, size_t ndlg, int with_contacts, uint8_t **out, size_t *outn)
{
    wbuf body, pw, fin;
    pset ps;
    size_t i, k, nd = s->nd < ndlg ? s->nd : ndlg, nch = 0, np_pend = 0;
    int rc = TGL_ERR_MEM;
    const tgl_login_info *li = tgl_login_get(s->c);
    memset(&body, 0, sizeof body); memset(&pw, 0, sizeof pw); memset(&fin, 0, sizeof fin);
    ps.s = s; ps.np = 0;
    ps.pmap = (int *)malloc((s->np + 1) * sizeof *ps.pmap);
    ps.plist = (size_t *)malloc((s->np + 1) * sizeof *ps.plist);
    if (!ps.pmap || !ps.plist)
        goto done;
    for (i = 0; i < s->np; i++)
        ps.pmap[i] = -1;
    pref(&ps, ht_find(s, TGL_PEER_USER, li ? li->user_id : 0));
    /* The people of the secret chats: they may have no cloud chat, and the chat list needs their names after a restart. */
    for (i = 0; i < tgl_chats_e2e_count(s); i++)
        (void)pref(&ps, ht_find(s, TGL_PEER_USER, tgl_chats_e2e_at(s, i)->peer_id));
    /* dialogs */
    w8(&body, s->dialogs_loaded ? 1 : 0);
    w32(&body, (uint32_t)nd);
    for (i = 0; i < nd; i++) {
        const dlg_t *d = &s->dl[i];
        w32(&body, (uint32_t)pref(&ps, d->pidx));
        w32(&body, (uint32_t)d->unread); w8(&body, d->unread_mark ? 1 : 0); w8(&body, d->pinned ? 1 : 0);
        w32(&body, (uint32_t)d->pin_order);
        w8(&body, d->archived ? 1 : 0);
        w8(&body, d->has_last ? 1 : 0);
        if (d->has_last)
            wmsg(&body, &ps, &d->last);
    }
    w8(&body, s->a_loaded ? 1 : 0); w8(&body, s->af_present ? 1 : 0);
    w32(&body, (uint32_t)s->af_unread); w32(&body, (uint32_t)s->af_chats);
    /* contacts */
    w8(&body, s->contacts_loaded ? 1 : 0);
    if (with_contacts)
        for (i = 0; i < s->np; i++)
            if (s->peers[i].contact && s->peers[i].known)
                pref(&ps, (int)i);
    /* remembered chats, most recent first: the open one, then the LRU by stamp */
    {
        size_t order[TGL_CACHE_MAX_CHATS + 1], no = 0, j;
        wbuf cw;
        memset(&cw, 0, sizeof cw);
        for (i = 0; i < s->nrc; i++) {
            for (j = no; j > 0 && (int)(s->rc[order[j - 1]].stamp - s->rc[i].stamp) < 0; j--)
                order[j] = order[j - 1];
            order[j] = i;
            no++;
        }
        {
            int have_open = s->open.type != TGL_PEER_NONE && s->hist_loaded && s->hn > 0 && !s->more.detached && !s->thr.on;
            for (k = 0; k < no + (have_open ? 1 : 0) && nch < nchats; k++) {
                const msg_t *ms;
                size_t cnt, st = 0, c, pidx;
                int complete;
                tgl_peer key;
                if (have_open && k == 0) {
                    cnt = s->hn < TGL_CACHE_MAX_MESSAGES ? s->hn : TGL_CACHE_MAX_MESSAGES;
                    ms = s->h + (s->hn - cnt);
                    key = s->open;
                    complete = s->hist_complete && s->hn <= TGL_CACHE_MAX_MESSAGES;
                } else {
                    const rchat_t *r = &s->rc[order[k - (have_open ? 1 : 0)]];
                    cnt = r->n; ms = r->m; key = r->key; complete = r->complete;
                }
                for (c = 0; c < cnt; c++)
                    if (!msg_fits(&ms[c]))
                        st = c + 1;                        /* keep only the contiguous part after the last oversized one */
                if (st >= cnt)
                    continue;
                if (st > 0)
                    complete = 0;
                pidx = (size_t)ht_find(s, key.type, key.id);
                if ((int)pidx < 0)
                    continue;
                w32(&cw, (uint32_t)pref(&ps, (int)pidx)); w8(&cw, complete ? 1 : 0); w32(&cw, (uint32_t)(cnt - st));
                for (c = st; c < cnt; c++)
                    wmsg(&cw, &ps, &ms[c]);
                nch++;
            }
        }
        w32(&body, (uint32_t)nch);
        wput(&body, cw.p, cw.n);
        wfree(&cw);
    }
    /* unsent messages */
    for (i = 0; i < s->npd; i++)
        if (!s->pd[i].done && !s->pd[i].stk && !s->pd[i].gif && !(s->pd[i].vu && s->pd[i].vu->path))   /* no sticker, no video (its temporary
                                                                                        * file is deleted at launch) */
            np_pend++;
    w32(&body, (uint32_t)np_pend);
    {
        size_t vbudget = SNAP_VOICE_BUDGET;       /* unsent voice audio kept in the snapshot, first come first served */
        size_t pbudget = SNAP_PHOTO_BUDGET;       /* same for unsent photos; a picture that does not fit whole is left out whole (degraded: FAILED, discard only) */
        for (i = 0; i < s->npd; i++) {
            const pend_t *p = &s->pd[i];
            int pi;
            if (p->done || p->stk || p->gif || p->album || (p->vu && p->vu->path))
                continue;
            pi = ht_find(s, p->key.type, p->key.id);
            w32(&body, (uint32_t)pref(&ps, pi)); w64(&body, (uint64_t)p->local_id); w64(&body, (uint64_t)p->random_id);
            w32(&body, (uint32_t)p->date);
            wstr(&body, p->text, TGL_CHATS_MAX_TEXT * 4);
            w8(&body, p->vu ? (p->vu->kind == UP_PHOTO ? 2 : 1) : 0);   /* version 4: 0 text, 1 voice; version 5: 2 photo */
            if (p->vu && p->vu->kind == UP_PHOTO) {
                const vup_t *v = p->vu;
                size_t keep = v->data && v->len <= pbudget ? v->len : 0;
                pbudget -= keep;
                w32(&body, (uint32_t)v->w); w32(&body, (uint32_t)v->h);
                w32(&body, (uint32_t)keep);
                wput(&body, v->data, keep);
            } else if (p->vu) {
                const vup_t *v = p->vu;
                size_t keep = v->data && v->len <= vbudget ? v->len : 0;
                vbudget -= keep;
                w32(&body, (uint32_t)v->duration_ms);
                wput(&body, v->wave, sizeof v->wave);
                w32(&body, (uint32_t)keep);
                wput(&body, v->data, keep);
            }
            w32(&body, (uint32_t)p->reply_id);                       /* version 10 */
            wfmt(&body, p->fmt);                                     /* version 16 */
            w32(&body, (uint32_t)p->thread);                         /* version 19 */
            w32(&body, (uint32_t)(p->vu ? p->vu->ttl : 0));          /* version 20 */
        }
    }
    /* version 16: drafts */
    {
        size_t nx = 0;
        wbuf xw;
        memset(&xw, 0, sizeof xw);
        for (i = 0; i < s->more.nx; i++) {
            const tgl_chat_extra *x = &s->more.x[i];
            int pi = ht_find(s, x->peer.type, x->peer.id);
            if (pi < 0)
                continue;
            w32(&xw, (uint32_t)pref(&ps, pi));
            wstr(&xw, x->text, TGL_CHATS_MAX_TEXT * 4);
            w32(&xw, (uint32_t)x->reply_id); w32(&xw, (uint32_t)x->date); w8(&xw, x->dirty); w32(&xw, (uint32_t)x->hidden_pin);
            nx++;
        }
        w32(&body, (uint32_t)nx);
        wput(&body, xw.p, xw.n);
        if (xw.err)
            body.err = 1;
        wfree(&xw);
    }
    /* peers */
    for (i = 0; i < ps.np; i++)
        wpeer(&pw, &s->peers[ps.plist[i]]);
    /* header */
    wput(&fin, SNAP_MAGIC, 4);
    w32(&fin, SNAP_VERSION);
    w8(&fin, tgl_client_is_test(s->c)); w8(&fin, 0); w8(&fin, 0); w8(&fin, 0);
    w64(&fin, (uint64_t)(li ? li->user_id : 0));
    w64(&fin, (uint64_t)s->next_local);
    w32(&fin, (uint32_t)ps.np);
    wput(&fin, pw.p, pw.n);
    wput(&fin, body.p, body.n);
    if (fin.err || body.err || pw.err)
        goto done;
    if (fin.n > TGL_CACHE_MAX_BYTES) {
        rc = TGL_ERR_MEM;
        goto done;
    }
    *out = fin.p; *outn = fin.n;
    fin.p = NULL;
    rc = TGL_OK;
done:
    wfree(&body); wfree(&pw); wfree(&fin);
    free(ps.pmap); free(ps.plist);
    return rc;
}

unsigned tgl_chats_cache_rev(const tgl_chats *s) { return s ? s->crev : 0; }

int tgl_chats_export(const tgl_chats *s, uint8_t **out, size_t *n)
{
    const tgl_login_info *li;
    size_t nchats = TGL_CACHE_MAX_CHATS, ndlg = TGL_CACHE_MAX_DIALOGS;
    int with_contacts = 1, rc;
    if (out) *out = NULL;
    if (n) *n = 0;
    if (!s || !out || !n)
        return TGL_ERR_ARG;
    li = tgl_login_get(s->c);
    if (!li || li->state != TGL_LOGIN_READY || li->user_id <= 0)
        return TGL_ERR_ARG;
    for (;;) {                                  /* too big: remembered chats go first, then contacts, then dialogs */
        rc = snap_build(s, nchats, ndlg, with_contacts, out, n);
        if (rc != TGL_ERR_MEM || (nchats == 0 && !with_contacts && ndlg == 0))
            return rc;
        if (nchats > 0) nchats /= 2;
        else if (with_contacts) with_contacts = 0;
        else ndlg /= 2;
    }
}

/* ---- import ---- */

typedef struct { const uint8_t *p; size_t n, pos; int bad; } rbuf;

static int rneed(rbuf *r, size_t k)
{
    if (r->bad || k > r->n - r->pos) { r->bad = 1; return 0; }
    return 1;
}
static unsigned r8(rbuf *r) { return rneed(r, 1) ? r->p[r->pos++] : 0; }
static uint32_t r32(rbuf *r)
{
    uint32_t v = 0;
    int i;
    if (!rneed(r, 4)) return 0;
    for (i = 0; i < 4; i++) v |= (uint32_t)r->p[r->pos + i] << (8 * i);
    r->pos += 4;
    return v;
}
static uint64_t r64(rbuf *r)
{
    uint64_t v = 0;
    int i;
    if (!rneed(r, 8)) return 0;
    for (i = 0; i < 8; i++) v |= (uint64_t)r->p[r->pos + i] << (8 * i);
    r->pos += 8;
    return v;
}
/* Strict UTF-8 string of at most `cap` bytes; *out is a new NUL-terminated copy ("" when empty). */
static void rstr(rbuf *r, char **out, size_t cap)
{
    uint32_t n = r32(r);
    size_t units;
    char *d;
    *out = NULL;
    if (r->bad)
        return;
    if (n > cap || !rneed(r, n)) { r->bad = 1; return; }
    if (n && utf8_units((const char *)r->p + r->pos, n, &units) != 0) { r->bad = 1; return; }
    d = (char *)malloc((size_t)n + 1);
    if (!d) { r->bad = 1; return; }
    memcpy(d, r->p + r->pos, n);
    d[n] = 0;
    r->pos += n;
    *out = d;
}

/* Strict photo block (version 2). */
static void rphoto(rbuf *r, msg_t *m)
{
    photo_t *p = (photo_t *)calloc(1, sizeof *p);
    unsigned nsz, nref, i;
    uint32_t nthumb;
    const uint8_t *q;
    if (!p) { r->bad = 1; return; }
    m->ph = p;
    p->id = (int64_t)r64(r); p->hash = (int64_t)r64(r); p->dc = (int)r32(r);
    nsz = r8(r);
    if (r->bad || p->id == 0 || p->dc < 0 || p->dc > 15 || nsz > PH_MAX_SIZES) { r->bad = 1; return; }
    for (i = 0; i < nsz; i++) {
        phsize_t *z = &p->sz[i];
        if (!rneed(r, 4)) return;
        memcpy(z->type, r->p + r->pos, 4);
        r->pos += 4;
        z->w = (int)r32(r); z->h = (int)r32(r); z->bytes = (int)r32(r);
        if (r->bad || !safe_type(z->type) || z->type[3] || z->w <= 0 || z->h <= 0 || z->w > PH_MAX_DIM || z->h > PH_MAX_DIM ||
            z->bytes < 0) { r->bad = 1; return; }
    }
    p->nsz = (int)nsz;
    nref = r8(r);
    if (r->bad || nref > TGL_MEDIA_MAX_FILEREF || !rneed(r, nref)) { r->bad = 1; return; }
    memcpy(p->ref, r->p + r->pos, nref); r->pos += nref; p->nref = (int)nref;
    nthumb = r32(r);
    if (r->bad || nthumb > PH_MAX_THUMB || (nthumb && nthumb < 4) || !rneed(r, nthumb)) { r->bad = 1; return; }
    q = r->p + r->pos;
    if (nthumb && q[0] != 1) { r->bad = 1; return; }
    memcpy(p->thumb, q, nthumb); r->pos += nthumb; p->nthumb = (int)nthumb;
    if (p->nsz == 0 && p->nthumb == 0)
        r->bad = 1;
}

/* Strict voice block (version 4). */
static void rvoice(rbuf *r, msg_t *m)
{
    voice_t *v = (voice_t *)calloc(1, sizeof *v);
    unsigned nref, nwave;
    if (!v) { r->bad = 1; return; }
    m->vc = v;
    v->id = (int64_t)r64(r); v->hash = (int64_t)r64(r); v->dc = (int)r32(r);
    v->size = (int)r32(r); v->duration = (int)r32(r);
    nref = r8(r);
    if (r->bad || v->id == 0 || v->dc < 0 || v->dc > 15 || v->size < 0 || v->duration < 0 || v->duration > 86400 ||
        nref > TGL_MEDIA_MAX_FILEREF || !rneed(r, nref)) { r->bad = 1; return; }
    memcpy(v->ref, r->p + r->pos, nref); r->pos += nref; v->nref = (int)nref;
    nwave = r8(r);
    if (r->bad || nwave > VC_MAX_WAVE || !rneed(r, nwave)) { r->bad = 1; return; }
    memcpy(v->wave, r->p + r->pos, nwave); r->pos += nwave; v->nwave = (int)nwave;
}

/* Strict video fields (version 6), after the document block of rvoice. */
static void rvideo(rbuf *r, voice_t *v)
{
    uint32_t w = r32(r), h = r32(r), tw, th, tb, nt;
    unsigned st = r8(r), mime = r8(r), ntype = r8(r);
    if (r->bad || w > PH_MAX_DIM || h > PH_MAX_DIM || st > 1 || mime > 4 || ntype > 3 || !rneed(r, ntype)) { r->bad = 1; return; }
    if (ntype) {
        char ty[4];
        memset(ty, 0, sizeof ty);
        memcpy(ty, r->p + r->pos, ntype);
        if (!safe_type(ty)) { r->bad = 1; return; }
        memcpy(v->tthumb, ty, 4);
    }
    r->pos += ntype;
    tw = r32(r); th = r32(r); tb = r32(r); nt = r32(r);
    if (r->bad || tw > 400 || th > 400 || tb > INT_MAX || (ntype != 0) != (tw > 0 && th > 0) || (!ntype && (tw || th || tb)) ||
        nt > PH_MAX_THUMB || (nt && nt < 4) || !rneed(r, nt)) { r->bad = 1; return; }
    if (nt && r->p[r->pos] != 1) { r->bad = 1; return; }
    memcpy(v->thumb, r->p + r->pos, nt); r->pos += nt; v->nthumb = (int)nt;
    v->vw = (int)w; v->vh = (int)h; v->vstream = (uint8_t)st; v->vmime = (uint8_t)mime;
    v->ttw = (int)tw; v->tth = (int)th; v->ttbytes = (int)tb;
}

/* Strict sticker fields (version 7), after rvideo. */
static void rsticker(rbuf *r, voice_t *v)
{
    unsigned sk = r8(r), mask = r8(r), nn;
    uint64_t id = r64(r), hash = r64(r);
    nn = r8(r);
    if (r->bad || sk > 3 || mask > 1 || nn > STK_MAX_SET_NAME || !rneed(r, nn)) { r->bad = 1; return; }
    memcpy(v->sset_name, r->p + r->pos, nn); r->pos += nn;
    v->sset_name[nn] = 0;
    {   /* the name must be clean UTF-8 without a NUL: copy_utf8 would change anything else */
        char tmp[STK_MAX_SET_NAME + 1];
        if (strlen(v->sset_name) != nn || tgl_client_copy_utf8(tmp, sizeof tmp, (const uint8_t *)v->sset_name, nn) != nn ||
            memcmp(tmp, v->sset_name, nn) != 0) { r->bad = 1; return; }
    }
    v->skind = (uint8_t)sk; v->smask = (uint8_t)mask; v->sset_id = (int64_t)id; v->sset_hash = (int64_t)hash;
}

/* Strict alternative video version (version 11). */
static void ralt(rbuf *r, voice_t *v)
{
    uint64_t id = r64(r), hash = r64(r);
    uint32_t dc = r32(r), size = r32(r), w = r32(r), h = r32(r);
    unsigned nref = r8(r);
    if (r->bad || id == 0 || dc > 15 || size > INT_MAX || w > PH_MAX_DIM || h > PH_MAX_DIM || nref > TGL_MEDIA_MAX_FILEREF ||
        !rneed(r, nref)) { r->bad = 1; return; }
    memcpy(v->aref, r->p + r->pos, nref); r->pos += nref;
    v->aid = (int64_t)id; v->ahash = (int64_t)hash; v->adc = (int)dc; v->asize = (int)size;
    v->aw = (int)w; v->ah = (int)h; v->anref = (int)nref;
}

static void rfmt(rbuf *r, tgl_fmt **f, const char *text)
{
    uint32_t n = r32(r);
    int bad = 0;
    if (r->bad || !rneed(r, n))
        return;
    *f = tgl_fmt_unpack(r->p + r->pos, n, text ? text : "", &bad);
    r->pos += n;
    if (bad)
        r->bad = 1;
}

static void rmsg(rbuf *r, msg_t *m, unsigned ver)
{
    uint32_t id = r32(r), date = r32(r);
    unsigned edited = r8(r), out = r8(r), kind = r8(r), svc = r8(r);
    uint64_t from = r64(r), local = r64(r);
    memset(m, 0, sizeof *m);
    rstr(r, &m->text, SNAP_MAX_TEXT); rstr(r, &m->media, SNAP_MAX_SMALL); rstr(r, &m->sarg, SNAP_MAX_SMALL);
    if (ver >= 2 && !r->bad) {
        unsigned has = r8(r);
        if (has > 1 || (has && kind != TGL_MSG_PHOTO))
            r->bad = 1;
        else if (has)
            rphoto(r, m);
    }
    if (ver >= 3 && !r->bad) {
        uint32_t ed = r32(r);
        unsigned fl = r8(r), ft = r8(r);
        uint64_t fid = r64(r);
        rstr(r, &m->fwd_name, 300);
        if (r->bad || ed > INT_MAX || fl > 15 || ft > TGL_PEER_CHANNEL || (int64_t)fid < 0 || (ft == 0) != (fid == 0) ||
            (ft && !(fl & 8)) || ((fl & 8) == 0 && m->fwd_name && m->fwd_name[0]) || ((fl & 1) && edited))
            r->bad = 1;
        m->edit_date = (int)ed; m->edit_hide = (fl & 1) != 0; m->noforwards = (fl & 2) != 0; m->has_ent = (fl & 4) != 0;
        m->fwd = (fl & 8) != 0; m->fwd_type = (uint8_t)ft; m->fwd_id = (int64_t)fid;
    }
    if (ver >= 4 && !r->bad) {
        unsigned fl = r8(r);
        int video = IS_VIDEO_KIND(kind), stk = ver >= 7 && IS_STICKER_KIND(kind);
        int img = ver >= 11 && (fl & 16) && (kind == TGL_MSG_FILE || kind == TGL_MSG_GIF);
        int docfields = (ver >= 6 && video) || stk || img;
        if (r->bad || fl > (ver >= 11 ? 63u : ver >= 7 ? 15u : ver >= 6 ? 7u : 3u) || ((fl & 16) && (!img || !(fl & 2))) ||
            ((fl & 32) && (!video || !(fl & 2))) || ((fl & 2) && kind != TGL_MSG_VOICE && !docfields) ||
            ((fl & 4) && (!(fl & 2) || !docfields)) || (docfields && (fl & 2) && !(fl & 4)) ||
            ((fl & 8) && (!(fl & 2) || !stk)) || (stk && (fl & 2) && !(fl & 8)))
            r->bad = 1;
        else {
            m->media_unread = (fl & 1) != 0;
            if (fl & 2)
                rvoice(r, m);
            if ((fl & 4) && !r->bad)
                rvideo(r, m->vc);
            if ((fl & 8) && !r->bad)
                rsticker(r, m->vc);
            if ((fl & 16) && !r->bad) {
                unsigned ik = r8(r);
                if (ik < TGL_IMAGE_JPEG || ik > TGL_IMAGE_BMP)
                    r->bad = 1;
                else
                    m->vc->ikind = (uint8_t)ik;
            }
            if ((fl & 32) && !r->bad)
                ralt(r, m->vc);
        }
    }
    if (ver >= 10 && !r->bad) {
        uint32_t rid = r32(r);
        if (rid > INT_MAX)
            r->bad = 1;
        m->reply_id = (int)rid;
    }
    if (ver >= 12 && !r->bad) {
        uint32_t ttl = r32(r);
        unsigned gone = r8(r);
        if (ttl > INT_MAX || gone > 1 || ((ttl || gone) && (m->ph || m->vc)))
            r->bad = 1;
        m->ttl = (int32_t)ttl; m->expired = (uint8_t)gone;
    }
    if (ver >= 16 && !r->bad)
        m->group = (int64_t)r64(r);
    if (ver >= 16 && !r->bad)
        rfmt(r, &m->fmt, m->text);
    if (ver >= 16 && !r->bad) {
        uint32_t rn = r32(r);
        int bad = 0;
        if (!r->bad && rneed(r, rn)) {
            m->rx = tgl_react_unpack(r->p + r->pos, rn, &bad);
            r->pos += rn;
            if (bad)
                r->bad = 1;
        }
    }
    if (ver >= 17 && !r->bad) {
        uint32_t mn = r32(r);
        int bad = 0;
        if (!r->bad && rneed(r, mn)) {
            m->mk = tgl_markup_unpack(r->p + r->pos, mn, &bad);
            r->pos += mn;
            if (bad)
                r->bad = 1;
        }
    }
    if (ver >= 18 && !r->bad) {
        uint32_t pn = r32(r);
        int bad = 0;
        if (!r->bad && rneed(r, pn)) {
            m->pl = tgl_poll_unpack(r->p + r->pos, pn, &bad);
            r->pos += pn;
            if (bad || (m->pl && kind != TGL_MSG_POLL))
                r->bad = 1;
        }
    }
    if (ver >= 19 && !r->bad) {
        uint32_t tn = r32(r);
        int bad = 0;
        if (!r->bad && rneed(r, tn)) {
            m->th = tgl_replies_unpack(r->p + r->pos, tn, &bad);
            r->pos += tn;
            if (bad)
                r->bad = 1;
        }
    }
    if (r->bad || id == 0 || id > INT_MAX || date > INT_MAX || edited > 1 || out > 1 || kind > TGL_MSG_SERVICE ||
        svc > TGL_SVC_CUSTOM || (int64_t)from < 0 || (int64_t)local < 0 || local >= SNAP_MAX_LOCAL)
        r->bad = 1;
    m->id = (int)id; m->date = (int)date; m->edited = (int)edited; m->out = (uint8_t)out; m->kind = (uint8_t)kind;
    m->service = (uint8_t)svc; m->from_id = (int64_t)from; m->local_id = (int64_t)local;
}

static int snap_parse(tgl_chats *t, rbuf *r, int64_t me, int test, int64_t *maxlocal)
{
    unsigned ver;
    uint32_t np, nd, nrc, npend, i, j;
    int *pmap;
    unsigned flags;
    uint64_t next_local;
    int rc = TGL_ERR_PROTO;
    if (!rneed(r, 4) || memcmp(r->p, SNAP_MAGIC, 4) != 0)
        return TGL_ERR_PROTO;
    r->pos = 4;
    ver = r32(r);
    if (ver < 1 || ver > SNAP_VERSION || (ver >= 13 && ver <= 15) || r->bad)
        return TGL_ERR_PROTO;
    flags = r8(r); r8(r); r8(r); r8(r);
    if (r->bad)
        return TGL_ERR_PROTO;
    if (flags > 1 || (int)flags != test || (int64_t)r64(r) != me)
        return r->bad ? TGL_ERR_PROTO : TGL_ERR_ARG;          /* other environment or account: not ours */
    next_local = r64(r);
    np = r32(r);
    if (r->bad || next_local >= (uint64_t)SNAP_MAX_LOCAL || np > MAX_PEERS || !rneed(r, (size_t)np * SNAP_PEER_MIN))
        return TGL_ERR_PROTO;
    pmap = (int *)malloc(((size_t)np + 1) * sizeof *pmap);
    if (!pmap)
        return TGL_ERR_MEM;
    for (i = 0; i < np; i++) {
        unsigned type = r8(r), bits;
        int64_t id = (int64_t)r64(r), hash = (int64_t)r64(r);
        int pi;
        peer_t *p;
        bits = r32(r);
        if (r->bad || type < TGL_PEER_USER || type > TGL_PEER_CHANNEL || id <= 0 || (bits & ~PEER_BITS_ALL) ||
            ht_find(t, (int)type, id) >= 0)
            goto fail;
        pi = peer_add(t, (int)type, id);
        if (pi < 0) { rc = TGL_ERR_MEM; goto fail; }
        pmap[i] = pi;
        p = &t->peers[pi];
        p->hash = hash;
        p->members = (int)r32(r); p->read_in = (int)r32(r); p->read_out = (int)r32(r);
        p->mute_until = (int)r32(r); p->ban_until = (int)r32(r);
        p->mute_set = p->mute_until != 0;     /* a saved 0 may have been 'unset': the class default decides until the next reload */
        p->status = (uint8_t)r8(r); p->was_online = (int)r32(r);
        if (ver >= 2) {
            p->photo_id = (int64_t)r64(r); p->photo_dc = (int)r32(r);
            if (p->photo_id < 0 || p->photo_dc < 0 || p->photo_dc > 15)
                goto fail;
        }
        rstr(r, &p->title, 700); rstr(r, &p->first, 300); rstr(r, &p->last, 300); rstr(r, &p->uname, 70);
        rstr(r, &p->phone, 40);
        if (r->bad || p->status > TGL_STATUS_MONTH || p->members < 0)
            goto fail;
        p->known = (bits & 1) != 0; p->has_hash = (bits & 2) != 0; p->min = (bits & 4) != 0; p->self = (bits & 8) != 0;
        p->deleted = (bits & 16) != 0; p->bot = (bits & 32) != 0; p->broadcast = (bits & 64) != 0;
        p->verified = (bits & 128) != 0; p->left = (bits & 256) != 0; p->forbidden = (bits & 512) != 0;
        p->hidden = (bits & 1024) != 0; p->creator = (bits & 2048) != 0; p->admin = (bits & 4096) != 0;
        p->admin_post = (bits & 8192) != 0; p->ban_send = (bits & 16384) != 0; p->def_ban = (bits & 32768) != 0;
        p->view_banned = (bits & 65536) != 0; p->contact = (bits & 131072) != 0; p->mutual = (bits & 262144) != 0;
        p->noforwards = (bits & 524288) != 0; p->admin_del = (bits & 1048576) != 0;
        if (p->type != TGL_PEER_USER && (p->contact || p->self || p->bot))
            goto fail;
        if (p->self) {
            if (id != me)
                goto fail;
            t->self_id = id;
        }
    }
    /* dialogs */
    t->dialogs_loaded = (int)r8(r);
    nd = r32(r);
    if (r->bad || t->dialogs_loaded > 1 || nd > TGL_CACHE_MAX_DIALOGS || !rneed(r, (size_t)nd * 15))
        goto fail;
    for (i = 0; i < nd; i++) {
        uint32_t pr = r32(r);
        int unread = (int)r32(r), di;
        unsigned mark = r8(r), pinned = r8(r), has_last, archived = 0;
        int pin_order = (int)r32(r);
        dlg_t *d;
        if (ver >= 8)
            archived = r8(r);
        has_last = r8(r);
        if (r->bad || pr >= np || unread < 0 || mark > 1 || pinned > 1 || archived > 1 || has_last > 1 || dl_find(t, pmap[pr]) >= 0)
            goto fail;
        di = dl_add(t, pmap[pr]);
        if (di < 0) { rc = TGL_ERR_MEM; goto fail; }
        d = &t->dl[di];
        d->unread = unread; d->unread_mark = (int)mark; d->pinned = (int)pinned; d->pin_order = pin_order;
        d->archived = (int)archived;
        if (has_last) {
            rmsg(r, &d->last, ver);
            d->has_last = 1;
            if (r->bad)
                goto fail;
            if (*maxlocal < d->last.local_id)
                *maxlocal = d->last.local_id;
        }
        d->dirty = 1;
    }
    if (ver >= 8) {
        unsigned al = r8(r), fp = r8(r);
        int fu = (int)r32(r), fc = (int)r32(r);
        if (r->bad || al > 1 || fp > 1 || fu < 0 || fu > 99999 || fc < 0 || fc > 99999)
            goto fail;
        t->a_loaded = (int)al; t->af_present = (int)fp; t->af_unread = fu; t->af_chats = fc;
        if (ver == 8) {
            size_t k = t->nd;
            while (k > 0)
                if (t->dl[--k].archived)
                    dl_remove(t, k);
            t->a_loaded = 0;
        }
    }
    dl_resort(t);
    t->contacts_loaded = (int)r8(r);
    if (r->bad || t->contacts_loaded > 1)
        goto fail;
    /* remembered chats */
    nrc = r32(r);
    if (r->bad || nrc > TGL_CACHE_MAX_CHATS || !rneed(r, (size_t)nrc * 9))
        goto fail;
    for (i = 0; i < nrc; i++) {
        uint32_t pr = r32(r), cnt;
        unsigned complete = r8(r);
        rchat_t *rcp = &t->rc[t->nrc];
        tgl_peer key;
        cnt = r32(r);
        if (r->bad || pr >= np || complete > 1 || cnt == 0 || cnt > TGL_CACHE_MAX_MESSAGES || !rneed(r, (size_t)cnt * SNAP_MSG_MIN))
            goto fail;
        key.type = (tgl_peer_type)t->peers[pmap[pr]].type; key.id = t->peers[pmap[pr]].id;
        if (rc_find(t, key) >= 0)
            goto fail;
        memset(rcp, 0, sizeof *rcp);
        rcp->m = (msg_t *)calloc(cnt, sizeof *rcp->m);
        if (!rcp->m) { rc = TGL_ERR_MEM; goto fail; }
        t->nrc++;
        rcp->key = key; rcp->complete = (int)complete; rcp->stamp = (unsigned)(nrc - i);
        for (j = 0; j < cnt; j++) {
            rmsg(r, &rcp->m[j], ver);
            rcp->n = j + 1;
            if (r->bad || (j > 0 && rcp->m[j].id <= rcp->m[j - 1].id))
                goto fail;
            if (*maxlocal < rcp->m[j].local_id)
                *maxlocal = rcp->m[j].local_id;
        }
    }
    t->rc_stamp = nrc;
    /* unsent messages */
    npend = r32(r);
    if (r->bad || npend > MAX_PEND || !rneed(r, (size_t)npend * 28))
        goto fail;
    if (npend) {
        t->pd = (pend_t *)calloc(npend, sizeof *t->pd);
        if (!t->pd) { rc = TGL_ERR_MEM; goto fail; }
        t->cappd = npend;
    }
    for (i = 0; i < npend; i++) {
        uint32_t pr = r32(r);
        int64_t local = (int64_t)r64(r), rid = (int64_t)r64(r);
        int date = (int)r32(r);
        pend_t *p = &t->pd[t->npd];
        size_t units;
        memset(p, 0, sizeof *p);
        t->npd++;                                  /* owned from here: freed with the store on failure */
        unsigned pkind = 0;
        rstr(r, &p->text, TGL_CHATS_MAX_TEXT * 4);
        if (ver >= 4 && !r->bad)
            pkind = r8(r);
        if (pkind == 1 && !r->bad) {                 /* unsent voice message: text must be empty */
            vup_t *v = (vup_t *)calloc(1, sizeof *v);
            uint32_t dms, dl;
            if (!v) { rc = TGL_ERR_MEM; goto fail; }
            p->vu = v;
            dms = r32(r);
            if (rneed(r, sizeof v->wave)) { memcpy(v->wave, r->p + r->pos, sizeof v->wave); r->pos += sizeof v->wave; }
            dl = r32(r);
            if (r->bad || dms == 0 || dms > (uint32_t)TGL_VOICE_MAX_MS || dl > (uint32_t)TGL_VOICE_MAX_FILE || !rneed(r, dl) ||
                (p->text && p->text[0]))
                goto fail;
            v->duration_ms = (int)dms;
            if (dl) {                                 /* the audio comes back only if it is a well formed OGG/Opus file */
                tgl_voice_dec *vd = NULL;
                if (tgl_voice_dec_open(r->p + r->pos, dl, 8000, &vd) != TGL_OK)
                    goto fail;
                tgl_voice_dec_free(vd);
                v->data = (uint8_t *)malloc(dl);
                if (!v->data) { rc = TGL_ERR_MEM; goto fail; }
                memcpy(v->data, r->p + r->pos, dl);
                v->len = dl; r->pos += dl;
            }
        } else if (pkind == 2 && ver >= 5 && !r->bad) {   /* unsent photo: the caption is the text, the JPEG must be clean */
            vup_t *v = (vup_t *)calloc(1, sizeof *v);
            uint32_t pw, ph, dl;
            if (!v) { rc = TGL_ERR_MEM; goto fail; }
            p->vu = v;
            v->kind = UP_PHOTO;
            pw = r32(r); ph = r32(r); dl = r32(r);
            if (r->bad || pw == 0 || ph == 0 || pw > 10000 || ph > 10000 || !photo_dims_ok((int)pw, (int)ph) ||
                dl > (uint32_t)TGL_PHOTO_MAX_FILE || !rneed(r, dl) ||
                !p->text || utf8_units(p->text, strlen(p->text), &units) != 0 || units > TGL_CHATS_MAX_CAPTION)
                goto fail;
            v->w = (int)pw; v->h = (int)ph;
            if (dl) {                                 /* the picture comes back only if it is a clean JPEG of the announced size */
                int jw = 0, jh = 0;
                uint8_t *clean = NULL;
                size_t cn = 0;
                int m = tgl_jpeg_has_metadata(r->p + r->pos, dl);
                if (m != 0 || tgl_jpeg_sanitize(r->p + r->pos, dl, &clean, &cn, &jw, &jh) != TGL_OK)
                    goto fail;
                if (jw != (int)pw || jh != (int)ph || cn != dl) { free(clean); goto fail; }
                v->data = clean; v->len = cn; r->pos += dl;
            }
        } else if (pkind != 0) {
            goto fail;
        }
        if (ver >= 10 && !r->bad) {
            uint32_t rid = r32(r);
            if (rid > INT_MAX)
                goto fail;
            p->reply_id = (int)rid;
        }
        if (ver >= 16 && !r->bad)
            rfmt(r, &p->fmt, p->text);
        if (ver >= 19 && !r->bad) {
            uint32_t top = r32(r);
            if (top > INT_MAX)
                goto fail;
            p->thread = (int)top;
        }
        if (ver >= 20 && !r->bad) {
            uint32_t ttl = r32(r);
            if (ttl && !r->bad) {
                if (!p->vu || ttl > INT_MAX || !ttl_fits(p->vu->kind == UP_VOICE, (int64_t)ttl))
                    goto fail;
                p->vu->ttl = (int32_t)ttl;
            }
        }
        if (r->bad || pr >= np || local <= 0 || local >= SNAP_MAX_LOCAL || rid == 0 || date < 0 || !p->text ||
            (pkind == 0 && (!p->text[0] || utf8_units(p->text, strlen(p->text), &units) != 0 || units > TGL_CHATS_MAX_TEXT)))
            goto fail;
        for (j = 0; j < i; j++)
            if (t->pd[j].local_id == local || t->pd[j].random_id == rid)
                goto fail;
        p->local_id = local; p->random_id = rid; p->date = date;
        p->key.type = (tgl_peer_type)t->peers[pmap[pr]].type; p->key.id = t->peers[pmap[pr]].id;
        p->state = TGL_SEND_FAILED;
        p->dup = 1;                                /* unknown whether it was delivered before the app stopped */
        if (*maxlocal < local)
            *maxlocal = local;
    }
    if (ver >= 16) {                               /* drafts */
        uint32_t nx = r32(r);
        if (r->bad || nx > TGL_CHATS_MAX_DRAFTS || !rneed(r, (size_t)nx * 21))
            goto fail;
        for (i = 0; i < nx; i++) {
            uint32_t pr = r32(r);
            tgl_chat_extra *x = &t->more.x[t->more.nx];
            char *text = NULL;
            uint32_t reply, date, hidden;
            unsigned dirty;
            rstr(r, &text, TGL_CHATS_MAX_TEXT * 4);
            reply = r32(r); date = r32(r); dirty = r8(r); hidden = r32(r);
            if (r->bad || pr >= np || reply > INT_MAX || date > INT_MAX || dirty > 1 || hidden > INT_MAX) {
                free(text);
                goto fail;
            }
            x->peer.type = (tgl_peer_type)t->peers[pmap[pr]].type; x->peer.id = t->peers[pmap[pr]].id;
            if (extra_find(t, x->peer) >= 0) {
                free(text);
                goto fail;
            }
            if (text && text[0])
                x->text = text;
            else
                free(text);
            x->reply_id = (int)reply; x->date = (int)date; x->dirty = (uint8_t)dirty; x->hidden_pin = (int)hidden;
            t->more.nx++;
        }
    }
    if (r->bad || r->pos != r->n)
        goto fail;
    if ((uint64_t)*maxlocal >= next_local)
        next_local = (uint64_t)*maxlocal + 1;
    t->next_local = next_local ? (int64_t)next_local : 1;
    rc = TGL_OK;
fail:
    free(pmap);
    return rc == TGL_OK ? TGL_OK : (rc == TGL_ERR_PROTO && r->bad ? TGL_ERR_PROTO : rc);
}

int tgl_chats_import(tgl_chats *s, const uint8_t *p, size_t n)
{
    const tgl_login_info *li;
    tgl_chats *t, old;
    rbuf r;
    int64_t maxlocal = 0;
    int rc, to;
    if (!s || !p)
        return TGL_ERR_ARG;
    if (s->np || s->nd || s->npd || s->nrc || s->dialogs_loaded || s->a_loaded || s->open.type != TGL_PEER_NONE)
        return TGL_ERR_ARG;                        /* only into an empty store */
    li = tgl_login_get(s->c);
    if (!li || li->state != TGL_LOGIN_READY || li->user_id <= 0)
        return TGL_ERR_ARG;
    if (n < 32 || n > TGL_CACHE_MAX_BYTES)
        return TGL_ERR_PROTO;
    t = tgl_chats_new(s->c);
    if (!t)
        return TGL_ERR_MEM;
    r.p = p; r.n = n; r.pos = 0; r.bad = 0;
    rc = snap_parse(t, &r, li->user_id, tgl_client_is_test(s->c), &maxlocal);
    if (rc != TGL_OK) {
        tgl_chats_free(t);
        return rc;
    }
    t->stale_dialogs = t->dialogs_loaded; t->dialogs_complete = 0; t->dialogs_fresh = 0; t->imported = 1;
    t->a_stale = t->a_loaded; t->a_complete = 0; t->a_fresh = 0;
    t->ct_dirty = 1;
    old = *s; to = s->timeout_ms;
    *s = *t;
    s->timeout_ms = to;
    s->more.rev = old.more.rev + 1;
    s->drev = old.drev + 1; s->mrev = old.mrev + 1; s->ctrev = old.ctrev + 1; s->crev = old.crev;
    /* The libraries stay hooked to this store: without this the import would cut them off, and freeing the old content would
     * wipe them. */
    s->stk = old.stk; s->gifs = old.gifs;
    memset(&old.stk, 0, sizeof old.stk); memset(&old.gifs, 0, sizeof old.gifs);
    *t = old;
    tgl_chats_free(t);
    return TGL_OK;
}

/* ------------------------------------------------------------------ disappearing media */

#define SEC_BLOB "secret.seen"
#define SEC_REC 21                            /* chan 8, hash 8, id 4, sent 1 */
#define SEC_CAP (14 + SEC_MAX * SEC_REC)
#define SEC_RETRY_MS 5000

/* What a disappearing or expired photo/document leaves in the store: kind, seconds, gone. Never the file's reference, name or
 * thumbnail: nothing here can be downloaded, cached, listed, forwarded or written to the snapshot. */
static void secret_strip(const tgl_value *md, msg_t *m)
{
    const char *n = vname(md);
    int photo = strcmp(n, "messageMediaPhoto") == 0, doc = strcmp(n, "messageMediaDocument") == 0, ttl, gone, kind;
    if (!photo && !doc)
        return;
    ttl = vget(md, "ttl_seconds") ? ival(vi(md, "ttl_seconds", 0)) : 0;
    if (vget(md, "ttl_seconds") && ttl <= 0)
        ttl = 1;
    gone = !is(vget(md, photo ? "photo" : "document"), photo ? "photo" : "document");
    kind = vflag(md, "round") ? TGL_MSG_ROUND_VIDEO : vflag(md, "voice") ? TGL_MSG_VOICE : vflag(md, "video") ? TGL_MSG_VIDEO : 0;
    if (doc && gone && !ttl && !kind)
        return;                                  /* an unknown document, not an expired one */
    if (!ttl && !gone)
        return;
    if (gone && doc)
        m->kind = (uint8_t)(kind ? kind : TGL_MSG_OTHER);
    m->ttl = ttl; m->expired = (uint8_t)gone;
    free(m->ph); m->ph = NULL;
    free(m->vc); m->vc = NULL;
    sfree(&m->media);
}

static void sec_save(tgl_chats *s)
{
    uint8_t b[SEC_CAP], *p = b;
    const tgl_login_info *li = tgl_login_get(s->c);
    size_t i;
    int k;
    if (!li || li->user_id <= 0)
        return;
    memcpy(p, "LGSV\1", 5); p += 5;
    for (k = 0; k < 8; k++) *p++ = (uint8_t)((uint64_t)li->user_id >> (8 * k));
    *p++ = (uint8_t)s->sec_n;
    for (i = 0; i < s->sec_n; i++) {
        const seen1_t *e = &s->sec[i];
        for (k = 0; k < 8; k++) *p++ = (uint8_t)((uint64_t)e->chan >> (8 * k));
        for (k = 0; k < 8; k++) *p++ = (uint8_t)((uint64_t)e->hash >> (8 * k));
        for (k = 0; k < 4; k++) *p++ = (uint8_t)((uint32_t)e->id >> (8 * k));
        *p++ = e->sent;
    }
    s->sec_unsaved = !tgl_client_blob_save(s->c, SEC_BLOB, b, (size_t)(p - b));      /* locked storage: tried again at the next sync */
}

static uint64_t sec_le(const uint8_t *p, int n)
{
    uint64_t v = 0;
    while (n--) v = (v << 8) | p[n];
    return v;
}

/* Lazy: the account must be known first. Another account's blob is ignored (and overwritten by the next save). */
static void sec_load(tgl_chats *s)
{
    uint8_t b[SEC_CAP];
    const tgl_login_info *li = tgl_login_get(s->c);
    size_t n = 0, i, cnt;
    int r;
    if (s->sec_loaded || !li || li->state != TGL_LOGIN_READY || li->user_id <= 0)
        return;
    r = tgl_client_blob_load(s->c, SEC_BLOB, b, sizeof b, &n);
    if (r < 0)
        return;                                  /* not readable now: asked again */
    s->sec_loaded = 1;
    if (r != 1 || n < 14 || memcmp(b, "LGSV\1", 5) != 0 || (int64_t)sec_le(b + 5, 8) != li->user_id)
        return;
    cnt = b[13];
    if (cnt > SEC_MAX || n != 14 + cnt * SEC_REC)
        return;
    for (i = 0; i < cnt; i++) {
        const uint8_t *p = b + 14 + i * SEC_REC;
        seen1_t *e = &s->sec[i];
        e->chan = (int64_t)sec_le(p, 8); e->hash = (int64_t)sec_le(p + 8, 8);
        e->id = (int)(sec_le(p + 16, 4) & 0x7fffffffu); e->sent = p[20] != 0;
    }
    s->sec_n = cnt;
}

static int sec_has(const tgl_chats *s, int64_t chan, int id)
{
    size_t i;
    sec_load((tgl_chats *)s);                   /* a cache of the stored ids: logically const */
    for (i = 0; i < s->sec_n; i++)
        if (s->sec[i].id == id && s->sec[i].chan == chan)
            return 1;
    return 0;
}

static int sec_pending(const tgl_chats *s)
{
    size_t i;
    sec_load((tgl_chats *)s);
    if (tgl_client_now_ms() < s->sec_retry_ms)
        return 0;
    for (i = 0; i < s->sec_n; i++)
        if (!s->sec[i].sent)
            return 1;
    return 0;
}

int tgl_chats_secret_shown(tgl_chats *s, tgl_peer p, int msg_id)
{
    seen1_t e;
    size_t i;
    int pi;
    if (!s || msg_id <= 0 || (pi = ht_find(s, p.type, p.id)) < 0)
        return TGL_ERR_ARG;
    memset(&e, 0, sizeof e);
    e.id = msg_id;
    if (p.type == TGL_PEER_CHANNEL) {
        e.chan = p.id;
        e.hash = s->peers[pi].hash;
    }
    if (sec_has(s, e.chan, e.id))
        return TGL_OK;
    if (s->sec_n == SEC_MAX) {                   /* the oldest one the server already knows about goes */
        for (i = 0; i + 1 < s->sec_n && !s->sec[i].sent; i++)
            ;
        if (!s->sec[i].sent)
            i = 0;
        memmove(&s->sec[i], &s->sec[i + 1], (s->sec_n - i - 1) * sizeof s->sec[0]);
        s->sec_n--;
    }
    s->sec[s->sec_n++] = e;
    s->sec_retry_ms = 0;
    sec_save(s);
    s->crev++;
    bump_d(s); bump_m(s);
    return TGL_OK;
}

void tgl_chats_secret_forget(tgl_chats *s)
{
    if (!s)
        return;
    tgl_client_blob_remove(s->c, SEC_BLOB);
    memset(s->sec, 0, sizeof s->sec);
    s->sec_n = 0; s->sec_unsaved = 0;
}

/* One request per box (all users and basic groups together, each channel alone). An answer of any kind other than "try later"
 * settles the entries; a network problem keeps them. */
static int sec_flush(tgl_chats *s)
{
    size_t i, j;
    if (s->sec_unsaved)
        sec_save(s);
    if (!sec_pending(s))
        return TGL_OK;
    for (i = 0; i < s->sec_n; i++) {
        int64_t chan = s->sec[i].chan, hash = s->sec[i].hash;
        tgl_value *idv, *q, *res = NULL;
        int rc;
        if (s->sec[i].sent)
            continue;
        idv = tgl_v_vector();
        if (!idv)
            return TGL_ERR_MEM;
        for (j = i; j < s->sec_n; j++)
            if (!s->sec[j].sent && s->sec[j].chan == chan && tgl_v_push(idv, tgl_v_int(s->sec[j].id)) != TGL_OK) {
                tgl_value_free(idv);
                return TGL_ERR_MEM;
            }
        if (chan)
            q = vobj(s, "channels.readMessageContents", "channel", vobj(s, "inputChannel", "channel_id", tgl_v_int(chan),
                     "access_hash", tgl_v_int(hash), END), "id", idv, END);
        else
            q = vobj(s, "messages.readMessageContents", "id", idv, END);
        rc = call(s, q, &res);
        if (rc == TGL_ERR_LOGGED_OUT)
            return rc;                           /* the store was cleared */
        if (rc != TGL_OK && (rc != TGL_ERR_RPC || (int64_t)time(NULL) < s->flood_until)) {
            s->sec_retry_ms = tgl_client_now_ms() + SEC_RETRY_MS;
            return rc == TGL_ERR_RPC ? TGL_OK : rc;
        }
        if (rc == TGL_OK && !chan && is(res, "messages.affectedMessages")) {
            int tracked;
            if (box_check(&s->common, vi(res, "pts", -1), vi(res, "pts_count", -1), &tracked) == PTS_GAP)
                dialogs_stale(s);
        }
        tgl_value_free(res);
        for (j = i; j < s->sec_n; j++)
            if (s->sec[j].chan == chan)
                s->sec[j].sent = 1;
        sec_save(s);
    }
    return TGL_OK;
}

/* The content of one message as the server has it now, turned into a loader reference. 0: nothing to show. */
static int sec_ref(tgl_chats *s, const tgl_value *md, int kind, tgl_media_ref *ref, tgl_secret_info *info)
{
    msg_t t;
    int ok = 0;
    memset(&t, 0, sizeof t);
    if (strcmp(vname(md), "messageMediaPhoto") == 0) {
        photo_t *p = parse_photo(vget(md, "photo"));
        tgl_photo_size sz[PH_MAX_SIZES];
        int k, pick;
        if (!p)
            return 0;
        for (k = 0; k < p->nsz; k++) {
            memcpy(sz[k].type, p->sz[k].type, 4);
            sz[k].w = p->sz[k].w; sz[k].h = p->sz[k].h; sz[k].bytes = p->sz[k].bytes;
        }
        pick = p->nsz ? tgl_photo_pick_size(sz, (size_t)p->nsz, TGL_MEDIA_MAX_PIXELS, TGL_MEDIA_MAX_PIXELS, TGL_MEDIA_MAX_PIXELS) : -1;
        if (pick >= 0) {
            ref->kind = TGL_MREF_PHOTO;
            ref->dc_id = p->dc;
            ref->id = p->id; ref->access_hash = p->hash;
            memcpy(ref->file_ref, p->ref, (size_t)p->nref); ref->file_ref_len = p->nref;
            memcpy(ref->thumb_type, p->sz[pick].type, 4);
            ref->size_hint = p->sz[pick].bytes;
            info->w = p->sz[pick].w; info->h = p->sz[pick].h;
            ok = 1;
        }
        free(p);
    } else {
        const tgl_value *doc = vget(md, "document"), *at = doc ? vget(doc, "attributes") : NULL, *aa = NULL, *va = NULL;
        size_t i, n = vcount(at, 64);
        voice_t *v = NULL;
        for (i = 0; i < n; i++) {
            if (strcmp(vname(at->items[i]), "documentAttributeAudio") == 0) aa = at->items[i];
            else if (strcmp(vname(at->items[i]), "documentAttributeVideo") == 0) va = at->items[i];
        }
        if (kind == TGL_MSG_VOICE) v = parse_voice(doc, aa);
        else if (kind == TGL_MSG_VIDEO || kind == TGL_MSG_ROUND_VIDEO) v = parse_video(doc, va);
        if (v) {
            const tgl_value *alt = kind == TGL_MSG_VOICE ? NULL : pick_alt(doc, vget(md, "alt_documents"), s->vdev, kind == TGL_MSG_ROUND_VIDEO);
            if (alt)
                set_alt(v, alt);
            ref->kind = kind == TGL_MSG_VOICE ? TGL_MREF_VOICE : TGL_MREF_VIDEO;
            ref->round = kind == TGL_MSG_ROUND_VIDEO;
            if (v->aid) {
                ref->dc_id = v->adc; ref->id = v->aid; ref->access_hash = v->ahash;
                memcpy(ref->file_ref, v->aref, (size_t)v->anref); ref->file_ref_len = v->anref;
                ref->size_hint = v->asize;
                info->w = v->aw; info->h = v->ah;
            } else {
                ref->dc_id = v->dc; ref->id = v->id; ref->access_hash = v->hash;
                memcpy(ref->file_ref, v->ref, (size_t)v->nref); ref->file_ref_len = v->nref;
                ref->size_hint = v->size;
                info->w = v->vw; info->h = v->vh;
            }
            info->duration = v->duration;
            ok = 1;
            free(v);
        }
    }
    return ok;
}

int tgl_chats_secret_fetch(tgl_chats *s, tgl_peer p, int msg_id, tgl_media_ref *ref, tgl_secret_info *info)
{
    msg_t *m, parsed;
    tgl_value *vec, *q, *res = NULL;
    const tgl_value *msgs;
    size_t i, n;
    int rc, pi, found = 0;
    if (ref) memset(ref, 0, sizeof *ref);
    if (info) memset(info, 0, sizeof *info);
    if (!s || !ref || !info || msg_id <= 0)
        return TGL_ERR_ARG;
    m = msg_lookup(s, p, msg_id);
    if (!m || m->out || (!m->ttl && !m->expired))
        return TGL_ERR_ARG;
    info->kind = m->kind; info->ttl = m->ttl;
    if (m->expired || sec_has(s, p.type == TGL_PEER_CHANNEL ? p.id : 0, msg_id)) {
        info->expired = 1;
        return TGL_ERR_ARG;
    }
    pi = ht_find(s, p.type, p.id);
    if (p.type == TGL_PEER_CHANNEL && (pi < 0 || !s->peers[pi].has_hash))
        return TGL_ERR_ARG;
    vec = tgl_v_vector();
    if (!vec || tgl_v_push(vec, vobj(s, "inputMessageID", "id", tgl_v_int(msg_id), END)) != TGL_OK) {
        tgl_value_free(vec);
        return TGL_ERR_MEM;
    }
    if (p.type == TGL_PEER_CHANNEL)
        q = vobj(s, "channels.getMessages", "channel", vobj(s, "inputChannel", "channel_id", tgl_v_int(p.id),
                 "access_hash", tgl_v_int(s->peers[pi].hash), END), "id", vec, END);
    else
        q = vobj(s, "messages.getMessages", "id", vec, END);
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    msgs = vget(res, "messages");
    n = vcount(msgs, 4);
    for (i = 0; i < n && !found; i++) {
        tgl_peer key;
        if (!msg_parse(s, msgs->items[i], &parsed, &key))
            continue;
        if (parsed.id == msg_id && peq(key, p)) {
            found = 1;
            if (parsed.ttl && !parsed.expired)
                found = sec_ref(s, vget(msgs->items[i], "media"), parsed.kind, ref, info) ? 2 : 1;
            else if (parsed.expired)
                apply_edit(s, key, &parsed);       /* consumes parsed */
            if (parsed.ttl && !parsed.expired)
                info->ttl = parsed.ttl;
            else
                info->expired = 1;
        }
        msg_free(&parsed);
    }
    tgl_value_free(res);
    if (found != 2) {
        if (!found)
            info->expired = 1;                   /* deleted; else expired, or nothing this client can show */
        memset(ref, 0, sizeof *ref);
        return TGL_ERR_ARG;
    }
    ref->secret = 1;
    ref->msg_peer_type = (int)p.type; ref->msg_peer_id = p.id; ref->msg_id = msg_id;
    return TGL_OK;
}

/* ---- internal door for tgl_book.c (see tgl_chats_int.h) ---- */

tgl_client *tgl_chats_x_client(const tgl_chats *s) { return s ? s->c : NULL; }

int tgl_chats_x_call(tgl_chats *s, tgl_value *q, tgl_value **out)
{
    int rc;
    *out = NULL;
    if (!s || !q) {
        tgl_value_free(q);
        return TGL_ERR_ARG;
    }
    rc = tgl_client_call(s->c, q, s->timeout_ms, out);
    tgl_value_free(q);
    if (rc == TGL_ERR_LOGGED_OUT)
        tgl_chats_clear(s);
    return rc;
}

int tgl_chats_x_call_ms(tgl_chats *s, tgl_value *q, int most_ms, tgl_value **out)
{
    int rc;
    *out = NULL;
    if (!s || !q) {
        tgl_value_free(q);
        return TGL_ERR_ARG;
    }
    rc = tgl_client_call(s->c, q, most_ms < s->timeout_ms ? most_ms : s->timeout_ms, out);
    tgl_value_free(q);
    if (rc == TGL_ERR_LOGGED_OUT)
        tgl_chats_clear(s);
    return rc;
}

tgl_react_state *tgl_chats_x_react_state(tgl_chats *s) { return &s->react; }
tgl_bots_state *tgl_chats_x_bots_state(tgl_chats *s) { return &s->bots; }

const tgl_markup *tgl_chats_x_markup(const tgl_chats *s, tgl_peer p, int id)
{
    const msg_t *m = msg_find(s, p, id);
    int pi, di;
    if (m)
        return m->mk;
    pi = ht_find(s, p.type, p.id);
    if (pi >= 0 && (di = dl_find(s, pi)) >= 0 && s->dl[di].has_last && s->dl[di].last.id == id)
        return s->dl[di].last.mk;
    return NULL;
}

const char *tgl_chats_x_username(const tgl_chats *s, int64_t user_id)
{
    int pi = s ? ht_find(s, TGL_PEER_USER, user_id) : -1;
    return pi >= 0 ? cs(s->peers[pi].uname) : "";
}

const tgl_react *tgl_chats_x_reactions(const tgl_chats *s, tgl_peer p, int id)
{
    const msg_t *m = msg_find(s, p, id);
    int pi, di;
    if (m)
        return m->rx;
    pi = ht_find(s, p.type, p.id);
    if (pi >= 0 && (di = dl_find(s, pi)) >= 0 && s->dl[di].has_last && s->dl[di].last.id == id)
        return s->dl[di].last.rx;
    return NULL;
}

static int set_rx(msg_t *m, int id, const tgl_react *rx, unsigned seq)
{
    tgl_react *d;
    if (m->id != id || tgl_react_equal(m->rx, rx))
        return 0;
    d = tgl_react_dup(rx);
    if (rx && !d)
        return 0;
    free(m->rx);
    m->rx = d;
    m->touch = seq;
    return 1;
}

/* Every copy the store holds of one message. rx may point into one of them: it is copied before anything is freed. */
void tgl_chats_x_set_reactions(tgl_chats *s, tgl_peer p, int id, const tgl_react *rx)
{
    int pi, di, ri;
    size_t i;
    tgl_react *mine;
    if (!s || id <= 0)
        return;
    mine = tgl_react_dup(rx);
    if (rx && !mine)
        return;
    s->seq++;
    if (peq(s->open, p))
        for (i = 0; i < s->hn; i++)
            if (set_rx(&s->h[i], id, mine, s->seq))
                bump_m(s);
    if ((ri = rc_find(s, p)) >= 0)
        for (i = 0; i < s->rc[ri].n; i++)
            if (set_rx(&s->rc[ri].m[i], id, mine, s->seq))
                s->crev++;
    pi = ht_find(s, p.type, p.id);
    if (pi >= 0 && (di = dl_find(s, pi)) >= 0 && s->dl[di].has_last && set_rx(&s->dl[di].last, id, mine, s->seq))
        s->crev++;
    free(mine);
}

tgl_poll_state *tgl_chats_x_poll_state(tgl_chats *s) { return &s->polls; }

int tgl_chats_x_can_poll(const tgl_chats *s, tgl_peer p)
{
    int pi = ht_find(s, p.type, p.id);
    return pi >= 0 && can_poll(s, &s->peers[pi]);
}

const tgl_poll *tgl_chats_x_poll(const tgl_chats *s, tgl_peer p, int id)
{
    const msg_t *m = msg_find(s, p, id);
    int pi, di;
    if (m)
        return m->pl;
    pi = ht_find(s, p.type, p.id);
    if (pi >= 0 && (di = dl_find(s, pi)) >= 0 && s->dl[di].has_last && s->dl[di].last.id == id)
        return s->dl[di].last.pl;
    return NULL;
}

static int set_poll(msg_t *m, int64_t id, tgl_poll *(*fn)(const tgl_poll *, void *), void *ctx, unsigned seq)
{
    tgl_poll *x;
    if (!m->pl || m->pl->id != id || !(x = fn(m->pl, ctx)))
        return 0;
    if (tgl_poll_equal(m->pl, x)) {
        free(x);
        return 0;
    }
    free(m->pl);
    m->pl = x;
    m->touch = seq;
    return 1;
}

void tgl_chats_x_map_polls(tgl_chats *s, int64_t poll_id, tgl_poll *(*fn)(const tgl_poll *old, void *ctx), void *ctx)
{
    size_t i, k;
    s->seq++;
    for (i = 0; i < s->hn; i++)
        if (set_poll(&s->h[i], poll_id, fn, ctx, s->seq))
            bump_m(s);
    for (k = 0; k < s->nrc; k++)
        for (i = 0; i < s->rc[k].n; i++)
            if (set_poll(&s->rc[k].m[i], poll_id, fn, ctx, s->seq))
                s->crev++;
    for (i = 0; i < s->nd; i++)
        if (s->dl[i].has_last && set_poll(&s->dl[i].last, poll_id, fn, ctx, s->seq))
            s->crev++;
}

tgl_value *tgl_chats_x_input_peer(const tgl_chats *s, tgl_peer p) { return s ? input_peer(s, p) : NULL; }
tgl_value *tgl_chats_x_input_channel(const tgl_chats *s, tgl_peer p) { return s && p.type == TGL_PEER_CHANNEL ? input_channel(s, p) : NULL; }
tgl_seen_limits *tgl_chats_x_seen_limits(tgl_chats *s) { return s ? &s->seen_cfg : NULL; }

void tgl_chats_x_merge_users(tgl_chats *s, const tgl_value *users)
{
    if (s)
        reg_peers(s, users, NULL);
}

/* Why this exists: the login only learns the own name from users.getUsers(self); the store would learn the own profile
 * picture only if some dialog or message happened to mention the own account. Asking for it explicitly makes the picture
 * (and the "self" flag) known right after every connect. Uses the door without the flood timer: a failure here must never
 * freeze chat sync. */
int tgl_chats_load_self(tgl_chats *s)
{
    tgl_value *vec, *res = NULL;
    int rc;
    if (!s)
        return TGL_ERR_ARG;
    vec = tgl_v_vector();
    if (!vec || tgl_v_push(vec, vobj(s, "inputUserSelf", END)) != TGL_OK) {
        tgl_value_free(vec);
        return TGL_ERR_MEM;
    }
    rc = tgl_chats_x_call(s, vobj(s, "users.getUsers", "id", vec, END), &res);
    if (rc != TGL_OK)
        return rc;
    if (!res || res->kind != TGL_V_VECTOR) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, res, NULL);
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_x_is_contact(const tgl_chats *s, int64_t user_id)
{
    int pi = s && user_id > 0 ? ht_find(s, TGL_PEER_USER, user_id) : -1;
    return pi >= 0 && s->peers[pi].contact;
}

void tgl_chats_x_set_contact(tgl_chats *s, int64_t user_id, int on)
{
    int pi = s && user_id > 0 ? ht_find(s, TGL_PEER_USER, user_id) : -1;
    if (pi < 0 || (int)s->peers[pi].contact == (on ? 1 : 0))
        return;
    s->peers[pi].contact = on ? 1 : 0;
    if (!on)
        s->peers[pi].mutual = 0;
    contact_changed(s);
    s->crev++;
}

/* ---- call log (messages.search with the phone-call filter over all chats) ---- */

#define CALL_PAGE 40
#define CALL_MAX 400

int tgl_chats_calls_load(tgl_chats *s, int more)
{
    tgl_value *res = NULL, *q, *flt, *empty;
    size_t raw, i;
    int rc, off = 0;
    if (!s)
        return TGL_ERR_ARG;
    if (more) {
        if (s->cl_complete || s->cln >= CALL_MAX)
            return TGL_OK;
        off = s->cln ? s->cl[s->cln - 1].msg_id : 0;
    }
    flt = vobj(s, "inputMessagesFilterPhoneCalls", END);
    empty = vobj(s, "inputPeerEmpty", END);
    if (!flt || !empty) {
        tgl_value_free(flt); tgl_value_free(empty);
        return TGL_ERR_MEM;
    }
    q = vobj(s, "messages.search", "peer", empty, "q", tgl_v_str(""), "filter", flt, "min_date", tgl_v_int(0), "max_date", tgl_v_int(0),
             "offset_id", tgl_v_int(off), "add_offset", tgl_v_int(0), "limit", tgl_v_int(CALL_PAGE), "max_id", tgl_v_int(0),
             "min_id", tgl_v_int(0), "hash", tgl_v_int(0), END);
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!is(res, "messages.messages") && !is(res, "messages.messagesSlice") && !is(res, "messages.channelMessages")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    {
        const tgl_value *vec = vget(res, "messages");
        raw = vcount(vec, MAX_ITEMS);
        if (!more)
            s->cln = 0;
        for (i = 0; i < raw; i++) {                   /* the server answers newest first */
            msg_t m;
            tgl_peer key;
            calllog_t *e;
            char reason;
            if (!msg_parse(s, vec->items[i], &m, &key))
                continue;
            if (m.service != TGL_SVC_CALL || key.type != TGL_PEER_USER) {
                msg_free(&m);
                continue;
            }
            if (s->cln >= s->clcap) {
                size_t nc = s->clcap ? s->clcap * 2 : 64;
                calllog_t *nl = (calllog_t *)realloc(s->cl, nc * sizeof *nl);
                if (!nl) {
                    msg_free(&m);
                    break;
                }
                s->cl = nl; s->clcap = nc;
            }
            e = &s->cl[s->cln++];
            memset(e, 0, sizeof *e);
            e->msg_id = m.id; e->date = m.date; e->out = m.out; e->user_id = key.id;
            reason = m.sarg && m.sarg[0] ? m.sarg[0] : '-';
            e->duration = m.sarg && m.sarg[0] ? atoi(m.sarg + 1) : 0;
            e->missed = !m.out && (reason == 'm' || reason == 'b');
            msg_free(&m);
        }
    }
    s->cl_loaded = 1;
    s->cl_complete = is(res, "messages.messages") || raw < CALL_PAGE / 2;
    tgl_value_free(res);
    return TGL_OK;
}

size_t tgl_chats_calls_count(const tgl_chats *s) { return s ? s->cln : 0; }
int tgl_chats_calls_loaded(const tgl_chats *s) { return s && s->cl_loaded; }
int tgl_chats_calls_complete(const tgl_chats *s) { return s && s->cl_complete; }

int tgl_chats_call_at(const tgl_chats *s, size_t i, tgl_call_view *out)
{
    const calllog_t *e;
    if (!s || !out || i >= s->cln)
        return TGL_ERR_ARG;
    e = &s->cl[i];
    out->msg_id = e->msg_id; out->date = e->date; out->duration = e->duration; out->user_id = e->user_id;
    out->outgoing = e->out; out->missed = e->missed;
    return TGL_OK;
}

int tgl_chats_calls_delete(tgl_chats *s, const int *ids, size_t n)
{
    tgl_value *vec, *q, *res = NULL;
    size_t i, j;
    int rc;
    if (!s || !ids || n == 0 || n > 100)
        return TGL_ERR_ARG;
    vec = tgl_v_vector();
    if (!vec)
        return TGL_ERR_MEM;
    for (i = 0; i < n; i++)
        if (tgl_v_push(vec, tgl_v_int(ids[i])) != TGL_OK) {
            tgl_value_free(vec);
            return TGL_ERR_MEM;
        }
    q = vobj(s, "messages.deleteMessages", "id", vec, END);       /* for us only: the other side keeps its own entry */
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    tgl_value_free(res);
    for (i = j = 0; i < s->cln; i++) {
        size_t k2;
        int gone = 0;
        for (k2 = 0; k2 < n; k2++)
            if (ids[k2] == s->cl[i].msg_id)
                gone = 1;
        if (!gone)
            s->cl[j++] = s->cl[i];
    }
    s->cln = j;
    return TGL_OK;
}

/* ------------------------------------------------------------------ shared media */

#define SH_PAGE 40
#define SH_TEXT_MAX 1024                    /* bytes of a caption or text kept per entry */

static const char *const sh_filters[TGL_SHARED_CATS] = {
    "inputMessagesFilterPhotoVideo", "inputMessagesFilterDocument", "inputMessagesFilterRoundVoice",
    "inputMessagesFilterMusic", "inputMessagesFilterUrl"
};

static void sh_free(sh_t *e)
{
    msg_free(&e->m);
    sfree(&e->name); sfree(&e->info);
}

static void sh_remove(shlist_t *l, size_t at)
{
    sh_free(&l->e[at]);
    memmove(&l->e[at], &l->e[at + 1], (l->n - at - 1) * sizeof *l->e);
    l->n--;
}

static void sh_reset(tgl_chats *s)
{
    size_t c, i;
    for (c = 0; c < TGL_SHARED_CATS; c++) {
        shlist_t *l = &s->sh.l[c];
        for (i = 0; i < l->n; i++)
            sh_free(&l->e[i]);
        free(l->e);
        memset(l, 0, sizeof *l);
        l->total = -1;
    }
    memset(&s->sh.key, 0, sizeof s->sh.key);
    s->sh.rev++;
}

/* Position of id in a list sorted newest first. */
static size_t sh_pos(const shlist_t *l, int id, int *found)
{
    size_t lo = 0, hi = l->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (l->e[mid].m.id > id) lo = mid + 1; else hi = mid;
    }
    *found = lo < l->n && l->e[lo].m.id == id;
    return lo;
}

static sh_t *sh_find(const tgl_chats *s, int cat, int id)
{
    int found;
    size_t at = sh_pos(&s->sh.l[cat], id, &found);
    return found ? &s->sh.l[cat].e[at] : NULL;
}

/* Takes e. A full list keeps the newest entries and is complete: nothing older is asked any more. */
static void sh_insert(shlist_t *l, sh_t *e)
{
    int found;
    size_t at = sh_pos(l, e->m.id, &found);
    if (found) {
        sh_free(&l->e[at]);
        l->e[at] = *e;
        return;
    }
    if (l->n >= TGL_SHARED_MAX) {
        l->complete = 1;
        if (at >= l->n) {
            sh_free(e);
            return;
        }
        sh_free(&l->e[--l->n]);
    }
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 16;
        sh_t *ne = (sh_t *)realloc(l->e, nc * sizeof *ne);
        if (!ne) {
            sh_free(e);
            return;
        }
        l->e = ne; l->cap = nc;
    }
    memmove(&l->e[at + 1], &l->e[at], (l->n - at) * sizeof *l->e);
    l->e[at] = *e;
    l->n++;
}

static char *sh_str(const tgl_value *v, size_t cap)
{
    return v && v->kind == TGL_V_BYTES && v->nbytes ? dupn(v->bytes, v->nbytes < cap ? v->nbytes : cap) : NULL;
}

/* Byte offset in UTF-8 text `t` of the UTF-16 offset `units` (entity offsets count UTF-16 units); the end when it is past it. */
static size_t utf16_at(const uint8_t *t, size_t n, int64_t units)
{
    size_t i = 0;
    while (i < n && units > 0) {
        size_t k = t[i] < 0xc0 ? 1 : t[i] < 0xe0 ? 2 : t[i] < 0xf0 ? 3 : 4;
        units -= k == 4 ? 2 : 1;
        i += k;
    }
    return i < n ? i : n;
}

/* The address of a message with a link: the web page preview's, else the first link entity. NULL: none. */
static char *sh_url(const tgl_value *v, const tgl_value *page)
{
    const tgl_value *ents = vget(v, "entities"), *t = vget(v, "message");
    size_t i, n = vcount(ents, 64);
    char *u = page ? sh_str(vget(page, "url"), 1000) : NULL;
    for (i = 0; !u && i < n; i++) {
        const tgl_value *e = ents->items[i];
        if (is(e, "messageEntityTextUrl")) {
            u = sh_str(vget(e, "url"), 1000);
        } else if (is(e, "messageEntityUrl") && t && t->kind == TGL_V_BYTES) {
            int64_t off = vi(e, "offset", -1), len = vi(e, "length", 0);
            size_t a, b;
            if (off < 0 || len <= 0 || off > MAX_TEXT_BYTES || len > 1000)
                continue;
            a = utf16_at(t->bytes, t->nbytes, off);
            b = utf16_at(t->bytes, t->nbytes, off + len);
            if (b > a)
                u = dupn(t->bytes + a, b - a < 1000 ? b - a : 1000);
        }
    }
    return u;
}

/* Raw Message -> an entry of list `cat` of chat `want`. 0: it does not belong there (another chat, another kind, self-destructing). */
static int sh_parse(tgl_chats *s, const tgl_value *v, tgl_peer want, int cat, sh_t *e)
{
    const tgl_value *md = vget(v, "media"), *doc, *at, *page = NULL, *title = NULL, *perf = NULL, *file = NULL;
    tgl_peer key;
    int ok = 0, dur = 0;
    size_t i, n;
    memset(e, 0, sizeof *e);
    if (!is(v, "message") || (md && vget(md, "ttl_seconds")) || !msg_parse(s, v, &e->m, &key))
        return 0;
    doc = is(md, "messageMediaDocument") ? vget(md, "document") : NULL;
    if (!is(doc, "document"))
        doc = NULL;
    switch (cat) {
    case TGL_SHARED_MEDIA: ok = (e->m.kind == TGL_MSG_PHOTO && e->m.ph) || (e->m.kind == TGL_MSG_VIDEO && e->m.vc); break;
    case TGL_SHARED_FILES: ok = doc && e->m.kind != TGL_MSG_STICKER && e->m.kind != TGL_MSG_VOICE && e->m.kind != TGL_MSG_ROUND_VIDEO; break;
    case TGL_SHARED_VOICE: ok = (e->m.kind == TGL_MSG_VOICE || e->m.kind == TGL_MSG_ROUND_VIDEO) && e->m.vc; break;
    case TGL_SHARED_MUSIC: ok = doc && e->m.kind == TGL_MSG_AUDIO; break;
    default: break;
    }
    at = doc ? vget(doc, "attributes") : NULL;
    n = vcount(at, 64);
    for (i = 0; i < n; i++) {
        const tgl_value *a = at->items[i];
        if (is(a, "documentAttributeFilename")) {
            file = vget(a, "file_name");
        } else if (is(a, "documentAttributeAudio")) {
            title = vget(a, "title"); perf = vget(a, "performer"); dur = ival(vi(a, "duration", 0));
        } else if (is(a, "documentAttributeVideo") && !dur) {
            const tgl_value *d = vget(a, "duration");
            dur = d && d->kind == TGL_V_DOUBLE ? (d->d > 0 && d->d < 1e7 ? (int)(d->d + 0.5) : 0) : ival(vi(a, "duration", 0));
        }
    }
    e->duration = dur > 0 ? dur : 0;
    e->size = doc ? vi(doc, "size", 0) : 0;
    if (e->size < 0)
        e->size = 0;
    if (e->m.ttl || e->m.expired)                   /* disappearing media is never listed */
        ok = 0;
    if (cat == TGL_SHARED_LINKS) {
        if (is(md, "messageMediaWebPage") && is(vget(md, "webpage"), "webPage"))
            page = vget(md, "webpage");
        e->info = sh_url(v, page);
        if (page && !(e->name = sh_str(vget(page, "title"), 300)))
            e->name = sh_str(vget(page, "site_name"), 300);
        ok = e->info != NULL;
    } else if (cat == TGL_SHARED_MUSIC) {
        e->name = sh_str(title && title->kind == TGL_V_BYTES && title->nbytes ? title : file, 300);
        e->info = sh_str(perf, 300);
    } else if (cat == TGL_SHARED_FILES) {
        e->name = sh_str(file, 512);
    }
    if (!ok || !peq(key, want)) {
        sh_free(e);
        return 0;
    }
    if (e->m.text && strlen(e->m.text) > SH_TEXT_MAX) {
        char *t = (char *)malloc(SH_TEXT_MAX);
        if (t)
            tgl_client_copy_utf8(t, SH_TEXT_MAX, (const uint8_t *)e->m.text, strlen(e->m.text));
        free(e->m.text);
        e->m.text = t;
    }
    return 1;
}

/* A new or edited message of the open lists, when that is cheap: no request. An edit only changes entries already there. */
static void sh_live(tgl_chats *s, const tgl_value *v, int is_new)
{
    tgl_peer pp;
    int c, id;
    if (s->sh.key.type == TGL_PEER_NONE || !peer_of(vget(v, "peer_id"), &pp))
        return;
    if (pp.type != s->sh.key.type || (pp.type != TGL_PEER_USER && pp.id != s->sh.key.id))
        return;                                  /* (users: sh_parse checks the chat, an incoming legacy form names us) */
    id = ival(vi(v, "id", 0));
    for (c = 0; c < TGL_SHARED_CATS; c++) {
        shlist_t *l = &s->sh.l[c];
        int had, found;
        size_t at = sh_pos(l, id, &had);
        sh_t e;
        found = sh_parse(s, v, s->sh.key, c, &e);
        if (!found) {
            if (had && !is_new) {                /* edited into something else */
                sh_remove(l, at);
                if (l->total > 0) l->total--;
                s->sh.rev++;
            }
            continue;
        }
        if (!had && !is_new) {
            sh_free(&e);
            continue;
        }
        e.m.touch = s->seq;
        if (!had && l->total >= 0)
            l->total++;
        if (l->loaded)
            sh_insert(l, &e);
        else
            sh_free(&e);
        s->sh.rev++;
    }
}

static void sh_deleted(tgl_chats *s, tgl_peer box, int id)
{
    int c;
    if (s->sh.key.type == TGL_PEER_NONE)
        return;
    if (box.type == TGL_PEER_CHANNEL ? !peq(s->sh.key, box) : s->sh.key.type == TGL_PEER_CHANNEL)
        return;
    for (c = 0; c < TGL_SHARED_CATS; c++) {
        shlist_t *l = &s->sh.l[c];
        int found;
        size_t at = sh_pos(l, id, &found);
        if (!found)
            continue;
        sh_remove(l, at);
        if (l->total > 0)
            l->total--;
        s->sh.rev++;
    }
}

/* Makes p the peer of the lists (dropping another's). */
static int sh_select(tgl_chats *s, tgl_peer p)
{
    tgl_value *ip;
    int pi;
    if (p.type == TGL_PEER_NONE || p.type > TGL_PEER_CHANNEL || p.id <= 0)
        return TGL_ERR_ARG;
    pi = ht_find(s, p.type, p.id);
    if (pi < 0 && !(p.type == TGL_PEER_USER && p.id == self_id(s)))
        return TGL_ERR_ARG;
    ip = input_peer(s, p);
    if (!ip)
        return TGL_ERR_ARG;
    tgl_value_free(ip);
    if (!peq(s->sh.key, p)) {
        sh_reset(s);
        s->sh.key = p;
    }
    return TGL_OK;
}

void tgl_chats_shared_close(tgl_chats *s, tgl_peer p)
{
    if (s && peq(s->sh.key, p))
        sh_reset(s);
}

int tgl_chats_shared_counters(tgl_chats *s, tgl_peer p)
{
    tgl_value *q, *vec, *res = NULL;
    size_t i, n;
    int c, rc;
    if (!s || (rc = sh_select(s, p)) != TGL_OK)
        return TGL_ERR_ARG;
    vec = tgl_v_vector();
    if (!vec)
        return TGL_ERR_MEM;
    for (c = 0; c < TGL_SHARED_CATS; c++)
        if (tgl_v_push(vec, vobj(s, sh_filters[c], END)) != TGL_OK) {
            tgl_value_free(vec);
            return TGL_ERR_MEM;
        }
    q = vobj(s, "messages.getSearchCounters", "peer", input_peer(s, p), "filters", vec, END);
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!res || res->kind != TGL_V_VECTOR) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    n = vcount(res, 32);
    for (i = 0; i < n && peq(s->sh.key, p); i++) {
        const tgl_value *r = res->items[i];
        const char *f = vname(vget(r, "filter"));
        int total = ival(vi(r, "count", -1));
        for (c = 0; c < TGL_SHARED_CATS; c++)
            if (strcmp(f, sh_filters[c]) == 0 && total >= 0)
                s->sh.l[c].total = total;
    }
    s->sh.rev++;
    tgl_value_free(res);
    return TGL_OK;
}

int tgl_chats_shared_load(tgl_chats *s, tgl_peer p, int cat, int more)
{
    tgl_value *q, *res = NULL;
    const tgl_value *vec;
    shlist_t *l;
    size_t i, n;
    unsigned S;
    int rc, offset, low = INT_MAX;
    if (!s || cat < 0 || cat >= TGL_SHARED_CATS || sh_select(s, p) != TGL_OK)
        return TGL_ERR_ARG;
    l = &s->sh.l[cat];
    if (more && l->loaded && l->complete)
        return TGL_OK;
    offset = more && l->loaded ? l->offset_id : 0;
    q = vobj(s, "messages.search", "peer", input_peer(s, p), "q", tgl_v_str(""), "filter", vobj(s, sh_filters[cat], END),
             "min_date", tgl_v_int(0), "max_date", tgl_v_int(0), "offset_id", tgl_v_int(offset), "add_offset", tgl_v_int(0),
             "limit", tgl_v_int(SH_PAGE), "max_id", tgl_v_int(0), "min_id", tgl_v_int(0), "hash", tgl_v_int(0), END);
    S = s->seq;
    rc = call(s, q, &res);
    if (rc != TGL_OK)
        return rc;
    if (!is(res, "messages.messages") && !is(res, "messages.messagesSlice") && !is(res, "messages.channelMessages")) {
        tgl_value_free(res);
        return TGL_ERR_PROTO;
    }
    if (!peq(s->sh.key, p)) {
        tgl_value_free(res);
        return TGL_OK;
    }
    reg_peers(s, vget(res, "users"), vget(res, "chats"));
    if (!offset) {                               /* a first page replaces the list; what updates added meanwhile stays */
        for (i = l->n; i > 0; i--)
            if (l->e[i - 1].m.touch <= S)
                sh_remove(l, i - 1);
        l->complete = 0;
    }
    vec = vget(res, "messages");
    n = vcount(vec, MAX_ITEMS);
    for (i = 0; i < n; i++) {
        int id = ival(vi(vec->items[i], "id", 0));
        sh_t e;
        if (id > 0 && id < low)
            low = id;
        if (!sh_parse(s, vec->items[i], p, cat, &e))
            continue;
        if (tomb_has(s, p, e.m.id, S)) {
            sh_free(&e);
            continue;
        }
        sh_insert(l, &e);
    }
    l->loaded = 1;
    if (is(res, "messages.messages")) {
        l->complete = 1;
        if (!offset)
            l->total = (int)l->n;
    } else {
        int total = ival(vi(res, "count", -1));
        if (total >= 0 && !vflag(res, "inexact"))
            l->total = total;
        if (!offset && total >= 0 && (size_t)total <= n)
            l->complete = 1;
    }
    if (n == 0 || low == INT_MAX || (offset && low >= offset)) {
        l->complete = 1;                         /* the server has nothing older (or does not move on) */
        if (l->total > (int)l->n)
            l->total = (int)l->n;
    } else {
        l->offset_id = low;
    }
    if (l->n >= TGL_SHARED_MAX)
        l->complete = 1;
    s->sh.rev++;
    tgl_value_free(res);
    return TGL_OK;
}

unsigned tgl_chats_shared_rev(const tgl_chats *s) { return s ? s->sh.rev : 0; }

int tgl_chats_shared_state(const tgl_chats *s, tgl_peer p, int cat, tgl_shared_state *out)
{
    const shlist_t *l;
    if (out) {
        memset(out, 0, sizeof *out);
        out->total = -1;
    }
    if (!s || !out || cat < 0 || cat >= TGL_SHARED_CATS || p.type == TGL_PEER_NONE || !peq(s->sh.key, p))
        return 0;
    l = &s->sh.l[cat];
    out->total = l->total;
    out->loaded = l->loaded;
    out->complete = l->complete;
    out->count = l->n;
    return 1;
}

int tgl_chats_shared_at(const tgl_chats *s, tgl_peer p, int cat, size_t i, tgl_shared_item *out)
{
    const sh_t *e;
    if (!s || !out || cat < 0 || cat >= TGL_SHARED_CATS || !peq(s->sh.key, p) || i >= s->sh.l[cat].n)
        return 0;
    e = &s->sh.l[cat].e[i];
    out->index = TGL_SHARED_BASE + (size_t)cat * TGL_SHARED_MAX + i;
    out->size = e->size;
    out->duration = e->duration;
    out->name = cs(e->name);
    out->info = cs(e->info);
    return 1;
}

int tgl_chats_shared_index(const tgl_chats *s, tgl_peer p, int msg_id, size_t *index)
{
    int c;
    if (!s || !index || p.type == TGL_PEER_NONE || !peq(s->sh.key, p))
        return 0;
    for (c = 0; c < TGL_SHARED_CATS; c++) {
        const sh_t *e = sh_find(s, c, msg_id);
        if (e) {
            *index = TGL_SHARED_BASE + (size_t)c * TGL_SHARED_MAX + (size_t)(e - s->sh.l[c].e);
            return 1;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ door for tgl_groups.c (tgl_chats_int.h) */

int tgl_chats_x_group(const tgl_chats *s, tgl_peer p, tgl_x_group *o)
{
    int pi;
    const peer_t *r;
    if (!s || !o || (p.type != TGL_PEER_GROUP && p.type != TGL_PEER_CHANNEL) || (pi = ht_find(s, p.type, p.id)) < 0 || !s->peers[pi].known)
        return 0;
    r = &s->peers[pi];
    memset(o, 0, sizeof *o);
    o->title = cs(r->title);
    o->username = cs(r->uname);
    o->invite = cs(r->invite);
    o->creator = r->creator; o->admin = r->admin; o->broadcast = p.type == TGL_PEER_CHANNEL && r->broadcast;
    o->megagroup = p.type == TGL_PEER_CHANNEL && (r->mega || !r->broadcast);
    o->left = r->left; o->forbidden = r->forbidden || r->view_banned; o->deactivated = r->hidden;
    o->adm = r->adm; o->def_no_info = r->def_no_info; o->def_no_invite = r->def_no_invite;
    o->migrated = r->migrated;
    return 1;
}

const char *tgl_chats_x_title(const tgl_chats *s, tgl_peer p)
{
    int pi = s ? ht_find(s, p.type, p.id) : -1;
    return pi >= 0 ? cs(s->peers[pi].title) : "";
}

tgl_value *tgl_chats_x_input_user(const tgl_chats *s, int64_t id) { return input_user(s, id); }
int64_t tgl_chats_x_self(const tgl_chats *s) { return self_id(s); }

void tgl_chats_x_merge(tgl_chats *s, const tgl_value *users, const tgl_value *chats) { reg_peers(s, users, chats); bump_d(s); }

void tgl_chats_x_merge_chat(tgl_chats *s, const tgl_value *chat) { reg_chat(s, chat); bump_d(s); }

void tgl_chats_x_apply(tgl_chats *s, const tgl_value *updates)
{
    if (updates) {
        apply_updates(s, updates, 0);
        bump_d(s);
    }
}

void tgl_chats_x_reload(tgl_chats *s, tgl_peer p)
{
    if (s->dialogs_loaded)
        s->stale_dialogs = 1;
    dialogs_stale(s);
    if (peq(p, s->open) && s->hist_loaded)
        mark_hist_stale(s);
}

void tgl_chats_x_forget_dialog(tgl_chats *s, tgl_peer p, int left)
{
    int pi = ht_find(s, p.type, p.id), di;
    if (pi < 0)
        return;
    if (left)
        s->peers[pi].left = 1;
    if ((di = dl_find(s, pi)) >= 0)
        dl_remove(s, (size_t)di);
    nq_purge(s, p.type, p.id, INT_MAX, 0);
    bump_d(s);
}

void tgl_chats_x_set_profile(tgl_chats *s, tgl_peer p, const char *about, const char *invite)
{
    int pi = ht_find(s, p.type, p.id);
    peer_t *r;
    if (pi < 0)
        return;
    r = &s->peers[pi];
    if (about) { sfree(&r->about); r->about = xdup(about); }
    if (invite) { sfree(&r->invite); r->invite = xdup(invite); }
    bump_d(s);
}

void tgl_chats_x_preview_photo(tgl_chats *s, tgl_peer key, const tgl_value *photo)
{
    pp_select(s, key);
    free(s->pp.ph);
    s->pp.ph = NULL; s->pp.n = s->pp.cap = 0;
    pp_add(s, photo);
    s->pp.total = s->pp.raw = (int)s->pp.n;
}

void tgl_chats_x_add_mentions(tgl_chats *s, tgl_peer p, int delta, int msg_id)
{
    int pi = ht_find(s, p.type, p.id), di;
    msg_t *m = msg_id > 0 ? msg_lookup(s, p, msg_id) : NULL;
    if (m)
        m->media_unread = 0;
    if (pi < 0 || (di = dl_find(s, pi)) < 0)
        return;
    s->dl[di].mentions = delta < -s->dl[di].mentions ? 0 : s->dl[di].mentions + delta;
    bump_d(s);
}
#include "tgl_chats_more.inc"
#include "tgl_chats_search.inc"
#include "tgl_chats_reactn.inc"
#include "tgl_chats_thread.inc"
#include "tgl_chats_e2e.inc"
