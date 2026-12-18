/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Tests for core/tgl_crypto.c. Exits with a non-zero code at the first failure.
 * The vectors come from independent tools (python hashlib, `openssl enc -aes-256-ecb`
 * block by block for IGE, `openssl genrsa`, `openssl genpkey` modp_2048, a simulated SRP server in python).
 * The RSA key below is TEST ONLY, generated for this file: do not use it elsewhere. */
#include "tgl_crypto.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)

#define PBKDF2_1 "867f70cf1ade02cff3752599a3a53dc4af34c7a669815ae5d513554e1c8cf252c02d470a285a0501bad999bfe943c08f050235d7d68b1da55e63f73b60a57fce"
#define PBKDF2_2 "d197b1b33db0143e018b12f3d1d1479e6cdebdcc97c5c0f87f6902e072f457b5143f30602641b3d55cd335988cb36b84376060ecd532e039b742a239434af2d5"
#define PBKDF2_3 "ba78a2c18fe1f3cfffaba0f93ccf85fc342edf2c34ff439f928c464fe04ee9c43d6516594282bf31d9b80ba31d67e6d076cc2e45ba2d5c9d6bca44f288940c5d"
#define IGE_KEY "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f"
#define IGE_IV "6465666768696a6b6c6d6e6f707172737475767778797a7b7c7d7e7f80818283"
#define IGE_PT "030a11181f262d343b424950575e656c737a81888f969da4abb2b9c0c7ced5dce3eaf1f8ff060d141b222930373e454c535a61686f767d848b9299a0a7aeb5bcc3cad1d8dfe6edf4fb020910171e252c"
#define IGE_CT "b1558c09fe02f8becabd61286c912b60285bba5790d4828ea98199e7d606f40367ba8a99cffa54faa69ed9e90995e4eb67bb674b8e8584512e33bb540c0534cdcc7ac7f52edb3c85386715720a11b5a5"
#define IGE_Z_CT "dc95c078a2408989ad48a2149284208708c374848c228233c2b34f332bd2e9d3"
#define AK "05121f2c394653606d7a8794a1aebbc8d5e2effc091623303d4a5764717e8b98a5b2bfccd9e6f3000d1a2734414e5b6875828f9ca9b6c3d0ddeaf704111e2b3845525f6c798693a0adbac7d4e1eefb0815222f3c495663707d8a97a4b1becbd8e5f2ff0c192633404d5a6774818e9ba8b5c2cfdce9f603101d2a3744515e6b7885929facb9c6d3e0edfa0714212e3b4855626f7c8996a3b0bdcad7e4f1fe0b1825323f4c596673808d9aa7b4c1cedbe8f5020f1c293643505d6a7784919eabb8c5d2dfecf90613202d3a4754616e7b8895a2afbcc9d6e3f0fd0a1724313e4b5865727f8c99a6b3c0cddae7f4010e1b2835424f5c697683909daab7c4d1deebf8"
#define MK_PLAIN "01060b10151a1f24292e33383d42474c51565b60656a6f74797e83888d92979ca1a6abb0b5babfc4c9ced3d8dde2e7ec"
#define MK0 "af30fdb040e40cad8a21130d87428dcd"
#define MK_KEY0 "e31a2e72b2a8f4b188ed85daf2cf2ec9398d74de6d7a9d22ff842dab1df0a0a8"
#define MK_IV0 "e2a6c194e1436a196eed6002712bcd555e379305a956478889cbd7a814afff3c"
#define MK8 "dc3506266f6d35d46ad290f0a92709fc"
#define MK_KEY8 "4a7ee2e533cb2f4ac6464f89b04cfe3564fbb634f4e42192ea26a4620b548671"
#define MK_IV8 "b64dd3e05b0be7517da8867688db09d839aeca37eda3172d5a1bfeb3bc7e61f9"
#define RSA_N "e83ccb6230809d51a11e182fbfbb74a69f516bb9e71c73d91c7151aa8eed18ac010b167d4c129cf086141aa08ef26ccdf8ab600fe740d83358e83ac663542668355280b46133a6716bee6dff651d2e3f309c7b531d4a98c4a77ce0d3947d625e338191c14c5ea6b0b13b73a4ba1caab4b6855b25a85a568b005839ac8b3e0028008cf12cfb7649a7cd5d20f261c2832b5b2ec53fe985306693044ab5d2e2d12dd4dee4895bcb73efc92650667b9fc206eeff5520f3d0b2d9bca2a753aa28df90cbe8609fba16c147114eeab0c505fc2846e27dbdcff6b714da9a8184254eb844d019a7351713346fa7c9b110f9cca4756f6e4c2dee39540232ef117c9f92db4b"
#define RSA_D "2deb7b719e528808d0795161fba0d6b76d901d636459c1646015de0681fd4aa01412bbaf29c0126d12adddf7fa5bdffcb81b36c2de40799f69887dbaa5804999d8554862a247a2b51198d302295da43bd56253964317f16e0d0a09b07c4f70885cd9d556a9c19b671b9c3c49098dca8931ffdb5e6e53f281c89f29443f4212a875b7fd1b731ba3957cc435ef7701b42c40f627f31a1fc0ba89b7d25ba71f171fb31b39bae91b20c73643238873ed744bc32abe0a3f79b05f7d694a1319bccecac69048df1e5ce42d5b9285030391ec03cc50232fa8e62a268c40ca6fd6ca01abd3a98217823e7d25c5ec2d3689cad1cc392f256f55e7383b77594fbd309ff329"
#define DH_P "ffffffffffffffffc90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404ddef9519b3cd3a431b302b0a6df25f14374fe1356d6d51c245e485b576625e7ec6f44c42e9a637ed6b0bff5cb6f406b7edee386bfb5a899fa5ae9f24117c4b1fe649286651ece45b3dc2007cb8a163bf0598da48361c55d39a69163fa8fd24cf5f83655d23dca3ad961c62f356208552bb9ed529077096966d670c354e4abc9804f1746c08ca18217c32905e462e36ce3be39e772c180e86039b2783a2ec07a28fb5c55df06f4c52c9de2bcbf6955817183995497cea956ae515d2261898fa051015728e5a8aacaa68ffffffffffffffff"
#define DH_GOOD_MASK 0xfc
#define DH_X_LOW "00000000000000010000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"
#define DH_X_HIGH "fffffffffffffffec90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404ddef9519b3cd3a431b302b0a6df25f14374fe1356d6d51c245e485b576625e7ec6f44c42e9a637ed6b0bff5cb6f406b7edee386bfb5a899fa5ae9f24117c4b1fe649286651ece45b3dc2007cb8a163bf0598da48361c55d39a69163fa8fd24cf5f83655d23dca3ad961c62f356208552bb9ed529077096966d670c354e4abc9804f1746c08ca18217c32905e462e36ce3be39e772c180e86039b2783a2ec07a28fb5c55df06f4c52c9de2bcbf6955817183995497cea956ae515d2261898fa051015728e5a8aacaa68ffffffffffffffff"
#define DH_X_LOWM1 "0000000000000000ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff"
#define DH_X_HIGHP1 "fffffffffffffffec90fdaa22168c234c4c6628b80dc1cd129024e088a67cc74020bbea63b139b22514a08798e3404ddef9519b3cd3a431b302b0a6df25f14374fe1356d6d51c245e485b576625e7ec6f44c42e9a637ed6b0bff5cb6f406b7edee386bfb5a899fa5ae9f24117c4b1fe649286651ece45b3dc2007cb8a163bf0598da48361c55d39a69163fa8fd24cf5f83655d23dca3ad961c62f356208552bb9ed529077096966d670c354e4abc9804f1746c08ca18217c32905e462e36ce3be39e772c180e86039b2783a2ec07a28fb5c55df06f4c52c9de2bcbf6955817183995497cea956ae515d2261898fa051015728e5a8aacaa690000000000000000"
#define SRP_A_RAND "0b30557a9fc4e90e33587da2c7ec11365b80a5caef14395e83a8cdf2173c6186abd0f51a3f6489aed3f81d42678cb1d6fb20456a8fb4d9fe23486d92b7dc01264b7095badf04294e7398bde2072c51769bc0e50a2f54799ec3e80d32577ca1c6eb10355a7fa4c9ee13385d82a7ccf1163b6085aacff4193e6388add2f71c41668bb0d5fa1f44698eb3d8fd22476c91b6db00254a6f94b9de03284d7297bce1062b50759abfe4092e53789dc2e70c31567ba0c5ea0f34597ea3c8ed12375c81a6cbf0153a5f84a9cef3183d6287acd1f61b40658aafd4f91e43688db2d7fc21466b90b5daff24496e93b8dd02274c7196bbe0052a4f7499bee3082d52779cc1e6"
#define SRP_B "40dca7d028baa9cad0b15ce20ab387d6cabe05d9b048fc92953551996ebccd6177e42c54875b87b535caac05056fed72101fbf83f369e90413e5841cc6728749ee69ad0778ae3a7c306dcddcd8f19a8700b90de31daabcc6cdece828c0ff08c6576c6d696b163ac080a74db62eaf13b14c7af2245f4adb32d6f18b3e2b9cb57341be7d88ad1a45a88390f542702cd773687e6948b84afdcc371d7709c766ab477a307f5f61d2bcfda8493c38c6d48f55252cf2c7e9f7c0d7b659c0e76283c0f9ac9c92c5ab6aba6d3729b66520af67dd583e50bddad06cb6c11e82028fb77bf156f001ca7c8ac4f406a3380e53eea3d451462a32869fabbf2475fe2dae54d0cc"
#define SRP_A "65993a64670a8685c722844cb988e2bc6e090b93e70bfb603a9f844a9be889169e0d20f4bca4f6d35dc74e73c63176646061c392b0ae1db0f7bb9aa85637f3277829f543c61a1cf172de8084712942de086bddd3f4b75995ffeecfcd94e315ab14b3f7205ce860194bbcc6bb308839f938ca3834e73ef07fc3798ee4f15b4a20d4206592d681ddfbf8cfb3ff6d9fd06f78f03ebef28801cf1363bb2be20f1d6d929a85ea420ac48ad74023f14c5fe360938853b4cc35020ed6f67d7801c083111137bb977f8a0623b9f4ae10e1ac914407b9a11fd5df5f59677ac43866b2f9b11a3df003ed03fc292dbf3b4095b24530be95cc6b66d4efd904ce9bc6fff55c23"
#define SRP_M1 "1043b654be008896602bf9a17ad51b9d0cda19cef7b7d6b22f1cb4067a8d2140"
#define SRP_S1 "1e1f202122232425262728292a2b2c2d2e2f303132333435363738393a3b"
#define SRP_S2 "c8c9cacbcccdcecfd0d1d2d3d4d5d6d7d8d9dadbdcdddedfe0e1e2e3e4e5e6e7"
/* B len 256 */


static const char PUBN_PROD[] = "e8bb3305c0b52c6cf2afdf7637313489e63e05268e5badb601af417786472e5f93b85438968e20e6729a301c0afc121bf7151f834436f7fda680847a66bf64accec78ee21c0b316f0edafe2f41908da7bd1f4a5107638eeb67040ace472a14f90d9f7c2b7def99688ba3073adb5750bb02964902a359fe745d8170e36876d4fd8a5d41b2a76cbff9a13267eb9580b2d06d10357448d20d9da2191cb5d8c93982961cdfdeda629e37f1fb09a0722027696032fe61ed663db7a37f6f263d370f69db53a0dc0a1748bdaaff6209d5645485e6e001d1953255757e4b8e42813347b11da6ab500fd0ace7e6dfa3736199ccaf9397ed0745a427dcfa6cd67bcb1acff3";
static const char PUBN_TEST[] = "c8c11d635691fac091dd9489aedced2932aa8a0bcefef05fa800892d9b52ed03200865c9e97211cb2ee6c7ae96d3fb0e15aeffd66019b44a08a240cfdd2868a85e1f54d6fa5deaa041f6941ddf302690d61dc476385c2fa655142353cb4e4b59f6e5b6584db76fe8b1370263246c010c93d011014113ebdf987d093f9d37c2be48352d69a1683f8f6e6c2167983c761e3ab169fde5daaa12123fa1beab621e4da5935e9c198f82f35eae583a99386d8110ea6bd1abb0f568759f62694419ea5f69847c43462abef858b4cb5edc84e7b9226cd7bd7e183aa974a712c079dde85b9dc063b8a5c08e8f859c0ee5dcd824c7807f20153361a7f63cfd2a433a1be7f5";
static const struct { uint64_t pq; uint32_t p, q; } FACT[] = {
    {0x850b7aabULL, 35933u, 62119u},
    {0x7001d2f5ULL, 38713u, 48541u},
    {0x654af99e9dULL, 657911u, 661259u},
    {0x78c83fafd7ULL, 576287u, 900169u},
    {0x4f1046be3879ULL, 9071203u, 9583219u},
    {0x6d012585a039ULL, 10385257u, 11540561u},
    {0xb413d2ff9d6f27ULL, 189504349u, 267472979u},
    {0xc9409a95e1c13fULL, 218545967u, 259201777u},
    {0x15828561ae53cd1dULL, 1240430531u, 1249524127u},
    {0x18d5713d11008e6bULL, 1198458557u, 1493135431u},
    {0x2249e7f023584a0dULL, 1571865403u, 1571865431u},
    {0x226b0478ca584ed7ULL, 1574827253u, 1574827291u},
    {0x1101be61a7482247ULL, 1107009419u, 1107009461u},
    {0x3ffffff600000013ULL, 2147483629u, 2147483647u},
    {0x7ffffffc80000005ULL, 2147483647u, 4294967291u},
    {0x26f80a93dULL, 3u, 3486879167u},
};


static size_t unhex(const char *h, uint8_t *out, size_t max) {
    size_t n = strlen(h) / 2, i;
    CHECK(n <= max);
    for (i = 0; i < n; i++) {
        unsigned v;
        CHECK(sscanf(h + 2 * i, "%2x", &v) == 1);
        out[i] = (uint8_t)v;
    }
    return n;
}

static void hex_eq(const char *name, const uint8_t *got, size_t n, const char *expect) {
    uint8_t e[512];
    size_t en = unhex(expect, e, sizeof e);
    if (en != n || memcmp(e, got, n) != 0) { fprintf(stderr, "FAIL vettore %s\n", name); exit(1); }
}

static void test_wipe_ct(void) {
    uint8_t a[8] = {1, 2, 3, 4, 5, 6, 7, 8}, b[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    CHECK(tgl_ct_equal(a, b, 8) == 1);
    b[7] ^= 1;
    CHECK(tgl_ct_equal(a, b, 8) == 0);
    CHECK(tgl_ct_equal(a, b, 0) == 1);
    tgl_wipe(a, 8);
    CHECK(a[0] == 0 && a[7] == 0);
    tgl_wipe(NULL, 0);
}

static void test_random(void) {
    uint8_t a[1000], b[1000], z[1000];
    memset(z, 0, sizeof z);
    CHECK(tgl_random(a, sizeof a) == TGL_OK);
    CHECK(tgl_random(b, sizeof b) == TGL_OK);
    CHECK(memcmp(a, b, sizeof a) != 0);
    CHECK(memcmp(a, z, sizeof a) != 0);
    CHECK(tgl_random(NULL, 0) == TGL_OK);
    CHECK(tgl_random(NULL, 4) == TGL_ERR_ARG);
}

static void test_hash(void) {
    uint8_t h[64];
    tgl_slice s[3];
    s[0].p = "a"; s[0].n = 1; s[1].p = ""; s[1].n = 0; s[2].p = "bc"; s[2].n = 2;
    CHECK(tgl_sha256(s, 3, h) == TGL_OK);
    hex_eq("sha256abc", h, 32, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    CHECK(tgl_sha1(s, 3, h) == TGL_OK);
    hex_eq("sha1abc", h, 20, "a9993e364706816aba3e25717850c26c9cd0d89d");
    CHECK(tgl_sha256(NULL, 0, h) == TGL_OK);
    hex_eq("sha256empty", h, 32, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    CHECK(tgl_sha1(NULL, 0, h) == TGL_OK);
    hex_eq("sha1empty", h, 20, "da39a3ee5e6b4b0d3255bfef95601890afd80709");
    CHECK(tgl_sha256(NULL, 1, h) == TGL_ERR_ARG);
    CHECK(tgl_sha256(s, -1, h) == TGL_ERR_ARG);
    CHECK(tgl_pbkdf2_sha512((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 1, h) == TGL_OK);
    hex_eq("pbkdf2-1", h, 64, PBKDF2_1);
    CHECK(tgl_pbkdf2_sha512((const uint8_t *)"password", 8, (const uint8_t *)"salt", 4, 4096, h) == TGL_OK);
    hex_eq("pbkdf2-2", h, 64, PBKDF2_2);
    CHECK(tgl_pbkdf2_sha512(NULL, 0, NULL, 0, 3, h) == TGL_OK);
    hex_eq("pbkdf2-3", h, 64, PBKDF2_3);
    CHECK(tgl_pbkdf2_sha512((const uint8_t *)"a", 1, (const uint8_t *)"b", 1, 0, h) == TGL_ERR_ARG);
}

static void test_ige(void) {
    uint8_t key[32], iv[32], iv0[32], pt[80], ct[80], buf[80], z[32], zo[32];
    unhex(IGE_KEY, key, 32); unhex(IGE_IV, iv, 32); unhex(IGE_PT, pt, 80);
    memcpy(iv0, iv, 32);
    CHECK(tgl_aes_ige_encrypt(pt, ct, 80, key, iv) == TGL_OK);
    hex_eq("ige-ct", ct, 80, IGE_CT);
    CHECK(memcmp(iv, iv0, 32) == 0);
    CHECK(tgl_aes_ige_decrypt(ct, buf, 80, key, iv) == TGL_OK);
    CHECK(memcmp(buf, pt, 80) == 0);
    /* in-place */
    memcpy(buf, pt, 80);
    CHECK(tgl_aes_ige_encrypt(buf, buf, 80, key, iv) == TGL_OK);
    CHECK(memcmp(buf, ct, 80) == 0);
    CHECK(tgl_aes_ige_decrypt(buf, buf, 80, key, iv) == TGL_OK);
    CHECK(memcmp(buf, pt, 80) == 0);
    memset(z, 0, 32);
    CHECK(tgl_aes_ige_encrypt(z, zo, 32, z, z) == TGL_OK);
    hex_eq("ige-zero", zo, 32, IGE_Z_CT);
    CHECK(tgl_aes_ige_encrypt(pt, ct, 17, key, iv) == TGL_ERR_ARG);
    CHECK(tgl_aes_ige_encrypt(pt, ct, 0, key, iv) == TGL_OK);
}

static void test_factor(void) {
    uint32_t p, q;
    size_t i;
    CHECK(tgl_factor_pq(0x17ED48941A08F981ULL, &p, &q) == TGL_OK);
    CHECK(p == 0x494C553Bu && q == 0x53911073u);
    for (i = 0; i < sizeof FACT / sizeof FACT[0]; i++) {
        p = q = 0;
        CHECK(tgl_factor_pq(FACT[i].pq, &p, &q) == TGL_OK);
        CHECK(p == FACT[i].p && q == FACT[i].q);
    }
    CHECK(tgl_factor_pq(15, &p, &q) == TGL_OK && p == 3 && q == 5);
    CHECK(tgl_factor_pq(6, &p, &q) == TGL_OK && p == 2 && q == 3);
    CHECK(tgl_factor_pq(2ULL * 2147483647ULL, &p, &q) == TGL_OK && p == 2 && q == 2147483647u);
    /* pathological: an error, never a hang */
    CHECK(tgl_factor_pq(0, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(1, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(2, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(3, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(4, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(8, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(9, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(105, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(1000, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(2305843009213693951ULL, &p, &q) != TGL_OK);        /* 2^61-1 primo */
    CHECK(tgl_factor_pq(2147483647ULL * 2147483647ULL, &p, &q) != TGL_OK); /* quadrato */
    CHECK(tgl_factor_pq(1ULL << 63, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(UINT64_MAX, &p, &q) != TGL_OK);
    CHECK(tgl_factor_pq(4611686018427387903ULL, &p, &q) != TGL_OK); /* 2^62-1 = 3 * 715827883 * 2147483647: 3 fattori */
    CHECK(tgl_factor_pq(15, NULL, &q) == TGL_ERR_ARG);
}

static void test_fingerprint(void) {
    uint8_t n[256];
    uint64_t fp = 0;
    unhex(PUBN_PROD, n, 256);
    CHECK(tgl_rsa_fingerprint(n, 65537, &fp) == TGL_OK);
    CHECK(fp == 0xd09d1d85de64fd85ULL);
    unhex(PUBN_TEST, n, 256);
    CHECK(tgl_rsa_fingerprint(n, 65537, &fp) == TGL_OK);
    CHECK(fp == 0xb25898df208d2603ULL);
    CHECK(tgl_rsa_fingerprint(n, 0, &fp) == TGL_ERR_ARG);
}

static void test_rsa_pad(void) {
    tgl_rsa_key key;
    uint8_t d[256], data[144], out[256], out2[256], m[256], tk[32], h[32], dwh[224], dwp[192], zero_iv[32];
    tgl_slice sl[2];
    int round, i;
    memset(zero_iv, 0, 32);
    unhex(RSA_N, key.n, 256); key.e = 65537; key.fingerprint = 0;
    unhex(RSA_D, d, 256);
    for (i = 0; i < 144; i++) data[i] = (uint8_t)(i * 3 + 1);
    for (round = 0; round < 40; round++) {   /* repeated: also covers the "number >= n" branch if it happens */
        CHECK(tgl_rsa_pad_encrypt(&key, data, 144, out) == TGL_OK);
        CHECK(tgl_modexp(out, 256, d, key.n, m) == TGL_OK);
        /* m = temp_key_xor(32) + aes_encrypted(224) */
        sl[0].p = m + 32; sl[0].n = 224;
        CHECK(tgl_sha256(sl, 1, h) == TGL_OK);
        for (i = 0; i < 32; i++) tk[i] = (uint8_t)(m[i] ^ h[i]);
        CHECK(tgl_aes_ige_decrypt(m + 32, dwh, 224, tk, zero_iv) == TGL_OK);
        for (i = 0; i < 192; i++) dwp[i] = dwh[191 - i];       /* un-reverse */
        sl[0].p = tk; sl[0].n = 32; sl[1].p = dwp; sl[1].n = 192;
        CHECK(tgl_sha256(sl, 2, h) == TGL_OK);
        CHECK(memcmp(h, dwh + 192, 32) == 0);
        CHECK(memcmp(dwp, data, 144) == 0);
    }
    CHECK(tgl_rsa_pad_encrypt(&key, data, 144, out) == TGL_OK);
    CHECK(tgl_rsa_pad_encrypt(&key, data, 144, out2) == TGL_OK);
    CHECK(memcmp(out, out2, 256) != 0);               /* padding e temp_key casuali */
    CHECK(tgl_rsa_pad_encrypt(&key, data, 100, out) == TGL_OK);   /* dato corto */
    CHECK(tgl_modexp(out, 256, d, key.n, m) == TGL_OK);
    sl[0].p = m + 32; sl[0].n = 224;
    CHECK(tgl_sha256(sl, 1, h) == TGL_OK);
    for (i = 0; i < 32; i++) tk[i] = (uint8_t)(m[i] ^ h[i]);
    CHECK(tgl_aes_ige_decrypt(m + 32, dwh, 224, tk, zero_iv) == TGL_OK);
    for (i = 0; i < 192; i++) dwp[i] = dwh[191 - i];
    CHECK(memcmp(dwp, data, 100) == 0);
    CHECK(tgl_rsa_pad_encrypt(&key, data, 145, out) == TGL_ERR_ARG);
    key.n[0] = 0;
    CHECK(tgl_rsa_pad_encrypt(&key, data, 144, out) == TGL_ERR_ARG);
}

static void set_g(uint8_t *x, uint8_t v) { memset(x, 0, 256); x[255] = v; }

static void test_dh(void) {
    uint8_t p[256], bad[256], x[256], r[256], e[256], one[256];
    int g;
    unhex(DH_P, p, 256);
    for (g = 2; g <= 7; g++) {
        int want = (DH_GOOD_MASK >> g) & 1;
        CHECK((tgl_dh_check_params(p, g) == TGL_OK) == want);
    }
    CHECK(tgl_dh_check_params(p, 2) == TGL_OK);
    CHECK(tgl_dh_check_params(p, 0) == TGL_ERR_SECURITY);
    CHECK(tgl_dh_check_params(p, 1) == TGL_ERR_SECURITY);
    CHECK(tgl_dh_check_params(p, 8) == TGL_ERR_SECURITY);
    CHECK(tgl_dh_check_params(p, -2) == TGL_ERR_SECURITY);
    memcpy(bad, p, 256); bad[200] ^= 0x10;        /* primo flippato (stessi residui mod 8/3/...: bit alto) */
    CHECK(tgl_dh_check_params(bad, 2) == TGL_ERR_SECURITY);
    memcpy(bad, p, 256); bad[255] ^= 0x02;        /* p+-2: composite or not safe */
    CHECK(tgl_dh_check_params(bad, 4) == TGL_ERR_SECURITY);
    memcpy(bad, p, 256); bad[0] = 0x7f;           /* 2047 bit */
    CHECK(tgl_dh_check_params(bad, 4) == TGL_ERR_SECURITY);
    memcpy(bad, p, 256); bad[255] = 0xfe;         /* pari */
    CHECK(tgl_dh_check_params(bad, 4) == TGL_ERR_SECURITY);
    /* p = (p-1)/2 not prime but p prime? cannot be built without generating primes: covered by the bit flips */

    /* public */
    memset(x, 0, 256);
    CHECK(tgl_dh_check_public(p, x) == TGL_ERR_SECURITY);                 /* 0 */
    set_g(x, 1);
    CHECK(tgl_dh_check_public(p, x) == TGL_ERR_SECURITY);                 /* 1 */
    memcpy(x, p, 256); x[255] -= 1;
    CHECK(tgl_dh_check_public(p, x) == TGL_ERR_SECURITY);                 /* p-1 */
    CHECK(tgl_dh_check_public(p, p) == TGL_ERR_SECURITY);                 /* p */
    memcpy(x, p, 256); x[255] += 1;
    CHECK(tgl_dh_check_public(p, x) == TGL_ERR_SECURITY);                 /* p+1 */
    memset(x, 0xff, 256);
    CHECK(tgl_dh_check_public(p, x) == TGL_ERR_SECURITY);                 /* > p */
    unhex(DH_X_LOWM1, x, 256);
    CHECK(tgl_dh_check_public(p, x) == TGL_ERR_SECURITY);                 /* 2^1984-1 */
    unhex(DH_X_HIGHP1, x, 256);
    CHECK(tgl_dh_check_public(p, x) == TGL_ERR_SECURITY);                 /* p-2^1984+1 */
    unhex(DH_X_LOW, x, 256);
    CHECK(tgl_dh_check_public(p, x) == TGL_OK);                           /* limite incluso */
    unhex(DH_X_HIGH, x, 256);
    CHECK(tgl_dh_check_public(p, x) == TGL_OK);
    unhex(SRP_A, x, 256);
    CHECK(tgl_dh_check_public(p, x) == TGL_OK);

    /* modexp */
    memset(e, 0, 256); e[255] = 5;
    CHECK(tgl_modexp((const uint8_t *)"\x02", 1, e, p, r) == TGL_OK);
    set_g(one, 32);
    CHECK(memcmp(r, one, 256) == 0);                                      /* 2^5 = 32 */
    memcpy(e, p, 256); e[255] -= 1;                                       /* Fermat: 3^(p-1) = 1 */
    CHECK(tgl_modexp((const uint8_t *)"\x03", 1, e, p, r) == TGL_OK);
    set_g(one, 1);
    CHECK(memcmp(r, one, 256) == 0);
    CHECK(tgl_modexp((const uint8_t *)"\x03", 1, e, bad, r) == TGL_ERR_ARG);  /* modulo pari */
}

static void test_msg_key(void) {
    uint8_t ak[256], pl[48], mk[16], k[32], iv[32];
    int x;
    unhex(AK, ak, 256); unhex(MK_PLAIN, pl, 48);
    CHECK(tgl_msg_key(ak, pl, 48, 0, mk) == TGL_OK);
    hex_eq("mk0", mk, 16, MK0);
    CHECK(tgl_msg_aes(ak, mk, 0, k, iv) == TGL_OK);
    hex_eq("mkkey0", k, 32, MK_KEY0); hex_eq("mkiv0", iv, 32, MK_IV0);
    x = 8;
    CHECK(tgl_msg_key(ak, pl, 48, x, mk) == TGL_OK);
    hex_eq("mk8", mk, 16, MK8);
    CHECK(tgl_msg_aes(ak, mk, x, k, iv) == TGL_OK);
    hex_eq("mkkey8", k, 32, MK_KEY8); hex_eq("mkiv8", iv, 32, MK_IV8);
    CHECK(tgl_msg_key(ak, pl, 48, 4, mk) == TGL_ERR_ARG);
}

static void test_srp(void) {
    uint8_t p[256], B[256], a[256], A[256], M1[32], expA[256], expM[32], s1[32], s2[32], B2[256], A2[256], M2[32], bshort[256];
    const char *pw = "correct horse battery staple";
    size_t pwl = strlen(pw), i;
    unhex(DH_P, p, 256); unhex(SRP_B, B, 256); unhex(SRP_A_RAND, a, 256);
    unhex(SRP_A, expA, 256); unhex(SRP_M1, expM, 32); unhex(SRP_S1, s1, 32); unhex(SRP_S2, s2, 32);
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 2, p, B, 256, a, A, M1) == TGL_OK);
    CHECK(memcmp(A, expA, 256) == 0);
    CHECK(memcmp(M1, expM, 32) == 0);
    /* srp_B shorter than 256 bytes: right-aligned with zeros (here B>>8, valid but different) */
    memset(bshort, 0, 256);
    memcpy(bshort + 1, B, 255);
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 2, p, bshort + 1, 255, a, A2, M2) == TGL_OK);
    CHECK(memcmp(M2, expM, 32) != 0);
    /* B with explicit leading zeros equals B at 256 bytes */
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 2, p, bshort, 256, a, A2, M2) == TGL_OK);
    CHECK(memcmp(M2, expM, 32) != 0);
    /* invalid parameters */
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 8, p, B, 256, a, A2, M2) == TGL_ERR_SECURITY);
    memcpy(B2, p, 256); B2[255] -= 1;
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 2, p, B2, 256, a, A2, M2) == TGL_ERR_SECURITY);
    memset(B2, 0, 256);
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 2, p, B2, 256, a, A2, M2) == TGL_ERR_SECURITY);
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 2, p, B, 0, a, A2, M2) == TGL_ERR_SECURITY);
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 2, p, B, 257, a, A2, M2) == TGL_ERR_SECURITY);
    /* a supplied out of range: a = 0 -> A = 1 */
    memset(B2, 0, 256);
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 2, p, B, 256, B2, A2, M2) == TGL_ERR_ARG);
    for (i = 0; i < 256; i++) CHECK(A2[i] == 0);
    /* password diversa -> M1 diversa, A uguale */
    CHECK(tgl_srp_compute((const uint8_t *)"x", 1, s1, 30, s2, 32, 2, p, B, 256, a, A2, M2) == TGL_OK);
    CHECK(memcmp(A2, A, 256) == 0 && memcmp(M2, M1, 32) != 0);
    /* random a: A in range and different between calls */
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 2, p, B, 256, NULL, A, M1) == TGL_OK);
    CHECK(tgl_srp_compute((const uint8_t *)pw, pwl, s1, 30, s2, 32, 2, p, B, 256, NULL, A2, M2) == TGL_OK);
    CHECK(memcmp(A, A2, 256) != 0);
    CHECK(tgl_dh_check_public(p, A) == TGL_OK);
}

/* Telegram's known prime passes the full check, and only with g = 3, 4, 7. */
static void test_known_prime(void) {
    uint8_t p[256];
    int g;
    CHECK(tgl_dh_check_params_full(tgl_known_prime, 3, 0) == TGL_OK);
    for (g = 0; g <= 8; g++)
        CHECK(tgl_dh_check_params(tgl_known_prime, g) == ((g == 3 || g == 4 || g == 7) ? TGL_OK : TGL_ERR_SECURITY));
    memcpy(p, tgl_known_prime, 256);
    p[200] ^= 0x10;                         /* one bit different: no shortcut */
    CHECK(tgl_dh_check_params(p, 4) == TGL_ERR_SECURITY);
}

int main(void) {
    test_wipe_ct();
    test_random();
    test_hash();
    test_ige();
    test_factor();
    test_fingerprint();
    test_rsa_pad();
    test_msg_key();
    test_dh();
    test_known_prime();
    test_srp();
    puts("test_crypto: OK");
    return 0;
}
