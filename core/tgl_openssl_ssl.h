/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* The libssl / certificate part of the OpenSSL surface, used ONLY by tgl_dtls.c (DTLS 1.2 + use_srtp, memory BIOs). Same rule as
 * tgl_openssl.h: only calls present in OpenSSL 1.1.1 and in 3.x (3.5 on the device, the host libssl.so.3), same ABI, none removed in 3.x.
 * Without TGL_OPENSSL_MIN the real headers are used. */
#ifndef TGL_OPENSSL_SSL_H
#define TGL_OPENSSL_SSL_H
#include "tgl_openssl.h"
#ifndef TGL_OPENSSL_MIN
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/evp.h>
#include <openssl/err.h>
#include <openssl/bio.h>
#include <openssl/srtp.h>
#include <openssl/ec.h>
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
#define TGL_SSL_PEER_CERT(s) SSL_get1_peer_certificate(s)
#else
#define TGL_SSL_PEER_CERT(s) SSL_get_peer_certificate(s)
#endif
#else
#include <stdint.h>
typedef struct ssl_st SSL; typedef struct ssl_ctx_st SSL_CTX; typedef struct ssl_method_st SSL_METHOD; typedef struct bio_st BIO;
typedef struct bio_method_st BIO_METHOD; typedef struct x509_st X509; typedef struct x509_store_ctx_st X509_STORE_CTX;
typedef struct x509_name_st X509_NAME; typedef struct evp_pkey_st EVP_PKEY; typedef struct evp_pkey_ctx_st EVP_PKEY_CTX;
typedef struct asn1_string_st ASN1_INTEGER; typedef struct asn1_string_st ASN1_TIME;
typedef struct srtp_protection_profile_st { const char *name; unsigned long id; } SRTP_PROTECTION_PROFILE;
int OPENSSL_init_ssl(uint64_t, const void *);
const SSL_METHOD *DTLS_client_method(void); const SSL_METHOD *DTLS_server_method(void);
SSL_CTX *SSL_CTX_new(const SSL_METHOD *); void SSL_CTX_free(SSL_CTX *);
long SSL_CTX_ctrl(SSL_CTX *, int, long, void *);
unsigned long SSL_CTX_set_options(SSL_CTX *, unsigned long);
int SSL_CTX_set_cipher_list(SSL_CTX *, const char *);
void SSL_CTX_set_verify(SSL_CTX *, int, int (*)(int, X509_STORE_CTX *));
int SSL_CTX_use_certificate(SSL_CTX *, X509 *); int SSL_CTX_use_PrivateKey(SSL_CTX *, EVP_PKEY *); int SSL_CTX_check_private_key(const SSL_CTX *);
int SSL_CTX_set_tlsext_use_srtp(SSL_CTX *, const char *);
SSL *SSL_new(SSL_CTX *); void SSL_free(SSL *);
void SSL_set_bio(SSL *, BIO *, BIO *); void SSL_set_connect_state(SSL *); void SSL_set_accept_state(SSL *);
int SSL_do_handshake(SSL *); int SSL_get_error(const SSL *, int); long SSL_ctrl(SSL *, int, long, void *);
int SSL_read(SSL *, void *, int);
int SSL_export_keying_material(SSL *, unsigned char *, size_t, const char *, size_t, const unsigned char *, size_t, int);
SRTP_PROTECTION_PROFILE *SSL_get_selected_srtp_profile(SSL *);
X509 *SSL_get1_peer_certificate(const SSL *);
#define TGL_SSL_PEER_CERT(s) SSL_get1_peer_certificate(s)
void DTLS_set_timer_cb(SSL *, unsigned int (*)(SSL *, unsigned int));
BIO *BIO_new(const BIO_METHOD *); const BIO_METHOD *BIO_s_mem(void);
int BIO_write(BIO *, const void *, int); int BIO_read(BIO *, void *, int); long BIO_ctrl(BIO *, int, long, void *);
size_t BIO_ctrl_pending(BIO *);
X509 *X509_new(void); void X509_free(X509 *);
int X509_set_version(X509 *, long); ASN1_INTEGER *X509_get_serialNumber(X509 *); int ASN1_INTEGER_set(ASN1_INTEGER *, long);
ASN1_TIME *X509_getm_notBefore(const X509 *); ASN1_TIME *X509_getm_notAfter(const X509 *);
ASN1_TIME *X509_gmtime_adj(ASN1_TIME *, long);
int X509_set_pubkey(X509 *, EVP_PKEY *); X509_NAME *X509_get_subject_name(const X509 *); int X509_set_issuer_name(X509 *, const X509_NAME *);
int X509_NAME_add_entry_by_txt(X509_NAME *, const char *, int, const unsigned char *, int, int, int);
int X509_sign(X509 *, EVP_PKEY *, const EVP_MD *); int i2d_X509(const X509 *, unsigned char **);
EVP_PKEY_CTX *EVP_PKEY_CTX_new_id(int, ENGINE *); void EVP_PKEY_CTX_free(EVP_PKEY_CTX *);
int EVP_PKEY_keygen_init(EVP_PKEY_CTX *); int EVP_PKEY_keygen(EVP_PKEY_CTX *, EVP_PKEY **);
int EVP_PKEY_CTX_ctrl(EVP_PKEY_CTX *, int, int, int, int, void *);
void EVP_PKEY_free(EVP_PKEY *);
void ERR_clear_error(void);
#define SSL_ERROR_WANT_READ 2
#define SSL_ERROR_WANT_WRITE 3
#define SSL_VERIFY_PEER 1
#define SSL_VERIFY_FAIL_IF_NO_PEER_CERT 2
#define SSL_OP_NO_QUERY_MTU 0x00001000UL
#define SSL_OP_NO_TICKET 0x00004000UL
#define SSL_OP_NO_RENEGOTIATION 0x40000000UL
#define SSL_CTRL_SET_MTU 17
#define DTLS_CTRL_HANDLE_TIMEOUT 74
#define SSL_CTRL_SET_MIN_PROTO_VERSION 123
#define SSL_CTRL_SET_MAX_PROTO_VERSION 124
#define DTLS1_2_VERSION 0xFEFD
#define BIO_C_SET_BUF_MEM_EOF_RETURN 130
#define MBSTRING_ASC 0x1001
#define EVP_PKEY_EC 408
#define EVP_PKEY_OP_PARAMGEN (1 << 1)
#define EVP_PKEY_OP_KEYGEN (1 << 2)
#define EVP_PKEY_ALG_CTRL 0x1000
#define EVP_PKEY_CTRL_EC_PARAMGEN_CURVE_NID (EVP_PKEY_ALG_CTRL + 1)
#define NID_X9_62_prime256v1 415
#endif
#endif
