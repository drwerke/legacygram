/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Test di tgl_schema: parser, CRC32, encode/decode, limiti, ownership, fuzz.
 * The expected bytes (H_*) and the ids (N_*) come from an independent python script
 * (struct + zlib.crc32 + gzip); they do not depend on the code under test. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <zlib.h>
#include "tgl_schema.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

#define H_RESPQ "63241605000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f0817ed48941a08f98100000015c4b51c02000000216be86c022bb4c30100000000000000"
#define N_ID_USER 0x0d906810u
#define N_ID_PHOTO 0xb3b1ad88u
#define N_ID_USEREMPTY 0xd3bc4b7au
#define H_USER "1068900d22040000141a99be1c00000003416e6e1800000015c4b51c02000000016100000262630088adb1b3f9ffffffffffffff02000000"
#define N_USER_FLAGS 0x00000422u
#define N_USER_FLAGS2 0x00000018u
#define H_USEREMPTY "7a4bbcd30500000000000000"
#define N_ID_DIALOGS 0xf4cbb4e0u
#define N_ID_DIALOG 0x1a0e0fe1u
#define H_DIALOGS "e0b4cbf415c4b51c02000000e10f0e1a0100000002000000e10f0e1afdffffff0400000015c4b51c020000001068900d22040000141a99be1c00000003416e6e1800000015c4b51c02000000016100000262630088adb1b3f9ffffffffffffff020000007a4bbcd30500000000000000"
#define H_VEC_USERS "15c4b51c020000007a4bbcd305000000000000001068900d22040000141a99be1c00000003416e6e1800000015c4b51c02000000016100000262630088adb1b3f9ffffffffffffff02000000"
#define N_ID_INITCONN 0xa8bb3cceu
#define H_INVOKE "0d0d9bda4d000000ce3cbba80100000004000000096950686f6e65332c31000005736f636b3500006b18f9c4"
#define N_ID_GETCONFIG 0xc4f9186bu
#define H_CONTAINER "dcf8f173020000008877665544332211010000001c00000059b4d66215c4b51c020000000b00000000000000f4ffffffffffffff04000000000000200300000004000000b5757299"
#define H_GZ_ACK "a1cf7230271f8b08000000000002ff8bdc722d49f4c85619260606066e0608f8f21f0200f0d6e6361c000000"
#define H_GZ_GZ_ACK "a1cf72303d1f8b08000000000002ff5b78bec8405dbe9b83010498fe77df29d2f5fc72224c528d8d8d2d8f8de3c7277926860fd79e99c900a501b6aad3b42c0000000000"
#define H_PT "ab731e5100000000000004c0379779bc"
#define N_ID_PT 0x511e73abu
#define N_ID_BV 0x09b289c6u
#define H_BV "c689b2090100000015c4b51c02000000b5757299379779bc02000000ffffffff070000006465666768696a6b6c6d6e6f707172737475767778797a7b7c7d7e7f80818283"
#define N_ID_RPCERR 0x2144ca19u
#define H_RPCERR "19ca4421a40100000c464c4f4f445f574149545f33000000"
#define N_ID_FLAGSONLY 0xf121b265u
#define H_FO "65b221f101000080fbffffff"
#define H_BIGSTR "fe2c010000070e151c232a31383f464d545b626970777e858c939aa1a8afb6bdc4cbd2d9e0e7eef5fc030a11181f262d343b424950575e656c737a81888f969da4abb2b9c0c7ced5dce3eaf1f8ff060d141b222930373e454c535a61686f767d848b9299a0a7aeb5bcc3cad1d8dfe6edf4fb020910171e252c333a41484f565d646b727980878e959ca3aab1b8bfc6cdd4dbe2e9f0f7fe050c131a21282f363d444b525960676e757c838a91989fa6adb4bbc2c9d0d7dee5ecf3fa01080f161d242b323940474e555c636a71787f868d949ba2a9b0b7bec5ccd3dae1e8eff6fd040b121920272e353c434a51585f666d747b828990979ea5acb3bac1c8cfd6dde4ebf2f900070e151c232a31383f464d545b626970777e858c939aa1a8afb6bdc4cbd2d9e0e7eef5fc030a11181f262d"
#define H_GZ_ACK_HEX_RAW "1f8b08000000000002ff8bdc722d49f4c85619260606066e0608f8f21f0200f0d6e6361c000000"
#define N_ID_PH 0x00e6ad56u
#define H_PH "56ade60000000000000004c0379779bc0200000000000000000004c0379779bc9c7500883ce4377eb57572999c7500883ce4377eb5757299"

static const char SCHEMA[] =
"// LAYER 77\n"
"/* comment\n   on several lines; with ; inside */\n"
"boolFalse = Bool;\r\n"
"boolTrue = Bool;\n"
"true#3fedd339 = True;\n"
"vector#1cb5c415 {t:Type} # [ t ] = Vector t;\n"
"int#a8509bda ? = Int;\n"
"long#22076cba ? = Long;\n"
"double#2210c154 ? = Double;\n"
"string#b5286e24 ? = String;\n"
"int128 4*[ int ] = Int128;\n"
"int256 8*[ int ] = Int256;\n"
"resPQ nonce:int128 server_nonce:int128 pq:string server_public_key_fingerprints:Vector<long> = ResPQ;\n"
"rpc_error error_code:int error_message:string = RpcError;\n"
"gzip_packed packed_data:bytes = Object;\n"
"msgs_ack msg_ids:Vector<long> = MsgsAck;\n"
"message msg_id:long seqno:int bytes:int body:Object = Message;\n"
"msg_container messages:vector<message> = MessageContainer;\n"
"rpc_result req_msg_id:long result:Object = RpcResult;\n"
"userProfilePhoto photo_id:long dc_id:int = UserProfilePhoto;\n"
"userEmpty id:long = User;\n"
"user\tflags:#   self:flags.10?true bot:flags.14?true id:long first_name:flags.1?string\n"
"    last_name : flags.2?string flags2:# premium:flags2.3?true usernames:flags2.4?Vector<string>\n"
"    photo:flags.5?UserProfilePhoto = User;\n"
"dialog peer:int top:int = Dialog;\n"
"messages.dialogs dialogs:Vector<Dialog> users:Vector<User> = messages.Dialogs;\n"
"pt value:double ok:Bool = Pt;\n"
"ph x:pt y:vector<pt> z:%Pt = Ph;\n"
"bv flags:# a:Vector<Bool> b:vector<int> c:flags.0?int256 = Bv;\n"
"fo flags:# x:flags.0?true y:flags.31?int = Fo;\n"
"config date:int = Config;\n"
"inputUserSelf = InputUser;\n"
"nest flags:# next:flags.0?Nest = Nest;\n"
"unit = Unit;\n"
"uv x:vector<unit> = Uv;\n"
"zv x:vector<true> = Zv;\n"
"blob data:string = Blob;\n"
"ob x:Vector<Object> = Ob;\n"
"   ---functions---   \n"
"ping ping_id:long = Pong;\n"
"pong msg_id:long ping_id:long = Pong;\n"
"invokeWithLayer {X:Type} layer:int query:!X = X;\n"
"initConnection { X : Type } flags:# api_id:int device_model:string proxy:flags.0?string query:!X = X;\n"
"help.getConfig = Config;\n"
"users.getUsers id:Vector<InputUser> = Vector<User>;\n"
"messages.getDialogs offset:int limit:int = messages.Dialogs;\n"
"// fine";

static tgl_schema *S;

static uint8_t *unhex(const char *h, size_t *n)
{
    size_t l = strlen(h) / 2, i;
    uint8_t *b = (uint8_t *)malloc(l ? l : 1);
    CHECK(b && strlen(h) % 2 == 0);
    for (i = 0; i < l; i++) {
        unsigned v;
        CHECK(sscanf(h + 2 * i, "%2x", &v) == 1);
        b[i] = (uint8_t)v;
    }
    *n = l;
    return b;
}

/* decodes from an exact heap copy, then frees it: the value must not refer to the buffer */
static int dec(const tgl_schema *s, const uint8_t *p, size_t n, const char *rt, tgl_value **out)
{
    uint8_t *c = (uint8_t *)malloc(n ? n : 1);
    tgl_rbuf r;
    int rc;
    CHECK(c);
    if (n) memcpy(c, p, n);
    tgl_r_init(&r, c, n);
    rc = tgl_schema_decode(s, &r, rt, out);
    memset(c, 0xa5, n);
    free(c);
    if (rc != TGL_OK) CHECK(*out == NULL);
    return rc;
}

static int dec_hex(const char *hex, const char *rt, tgl_value **out)
{
    size_t n;
    uint8_t *b = unhex(hex, &n);
    int rc = dec(S, b, n, rt, out);
    free(b);
    return rc;
}

static void check_enc(const tgl_value *v, const char *hex)
{
    tgl_wbuf w;
    size_t n;
    uint8_t *b = unhex(hex, &n);
    tgl_w_init(&w);
    CHECK(tgl_schema_encode(S, v, &w) == TGL_OK);
    CHECK(w.len == n && memcmp(w.data, b, n) == 0);
    tgl_w_free(&w);
    free(b);
}

static int cmp_str(const tgl_value *v, const char *s)
{
    return v && v->kind == TGL_V_BYTES && v->nbytes == strlen(s) && memcmp(v->bytes, s, v->nbytes) == 0 && v->bytes[v->nbytes] == 0;
}
static int is_int(const tgl_value *v, int64_t x) { return v && v->kind == TGL_V_INT && v->i == x; }
static int is_bool(const tgl_value *v, int x) { return v && v->kind == TGL_V_BOOL && v->i == x; }

#define SET(o, k, v) CHECK(tgl_v_set((o), (k), (v)) == TGL_OK)
#define OBJ(name) tgl_v_object(S, name)
static void put_id(tgl_wbuf *w, const char *name);

/* ---------- parser ---------- */

static void test_parse_ok(void)
{
    char err[200];
    tgl_schema *s;
    tgl_value *v;
    CHECK(S);
    CHECK(tgl_schema_layer(S) == 77);
    s = tgl_schema_parse("", 0, err, sizeof err);
    CHECK(s && tgl_schema_layer(s) == 0 && OBJ("x") == NULL);
    CHECK(tgl_v_object(s, "x") == NULL);
    tgl_schema_free(s);
    s = tgl_schema_parse("a = A;", 6, NULL, 0);
    CHECK(s);
    tgl_schema_free(s);
    tgl_schema_free(NULL);
    /* builtin lines ignored: no "int", "vector" etc. constructor */
    CHECK(tgl_v_object(S, "int") == NULL && tgl_v_object(S, "vector") == NULL && tgl_v_object(S, "int128") == NULL);
    /* the layer follows the last comment */
    { static const char lt[] = "// LAYER 12\na#1 = A;\n//   LAYER   34\n"; s = tgl_schema_parse(lt, sizeof lt - 1, err, sizeof err); }
    CHECK(s && tgl_schema_layer(s) == 34);
    tgl_schema_free(s);
    /* text with CRLF, tabs and ---types--- markers */
    {
        static const char t[] = "---types---\r\n\tfoo#a x:int\t=\tFoo\r\n;\r\n---functions---\r\nbar#b = Foo ;---types---\n";
        s = tgl_schema_parse(t, sizeof t - 1, err, sizeof err);
        CHECK(s);
        CHECK(tgl_schema_result_type(s, "bar") != NULL && tgl_schema_result_type(s, "foo") == NULL);
        v = tgl_v_object(s, "foo");
        CHECK(v && v->id == 0xa);
        tgl_value_free(v);
        tgl_schema_free(s);
    }
    /* n smaller than the real length: the text is not NUL-terminated */
    {
        char buf[16];
        memcpy(buf, "a#1 = A;GARBAGE", 15);
        s = tgl_schema_parse(buf, 8, err, sizeof err);
        CHECK(s);
        v = tgl_v_object(s, "a");
        CHECK(v);
        tgl_value_free(v);
        tgl_schema_free(s);
    }
}

static void bad(const char *text, const char *needle)
{
    char err[200] = "";
    tgl_schema *s = tgl_schema_parse(text, strlen(text), err, sizeof err);
    if (s) {
        fprintf(stderr, "schema accepted but invalid: %s\n", text);
        exit(1);
    }
    if (!err[0] || (needle && !strstr(err, needle))) {
        fprintf(stderr, "unexpected message '%s' for: %s\n", err, text);
        exit(1);
    }
}

static void test_parse_errors(void)
{
    char tiny[4];
    bad("a b:int", "missing");
    bad("a b:int = ;", NULL);
    bad("a b:int = T U;", NULL);
    bad("a b = T;", "parameter");
    bad("a b:flags.3?int = T;", "flags");
    bad("a flags:# b:flags.32?int = T;", "range");
    bad("a flags:# b:flags.x?int = T;", NULL);
    bad("a flags:# b:flags?int = T;", NULL);
    bad("a b:flags.1?int = T; ", NULL);
    bad("a#zz = T;", "hexadecimal");
    bad("a#123456789 = T;", "#id");
    bad("a# = T;", "#id");
    bad("a#1 = T;\nb#1 = T;", "duplicate");
    bad("a#1 = T;\na#2 = T;", "duplicate");
    bad("/* never closed", "comment");
    bad("a x:int x:int = T;", "duplicate");
    bad("a x:Vector<int = T;", NULL);
    bad("a x:Vector<> = T;", NULL);
    bad("a x:Vector<Vector<Vector<Vector<Vector<Vector<Vector<Vector<Vector<Vector<int>>>>>>>>>> = T;", NULL);
    bad("a x:#x = T;", NULL);
    bad("a {X:Type = T;", NULL);
    bad("1a = T;", "name");
    bad("a..b = T;", "name");
    bad("a x:foo$bar = T;", NULL);
    bad("a x:!  = T;", NULL);
    bad("\n\n  zzz x:int;", "line 3");
    bad("a#1 = A;\n\nb c = ;", "line 3");
    bad("a = %A;", NULL);
    bad("a = A", "missing");
    bad("a x:int = A;\nb#1 = B", "missing");
    memcpy(tiny, "a\0b;", 4);
    {
        char err[100];
        CHECK(tgl_schema_parse(tiny, 4, err, sizeof err) == NULL && err[0]);
    }
    /* tiny err: no overflow, string terminated */
    {
        char e[5];
        memset(e, 'x', sizeof e);
        CHECK(tgl_schema_parse("a b:int", 7, e, sizeof e) == NULL);
        CHECK(memchr(e, 0, sizeof e) != NULL);
    }
}

/* ---------- CRC32 ---------- */

static void test_ids(void)
{
    static const struct { const char *name; uint32_t id; } t[] = {
        {"boolFalse", 0xbc799737u}, {"boolTrue", 0x997275b5u}, {"resPQ", 0x05162463u},
        {"rpc_error", 0x2144ca19u}, {"gzip_packed", 0x3072cfa1u}, {"msgs_ack", 0x62d6b459u},
        {"message", 0x5bb8e511u}, {"msg_container", 0x73f1f8dcu}, {"rpc_result", 0xf35c6d01u},
        {"ping", 0x7abe77ecu}, {"pong", 0x347773c5u}, {"invokeWithLayer", 0xda9b0d0du},
        {"user", N_ID_USER}, {"userProfilePhoto", N_ID_PHOTO}, {"userEmpty", N_ID_USEREMPTY},
        {"messages.dialogs", N_ID_DIALOGS}, {"dialog", N_ID_DIALOG}, {"initConnection", N_ID_INITCONN},
        {"help.getConfig", N_ID_GETCONFIG}, {"pt", N_ID_PT}, {"ph", N_ID_PH}, {"bv", N_ID_BV},
        {"fo", N_ID_FLAGSONLY}, {"true", 0x3fedd339u}
    };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) {
        tgl_value *v = OBJ(t[i].name);
        if (!v || v->id != t[i].id) {
            fprintf(stderr, "wrong id for %s: %08x\n", t[i].name, v ? (unsigned)v->id : 0u);
            exit(1);
        }
        CHECK(strcmp(v->name, t[i].name) == 0);
        tgl_value_free(v);
    }
    CHECK(strcmp(tgl_schema_result_type(S, "help.getConfig"), "Config") == 0);
    CHECK(strcmp(tgl_schema_result_type(S, "users.getUsers"), "Vector<User>") == 0);
    CHECK(strcmp(tgl_schema_result_type(S, "invokeWithLayer"), "X") == 0);
    CHECK(tgl_schema_result_type(S, "user") == NULL && tgl_schema_result_type(S, "nope") == NULL);
    CHECK(tgl_schema_result_type(NULL, "ping") == NULL && tgl_schema_result_type(S, NULL) == NULL);
}

/* ---------- encode: expected bytes ---------- */

static tgl_value *mk_user(void)
{
    tgl_value *u = OBJ("user"), *ph = OBJ("userProfilePhoto"), *un = tgl_v_vector();
    CHECK(u && ph && un);
    SET(ph, "photo_id", tgl_v_int(-7));
    SET(ph, "dc_id", tgl_v_int(2));
    CHECK(tgl_v_push(un, tgl_v_str("a")) == TGL_OK && tgl_v_push(un, tgl_v_str("bc")) == TGL_OK);
    SET(u, "self", tgl_v_bool(1));
    SET(u, "id", tgl_v_int(123456789012ll));
    SET(u, "first_name", tgl_v_str("Ann"));
    SET(u, "premium", tgl_v_bool(1));
    SET(u, "usernames", un);
    SET(u, "photo", ph);
    return u;
}

static tgl_value *mk_ack(int64_t a, int64_t b)
{
    tgl_value *k = OBJ("msgs_ack"), *l = tgl_v_vector();
    CHECK(k && l);
    CHECK(tgl_v_push(l, tgl_v_int(a)) == TGL_OK && tgl_v_push(l, tgl_v_int(b)) == TGL_OK);
    SET(k, "msg_ids", l);
    return k;
}

static tgl_value *mk_message(int64_t id, int seq, int len, tgl_value *body)
{
    tgl_value *m = OBJ("message");
    CHECK(m);
    SET(m, "msg_id", tgl_v_int(id));
    SET(m, "seqno", tgl_v_int(seq));
    SET(m, "bytes", tgl_v_int(len));
    SET(m, "body", body);
    return m;
}

static void test_encode_expected(void)
{
    tgl_value *v, *l, *x;
    uint8_t nonce[16], sn[16], pq[8];
    static const uint8_t pqv[8] = {0x17, 0xed, 0x48, 0x94, 0x1a, 0x08, 0xf9, 0x81};
    int i;
    for (i = 0; i < 16; i++) { nonce[i] = (uint8_t)i; sn[i] = (uint8_t)(16 + i); }
    memcpy(pq, pqv, 8);
    /* resPQ */
    v = OBJ("resPQ"); l = tgl_v_vector();
    SET(v, "nonce", tgl_v_bytes(nonce, 16));
    SET(v, "server_nonce", tgl_v_bytes(sn, 16));
    SET(v, "pq", tgl_v_bytes(pq, 8));
    CHECK(tgl_v_push(l, tgl_v_int(-4344800451088585951ll)) == TGL_OK && tgl_v_push(l, tgl_v_int(1)) == TGL_OK);
    SET(v, "server_public_key_fingerprints", l);
    check_enc(v, H_RESPQ);
    tgl_value_free(v);
    /* user with computed flags and flags2; true fields absent/present */
    v = mk_user();
    check_enc(v, H_USER);
    /* true at 0 equals absent: premium=0 -> bit absent, and flags2 changes only for usernames */
    SET(v, "premium", tgl_v_bool(0));
    {
        tgl_wbuf w;
        tgl_w_init(&w);
        CHECK(tgl_schema_encode(S, v, &w) == TGL_OK);
        CHECK(w.data[20] == 0x10 && w.data[21] == 0 && w.data[22] == 0 && w.data[23] == 0);   /* flags2 without premium */
        tgl_w_free(&w);
    }
    tgl_value_free(v);
    /* dialogs */
    v = OBJ("messages.dialogs");
    l = tgl_v_vector();
    x = OBJ("dialog"); SET(x, "peer", tgl_v_int(1)); SET(x, "top", tgl_v_int(2)); CHECK(tgl_v_push(l, x) == TGL_OK);
    x = OBJ("dialog"); SET(x, "peer", tgl_v_int(-3)); SET(x, "top", tgl_v_int(4)); CHECK(tgl_v_push(l, x) == TGL_OK);
    SET(v, "dialogs", l);
    l = tgl_v_vector();
    CHECK(tgl_v_push(l, mk_user()) == TGL_OK);
    x = OBJ("userEmpty"); SET(x, "id", tgl_v_int(5)); CHECK(tgl_v_push(l, x) == TGL_OK);
    SET(v, "users", l);
    {
        /* the users in the hex are [user, userEmpty]: we build the expectation from the hex */
        check_enc(v, H_DIALOGS);
    }
    tgl_value_free(v);
    /* invokeWithLayer(initConnection(help.getConfig)): parametri generici !X */
    v = OBJ("invokeWithLayer");
    SET(v, "layer", tgl_v_int(77));
    x = OBJ("initConnection");
    SET(x, "api_id", tgl_v_int(4));
    SET(x, "device_model", tgl_v_str("iPhone3,1"));
    SET(x, "proxy", tgl_v_str("sock5"));
    SET(x, "query", OBJ("help.getConfig"));
    SET(v, "query", x);
    check_enc(v, H_INVOKE);
    tgl_value_free(v);
    /* container with two bare messages: body is Object (a boxed Bool is allowed) */
    v = OBJ("msg_container"); l = tgl_v_vector();
    CHECK(tgl_v_push(l, mk_message(0x1122334455667788ll, 1, 28, mk_ack(11, -12))) == TGL_OK);
    CHECK(tgl_v_push(l, mk_message(0x2000000000000004ll, 3, 4, tgl_v_bool(1))) == TGL_OK);
    SET(v, "messages", l);
    check_enc(v, H_CONTAINER);
    tgl_value_free(v);
    /* double, Bool, bare %Pt e vector<pt> */
    {
        tgl_value *p1 = OBJ("pt"), *p2 = OBJ("pt"), *p3 = OBJ("pt"), *p4 = OBJ("pt"), *ph = OBJ("ph");
        SET(p1, "value", tgl_v_double(-2.5)); SET(p1, "ok", tgl_v_bool(0));
        check_enc(p1, H_PT);
        SET(p2, "value", tgl_v_double(-2.5)); SET(p2, "ok", tgl_v_bool(0));
        SET(p3, "value", tgl_v_double(1e300)); SET(p3, "ok", tgl_v_bool(1));
        SET(p4, "value", tgl_v_double(1e300)); SET(p4, "ok", tgl_v_bool(1));
        l = tgl_v_vector();
        CHECK(tgl_v_push(l, p2) == TGL_OK && tgl_v_push(l, p3) == TGL_OK);
        {
            tgl_value *px = OBJ("pt");
            SET(px, "value", tgl_v_double(-2.5)); SET(px, "ok", tgl_v_bool(0));
            SET(ph, "x", OBJ("pt"));
            SET(ph, "x", px);   /* replaces the previous one: no leak */
        }
        SET(ph, "y", l);
        SET(ph, "z", p4);
        check_enc(ph, H_PH);
        tgl_value_free(ph);
        tgl_value_free(p1);
    }
    /* vector of Bool, bare vector<int>, int256, flags with bit 31 */
    {
        tgl_value *b = OBJ("bv"), *a = tgl_v_vector(), *bi = tgl_v_vector();
        uint8_t k[32];
        for (i = 0; i < 32; i++) k[i] = (uint8_t)(100 + i);
        CHECK(tgl_v_push(a, tgl_v_bool(1)) == TGL_OK && tgl_v_push(a, tgl_v_bool(0)) == TGL_OK);
        CHECK(tgl_v_push(bi, tgl_v_int(-1)) == TGL_OK && tgl_v_push(bi, tgl_v_int(7)) == TGL_OK);
        SET(b, "a", a); SET(b, "b", bi); SET(b, "c", tgl_v_bytes(k, 32));
        check_enc(b, H_BV);
        tgl_value_free(b);
        b = OBJ("fo");
        SET(b, "x", tgl_v_bool(1)); SET(b, "y", tgl_v_int(-5));
        check_enc(b, H_FO);
        tgl_value_free(b);
    }
    /* rpc_error */
    v = OBJ("rpc_error");
    SET(v, "error_code", tgl_v_int(420)); SET(v, "error_message", tgl_v_str("FLOOD_WAIT_3"));
    check_enc(v, H_RPCERR);
    tgl_value_free(v);
}

/* ---------- decode ---------- */

static void test_decode_values(void)
{
    tgl_value *v;
    const tgl_value *g;
    CHECK(dec_hex(H_RESPQ, "ResPQ", &v) == TGL_OK);
    CHECK(v->kind == TGL_V_OBJECT && strcmp(v->name, "resPQ") == 0 && v->id == 0x05162463u && v->count == 4);
    CHECK(strcmp(v->keys[2], "pq") == 0);
    g = tgl_get(v, "nonce"); CHECK(g && g->nbytes == 16 && g->bytes[0] == 0 && g->bytes[15] == 15);
    g = tgl_get(v, "server_nonce"); CHECK(g && g->nbytes == 16 && g->bytes[0] == 16);
    g = tgl_get(v, "pq"); CHECK(g && g->nbytes == 8 && g->bytes[0] == 0x17 && g->bytes[8] == 0);
    CHECK(is_int(tgl_get(v, "server_public_key_fingerprints.0"), -4344800451088585951ll));
    CHECK(is_int(tgl_get(v, "server_public_key_fingerprints.1"), 1));
    CHECK(tgl_get(v, "server_public_key_fingerprints.2") == NULL);
    CHECK(tgl_get(v, "server_public_key_fingerprints.-1") == NULL && tgl_get(v, "server_public_key_fingerprints.x") == NULL);
    CHECK(tgl_get(v, "pq.x") == NULL && tgl_get(v, "") == v);
    CHECK(tgl_get(v, "nope") == NULL && tgl_get(NULL, "a") == NULL && tgl_get(v, NULL) == NULL);
    CHECK(tgl_get(v, "nonce..x") == NULL && tgl_get(v, ".nonce") == NULL);
    tgl_value_free(v);

    CHECK(dec_hex(H_USER, "User", &v) == TGL_OK);
    CHECK(strcmp(v->name, "user") == 0);
    CHECK(is_int(tgl_get(v, "flags"), N_USER_FLAGS) && is_int(tgl_get(v, "flags2"), N_USER_FLAGS2));
    CHECK(is_bool(tgl_get(v, "self"), 1) && tgl_get(v, "bot") == NULL && is_bool(tgl_get(v, "premium"), 1));
    CHECK(is_int(tgl_get(v, "id"), 123456789012ll));
    CHECK(cmp_str(tgl_get(v, "first_name"), "Ann") && tgl_get(v, "last_name") == NULL);
    CHECK(cmp_str(tgl_get(v, "usernames.0"), "a") && cmp_str(tgl_get(v, "usernames.1"), "bc"));
    CHECK(is_int(tgl_get(v, "photo.photo_id"), -7) && is_int(tgl_get(v, "photo.dc_id"), 2));
    CHECK(strcmp(tgl_get(v, "photo")->name, "userProfilePhoto") == 0);
    tgl_value_free(v);

    CHECK(dec_hex(H_DIALOGS, "messages.Dialogs", &v) == TGL_OK);
    CHECK(is_int(tgl_get(v, "dialogs.1.peer"), -3) && is_int(tgl_get(v, "dialogs.0.top"), 2));
    CHECK(strcmp(tgl_get(v, "users.1")->name, "userEmpty") == 0 && is_int(tgl_get(v, "users.0.photo.dc_id"), 2));
    tgl_value_free(v);

    CHECK(dec_hex(H_VEC_USERS, "Vector<User>", &v) == TGL_OK);
    CHECK(v->kind == TGL_V_VECTOR && v->count == 2 && strcmp(v->items[1]->name, "user") == 0);
    CHECK(tgl_get(v, "0.id") && is_int(tgl_get(v, "0.id"), 5));
    tgl_value_free(v);
    /* a top-level boxed Vector requires a suitable result_type */
    CHECK(dec_hex(H_VEC_USERS, NULL, &v) == TGL_ERR_PROTO);
    CHECK(dec_hex(H_VEC_USERS, "User", &v) == TGL_ERR_PROTO);
    CHECK(dec_hex(H_VEC_USERS, "Vector<Dialog>", &v) == TGL_ERR_PROTO);
    CHECK(dec_hex(H_VEC_USERS, tgl_schema_result_type(S, "users.getUsers"), &v) == TGL_OK);
    tgl_value_free(v);

    /* request (method) decoded as any object; generic X */
    CHECK(dec_hex(H_INVOKE, NULL, &v) == TGL_OK);
    CHECK(strcmp(v->name, "invokeWithLayer") == 0 && is_int(tgl_get(v, "layer"), 77));
    CHECK(strcmp(tgl_get(v, "query")->name, "initConnection") == 0);
    CHECK(strcmp(tgl_get(v, "query.query")->name, "help.getConfig") == 0);
    CHECK(cmp_str(tgl_get(v, "query.proxy"), "sock5") && is_int(tgl_get(v, "query.flags"), 1));
    {   /* round trip */
        tgl_wbuf w; size_t n; uint8_t *b = unhex(H_INVOKE, &n);
        tgl_w_init(&w);
        CHECK(tgl_schema_encode(S, v, &w) == TGL_OK && w.len == n && memcmp(w.data, b, n) == 0);
        tgl_w_free(&w); free(b);
    }
    tgl_value_free(v);
    CHECK(dec_hex(H_INVOKE, "X", &v) == TGL_OK);
    tgl_value_free(v);
    CHECK(dec_hex(H_INVOKE, "!X", &v) == TGL_OK);
    tgl_value_free(v);
    CHECK(dec_hex(H_INVOKE, "Config", &v) == TGL_ERR_PROTO);   /* a method is not a type */
    CHECK(dec_hex(H_INVOKE, tgl_schema_result_type(S, "invokeWithLayer"), &v) == TGL_OK);
    tgl_value_free(v);

    CHECK(dec_hex(H_CONTAINER, "MessageContainer", &v) == TGL_OK);
    CHECK(is_int(tgl_get(v, "messages.0.msg_id"), 0x1122334455667788ll));
    CHECK(is_int(tgl_get(v, "messages.0.bytes"), 28) && is_int(tgl_get(v, "messages.1.seqno"), 3));
    CHECK(is_int(tgl_get(v, "messages.0.body.msg_ids.1"), -12) && strcmp(tgl_get(v, "messages.0.body")->name, "msgs_ack") == 0);
    CHECK(is_bool(tgl_get(v, "messages.1.body"), 1));
    CHECK(strcmp(tgl_get(v, "messages.1")->name, "message") == 0);
    {
        tgl_wbuf w; size_t n; uint8_t *b = unhex(H_CONTAINER, &n);
        tgl_w_init(&w);
        CHECK(tgl_schema_encode(S, v, &w) == TGL_OK && w.len == n && memcmp(w.data, b, n) == 0);
        tgl_w_free(&w); free(b);
    }
    tgl_value_free(v);

    CHECK(dec_hex(H_PT, "Pt", &v) == TGL_OK);
    CHECK(v->kind == TGL_V_OBJECT && tgl_get(v, "value")->kind == TGL_V_DOUBLE && tgl_get(v, "value")->d == -2.5 && is_bool(tgl_get(v, "ok"), 0));
    tgl_value_free(v);
    CHECK(dec_hex(H_PH, "Ph", &v) == TGL_OK);
    CHECK(tgl_get(v, "x.value")->d == -2.5 && tgl_get(v, "y.1.value")->d == 1e300 && tgl_get(v, "z.value")->d == 1e300);
    CHECK(is_bool(tgl_get(v, "y.1.ok"), 1) && v->items[1]->count == 2);
    tgl_value_free(v);
    CHECK(dec_hex(H_BV, "Bv", &v) == TGL_OK);
    CHECK(is_bool(tgl_get(v, "a.0"), 1) && is_bool(tgl_get(v, "a.1"), 0) && is_int(tgl_get(v, "b.0"), -1) && is_int(tgl_get(v, "b.1"), 7));
    CHECK(tgl_get(v, "c")->nbytes == 32 && tgl_get(v, "c")->bytes[31] == 131);
    tgl_value_free(v);
    CHECK(dec_hex(H_FO, "Fo", &v) == TGL_OK);
    CHECK(is_int(tgl_get(v, "flags"), 0x80000001ll) && is_bool(tgl_get(v, "x"), 1) && is_int(tgl_get(v, "y"), -5));
    tgl_value_free(v);
    CHECK(dec_hex(H_RPCERR, "RpcError", &v) == TGL_OK && cmp_str(tgl_get(v, "error_message"), "FLOOD_WAIT_3"));
    tgl_value_free(v);
    /* builtin types as result_type */
    CHECK(dec_hex("b5757299", "Bool", &v) == TGL_OK && is_bool(v, 1));
    tgl_value_free(v);
    CHECK(dec_hex("379779bc", "Bool", &v) == TGL_OK && is_bool(v, 0));
    tgl_value_free(v);
    CHECK(dec_hex("ffffffff", "Bool", &v) == TGL_ERR_PROTO);
    CHECK(dec_hex("b5757299", NULL, &v) == TGL_OK && is_bool(v, 1));   /* Bool boxed in contesto generico */
    tgl_value_free(v);
    CHECK(dec_hex("b5757299", "User", &v) == TGL_ERR_PROTO);
}

/* ---------- truncation at every length ---------- */

typedef struct { const char *hex; const char *rt; } fcase;
static const fcase CASES[] = {
    {H_RESPQ, "ResPQ"}, {H_USER, "User"}, {H_USEREMPTY, "User"}, {H_DIALOGS, "messages.Dialogs"},
    {H_VEC_USERS, "Vector<User>"}, {H_INVOKE, NULL}, {H_CONTAINER, "MessageContainer"},
    {H_GZ_ACK, "MsgsAck"}, {H_GZ_GZ_ACK, NULL}, {H_PT, "Pt"}, {H_PH, "Ph"}, {H_BV, "Bv"}, {H_FO, "Fo"},
    {H_RPCERR, NULL}
};
#define NCASES (sizeof CASES / sizeof CASES[0])

static void test_truncation(void)
{
    size_t c, cut;
    for (c = 0; c < NCASES; c++) {
        size_t n;
        uint8_t *b = unhex(CASES[c].hex, &n);
        tgl_value *v = NULL;
        CHECK(dec(S, b, n, CASES[c].rt, &v) == TGL_OK);
        tgl_value_free(v);
        for (cut = 0; cut < n; cut++) {
            tgl_value *t = NULL;
            int rc = dec(S, b, cut, CASES[c].rt, &t);
            if (rc == TGL_OK) {
                fprintf(stderr, "case %zu: prefix of %zu/%zu bytes accepted\n", c, cut, n);
                exit(1);
            }
            CHECK(t == NULL);
        }
        free(b);
    }
    /* BIGSTR: long bytes (header 0xfe) truncated everywhere, also in the padding */
    {
        size_t n;
        uint8_t *b = unhex(H_BIGSTR, &n);
        tgl_value *v;
        tgl_wbuf w;
        tgl_w_init(&w);
        put_id(&w, "blob");
        tgl_w_raw(&w, b, n);
        CHECK(dec(S, w.data, w.len, "Blob", &v) == TGL_OK && v->items[0]->nbytes == 300);
        CHECK(v->items[0]->bytes[299] == (uint8_t)((299 * 7) & 255));
        tgl_value_free(v);
        for (cut = 0; cut < w.len; cut++) CHECK(dec(S, w.data, cut, "Blob", &v) != TGL_OK);
        tgl_w_free(&w);
        free(b);
    }
}

/* ---------- limiti ---------- */

static void put_id(tgl_wbuf *w, const char *name)
{
    tgl_value *v = OBJ(name);
    CHECK(v);
    tgl_w_u32(w, v->id);
    tgl_value_free(v);
}

static uint8_t *gz_wrap(const uint8_t *in, size_t n, size_t *outn)
{
    z_stream zs;
    tgl_wbuf w;
    size_t cap = deflateBound(NULL, (uLong)n) + 64;
    uint8_t *o = (uint8_t *)malloc(cap), *res;
    CHECK(o);
    memset(&zs, 0, sizeof zs);
    CHECK(deflateInit2(&zs, 6, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY) == Z_OK);
    zs.next_in = (Bytef *)(uintptr_t)in; zs.avail_in = (uInt)n; zs.next_out = o; zs.avail_out = (uInt)cap;
    CHECK(deflate(&zs, Z_FINISH) == Z_STREAM_END);
    tgl_w_init(&w);
    tgl_w_u32(&w, 0x3072cfa1u);
    tgl_w_bytes(&w, o, zs.total_out);
    CHECK(!w.err);
    deflateEnd(&zs);
    free(o);
    res = w.data;
    *outn = w.len;
    return res;   /* the caller uses free() */
}

static void test_limits(void)
{
    tgl_wbuf w;
    tgl_value *v;
    size_t i;
    /* contatori enormi: nessuna allocazione proporzionale */
    {
        static const uint32_t cnt[] = {0xffffffffu, 0x7fffffffu, 0x10000000u, 1000u, 3u};
        for (i = 0; i < sizeof cnt / sizeof cnt[0]; i++) {
            tgl_w_init(&w);
            put_id(&w, "msgs_ack");
            tgl_w_u32(&w, 0x1cb5c415u); tgl_w_u32(&w, cnt[i]);
            tgl_w_u64(&w, 1); tgl_w_u64(&w, 2);
            CHECK(dec(S, w.data, w.len, "MsgsAck", &v) == TGL_ERR_PROTO);
            tgl_w_free(&w);
        }
    }
    /* zero-byte bare type: vector<true>, vector<unit> */
    {
        static const uint32_t cnt[] = {0xffffffffu, 0x7fffffffu, 600000u, 524289u};
        for (i = 0; i < sizeof cnt / sizeof cnt[0]; i++) {
            clock_t t0 = clock();
            tgl_w_init(&w); put_id(&w, "zv"); tgl_w_u32(&w, cnt[i]);
            CHECK(dec(S, w.data, w.len, "Zv", &v) == TGL_ERR_PROTO);
            tgl_w_free(&w);
            tgl_w_init(&w); put_id(&w, "uv"); tgl_w_u32(&w, cnt[i]);
            CHECK(dec(S, w.data, w.len, "Uv", &v) == TGL_ERR_PROTO);
            tgl_w_free(&w);
            CHECK((double)(clock() - t0) / CLOCKS_PER_SEC < 5.0);
        }
        tgl_w_init(&w); put_id(&w, "zv"); tgl_w_u32(&w, 300000u);
        CHECK(dec(S, w.data, w.len, "Zv", &v) == TGL_OK && v->items[0]->count == 300000 && is_bool(v->items[0]->items[299999], 1));
        tgl_value_free(v);
        tgl_w_free(&w);
        tgl_w_init(&w); put_id(&w, "uv"); tgl_w_u32(&w, 300000u);
        CHECK(dec(S, w.data, w.len, "Uv", &v) == TGL_OK && v->items[0]->count == 300000);
        tgl_value_free(v);
        tgl_w_free(&w);
        /* the node budget is per decode, not per vector: two vectors of 300000 do not fit */
        tgl_w_init(&w); put_id(&w, "ob");
        tgl_w_u32(&w, 0x1cb5c415u); tgl_w_u32(&w, 2);
        put_id(&w, "zv"); tgl_w_u32(&w, 300000u);
        put_id(&w, "zv"); tgl_w_u32(&w, 300000u);
        CHECK(dec(S, w.data, w.len, "Ob", &v) == TGL_ERR_PROTO);
        tgl_w_free(&w);
    }
    /* profondita': 64 oggetti annidati ok, 65 no (decode ed encode) */
    {
        int d;
        for (d = 60; d <= 70; d++) {
            tgl_value *top = NULL, *cur = NULL;
            int k, rc;
            tgl_w_init(&w);
            for (k = 0; k < d; k++) { put_id(&w, "nest"); tgl_w_u32(&w, k + 1 < d ? 1u : 0u); }
            rc = dec(S, w.data, w.len, "Nest", &v);
            CHECK((d <= 64) == (rc == TGL_OK));
            if (rc == TGL_OK) tgl_value_free(v);
            tgl_w_free(&w);
            for (k = 0; k < d; k++) {
                tgl_value *o = OBJ("nest");
                if (!top) top = o; else CHECK(tgl_v_set(cur, "next", o) == TGL_OK);
                cur = o;
            }
            tgl_w_init(&w);
            rc = tgl_schema_encode(S, top, &w);
            CHECK((d <= 64) == (rc == TGL_OK));
            CHECK(rc == TGL_OK || (rc == TGL_ERR_ARG && w.len == 0 && w.err == 0));
            tgl_w_free(&w);
            tgl_value_free(top);
        }
    }
    /* deeply nested vectors (Vector<Object> inside Ob inside...) */
    {
        tgl_w_init(&w);
        size_t depth;
        for (depth = 31; depth <= 32; depth++) {
            int rc;
            tgl_w_init(&w);
            for (i = 0; i < depth; i++) { put_id(&w, "ob"); tgl_w_u32(&w, 0x1cb5c415u); tgl_w_u32(&w, 1); }
            put_id(&w, "unit");
            rc = dec(S, w.data, w.len, "Ob", &v);     /* each ob = object + vector = 2 levels */
            CHECK((depth == 31) == (rc == TGL_OK));
            if (rc == TGL_OK) tgl_value_free(v);
            tgl_w_free(&w);
        }
    }
}

static void test_gzip(void)
{
    tgl_value *v;
    size_t n, i;
    uint8_t *cur, *nx;
    tgl_wbuf w;
    tgl_value *a = mk_ack(11, -12);
    CHECK(dec_hex(H_GZ_ACK, "MsgsAck", &v) == TGL_OK);
    CHECK(strcmp(v->name, "msgs_ack") == 0 && is_int(tgl_get(v, "msg_ids.1"), -12));
    tgl_value_free(v);
    CHECK(dec_hex(H_GZ_ACK, NULL, &v) == TGL_OK);
    tgl_value_free(v);
    CHECK(dec_hex(H_GZ_ACK, "RpcError", &v) == TGL_ERR_PROTO);
    CHECK(dec_hex(H_GZ_GZ_ACK, "MsgsAck", &v) == TGL_OK);
    tgl_value_free(v);
    /* annidamento: 3 livelli ok, 4 no */
    tgl_w_init(&w);
    CHECK(tgl_schema_encode(S, a, &w) == TGL_OK);
    tgl_value_free(a);
    cur = w.data; n = w.len; w.data = NULL; w.len = w.cap = 0;
    tgl_w_free(&w);
    for (i = 1; i <= 5; i++) {
        size_t nn;
        nx = gz_wrap(cur, n, &nn);
        free(cur);
        cur = nx; n = nn;
        CHECK((dec(S, cur, n, "MsgsAck", &v) == TGL_OK) == (i <= 3));
        if (i <= 3) tgl_value_free(v);
    }
    free(cur);
    /* bomb: 20 MiB and 64 MiB of zeros as payload */
    {
        size_t zn;
        static const size_t sizes[] = {20u << 20, 64u << 20};
        for (i = 0; i < 2; i++) {
            uint8_t *z = (uint8_t *)calloc(sizes[i], 1), *g;
            clock_t t0 = clock();
            CHECK(z);
            g = gz_wrap(z, sizes[i], &zn);
            free(z);
            CHECK(zn < (1u << 20));
            CHECK(dec(S, g, zn, NULL, &v) == TGL_ERR_PROTO);
            CHECK(dec(S, g, zn, "Blob", &v) == TGL_ERR_PROTO);
            free(g);
            CHECK((double)(clock() - t0) / CLOCKS_PER_SEC < 20.0);
        }
    }
    /* budget totale per decode: blob da 12 MiB, 2 ok (24 MiB), 3 no (36 > 32) */
    {
        tgl_wbuf b;
        uint8_t *z = (uint8_t *)calloc(12u << 20, 1), *g;
        size_t gn;
        CHECK(z);
        tgl_w_init(&b);
        put_id(&b, "blob");
        tgl_w_bytes(&b, z, 12u << 20);
        free(z);
        g = gz_wrap(b.data, b.len, &gn);
        tgl_w_free(&b);
        CHECK(dec(S, g, gn, "Blob", &v) == TGL_OK && v->items[0]->nbytes == (12u << 20));
        tgl_value_free(v);
        for (i = 2; i <= 3; i++) {
            size_t k;
            tgl_w_init(&b);
            put_id(&b, "ob");
            tgl_w_u32(&b, 0x1cb5c415u); tgl_w_u32(&b, (uint32_t)i);
            for (k = 0; k < i; k++) tgl_w_raw(&b, g, gn);
            CHECK((dec(S, b.data, b.len, "Ob", &v) == TGL_OK) == (i == 2));
            if (i == 2) tgl_value_free(v);
            tgl_w_free(&b);
        }
        free(g);
    }
    /* trailing bytes inside the decompressed stream; non-object payload; vector inside gzip */
    {
        size_t gn;
        uint8_t *g;
        tgl_w_init(&w);
        put_id(&w, "msgs_ack");
        tgl_w_u32(&w, 0x1cb5c415u); tgl_w_u32(&w, 0);
        tgl_w_u32(&w, 0x12345678u);
        g = gz_wrap(w.data, w.len, &gn);
        CHECK(dec(S, g, gn, NULL, &v) == TGL_ERR_PROTO);
        free(g);
        tgl_w_free(&w);
        {
            uint8_t junk[8] = {1, 2, 3, 4, 5, 6, 7, 8};
            g = gz_wrap(junk, 8, &gn);
            CHECK(dec(S, g, gn, NULL, &v) == TGL_ERR_PROTO);
            free(g);
        }
        {
            uint8_t *b = unhex(H_VEC_USERS, &n);
            g = gz_wrap(b, n, &gn);
            free(b);
            CHECK(dec(S, g, gn, "Vector<User>", &v) == TGL_OK && v->count == 2);
            tgl_value_free(v);
            CHECK(dec(S, g, gn, NULL, &v) == TGL_ERR_PROTO);
            g[gn / 2] ^= 0xff;                    /* stream corruption */
            CHECK(dec(S, g, gn, "Vector<User>", &v) == TGL_ERR_PROTO);
            free(g);
        }
    }
}

static void test_ownership_and_errors(void)
{
    tgl_value *o, *x, *vec;
    tgl_wbuf w;
    size_t i;
    /* set replaces and frees the old one (LeakSanitizer checks it), also with the same pointer */
    o = OBJ("dialog");
    x = tgl_v_int(1);
    SET(o, "peer", x);
    CHECK(tgl_v_set(o, "peer", x) == TGL_OK);      /* same pointer: no double free */
    CHECK(o->items[0] == x && x->i == 1);
    SET(o, "peer", tgl_v_int(2));
    CHECK(is_int(tgl_get(o, "peer"), 2));
    CHECK(tgl_v_set(o, "peer", NULL) == TGL_OK && tgl_get(o, "peer") == NULL);
    CHECK(tgl_v_set(o, "nope", tgl_v_str("leak?")) == TGL_ERR_ARG);        /* v liberato */
    CHECK(tgl_v_set(o, NULL, tgl_v_str("leak?")) == TGL_ERR_ARG);
    CHECK(tgl_v_set(NULL, "peer", tgl_v_str("leak?")) == TGL_ERR_ARG);
    x = tgl_v_int(3);
    CHECK(tgl_v_set(x, "peer", tgl_v_str("leak?")) == TGL_ERR_ARG);        /* obj is not an object */
    CHECK(tgl_v_set(o, "top", NULL) == TGL_OK);
    tgl_value_free(x);
    /* v cannot contain its own container */
    CHECK(tgl_v_set(o, "peer", o) == TGL_ERR_ARG);
    tgl_value_free(o);
    /* push */
    vec = tgl_v_vector();
    for (i = 0; i < 1000; i++) CHECK(tgl_v_push(vec, tgl_v_int((int64_t)i)) == TGL_OK);
    CHECK(vec->count == 1000 && vec->items[999]->i == 999);
    CHECK(tgl_v_push(vec, NULL) == TGL_ERR_ARG);
    CHECK(tgl_v_push(vec, vec) == TGL_ERR_ARG && vec->count == 1000);
    x = tgl_v_int(5);
    CHECK(tgl_v_push(x, tgl_v_str("leak?")) == TGL_ERR_ARG);              /* not a vector: item freed */
    CHECK(tgl_v_push(NULL, tgl_v_str("leak?")) == TGL_ERR_ARG);
    tgl_value_free(x);
    {
        tgl_value *k = OBJ("msgs_ack");
        SET(k, "msg_ids", vec);
        tgl_w_init(&w);
        CHECK(tgl_schema_encode(S, k, &w) == TGL_OK && w.len == 8 + 4 + 8 * 1000 + 0);
        {
            tgl_value *d;
            CHECK(dec(S, w.data, w.len, "MsgsAck", &d) == TGL_OK && d->items[0]->count == 1000 && d->items[0]->items[500]->i == 500);
            tgl_value_free(d);
        }
        tgl_w_free(&w);
        tgl_value_free(k);
    }
    /* a decode, extended with push, stays consistent (capacity) */
    CHECK(dec_hex(H_VEC_USERS, "Vector<User>", &o) == TGL_OK);
    for (i = 0; i < 20; i++) {
        CHECK(tgl_v_push(o, OBJ("inputUserSelf")) == TGL_OK);
    }
    CHECK(o->count == 22);
    tgl_value_free(o);
    /* costruttori degeneri */
    CHECK(tgl_v_bytes(NULL, 5) == NULL && tgl_v_str(NULL) == NULL);
    x = tgl_v_bytes(NULL, 0);
    CHECK(x && x->nbytes == 0 && x->bytes && x->bytes[0] == 0);
    tgl_value_free(x);
    tgl_value_free(NULL);
    CHECK(tgl_v_object(NULL, "dialog") == NULL && tgl_v_object(S, NULL) == NULL && tgl_v_object(S, "nope") == NULL);

    /* encode: errors -> ARG, buffer restored to its initial length, no sticky error */
    tgl_w_init(&w);
    tgl_w_u32(&w, 0xabcdu);
    o = OBJ("rpc_error");
    SET(o, "error_code", tgl_v_int(1));
    CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 4 && w.err == 0);      /* manca error_message */
    SET(o, "error_message", tgl_v_int(5));
    CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 4 && w.err == 0);      /* wrong type */
    SET(o, "error_message", tgl_v_str("ok"));
    SET(o, "error_code", tgl_v_int(4294967296ll));
    CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 4);                    /* int out of range */
    SET(o, "error_code", tgl_v_int(-2147483649ll));
    CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 4);
    SET(o, "error_code", tgl_v_int(-2147483647ll - 1));
    CHECK(tgl_schema_encode(S, o, &w) == TGL_OK && w.len == 4 + 4 + 4 + 4);
    CHECK(w.data[8] == 0 && w.data[11] == 0x80);
    tgl_w_free(&w);
    tgl_value_free(o);
    tgl_w_init(&w);
    /* int128 / int256 di lunghezza errata */
    {
        static const size_t lens[] = {0, 15, 17, 32};
        for (i = 0; i < 4; i++) {
            uint8_t z[40] = {0};
            o = OBJ("resPQ");
            SET(o, "nonce", tgl_v_bytes(z, lens[i]));
            SET(o, "server_nonce", tgl_v_bytes(z, 16));
            SET(o, "pq", tgl_v_str("x"));
            SET(o, "server_public_key_fingerprints", tgl_v_vector());
            CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 0 && !w.err);
            tgl_value_free(o);
        }
        o = OBJ("bv");
        SET(o, "a", tgl_v_vector()); SET(o, "b", tgl_v_vector());
        SET(o, "c", tgl_v_bytes("0123456789012345678901234567890", 31));
        CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 0);
        tgl_value_free(o);
    }
    /* string > 0xffffff refused, with no sticky state */
    {
        uint8_t *big = (uint8_t *)calloc(0x1000000u, 1);
        CHECK(big);
        o = OBJ("blob");
        SET(o, "data", tgl_v_bytes(big, 0x1000000u));
        CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 0 && w.err == 0);
        SET(o, "data", tgl_v_bytes(big, 0xffffffu));
        CHECK(tgl_schema_encode(S, o, &w) == TGL_OK && w.len == 4 + 4 + 0xffffffu + 1);
        tgl_value_free(o);
        free(big);
        tgl_w_free(&w);
        tgl_w_init(&w);
    }
    /* types: a User field with a Dialog, with a method, with a Bool; a Bool with an int; a vector with a wrong element */
    o = OBJ("messages.dialogs");
    vec = tgl_v_vector();
    CHECK(tgl_v_push(vec, OBJ("userEmpty")) == TGL_OK);       /* userEmpty.id manca ma tipo giusto per Vector<Dialog>? no */
    SET(o, "dialogs", vec);
    SET(o, "users", tgl_v_vector());
    CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 0);   /* userEmpty in Vector<Dialog> */
    vec = tgl_v_vector();
    CHECK(tgl_v_push(vec, OBJ("help.getConfig")) == TGL_OK);
    SET(o, "dialogs", tgl_v_vector());
    SET(o, "users", vec);
    CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 0);   /* method where a User is needed */
    SET(o, "users", NULL);
    CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG);                 /* mandatory field missing */
    tgl_value_free(o);
    o = OBJ("pt");
    SET(o, "value", tgl_v_double(1.0));
    SET(o, "ok", tgl_v_int(1));
    CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 0);
    SET(o, "value", tgl_v_int(1));
    SET(o, "ok", tgl_v_bool(1));
    CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 0);   /* double richiede DOUBLE */
    tgl_value_free(o);
    /* true: wrong kind in the flag field */
    o = OBJ("fo");
    SET(o, "x", tgl_v_int(1));
    CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG && w.len == 0);
    tgl_value_free(o);
    /* hand-built values inconsistent with the schema */
    {
        tgl_value fake;
        memset(&fake, 0, sizeof fake);
        fake.kind = TGL_V_OBJECT; fake.name = "dialog"; fake.id = 0x12345678u;
        CHECK(tgl_schema_encode(S, &fake, &w) == TGL_ERR_ARG);
        o = OBJ("dialog");
        o->name = "userEmpty";
        SET(o, "peer", tgl_v_int(1)); SET(o, "top", tgl_v_int(1));
        CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG);
        o->name = "dialog";
        o->count = 1;
        CHECK(tgl_schema_encode(S, o, &w) == TGL_ERR_ARG);
        o->count = 2;
        tgl_value_free(o);
        fake.kind = TGL_V_INT;
        CHECK(tgl_schema_encode(S, &fake, &w) == TGL_ERR_ARG);
        CHECK(tgl_schema_encode(NULL, &fake, &w) == TGL_ERR_ARG && tgl_schema_encode(S, NULL, &w) == TGL_ERR_ARG);
    }
    tgl_w_free(&w);
    /* decode: null arguments and invalid result_type; the value is always NULL on error */
    {
        tgl_rbuf r;
        uint8_t b[4] = {0, 0, 0, 0};
        tgl_value *d = (tgl_value *)1;
        tgl_r_init(&r, b, 4);
        CHECK(tgl_schema_decode(NULL, &r, NULL, &d) == TGL_ERR_ARG && d == NULL);
        CHECK(tgl_schema_decode(S, NULL, NULL, &d) == TGL_ERR_ARG);
        CHECK(tgl_schema_decode(S, &r, NULL, NULL) == TGL_ERR_ARG);
        CHECK(tgl_schema_decode(S, &r, "Vector<", &d) == TGL_ERR_ARG && d == NULL);
        CHECK(tgl_schema_decode(S, &r, NULL, &d) == TGL_ERR_PROTO && d == NULL && r.err != 0);
        tgl_r_init(&r, b, 0);
        CHECK(tgl_schema_decode(S, &r, "", &d) == TGL_ERR_PROTO && d == NULL);
    }
    /* generic encode: a Bool, a vector of boxed objects and an int at top level */
    {
        tgl_value *b = tgl_v_bool(1), *l = tgl_v_vector();
        tgl_wbuf ww;
        tgl_w_init(&ww);
        CHECK(tgl_schema_encode(S, b, &ww) == TGL_OK && ww.len == 4 && ww.data[0] == 0xb5);
        tgl_value_free(b);
        CHECK(tgl_v_push(l, OBJ("inputUserSelf")) == TGL_OK);
        CHECK(tgl_schema_encode(S, l, &ww) == TGL_OK && ww.len == 4 + 12);
        tgl_value_free(l);
        l = tgl_v_int(1);
        CHECK(tgl_schema_encode(S, l, &ww) == TGL_ERR_ARG && ww.len == 16);
        tgl_value_free(l);
        tgl_w_free(&ww);
    }
}

/* ---------- fuzz ---------- */

static uint64_t rng_s = 0x2545f4914f6cdd1dull;
static uint32_t rnd(void)
{
    rng_s ^= rng_s << 13; rng_s ^= rng_s >> 7; rng_s ^= rng_s << 17;
    return (uint32_t)(rng_s >> 16);
}

static void test_fuzz_decode(void)
{
    static const char *const rts[] = {NULL, "X", "Vector<long>", "User", "MessageContainer", "Vector<User>", "Bool",
                                      "messages.Dialogs", "Ob", "Vector<Vector<int>>", "message", "%Pt", "Ph", "Nest"};
    static uint32_t special[] = {0, 1, 0xffffffffu, 0x7fffffffu, 0x80000000u, 254, 255, 256, 0x1cb5c415u, 0x3072cfa1u,
                                 0x997275b5u, 0xbc799737u, 0x00ffffffu, 0xfeffffffu, 0x10000u, 64, 65};
    uint8_t *base[NCASES + 1];
    size_t blen[NCASES + 1], c, ok = 0, okprefix = 0;
    int it;
    tgl_value *v;
    for (c = 0; c < NCASES; c++) base[c] = unhex(CASES[c].hex, &blen[c]);
    base[NCASES] = unhex(H_BIGSTR, &blen[NCASES]);
    for (it = 0; it < 200000; it++) {
        size_t k = rnd() % (NCASES + 1), n = blen[k], i, nm;
        uint8_t *buf = (uint8_t *)malloc(n + 64);
        const char *rt = (rnd() & 1) ? CASES[k < NCASES ? k : 0].rt : rts[rnd() % (sizeof rts / sizeof rts[0])];
        tgl_rbuf r;
        int rc;
        CHECK(buf);
        memcpy(buf, base[k], n);
        nm = 1 + rnd() % 4;
        while (nm--) {
            switch (rnd() % 7) {
            case 0: if (n) buf[rnd() % n] ^= (uint8_t)(1u << (rnd() % 8)); break;
            case 1: if (n) buf[rnd() % n] = (uint8_t)rnd(); break;
            case 2: n = rnd() % (n + 1); break;                       /* troncamento */
            case 3:
                if (n >= 4) {
                    uint32_t sv = special[rnd() % (sizeof special / sizeof special[0])];
                    size_t p = rnd() % (n - 3);
                    buf[p] = (uint8_t)sv; buf[p + 1] = (uint8_t)(sv >> 8); buf[p + 2] = (uint8_t)(sv >> 16); buf[p + 3] = (uint8_t)(sv >> 24);
                }
                break;
            case 4: if (n + 8 <= n + 64 && n < blen[k] + 32) { size_t p = n ? rnd() % n : 0, l = rnd() % 8; memmove(buf + p + l, buf + p, n - p); for (i = 0; i < l; i++) buf[p + i] = (uint8_t)rnd(); n += l; } break;
            case 5: if (n > 1) { size_t p = rnd() % n, l = 1 + rnd() % (n - p); memmove(buf + p, buf + p + l, n - p - l); n -= l; } break;
            default: if (n >= 8) { size_t p = rnd() % (n - 7); memcpy(buf + p, buf + (rnd() % (n - 7)), 4); } break;
            }
        }
        {   /* exact copy: ASan catches every read past n */
            uint8_t *ex = (uint8_t *)malloc(n ? n : 1);
            CHECK(ex);
            if (n) memcpy(ex, buf, n);
            tgl_r_init(&r, ex, n);
            v = NULL;
            rc = tgl_schema_decode(S, &r, rt, &v);
            CHECK(rc == TGL_OK || v == NULL);
            if (rc == TGL_OK) {
                tgl_wbuf w;
                ok++;
                tgl_w_init(&w);
                (void)tgl_schema_encode(S, v, &w);       /* must not crash, whatever the outcome */
                tgl_w_free(&w);
                tgl_value_free(v);
            } else {
                CHECK(rc == TGL_ERR_PROTO);
            }
            (void)okprefix;
            free(ex);
        }
        free(buf);
    }
    for (c = 0; c <= NCASES; c++) free(base[c]);
    printf("  fuzz decode: 200000 iterations, %zu accepted\n", ok);
    CHECK(ok > 1000);   /* the fuzz must also reach deep, not only fail immediately */
}

static void test_fuzz_parser(void)
{
    static const char alpha[] = " \n\t;:#?.<>{}!%[]=*/-_0aZ,\"(){}\r$@x1";
    static const char *const words[] = {"flags:#", "flags.0?true", "Vector<int>", "vector<", "---functions---", "---types---",
                                        "= Foo;", "#deadbeef", "{X:Type}", "!X", "%Foo", "//", "/*", "*/", "LAYER 5", "int128", "bytes",
                                        "flags2.31?bytes", "a.b.c", "Vector<Vector<long>>", ";", " = ", "x:flags.9?%Foo"};
    size_t slen = sizeof SCHEMA - 1, parsed = 0;
    int it;
    for (it = 0; it < 150000; it++) {
        size_t n, i, nm;
        char *b, *ex;
        tgl_schema *s;
        char err[80];
        if (rnd() % 8 == 0) {
            n = rnd() % 200;
            b = (char *)malloc(n + 1);
            CHECK(b);
            for (i = 0; i < n; i++) b[i] = (rnd() % 3) ? alpha[rnd() % (sizeof alpha - 1)] : (char)('a' + rnd() % 26);
        } else {
            size_t off = (rnd() & 1) ? 0 : rnd() % slen;
            n = (rnd() & 1) ? slen - off : (rnd() % (slen - off + 1));
            if (n > 1500 && (rnd() & 1)) n = 1500;
            b = (char *)malloc(n + 64);
            CHECK(b);
            memcpy(b, SCHEMA + off, n);
            nm = 1 + rnd() % 5;
            while (nm--) {
                switch (rnd() % 5) {
                case 0: if (n) b[rnd() % n] = alpha[rnd() % (sizeof alpha - 1)]; break;
                case 1: if (n) b[rnd() % n] = (char)rnd(); break;
                case 2: if (n > 1) { size_t p = rnd() % n, l = 1 + rnd() % (n - p); memmove(b + p, b + p + l, n - p - l); n -= l; } break;
                case 3: {
                    const char *w = words[rnd() % (sizeof words / sizeof words[0])];
                    size_t l = strlen(w), p = n ? rnd() % n : 0;
                    if (l <= 60) { memmove(b + p + l, b + p, n - p); memcpy(b + p, w, l); n += l; }
                    break;
                }
                default: if (n > 4) { size_t p = rnd() % n, l = 1 + rnd() % 3; if (p + l <= n) memset(b + p, ' ', l); } break;
                }
            }
        }
        ex = (char *)malloc(n ? n : 1);     /* exact copy, not NUL-terminated */
        CHECK(ex);
        if (n) memcpy(ex, b, n);
        free(b);
        s = tgl_schema_parse(ex, n, err, sizeof err);
        if (s) {
            tgl_value *v;
            parsed++;
            CHECK(memchr(err, 0, sizeof err) != NULL || err[0] == 0);
            /* an accepted schema must be usable without crashing */
            v = tgl_v_object(s, "user");
            tgl_value_free(v);
            {
                tgl_rbuf r;
                uint8_t junk[24];
                for (i = 0; i < sizeof junk; i++) junk[i] = (uint8_t)rnd();
                tgl_r_init(&r, junk, sizeof junk);
                v = NULL;
                if (tgl_schema_decode(s, &r, (rnd() & 1) ? "Foo" : NULL, &v) == TGL_OK) tgl_value_free(v);
            }
            tgl_schema_free(s);
        } else {
            CHECK(err[0] != 0 && memchr(err, 0, sizeof err));
        }
        free(ex);
    }
    printf("  fuzz parser: 150000 iterations, %zu schemas accepted\n", parsed);
    CHECK(parsed > 1000);
}

/* schema grande (~2600 righe): parse e ricerche devono essere rapidi */
static void test_big_schema(void)
{
    enum { N = 2600 };
    char *t = (char *)malloc((size_t)N * 160 + 64), *p;
    int i;
    clock_t t0;
    tgl_schema *s;
    char err[100];
    CHECK(t);
    p = t;
    p += sprintf(p, "// LAYER 158\n");
    for (i = 0; i < N; i++) {
        if (i % 7 == 0)
            p += sprintf(p, "ns%d.ctor%d flags:# a:int b:flags.0?string c:Vector<long> d:flags.1?true e:flags.2?Foo%d = ns%d.Type%d;\n", i % 13, i, i, i % 13, i);
        else if (i % 7 == 3)
            p += sprintf(p, "---functions---\nns%d.method%d x:bytes y:!X {X:Type} = Vector<Res%d>;\n---types---\n", i % 13, i, i);
        else
            p += sprintf(p, "ctor%d x:long y:string z:vector<bytes> = Type%d;\n", i, i % 300);
    }
    t0 = clock();
    s = tgl_schema_parse(t, (size_t)(p - t), err, sizeof err);
    CHECK(s);
    printf("  schema of %d lines: parse %.1f ms (ASan)\n", N, 1000.0 * (double)(clock() - t0) / CLOCKS_PER_SEC);
    CHECK((double)(clock() - t0) / CLOCKS_PER_SEC < 3.0);
    CHECK(tgl_schema_layer(s) == 158);
    for (i = 0; i < N; i++) {
        char nm[64];
        tgl_value *v;
        if (i % 7 == 0) sprintf(nm, "ns%d.ctor%d", i % 13, i);
        else if (i % 7 == 3) sprintf(nm, "ns%d.method%d", i % 13, i);
        else sprintf(nm, "ctor%d", i);
        v = tgl_v_object(s, nm);
        CHECK(v && strcmp(v->name, nm) == 0);
        tgl_value_free(v);
        if (i % 7 == 3) CHECK(tgl_schema_result_type(s, nm) != NULL);
    }
    CHECK(tgl_v_object(s, "ctor99999") == NULL);
    tgl_schema_free(s);
    free(t);
}

int main(void)
{
    char err[200];
    S = tgl_schema_parse(SCHEMA, sizeof SCHEMA - 1, err, sizeof err);
    if (!S) { fprintf(stderr, "test schema not valid: %s\n", err); return 1; }
    test_parse_ok();
    test_parse_errors();
    test_ids();
    test_encode_expected();
    test_decode_values();
    test_truncation();
    test_limits();
    test_gzip();
    test_ownership_and_errors();
    test_big_schema();
    test_fuzz_decode();
    test_fuzz_parser();
    tgl_schema_free(S);
    printf("test_schema: OK\n");
    return 0;
}
