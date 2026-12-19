/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* STUN messages (RFC 5389 / 8489) with the TURN (RFC 5766 / 8656) and ICE (RFC 8445) attributes the call network layer needs:
 * a bounds-checked parser, a builder, MESSAGE-INTEGRITY (HMAC-SHA1) and FINGERPRINT (CRC-32 xor 0x5354554e). Also the small
 * transport address type shared by the whole network layer. No sockets, no clock, no allocation, no logging; every function
 * is thread-safe. Hostile input is the normal case: a datagram can come from anybody. */
#ifndef TGL_STUN_H
#define TGL_STUN_H
#include "tgl_common.h"
#include "tgl_crypto.h"

/* Transport address. fam 4 / 6 = IP; TGL_ADDR_REFLECTOR = a peer behind a Telegram reflector: ip[0] = reflector number (1-based),
 * ip[4..7] = the peer's 32-bit tag exactly as it travels on the wire (little endian), port = the reflector's port. */
enum { TGL_ADDR_NONE = 0, TGL_ADDR_V4 = 4, TGL_ADDR_V6 = 6, TGL_ADDR_REFLECTOR = 9 };
typedef struct { uint8_t fam; uint8_t ip[16]; uint16_t port; } tgl_addr;
int tgl_addr_eq(const tgl_addr *a, const tgl_addr *b);
int tgl_addr_same_ip(const tgl_addr *a, const tgl_addr *b);                /* ignores the port */
int tgl_addr_parse(const char *text, int port, tgl_addr *out);             /* "1.2.3.4" or "2001:db8::1"; TGL_ERR_ARG otherwise */
int tgl_addr_text(const tgl_addr *a, char *out, size_t cap);               /* IP text only (not for reflector addresses) */

#define TGL_STUN_HDR 20
#define TGL_STUN_MAX 1400            /* largest message built here: stays under every sane MTU */
enum {                               /* methods */
    TGL_STUN_BINDING = 0x001, TGL_STUN_ALLOCATE = 0x003, TGL_STUN_REFRESH = 0x004, TGL_STUN_SEND = 0x006, TGL_STUN_DATA = 0x007,
    TGL_STUN_CREATE_PERMISSION = 0x008, TGL_STUN_CHANNEL_BIND = 0x009
};
enum { TGL_STUN_REQUEST = 0, TGL_STUN_INDICATION = 1, TGL_STUN_SUCCESS = 2, TGL_STUN_ERROR = 3 };
enum {                               /* attributes */
    TGL_STUN_A_MAPPED = 0x0001, TGL_STUN_A_USERNAME = 0x0006, TGL_STUN_A_INTEGRITY = 0x0008, TGL_STUN_A_ERROR = 0x0009,
    TGL_STUN_A_LIFETIME = 0x000D, TGL_STUN_A_XOR_PEER = 0x0012, TGL_STUN_A_DATA = 0x0013, TGL_STUN_A_REALM = 0x0014,
    TGL_STUN_A_NONCE = 0x0015, TGL_STUN_A_XOR_RELAYED = 0x0016, TGL_STUN_A_REQ_TRANSPORT = 0x0019, TGL_STUN_A_XOR_MAPPED = 0x0020,
    TGL_STUN_A_PRIORITY = 0x0024, TGL_STUN_A_USE_CANDIDATE = 0x0025, TGL_STUN_A_SOFTWARE = 0x8022, TGL_STUN_A_FINGERPRINT = 0x8028,
    TGL_STUN_A_CONTROLLED = 0x8029, TGL_STUN_A_CONTROLLING = 0x802A
};
uint16_t tgl_stun_type(int method, int cls);
int tgl_stun_method(uint16_t type);
int tgl_stun_class(uint16_t type);
uint32_t tgl_crc32(const uint8_t *p, size_t n);                    /* IEEE 802.3 CRC-32 (zlib's crc32) */
/* Cheap demultiplexing test (RFC 7983 first byte 0..3 plus the magic cookie and a plausible length). */
int tgl_stun_looks_like(const uint8_t *p, size_t n);

typedef struct {
    uint16_t type; uint8_t txid[12];
    const uint8_t *username; size_t username_n;               /* all pointers point INTO the parsed datagram */
    const uint8_t *realm; size_t realm_n;
    const uint8_t *nonce; size_t nonce_n;
    const uint8_t *data; size_t data_n; int has_data;
    tgl_addr mapped, peer, relayed; int has_mapped, has_peer, has_relayed;
    int error_code, has_error;
    uint32_t lifetime; int has_lifetime;
    uint32_t priority; int has_priority;
    int use_candidate;
    uint64_t controlling, controlled; int has_controlling, has_controlled;
    int has_integrity; size_t integrity_off;                    /* offset of the attribute header of MESSAGE-INTEGRITY */
    int has_fingerprint;
} tgl_stun_msg;

/* TGL_OK, or TGL_ERR_PROTO: not a well formed STUN message (cookie, length, attribute bounds, bad FINGERPRINT when present). */
int tgl_stun_parse(const uint8_t *p, size_t n, tgl_stun_msg *m);
/* Verifies MESSAGE-INTEGRITY with key (constant time). TGL_ERR_SECURITY when absent or wrong. */
int tgl_stun_check_integrity(const uint8_t *p, size_t n, const tgl_stun_msg *m, const uint8_t *key, size_t keylen);

typedef struct { uint8_t *b; size_t cap, n; int err; } tgl_stun_w;
void tgl_stun_w_init(tgl_stun_w *w, uint8_t *buf, size_t cap, uint16_t type, const uint8_t txid[12]);
void tgl_stun_w_attr(tgl_stun_w *w, uint16_t type, const void *v, size_t n);
void tgl_stun_w_u32(tgl_stun_w *w, uint16_t type, uint32_t v);
void tgl_stun_w_u64(tgl_stun_w *w, uint16_t type, uint64_t v);
void tgl_stun_w_str(tgl_stun_w *w, uint16_t type, const char *s);
void tgl_stun_w_xaddr(tgl_stun_w *w, uint16_t type, const tgl_addr *a);   /* XOR-*-ADDRESS (IPv4 / IPv6 only) */
void tgl_stun_w_error(tgl_stun_w *w, int code, const char *reason);
/* Optionally appends MESSAGE-INTEGRITY (key != NULL) and FINGERPRINT. Returns the message length or a negative error. */
int tgl_stun_w_end(tgl_stun_w *w, const uint8_t *key, size_t keylen, int fingerprint);
/* TURN long-term credential key: MD5(username ":" realm ":" password). */
int tgl_stun_lt_key(const char *user, const char *realm, size_t realm_n, const char *pass, uint8_t key[16]);
#endif
