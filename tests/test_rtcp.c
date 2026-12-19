/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Host tests for core/tgl_rtcp.c: reception statistics (loss, extended sequence, jitter) against hand-computed numbers, the exact bytes
 * of SR / RR with a report block (RFC 3550 section 6.4), the parser on compound packets, round-trip arithmetic and a fuzz loop. */
#include "tgl_common.h"
#include "tgl_rtcp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void check_fail(const char *f, int l, const char *e) { fprintf(stderr, "FAIL %s:%d: %s\n", f, l, e); exit(1); }
#define CHECK(c) do { if (!(c)) check_fail(__FILE__, __LINE__, #c); } while (0)
static uint32_t rd32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static void test_stats_and_build(void)
{
    tgl_rtcp_rx rx;
    uint8_t out[128];
    tgl_rtcp_tx tx = { 0, 0, 0 };
    size_t n;
    int i;
    tgl_rtcp_rx_init(&rx, 48000);
    CHECK(tgl_rtcp_build(out, 8, 1, &tx, &rx, 0, 0) == 8);               /* RR without a report block */
    CHECK(out[0] == 0x80 && out[1] == 201 && out[2] == 0 && out[3] == 1 && rd32(out + 4) == 1);
    tgl_rtcp_rx_start(&rx, 0xAABBCCDD);
    /* 100 packets 20 ms apart, every 10th lost (seq 65530 start: crosses the wrap), perfect timing: jitter 0 */
    for (i = 0; i < 100; i++) {
        if (i % 10 == 9) continue;
        tgl_rtcp_rx_packet(&rx, (uint16_t)(65530 + i), 1000u + 960u * (uint32_t)i, 5000 + 20 * i);
    }
    CHECK(tgl_rtcp_rx_extended_seq(&rx) == 65530u + 98u);                /* the highest sequence number is 65530 + 98 = 4 + 65536 * 1 -> cycles 1 */
    CHECK(rx.received == 90 && tgl_rtcp_rx_jitter(&rx) == 0);
    rx.lsr = 0x12345678; rx.lsr_at_ms = 10000;
    tx.packets = 7; tx.octets = 700; tx.rtp_ts = 99999;
    n = tgl_rtcp_build(out, sizeof out, 0x11223344, &tx, &rx, 10500, 0x0000000100000002ull);
    CHECK(n == 8 + 20 + 24);
    CHECK(out[0] == 0x81 && out[1] == 200 && ((out[2] << 8) | out[3]) == (int)(n / 4 - 1));
    CHECK(rd32(out + 4) == 0x11223344 && rd32(out + 8) == 1 && rd32(out + 12) == 2 && rd32(out + 16) == 99999 && rd32(out + 20) == 7 && rd32(out + 24) == 700);
    CHECK(rd32(out + 28) == 0xAABBCCDD);
    CHECK(out[32] == 23);                                                 /* 9 lost of 99 expected: 9 / 99 * 256 = 23.27 */
    CHECK((rd32(out + 32) & 0xffffff) == 9);                              /* cumulative lost: expected 99 - received 90 */
    CHECK(rd32(out + 36) == 65530u + 98u && rd32(out + 40) == 0 && rd32(out + 44) == 0x12345678);
    CHECK(rd32(out + 48) == (uint32_t)(500 * 65536 / 1000));              /* 500 ms since the SR */
    /* the interval counters moved on: nothing lost since */
    for (i = 99; i < 110; i++) tgl_rtcp_rx_packet(&rx, (uint16_t)(65530 + i), 1000u + 960u * (uint32_t)i, 5000 + 20 * i);
    n = tgl_rtcp_build(out, sizeof out, 1, NULL, &rx, 11000, 0);
    CHECK(n == 8 + 24 && out[1] == 201 && out[32 - 20] == 0);
    CHECK(tgl_rtcp_build(out, 20, 1, &tx, &rx, 0, 0) == 0);              /* too small */
}

static void test_jitter_estimate(void)
{
    tgl_rtcp_rx rx;
    int i;
    tgl_rtcp_rx_init(&rx, 48000);
    tgl_rtcp_rx_start(&rx, 1);
    for (i = 0; i < 400; i++) tgl_rtcp_rx_packet(&rx, (uint16_t)i, 960u * (uint32_t)i, 20 * i + (i % 2 ? 10 : 0));   /* +-10 ms alternating */
    /* |D| = 480 ticks on every step: the estimate converges to 480 */
    CHECK(tgl_rtcp_rx_jitter(&rx) > 440 && tgl_rtcp_rx_jitter(&rx) < 500);
}

static void test_parse(void)
{
    uint8_t buf[200];
    tgl_rtcp_info in;
    tgl_rtcp_rx rx;
    tgl_rtcp_tx tx = { 5, 500, 123 };
    size_t n, m;
    int i;
    tgl_rtcp_rx_init(&rx, 48000); tgl_rtcp_rx_start(&rx, 0x01020304);
    for (i = 0; i < 10; i++) tgl_rtcp_rx_packet(&rx, (uint16_t)i, 960u * (uint32_t)i, 20 * i);
    n = tgl_rtcp_build(buf, sizeof buf, 0x0a0b0c0d, &tx, &rx, 1000, 0x00000005AABBCCDDull);
    CHECK(tgl_rtcp_parse(buf, n, 0x01020304, &in) == TGL_OK);
    CHECK(in.have_sr && in.sr_ssrc == 0x0a0b0c0d && in.sr_mid32 == ((0x0005u << 16) | 0xAABB) && in.have_report && in.fraction_lost == 0 && in.packets == 1);
    CHECK(tgl_rtcp_parse(buf, n, 0x99, &in) == TGL_OK && !in.have_report);                     /* a report about another stream */
    /* compound: RR + SDES-like (pt 202) + BYE */
    m = tgl_rtcp_build(buf, sizeof buf, 7, NULL, NULL, 0, 0);
    buf[m] = 0x81; buf[m + 1] = 202; buf[m + 2] = 0; buf[m + 3] = 1; memset(buf + m + 4, 0, 4); m += 8;
    buf[m] = 0x81; buf[m + 1] = 203; buf[m + 2] = 0; buf[m + 3] = 1; memset(buf + m + 4, 0, 4); m += 8;
    CHECK(tgl_rtcp_parse(buf, m, 1, &in) == TGL_OK && in.bye && in.packets == 3 && !in.have_sr);
    /* bad lengths */
    CHECK(tgl_rtcp_parse(buf, m - 1, 1, &in) != TGL_OK);
    CHECK(tgl_rtcp_parse(buf, 3, 1, &in) != TGL_OK && tgl_rtcp_parse(NULL, 8, 1, &in) != TGL_OK);
    buf[0] = 0x40;
    CHECK(tgl_rtcp_parse(buf, m, 1, &in) != TGL_OK);                                           /* version 1 */
    /* round trip: SR got at NTP-mid 1.0 s, answer 0.25 s later, held 0.1 s by the peer -> 150 ms */
    CHECK(tgl_rtcp_rtt_ms(65536 + 16384, 65536, 6554) >= 149 && tgl_rtcp_rtt_ms(65536 + 16384, 65536, 6554) <= 151);
    CHECK(tgl_rtcp_rtt_ms(1000, 0, 0) == -1 && tgl_rtcp_rtt_ms(10, 65536, 0) == -1);
}

static void test_fuzz(void)
{
    uint8_t b[300];
    tgl_rtcp_info in;
    unsigned seed = 12345;
    int it, i, ok = 0;
    for (it = 0; it < 200000; it++) {
        size_t n;
        seed = seed * 1664525u + 1013904223u;
        n = (seed % 30) * 4;
        for (i = 0; i < (int)n; i++) { seed = seed * 1664525u + 1013904223u; b[i] = (uint8_t)(seed >> 24); }
        if (it % 2 && n >= 8) { b[0] = (uint8_t)(0x80 | (b[0] & 0x1f)); b[1] = (uint8_t)(200 + b[1] % 4); b[2] = 0; b[3] = (uint8_t)(n / 4 - 1); }
        if (tgl_rtcp_parse(b, n, 5, &in) == TGL_OK) ok++;
    }
    CHECK(ok > 100);
}

int main(void)
{
    test_stats_and_build();
    test_jitter_estimate();
    test_parse();
    test_fuzz();
    printf("test_rtcp: ok\n");
    return 0;
}
