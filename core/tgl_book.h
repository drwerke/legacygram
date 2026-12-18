/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Address book sync: matches the phone's contacts with Telegram (contacts.importContacts) and can undo it.
 *
 * PRIVACY CONTRACT
 *  - Nothing leaves the device unless the app calls tgl_book_step() after tgl_book_prepare() (or the delete calls). Creating
 *    the object, importing its saved state, or preparing a sync never touches the network.
 *  - Phone numbers and names are never logged here. They live in memory only while a sync is prepared and are wiped after.
 *  - What WE uploaded is remembered (phone digits, a hash of the name sent, matched user id, "was already a contact") in a
 *    small state that is only ever exported sealed (AES-256-GCM, tgl_cache.h key). Names themselves are not stored.
 *  - tgl_book_delete_begin() removes from Telegram what this client uploaded.
 *
 * THREADING: like tgl_chats: every function from the one client thread. [net] functions block like tgl_client_call.
 * tgl_book_step() does ONE batch (at most TGL_BOOK_BATCH numbers), so the client thread can serve other commands between
 * steps. The book needs its tgl_chats store (users and the contact list are merged there) and must be freed before it.
 *
 * CALLING ORDER (sync)
 *   b = tgl_book_new(chats); tgl_book_import_sealed(b, key, saved)   (if a saved state exists; before anything else)
 *   tgl_book_prepare(b, entries, n, &info)      no network; the app shows info (to_send...) and may ask for consent
 *   loop: tgl_book_step(b); tgl_book_get_progress(b, &p); save when tgl_book_rev() changed;
 *         stop on p.status == IDLE (p.done), ERROR (show p.error; step() again retries), WAITING (p.resume_at: do not call
 *         step() before it; calling earlier is harmless and sends nothing)
 *   After the last batch the contact list is reloaded through tgl_chats_load_contacts, so tgl_chats_contacts_rev() changes.
 * Save the state (tgl_book_export_sealed) after EVERY step that changed tgl_book_rev(): progress is only as durable as that.
 * Losing the connection mid-batch is safe: the same batch is simply sent again (importContacts is idempotent).
 * After a restart call tgl_book_prepare again with the current address book: only what was not yet accepted is sent.
 * One imperfection: if the answer of a batch is lost AND the app restarts before it retries, people matched by that batch
 * look like "already contacts" and are kept by a later delete (the safe direction: never removes too much).
 *
 * WHAT A SYNC DOES NOT DO
 *  - Entries that disappeared from the address book are NOT deleted from Telegram.
 *  - importContacts overwrites the name under which an EXISTING Telegram contact is saved with the address book name.
 *  - A number that was not on Telegram when uploaded is not sent again later when it registers (same name hash): it only
 *    becomes a match if the name changes or after tgl_book_forget_unmatched().
 *  - No country code is guessed: "+39 333..." is sent with its '+', a local "0333..." as it is, and Telegram matches only what
 *    it can resolve. Two spellings with the same digits count as one number.
 *
 * DELETE ("remove uploaded contacts")
 *   tgl_book_delete_begin(b, reset_saved) then tgl_book_step() until IDLE, like a sync. Resumable: the state records that a
 *   delete is pending (progress.delete_pending), also across restarts; entries leave the state only as Telegram confirms
 *   contacts.deleteByPhones for them. People who were ALREADY contacts before the sync are never deleted (their entries are
 *   just forgotten). reset_saved additionally calls contacts.resetSaved: it clears ALL numbers saved on the account that are
 *   not Telegram users, including ones uploaded by OTHER devices or apps. The UI must say so before it passes 1.
 *   Without reset_saved, uploaded numbers that were not on Telegram are only forgotten here, not removed from the server.
 *   Contacts added by this client after the sync (tgl_chats_add_contact) are not tracked and not removed.
 */
#ifndef TGL_BOOK_H
#define TGL_BOOK_H
#include "tgl_chats.h"

#define TGL_BOOK_BATCH          100      /* numbers per request */
#define TGL_BOOK_MAX_ENTRIES    5000     /* distinct numbers taken from one address book; the rest is reported as over_cap */
#define TGL_BOOK_MAX_STATE      10000    /* hard bound of the saved state (also what import accepts) */
#define TGL_BOOK_MAX_RETRIES    2        /* per number, when the server answers retry_contacts */
#define TGL_BOOK_RETRY_DELAY    30       /* seconds before the retry */
#define TGL_BOOK_MAX_BLOB       (1 << 20)

typedef struct tgl_book tgl_book;

typedef struct { const char *phone, *first, *last; } tgl_book_contact;     /* UTF-8; first/last may be NULL or empty */

typedef enum { TGL_BOOK_IDLE = 0, TGL_BOOK_RUNNING, TGL_BOOK_WAITING, TGL_BOOK_ERROR } tgl_book_status;

typedef struct {
    size_t input;          /* entries given */
    size_t invalid;        /* dropped: fewer than 5 or more than 15 digits, letters in the number */
    size_t duplicates;     /* dropped: same digits as an earlier entry */
    size_t over_cap;       /* dropped: more than TGL_BOOK_MAX_ENTRIES distinct numbers (or the state would overflow) */
    size_t total;          /* numbers kept */
    size_t unchanged;      /* kept, already uploaded with the same name: not sent again */
    size_t to_send;        /* new or renamed: what the run will upload */
} tgl_book_info;

typedef struct {
    tgl_book_status status;
    int done;              /* the last run finished completely (and the contact list was reloaded) */
    int delete_pending;    /* a delete is under way or paused (also after a restart): call delete_begin / step to go on */
    int deleting;          /* the current run is a delete */
    int error;             /* TGL_ERR_* of the last failure when status == ERROR (TGL_ERR_RPC: see error_text) */
    char error_text[48];   /* server error string such as PHONE_NUMBER_INVALID; empty otherwise; contains no user data */
    int64_t resume_at;     /* unix time; WAITING only: flood wait or retry_contacts */
    size_t total;          /* numbers of this run (sync: to_send; delete: entries to remove at the start) */
    size_t sent;           /* accepted by the server so far */
    size_t matched;        /* of those, found on Telegram */
    size_t failed;         /* given up after TGL_BOOK_MAX_RETRIES (kept out of the state: a later sync tries again) */
    size_t uploaded;       /* numbers in the saved state (everything we uploaded and not yet removed) */
    size_t uploaded_matched;
} tgl_book_progress;

tgl_book *tgl_book_new(tgl_chats *s);
void tgl_book_free(tgl_book *b);                 /* wipes everything */
void tgl_book_clear(tgl_book *b);                /* logout / reset: forgets state and run; the caller removes the saved blob */

/* No network. "+39 (333) 123-4567" -> "+393331234567". Digits count 5..15, no letters; non-ASCII bytes and punctuation are
 * separators; '+' only counts as the first character. Returns the number of digits, or -1 (out = ""). cap >= 18. */
int tgl_book_normalize_phone(const char *in, char *out, size_t cap);

/* No network. Normalises, drops invalid ones and duplicates (the first of equal numbers wins), applies the caps, compares with
 * the saved state and keeps what is new or renamed for the following steps (replacing an earlier prepared run). A nameless entry
 * is uploaded with its number as name. TGL_ERR_ARG while a delete is pending or on bad arguments. Entries removed from the
 * address book stay in the state and on Telegram. */
int tgl_book_prepare(tgl_book *b, const tgl_book_contact *in, size_t n, tgl_book_info *info);
/* [net] One batch. TGL_OK: the batch was handled or nothing is to be done (look at the progress); WAITING until resume_at. Any
 * failure returns its code (status ERROR); the work is kept and the next call repeats it. Never loops, never sleeps. */
int tgl_book_step(tgl_book *b);
void tgl_book_get_progress(const tgl_book *b, tgl_book_progress *out);
/* Stops a prepared sync (drops the queue) or pauses a delete (keeps it pending). The state is untouched. */
void tgl_book_cancel(tgl_book *b);
/* Starts or continues the delete (idempotent). TGL_ERR_ARG when nothing was uploaded and no delete is pending. */
int tgl_book_delete_begin(tgl_book *b, int reset_saved);
void tgl_book_delete_abort(tgl_book *b);         /* gives up a pending delete; the remaining entries stay in the state */
/* Makes numbers that were not on Telegram eligible for the next sync (forgets them locally: no request). */
size_t tgl_book_forget_unmatched(tgl_book *b);

/* Changes whenever the state worth saving changed (batch accepted, delete confirmed, import). */
unsigned tgl_book_rev(const tgl_book *b);
/* Plaintext state (magic LGB1, version 1; bound to user id and test/production): wipe and free(*out). Prefer the sealed forms. */
int tgl_book_export(const tgl_book *b, uint8_t **out, size_t *n);
int tgl_book_import(tgl_book *b, const uint8_t *p, size_t n);          /* only into an empty book; hostile input: error, stays empty */
/* Sealed with tgl_cache (the same 32-byte key as the chat cache; the context is built here and differs from the chat's). */
int tgl_book_export_sealed(const tgl_book *b, const uint8_t key[32], uint8_t **out, size_t *n);
int tgl_book_import_sealed(tgl_book *b, const uint8_t key[32], const uint8_t *box, size_t n);

/* Tests only: shifts the clock used for waits (seconds), so that a test does not have to sleep. */
void tgl_book_test_skew(int64_t seconds);
#endif
