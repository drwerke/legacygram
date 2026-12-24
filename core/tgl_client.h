/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* High-level client: DC selection, connection, schema-driven calls and the login state machine.
 *
 * Blocking; every function must be called from one dedicated thread, except tgl_client_interrupt().
 * Platform independent: persistence goes through callbacks (Keychain on iOS, files in the host tools). */
#ifndef TGL_CLIENT_H
#define TGL_CLIENT_H
#include "tgl_schema.h"
#include "tgl_session.h"

/* Additional error codes (continue the TGL_ERR_* list). */
enum {
    TGL_ERR_INTERRUPTED = -20,   /* tgl_client_interrupt() was called */
    TGL_ERR_KEY_REJECTED = -21,  /* transport said -404 while logged in. NOT authenticated: a network attacker can forge it,
                                  * so stored keys are kept. The UI must ask before calling tgl_client_reset(). */
    TGL_ERR_LOGGED_OUT = -22,    /* authenticated 401 (AUTH_KEY_UNREGISTERED, SESSION_REVOKED, ...): login state was cleared */
    TGL_ERR_UNSUPPORTED = -23    /* server requires a flow this client does not implement; see last_error text */
};

/* Named secret blobs. Names: "state", "auth.dc<N>"; prefixed with "test." on the test environment.
 * load: returns 1 and sets *n if found, 0 if absent, <0 on failure (a failure must never be treated as "absent").
 * save/remove: 1 on success. */
typedef struct {
    void *ctx;
    int (*load)(void *ctx, const char *name, uint8_t *buf, size_t cap, size_t *n);
    int (*save)(void *ctx, const char *name, const uint8_t *buf, size_t n);
    int (*remove)(void *ctx, const char *name);
} tgl_storage;

typedef struct {
    int api_id;
    const char *api_hash;
    const char *device_model, *system_version, *app_version, *lang_code;   /* copied */
    int test_env;                       /* 1 = test DCs, test RSA key, dc + 10000 in the handshake */
    tgl_storage storage;
    void (*on_status)(void *ctx, const char *status);     /* optional: "connecting", "handshake", "ready"; never secrets */
    void (*on_update)(void *ctx, const tgl_value *update);/* optional: decoded Updates; valid only during the call */
    void *cb_ctx;
    /* Optional hook for the MAIN connection only (never the media one), called on the client thread:
     *   up = 1: the connection is established (handshake and initConnection done); fd is the connected BSD socket.
     *   up = 0: the socket is about to be closed by the core; fd is still open and is the same one given with up = 1.
     * Exactly one up = 0 follows every up = 1 (also on failure, disconnect, reconnect, logout and free), so a front end can
     * attach and release OS-level watchers (iOS: VoIP-tagged streams that wake the app) without ever owning the fd.
     * The callback must NOT read, write or close the fd and must not call back into the client. */
    void (*on_socket)(void *ctx, int fd, int up);
    /* Tests only: when override_host is set, DC n is reached at override_host:override_port + n and
     * override_key replaces the embedded RSA keys; addresses received from the server are ignored. */
    const char *override_host; int override_port; const tgl_rsa_key *override_key;
    /* A lone -404 on a saved key is usually a passing server-side fault: a fresh connection works a moment later. With
     * reject_strikes > 1, a logged-in client answers TGL_ERR_TRANSPORT (retry with a growing delay) until that many -404 came in
     * a row, with no authenticated answer between them, AND at least reject_window_ms passed since the first; only then
     * TGL_ERR_KEY_REJECTED, after which the count starts again. 0 or 1: every -404 is reported at once. Keys are kept always. */
    int reject_strikes, reject_window_ms;
} tgl_client_config;

typedef struct tgl_client tgl_client;

#define TGL_REJECT_STRIKES   5
#define TGL_REJECT_WINDOW_MS 20000

/* How often the transport said -404, and in which phase (for the diagnostics; counts only). */
enum { TGL_REJECT_CONNECT, TGL_REJECT_SESSION, TGL_REJECT_MEDIA, TGL_REJECT_SHOWN, TGL_REJECT_COUNT };
/* Returns the counts since the last call and zeroes them. Home client: its media connections are included. */
void tgl_client_reject_stats_take(tgl_client *c, unsigned out[TGL_REJECT_COUNT]);

/* schema_text: contents of schema/api.tl (parsed, not retained). NULL on error (reason in err). */
tgl_client *tgl_client_new(const tgl_client_config *cfg, const char *schema_text, size_t schema_len, char *err, size_t errn);
void tgl_client_free(tgl_client *c);
/* The storage of the config, with the environment prefix: small secrets of other modules. load: as tgl_storage. save: 1 on success. */
int tgl_client_blob_load(const tgl_client *c, const char *name, uint8_t *buf, size_t cap, size_t *n);
int tgl_client_blob_save(const tgl_client *c, const char *name, const uint8_t *buf, size_t n);
void tgl_client_blob_remove(const tgl_client *c, const char *name);
const tgl_schema *tgl_client_schema(const tgl_client *c);

/* Looks at the stored state blob of an environment WITHOUT creating a client (used to choose the server at the first launch).
 * 1: a logged-in session is stored. 0: none (absent, logged out or unreadable data). <0: storage cannot be read now. */
int tgl_client_stored_login(const tgl_storage *storage, int test_env);

/* Reads the stored login state without any network, so that tgl_login_get is right before the first connect. */
int tgl_client_restore(tgl_client *c);

/* Connects to the home DC: stored auth_key or a new handshake, then initConnection + help.getConfig.
 * Idempotent when already connected. -404 while not logged in: key discarded, one new handshake. */
int tgl_client_connect(tgl_client *c);
void tgl_client_disconnect(tgl_client *c);
/* Any thread, also while a call blocks: the current and later calls return TGL_ERR_INTERRUPTED until
 * tgl_client_clear_interrupt() is called from the client thread. Takes effect within 1 s. */
void tgl_client_interrupt(tgl_client *c);
void tgl_client_clear_interrupt(tgl_client *c);

/* Calls a method. q is NOT consumed. *out (free with tgl_value_free) is decoded with the method's result type.
 * Reconnects once if the connection dropped BEFORE the request was sent; never silently repeats a sent request.
 * TGL_ERR_RPC: see tgl_client_last_rpc_error. FLOOD_WAIT is reported, never slept on. */
int tgl_client_call(tgl_client *c, const tgl_value *q, int timeout_ms, tgl_value **out);
const tgl_rpc_error *tgl_client_last_rpc_error(const tgl_client *c);
/* Pumps incoming messages for up to timeout_ms and keeps the connection alive (ping every 60 s). */
int tgl_client_poll(tgl_client *c, int timeout_ms);
/* fd: a non-blocking pipe or socket the front end writes to when it has work for the client thread, -1 for none (default). With
 * it, tgl_client_poll returns early: when fd becomes readable (the bytes are drained here), and shortly after messages from
 * the server were handled. So the poll can be long, without delaying either. The front end keeps ownership of fd. */
void tgl_client_set_wake_fd(tgl_client *c, int fd);
/* Background policy (client thread). on = 1: the app is suspended most of the time and the connection is kept only for wake-ups:
 * pings every 10 minutes and a disconnect delay of 15 minutes (the server must not drop us between two wake-ups). on = 0:
 * foreground, ping every 60 s, delay 75 s. The next ping is due at once, so the server learns the new delay.
 * Note the monotonic clock does not advance while the device sleeps: after a suspension never rely on the ping timer, call
 * tgl_client_keepalive. */
void tgl_client_set_background(tgl_client *c, int on);
/* Checks the connection and proves it alive within timeout_ms: peer closed -> drops it and returns TGL_ERR_NET (the caller
 * reconnects with its normal backoff); otherwise processes what is waiting, sends a ping with the current delay and waits for
 * the pong. Never reconnects by itself. TGL_OK = alive. */
int tgl_client_keepalive(tgl_client *c, int timeout_ms);
int tgl_client_dc(const tgl_client *c);
/* Limits announced by help.getConfig at the last connect (edit_time_limit, revoke_time_limit, revoke_pm_time_limit,
 * revoke_pm_inbox, forwarded_count_max). Seconds. Before the first connect, or when the server omits a value, the documented
 * defaults apply (48 h to edit, no limit to delete for everyone, incoming private messages revocable, 100 forwards): the
 * server stays the judge and its refusal is reported, the numbers only decide what the UI offers. */
typedef struct { int edit_time, revoke_time, revoke_pm_time, revoke_pm_inbox, forwarded_max, from_server;
                 char gif_bot[33]; /* gif_search_username, "" when the server names none */ } tgl_client_limits;
void tgl_client_get_limits(const tgl_client *c, tgl_client_limits *out);
uint64_t tgl_client_key_id(const tgl_client *c);    /* public identifier, 0 if none */

/* ---- media connections (used by tgl_media.c; other code has no reason to call these) ----
 * A media client is a second, independent connection to another DC for upload.getFile. It shares the schema of the home
 * client (which must outlive it), keeps its keys under "media.dc<N>" and never reads or writes the login state: whatever
 * happens on it (rejected key, 401, timeout) cannot change or log out the home login. tgl_client_interrupt / _clear_interrupt
 * on the home client reach the media client too. At most one media client exists per home client: free it first.
 * Free media clients with tgl_client_free; use the normal tgl_client_call / disconnect / last_rpc_error on them. */
tgl_client *tgl_client_new_media(tgl_client *home, int dc);     /* NULL: invalid dc, one already exists, out of memory */
unsigned tgl_client_epoch(const tgl_client *home);              /* changes on logout / reset: media keys are gone then */
int64_t tgl_client_now_ms(void);                                /* monotonic clock */
/* Unix time by the server's clock (the device's plus the measured difference; the device's own before a connection). */
int64_t tgl_client_server_time(const tgl_client *c);
void tgl_client_media_forget_key(tgl_client *media);            /* drops the connection and the stored key of a media client */

/* ---- the api_id / api_hash pair ----
 * Telegram requires every app to identify itself with a pair created by its developer or user. The pair is data, not code: the
 * front end stores it and may change it at any time. */
#define TGL_API_HASH_LEN 32
/* 1 when api_id > 0 and api_hash is exactly 32 hexadecimal characters (either case). Says nothing about Telegram accepting it. */
int tgl_api_pair_valid(int api_id, const char *api_hash);
/* 1 for the rpc_error texts that mean the pair is not accepted: API_ID_INVALID, CONNECTION_API_ID_INVALID, API_ID_PUBLISHED_FLOOD
 * (the last one: the pair is banned for being used by too many people). Use on tgl_client_last_rpc_error()->message. */
int tgl_rpc_is_api_invalid(const char *message);
/* Changes the pair of a running client (client thread), for every server and every DC: the auth keys and the login are NOT
 * touched (they do not depend on it). A live connection is closed, so that the next call reconnects without a handshake and
 * sends initConnection again with the new pair; the media connection, if one exists, gets the pair too. The hash is copied.
 * TGL_ERR_ARG if the pair is not valid (nothing changes); the same pair is a no-op. */
int tgl_client_set_api(tgl_client *c, int api_id, const char *api_hash);

/* ---- login ---- */
typedef enum {
    TGL_LOGIN_PHONE = 0,   /* call tgl_login_send_code */
    TGL_LOGIN_CODE,        /* call tgl_login_sign_in / resend_code */
    TGL_LOGIN_PASSWORD,    /* two-step verification: call tgl_login_check_password */
    TGL_LOGIN_SIGNUP,      /* number has no account: call tgl_login_sign_up (mostly useful on test DCs) */
    TGL_LOGIN_READY
} tgl_login_state;

typedef enum { TGL_CODE_APP = 0, TGL_CODE_SMS, TGL_CODE_CALL, TGL_CODE_FLASH_CALL, TGL_CODE_MISSED_CALL, TGL_CODE_EMAIL,
               TGL_CODE_FRAGMENT, TGL_CODE_WORD /* word or phrase: free text */ } tgl_code_type;

typedef struct {
    tgl_login_state state;
    char phone[32];                /* digits only */
    tgl_code_type code_type; int code_length;   /* 0 = unknown */
    char code_hint[128];           /* e-mail pattern, call prefix, word beginning or fragment URL */
    int next_type_available, resend_timeout;    /* seconds; 0 = none */
    char password_hint[128];
    int64_t user_id; char first_name[128], last_name[128], username[64], user_phone[32];   /* READY; UTF-8, truncated on a char boundary */
} tgl_login_info;

/* Never contains the code or the password. Valid until the next call. */
const tgl_login_info *tgl_login_get(const tgl_client *c);

/* Return TGL_OK when the step completed (inspect state for what comes next). Follow PHONE_MIGRATE_X / NETWORK_MIGRATE_X /
 * USER_MIGRATE_X transparently (each target DC at most once per call). Other RPC errors (PHONE_NUMBER_INVALID,
 * PHONE_CODE_INVALID, PHONE_CODE_EXPIRED, PASSWORD_HASH_INVALID, FLOOD_WAIT_X, API_ID_INVALID...) -> TGL_ERR_RPC, state
 * unchanged, except PHONE_CODE_EXPIRED -> PHONE. */
int tgl_login_send_code(tgl_client *c, const char *phone);
int tgl_login_resend_code(tgl_client *c);
int tgl_login_sign_in(tgl_client *c, const char *code);
/* password: UTF-8. Fetches fresh SRP parameters on every attempt. Wipes every temporary copy. */
int tgl_login_check_password(tgl_client *c, const char *password);
int tgl_login_sign_up(tgl_client *c, const char *first_name, const char *last_name);
int tgl_login_cancel(tgl_client *c);               /* best effort auth.cancelCode, back to PHONE */
/* users.getUsers(self): refreshes the READY fields. */
int tgl_login_refresh_self(tgl_client *c);
/* auth.logOut; local keys are removed only if the server confirmed (or the session was already invalid). */
int tgl_login_log_out(tgl_client *c);
/* Forgets every local key and state WITHOUT telling the server. Only after explicit user confirmation. */
int tgl_client_reset(tgl_client *c);
#endif
