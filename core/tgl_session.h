/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Encrypted MTProto 2.0 session. Blocking; use from a single thread only. */
#ifndef TGL_SESSION_H
#define TGL_SESSION_H
#include "tgl_auth.h"
#include "tgl_tl.h"

typedef struct tgl_session tgl_session;
/* Receives non-RPC objects (Updates), already decompressed; the buffer is valid only during the call. */
typedef void (*tgl_update_cb)(void *ctx, const uint8_t *p, size_t n);

/* Non possiede conn; copia auth. session_id casuale. */
tgl_session *tgl_session_new(tgl_conn *conn, const tgl_auth_key *auth, tgl_update_cb cb, void *ctx);
void tgl_session_free(tgl_session *s);                         /* azzera i segreti */
const tgl_auth_key *tgl_session_auth(const tgl_session *s);    /* updated salt/offset, to be saved */

typedef struct { int code; char message[128]; } tgl_rpc_error;
/* Invia query serializzata e attende rpc_result. Risultato decompresso in *out (free()).
 * Gestisce internamente: container, gzip_packed, ack, new_session_created, bad_server_salt (reinvio),
 * bad_msg_notification 16/17 (correzione orario e reinvio), 32/33/64..., pong, msgs_state_req, msg_detailed_info.
 * rpc_error -> TGL_ERR_RPC with err filled in. */
int tgl_session_invoke(tgl_session *s, const uint8_t *q, size_t n, int timeout_ms,
                       uint8_t **out, size_t *out_n, tgl_rpc_error *err);
/* Processes incoming messages until the timeout (TGL_OK if it expires without errors); sends pending acks. */
int tgl_session_poll(tgl_session *s, int timeout_ms);
int tgl_session_ping(tgl_session *s);     /* ping_delay_disconnect with the current delay (75 s by default), waits PING_TIMEOUT 15 s */
/* Same with an explicit wait; TGL_ERR_TIMEOUT when no pong arrived in time. */
int tgl_session_ping_wait(tgl_session *s, int timeout_ms);
/* The delay sent with every ping: the server closes the connection when no further ping arrives within that many seconds.
 * 75 by default (foreground, pings every 60 s). In background the client pings only every ~10 minutes, so it must be longer
 * than that interval (10..3600, other values ignored). It only takes effect with the next ping. */
void tgl_session_set_disconnect_delay(tgl_session *s, int seconds);

/* Exposed for the tests. Builds/opens a complete encrypted packet (auth_key_id + msg_key + data).
 * x: 0 client->server, 8 server->client. open checks key_id and msg_key (constant time, computed over ALL the plaintext),
 * length a multiple of 4 and padding 12..1024, else TGL_ERR_SECURITY. *plain = salt(8) session(8) msg_id(8) seq(4) len(4) body, free(). */
int tgl_packet_seal(const tgl_auth_key *a, int x, uint64_t session_id, uint64_t msg_id, uint32_t seq,
                    const uint8_t *body, size_t n, tgl_wbuf *out);
int tgl_packet_open(const tgl_auth_key *a, int x, const uint8_t *pkt, size_t n, uint8_t **plain, size_t *plain_n);
#endif
