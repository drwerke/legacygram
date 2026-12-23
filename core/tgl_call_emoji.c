/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors; the table itself comes from the Telegram clients (GPL, see THIRD_PARTY.md) */
/* Call key verification emoji: the 333-entry table of the official clients, as UTF-8.
 * Source: Telegram for Android, TMessagesProj/src/main/java/org/telegram/messenger/voip/EncryptionKeyEmojifier.java
 * (pinned commit d62d2ed5ec2e1c565f771edce40f8340ab085a9b, array "emojis", 333 entries, same order), the file that
 * https://core.telegram.org/api/end-to-end/group-calls links for the fingerprint table. Telegram Android is GPLv2-or-later.
 * The same table is in Telegram Desktop (calls_emoji_fingerprint.cpp, GPLv3 with OpenSSL exception).
 * The list of code points is a fact of the protocol (the two peers must agree on it); the order must not change. */
#include "tgl_call_emoji.h"

static const char *const tbl[TGL_CALL_EMOJI_COUNT] = {
    /*  0*/ "\xf0\x9f\x98\x89", /* U+1F609 */
    /*  1*/ "\xf0\x9f\x98\x8d", /* U+1F60D */
    /*  2*/ "\xf0\x9f\x98\x9b", /* U+1F61B */
    /*  3*/ "\xf0\x9f\x98\xad", /* U+1F62D */
    /*  4*/ "\xf0\x9f\x98\xb1", /* U+1F631 */
    /*  5*/ "\xf0\x9f\x98\xa1", /* U+1F621 */
    /*  6*/ "\xf0\x9f\x98\x8e", /* U+1F60E */
    /*  7*/ "\xf0\x9f\x98\xb4", /* U+1F634 */
    /*  8*/ "\xf0\x9f\x98\xb5", /* U+1F635 */
    /*  9*/ "\xf0\x9f\x98\x88", /* U+1F608 */
    /* 10*/ "\xf0\x9f\x98\xac", /* U+1F62C */
    /* 11*/ "\xf0\x9f\x98\x87", /* U+1F607 */
    /* 12*/ "\xf0\x9f\x98\x8f", /* U+1F60F */
    /* 13*/ "\xf0\x9f\x91\xae", /* U+1F46E */
    /* 14*/ "\xf0\x9f\x91\xb7", /* U+1F477 */
    /* 15*/ "\xf0\x9f\x92\x82", /* U+1F482 */
    /* 16*/ "\xf0\x9f\x91\xb6", /* U+1F476 */
    /* 17*/ "\xf0\x9f\x91\xa8", /* U+1F468 */
    /* 18*/ "\xf0\x9f\x91\xa9", /* U+1F469 */
    /* 19*/ "\xf0\x9f\x91\xb4", /* U+1F474 */
    /* 20*/ "\xf0\x9f\x91\xb5", /* U+1F475 */
    /* 21*/ "\xf0\x9f\x98\xbb", /* U+1F63B */
    /* 22*/ "\xf0\x9f\x98\xbd", /* U+1F63D */
    /* 23*/ "\xf0\x9f\x99\x80", /* U+1F640 */
    /* 24*/ "\xf0\x9f\x91\xba", /* U+1F47A */
    /* 25*/ "\xf0\x9f\x99\x88", /* U+1F648 */
    /* 26*/ "\xf0\x9f\x99\x89", /* U+1F649 */
    /* 27*/ "\xf0\x9f\x99\x8a", /* U+1F64A */
    /* 28*/ "\xf0\x9f\x92\x80", /* U+1F480 */
    /* 29*/ "\xf0\x9f\x91\xbd", /* U+1F47D */
    /* 30*/ "\xf0\x9f\x92\xa9", /* U+1F4A9 */
    /* 31*/ "\xf0\x9f\x94\xa5", /* U+1F525 */
    /* 32*/ "\xf0\x9f\x92\xa5", /* U+1F4A5 */
    /* 33*/ "\xf0\x9f\x92\xa4", /* U+1F4A4 */
    /* 34*/ "\xf0\x9f\x91\x82", /* U+1F442 */
    /* 35*/ "\xf0\x9f\x91\x80", /* U+1F440 */
    /* 36*/ "\xf0\x9f\x91\x83", /* U+1F443 */
    /* 37*/ "\xf0\x9f\x91\x85", /* U+1F445 */
    /* 38*/ "\xf0\x9f\x91\x84", /* U+1F444 */
    /* 39*/ "\xf0\x9f\x91\x8d", /* U+1F44D */
    /* 40*/ "\xf0\x9f\x91\x8e", /* U+1F44E */
    /* 41*/ "\xf0\x9f\x91\x8c", /* U+1F44C */
    /* 42*/ "\xf0\x9f\x91\x8a", /* U+1F44A */
    /* 43*/ "\xe2\x9c\x8c", /* U+270C */
    /* 44*/ "\xe2\x9c\x8b", /* U+270B */
    /* 45*/ "\xf0\x9f\x91\x90", /* U+1F450 */
    /* 46*/ "\xf0\x9f\x91\x86", /* U+1F446 */
    /* 47*/ "\xf0\x9f\x91\x87", /* U+1F447 */
    /* 48*/ "\xf0\x9f\x91\x89", /* U+1F449 */
    /* 49*/ "\xf0\x9f\x91\x88", /* U+1F448 */
    /* 50*/ "\xf0\x9f\x99\x8f", /* U+1F64F */
    /* 51*/ "\xf0\x9f\x91\x8f", /* U+1F44F */
    /* 52*/ "\xf0\x9f\x92\xaa", /* U+1F4AA */
    /* 53*/ "\xf0\x9f\x9a\xb6", /* U+1F6B6 */
    /* 54*/ "\xf0\x9f\x8f\x83", /* U+1F3C3 */
    /* 55*/ "\xf0\x9f\x92\x83", /* U+1F483 */
    /* 56*/ "\xf0\x9f\x91\xab", /* U+1F46B */
    /* 57*/ "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa6", /* U+1F468 U+200D U+1F469 U+200D U+1F466 */
    /* 58*/ "\xf0\x9f\x91\xac", /* U+1F46C */
    /* 59*/ "\xf0\x9f\x91\xad", /* U+1F46D */
    /* 60*/ "\xf0\x9f\x92\x85", /* U+1F485 */
    /* 61*/ "\xf0\x9f\x8e\xa9", /* U+1F3A9 */
    /* 62*/ "\xf0\x9f\x91\x91", /* U+1F451 */
    /* 63*/ "\xf0\x9f\x91\x92", /* U+1F452 */
    /* 64*/ "\xf0\x9f\x91\x9f", /* U+1F45F */
    /* 65*/ "\xf0\x9f\x91\x9e", /* U+1F45E */
    /* 66*/ "\xf0\x9f\x91\xa0", /* U+1F460 */
    /* 67*/ "\xf0\x9f\x91\x95", /* U+1F455 */
    /* 68*/ "\xf0\x9f\x91\x97", /* U+1F457 */
    /* 69*/ "\xf0\x9f\x91\x96", /* U+1F456 */
    /* 70*/ "\xf0\x9f\x91\x99", /* U+1F459 */
    /* 71*/ "\xf0\x9f\x91\x9c", /* U+1F45C */
    /* 72*/ "\xf0\x9f\x91\x93", /* U+1F453 */
    /* 73*/ "\xf0\x9f\x8e\x80", /* U+1F380 */
    /* 74*/ "\xf0\x9f\x92\x84", /* U+1F484 */
    /* 75*/ "\xf0\x9f\x92\x9b", /* U+1F49B */
    /* 76*/ "\xf0\x9f\x92\x99", /* U+1F499 */
    /* 77*/ "\xf0\x9f\x92\x9c", /* U+1F49C */
    /* 78*/ "\xf0\x9f\x92\x9a", /* U+1F49A */
    /* 79*/ "\xf0\x9f\x92\x8d", /* U+1F48D */
    /* 80*/ "\xf0\x9f\x92\x8e", /* U+1F48E */
    /* 81*/ "\xf0\x9f\x90\xb6", /* U+1F436 */
    /* 82*/ "\xf0\x9f\x90\xba", /* U+1F43A */
    /* 83*/ "\xf0\x9f\x90\xb1", /* U+1F431 */
    /* 84*/ "\xf0\x9f\x90\xad", /* U+1F42D */
    /* 85*/ "\xf0\x9f\x90\xb9", /* U+1F439 */
    /* 86*/ "\xf0\x9f\x90\xb0", /* U+1F430 */
    /* 87*/ "\xf0\x9f\x90\xb8", /* U+1F438 */
    /* 88*/ "\xf0\x9f\x90\xaf", /* U+1F42F */
    /* 89*/ "\xf0\x9f\x90\xa8", /* U+1F428 */
    /* 90*/ "\xf0\x9f\x90\xbb", /* U+1F43B */
    /* 91*/ "\xf0\x9f\x90\xb7", /* U+1F437 */
    /* 92*/ "\xf0\x9f\x90\xae", /* U+1F42E */
    /* 93*/ "\xf0\x9f\x90\x97", /* U+1F417 */
    /* 94*/ "\xf0\x9f\x90\xb4", /* U+1F434 */
    /* 95*/ "\xf0\x9f\x90\x91", /* U+1F411 */
    /* 96*/ "\xf0\x9f\x90\x98", /* U+1F418 */
    /* 97*/ "\xf0\x9f\x90\xbc", /* U+1F43C */
    /* 98*/ "\xf0\x9f\x90\xa7", /* U+1F427 */
    /* 99*/ "\xf0\x9f\x90\xa5", /* U+1F425 */
    /*100*/ "\xf0\x9f\x90\x94", /* U+1F414 */
    /*101*/ "\xf0\x9f\x90\x8d", /* U+1F40D */
    /*102*/ "\xf0\x9f\x90\xa2", /* U+1F422 */
    /*103*/ "\xf0\x9f\x90\x9b", /* U+1F41B */
    /*104*/ "\xf0\x9f\x90\x9d", /* U+1F41D */
    /*105*/ "\xf0\x9f\x90\x9c", /* U+1F41C */
    /*106*/ "\xf0\x9f\x90\x9e", /* U+1F41E */
    /*107*/ "\xf0\x9f\x90\x8c", /* U+1F40C */
    /*108*/ "\xf0\x9f\x90\x99", /* U+1F419 */
    /*109*/ "\xf0\x9f\x90\x9a", /* U+1F41A */
    /*110*/ "\xf0\x9f\x90\x9f", /* U+1F41F */
    /*111*/ "\xf0\x9f\x90\xac", /* U+1F42C */
    /*112*/ "\xf0\x9f\x90\x8b", /* U+1F40B */
    /*113*/ "\xf0\x9f\x90\x90", /* U+1F410 */
    /*114*/ "\xf0\x9f\x90\x8a", /* U+1F40A */
    /*115*/ "\xf0\x9f\x90\xab", /* U+1F42B */
    /*116*/ "\xf0\x9f\x8d\x80", /* U+1F340 */
    /*117*/ "\xf0\x9f\x8c\xb9", /* U+1F339 */
    /*118*/ "\xf0\x9f\x8c\xbb", /* U+1F33B */
    /*119*/ "\xf0\x9f\x8d\x81", /* U+1F341 */
    /*120*/ "\xf0\x9f\x8c\xbe", /* U+1F33E */
    /*121*/ "\xf0\x9f\x8d\x84", /* U+1F344 */
    /*122*/ "\xf0\x9f\x8c\xb5", /* U+1F335 */
    /*123*/ "\xf0\x9f\x8c\xb4", /* U+1F334 */
    /*124*/ "\xf0\x9f\x8c\xb3", /* U+1F333 */
    /*125*/ "\xf0\x9f\x8c\x9e", /* U+1F31E */
    /*126*/ "\xf0\x9f\x8c\x9a", /* U+1F31A */
    /*127*/ "\xf0\x9f\x8c\x99", /* U+1F319 */
    /*128*/ "\xf0\x9f\x8c\x8e", /* U+1F30E */
    /*129*/ "\xf0\x9f\x8c\x8b", /* U+1F30B */
    /*130*/ "\xe2\x9a\xa1", /* U+26A1 */
    /*131*/ "\xe2\x98\x94", /* U+2614 */
    /*132*/ "\xe2\x9d\x84", /* U+2744 */
    /*133*/ "\xe2\x9b\x84", /* U+26C4 */
    /*134*/ "\xf0\x9f\x8c\x80", /* U+1F300 */
    /*135*/ "\xf0\x9f\x8c\x88", /* U+1F308 */
    /*136*/ "\xf0\x9f\x8c\x8a", /* U+1F30A */
    /*137*/ "\xf0\x9f\x8e\x93", /* U+1F393 */
    /*138*/ "\xf0\x9f\x8e\x86", /* U+1F386 */
    /*139*/ "\xf0\x9f\x8e\x83", /* U+1F383 */
    /*140*/ "\xf0\x9f\x91\xbb", /* U+1F47B */
    /*141*/ "\xf0\x9f\x8e\x85", /* U+1F385 */
    /*142*/ "\xf0\x9f\x8e\x84", /* U+1F384 */
    /*143*/ "\xf0\x9f\x8e\x81", /* U+1F381 */
    /*144*/ "\xf0\x9f\x8e\x88", /* U+1F388 */
    /*145*/ "\xf0\x9f\x94\xae", /* U+1F52E */
    /*146*/ "\xf0\x9f\x8e\xa5", /* U+1F3A5 */
    /*147*/ "\xf0\x9f\x93\xb7", /* U+1F4F7 */
    /*148*/ "\xf0\x9f\x92\xbf", /* U+1F4BF */
    /*149*/ "\xf0\x9f\x92\xbb", /* U+1F4BB */
    /*150*/ "\xe2\x98\x8e", /* U+260E */
    /*151*/ "\xf0\x9f\x93\xa1", /* U+1F4E1 */
    /*152*/ "\xf0\x9f\x93\xba", /* U+1F4FA */
    /*153*/ "\xf0\x9f\x93\xbb", /* U+1F4FB */
    /*154*/ "\xf0\x9f\x94\x89", /* U+1F509 */
    /*155*/ "\xf0\x9f\x94\x94", /* U+1F514 */
    /*156*/ "\xe2\x8f\xb3", /* U+23F3 */
    /*157*/ "\xe2\x8f\xb0", /* U+23F0 */
    /*158*/ "\xe2\x8c\x9a", /* U+231A */
    /*159*/ "\xf0\x9f\x94\x92", /* U+1F512 */
    /*160*/ "\xf0\x9f\x94\x91", /* U+1F511 */
    /*161*/ "\xf0\x9f\x94\x8e", /* U+1F50E */
    /*162*/ "\xf0\x9f\x92\xa1", /* U+1F4A1 */
    /*163*/ "\xf0\x9f\x94\xa6", /* U+1F526 */
    /*164*/ "\xf0\x9f\x94\x8c", /* U+1F50C */
    /*165*/ "\xf0\x9f\x94\x8b", /* U+1F50B */
    /*166*/ "\xf0\x9f\x9a\xbf", /* U+1F6BF */
    /*167*/ "\xf0\x9f\x9a\xbd", /* U+1F6BD */
    /*168*/ "\xf0\x9f\x94\xa7", /* U+1F527 */
    /*169*/ "\xf0\x9f\x94\xa8", /* U+1F528 */
    /*170*/ "\xf0\x9f\x9a\xaa", /* U+1F6AA */
    /*171*/ "\xf0\x9f\x9a\xac", /* U+1F6AC */
    /*172*/ "\xf0\x9f\x92\xa3", /* U+1F4A3 */
    /*173*/ "\xf0\x9f\x94\xab", /* U+1F52B */
    /*174*/ "\xf0\x9f\x94\xaa", /* U+1F52A */
    /*175*/ "\xf0\x9f\x92\x8a", /* U+1F48A */
    /*176*/ "\xf0\x9f\x92\x89", /* U+1F489 */
    /*177*/ "\xf0\x9f\x92\xb0", /* U+1F4B0 */
    /*178*/ "\xf0\x9f\x92\xb5", /* U+1F4B5 */
    /*179*/ "\xf0\x9f\x92\xb3", /* U+1F4B3 */
    /*180*/ "\xe2\x9c\x89", /* U+2709 */
    /*181*/ "\xf0\x9f\x93\xab", /* U+1F4EB */
    /*182*/ "\xf0\x9f\x93\xa6", /* U+1F4E6 */
    /*183*/ "\xf0\x9f\x93\x85", /* U+1F4C5 */
    /*184*/ "\xf0\x9f\x93\x81", /* U+1F4C1 */
    /*185*/ "\xe2\x9c\x82", /* U+2702 */
    /*186*/ "\xf0\x9f\x93\x8c", /* U+1F4CC */
    /*187*/ "\xf0\x9f\x93\x8e", /* U+1F4CE */
    /*188*/ "\xe2\x9c\x92", /* U+2712 */
    /*189*/ "\xe2\x9c\x8f", /* U+270F */
    /*190*/ "\xf0\x9f\x93\x90", /* U+1F4D0 */
    /*191*/ "\xf0\x9f\x93\x9a", /* U+1F4DA */
    /*192*/ "\xf0\x9f\x94\xac", /* U+1F52C */
    /*193*/ "\xf0\x9f\x94\xad", /* U+1F52D */
    /*194*/ "\xf0\x9f\x8e\xa8", /* U+1F3A8 */
    /*195*/ "\xf0\x9f\x8e\xac", /* U+1F3AC */
    /*196*/ "\xf0\x9f\x8e\xa4", /* U+1F3A4 */
    /*197*/ "\xf0\x9f\x8e\xa7", /* U+1F3A7 */
    /*198*/ "\xf0\x9f\x8e\xb5", /* U+1F3B5 */
    /*199*/ "\xf0\x9f\x8e\xb9", /* U+1F3B9 */
    /*200*/ "\xf0\x9f\x8e\xbb", /* U+1F3BB */
    /*201*/ "\xf0\x9f\x8e\xba", /* U+1F3BA */
    /*202*/ "\xf0\x9f\x8e\xb8", /* U+1F3B8 */
    /*203*/ "\xf0\x9f\x91\xbe", /* U+1F47E */
    /*204*/ "\xf0\x9f\x8e\xae", /* U+1F3AE */
    /*205*/ "\xf0\x9f\x83\x8f", /* U+1F0CF */
    /*206*/ "\xf0\x9f\x8e\xb2", /* U+1F3B2 */
    /*207*/ "\xf0\x9f\x8e\xaf", /* U+1F3AF */
    /*208*/ "\xf0\x9f\x8f\x88", /* U+1F3C8 */
    /*209*/ "\xf0\x9f\x8f\x80", /* U+1F3C0 */
    /*210*/ "\xe2\x9a\xbd", /* U+26BD */
    /*211*/ "\xe2\x9a\xbe", /* U+26BE */
    /*212*/ "\xf0\x9f\x8e\xbe", /* U+1F3BE */
    /*213*/ "\xf0\x9f\x8e\xb1", /* U+1F3B1 */
    /*214*/ "\xf0\x9f\x8f\x89", /* U+1F3C9 */
    /*215*/ "\xf0\x9f\x8e\xb3", /* U+1F3B3 */
    /*216*/ "\xf0\x9f\x8f\x81", /* U+1F3C1 */
    /*217*/ "\xf0\x9f\x8f\x87", /* U+1F3C7 */
    /*218*/ "\xf0\x9f\x8f\x86", /* U+1F3C6 */
    /*219*/ "\xf0\x9f\x8f\x8a", /* U+1F3CA */
    /*220*/ "\xf0\x9f\x8f\x84", /* U+1F3C4 */
    /*221*/ "\xe2\x98\x95", /* U+2615 */
    /*222*/ "\xf0\x9f\x8d\xbc", /* U+1F37C */
    /*223*/ "\xf0\x9f\x8d\xba", /* U+1F37A */
    /*224*/ "\xf0\x9f\x8d\xb7", /* U+1F377 */
    /*225*/ "\xf0\x9f\x8d\xb4", /* U+1F374 */
    /*226*/ "\xf0\x9f\x8d\x95", /* U+1F355 */
    /*227*/ "\xf0\x9f\x8d\x94", /* U+1F354 */
    /*228*/ "\xf0\x9f\x8d\x9f", /* U+1F35F */
    /*229*/ "\xf0\x9f\x8d\x97", /* U+1F357 */
    /*230*/ "\xf0\x9f\x8d\xb1", /* U+1F371 */
    /*231*/ "\xf0\x9f\x8d\x9a", /* U+1F35A */
    /*232*/ "\xf0\x9f\x8d\x9c", /* U+1F35C */
    /*233*/ "\xf0\x9f\x8d\xa1", /* U+1F361 */
    /*234*/ "\xf0\x9f\x8d\xb3", /* U+1F373 */
    /*235*/ "\xf0\x9f\x8d\x9e", /* U+1F35E */
    /*236*/ "\xf0\x9f\x8d\xa9", /* U+1F369 */
    /*237*/ "\xf0\x9f\x8d\xa6", /* U+1F366 */
    /*238*/ "\xf0\x9f\x8e\x82", /* U+1F382 */
    /*239*/ "\xf0\x9f\x8d\xb0", /* U+1F370 */
    /*240*/ "\xf0\x9f\x8d\xaa", /* U+1F36A */
    /*241*/ "\xf0\x9f\x8d\xab", /* U+1F36B */
    /*242*/ "\xf0\x9f\x8d\xad", /* U+1F36D */
    /*243*/ "\xf0\x9f\x8d\xaf", /* U+1F36F */
    /*244*/ "\xf0\x9f\x8d\x8e", /* U+1F34E */
    /*245*/ "\xf0\x9f\x8d\x8f", /* U+1F34F */
    /*246*/ "\xf0\x9f\x8d\x8a", /* U+1F34A */
    /*247*/ "\xf0\x9f\x8d\x8b", /* U+1F34B */
    /*248*/ "\xf0\x9f\x8d\x92", /* U+1F352 */
    /*249*/ "\xf0\x9f\x8d\x87", /* U+1F347 */
    /*250*/ "\xf0\x9f\x8d\x89", /* U+1F349 */
    /*251*/ "\xf0\x9f\x8d\x93", /* U+1F353 */
    /*252*/ "\xf0\x9f\x8d\x91", /* U+1F351 */
    /*253*/ "\xf0\x9f\x8d\x8c", /* U+1F34C */
    /*254*/ "\xf0\x9f\x8d\x90", /* U+1F350 */
    /*255*/ "\xf0\x9f\x8d\x8d", /* U+1F34D */
    /*256*/ "\xf0\x9f\x8d\x86", /* U+1F346 */
    /*257*/ "\xf0\x9f\x8d\x85", /* U+1F345 */
    /*258*/ "\xf0\x9f\x8c\xbd", /* U+1F33D */
    /*259*/ "\xf0\x9f\x8f\xa1", /* U+1F3E1 */
    /*260*/ "\xf0\x9f\x8f\xa5", /* U+1F3E5 */
    /*261*/ "\xf0\x9f\x8f\xa6", /* U+1F3E6 */
    /*262*/ "\xe2\x9b\xaa", /* U+26EA */
    /*263*/ "\xf0\x9f\x8f\xb0", /* U+1F3F0 */
    /*264*/ "\xe2\x9b\xba", /* U+26FA */
    /*265*/ "\xf0\x9f\x8f\xad", /* U+1F3ED */
    /*266*/ "\xf0\x9f\x97\xbb", /* U+1F5FB */
    /*267*/ "\xf0\x9f\x97\xbd", /* U+1F5FD */
    /*268*/ "\xf0\x9f\x8e\xa0", /* U+1F3A0 */
    /*269*/ "\xf0\x9f\x8e\xa1", /* U+1F3A1 */
    /*270*/ "\xe2\x9b\xb2", /* U+26F2 */
    /*271*/ "\xf0\x9f\x8e\xa2", /* U+1F3A2 */
    /*272*/ "\xf0\x9f\x9a\xa2", /* U+1F6A2 */
    /*273*/ "\xf0\x9f\x9a\xa4", /* U+1F6A4 */
    /*274*/ "\xe2\x9a\x93", /* U+2693 */
    /*275*/ "\xf0\x9f\x9a\x80", /* U+1F680 */
    /*276*/ "\xe2\x9c\x88", /* U+2708 */
    /*277*/ "\xf0\x9f\x9a\x81", /* U+1F681 */
    /*278*/ "\xf0\x9f\x9a\x82", /* U+1F682 */
    /*279*/ "\xf0\x9f\x9a\x8b", /* U+1F68B */
    /*280*/ "\xf0\x9f\x9a\x8e", /* U+1F68E */
    /*281*/ "\xf0\x9f\x9a\x8c", /* U+1F68C */
    /*282*/ "\xf0\x9f\x9a\x99", /* U+1F699 */
    /*283*/ "\xf0\x9f\x9a\x97", /* U+1F697 */
    /*284*/ "\xf0\x9f\x9a\x95", /* U+1F695 */
    /*285*/ "\xf0\x9f\x9a\x9b", /* U+1F69B */
    /*286*/ "\xf0\x9f\x9a\xa8", /* U+1F6A8 */
    /*287*/ "\xf0\x9f\x9a\x94", /* U+1F694 */
    /*288*/ "\xf0\x9f\x9a\x92", /* U+1F692 */
    /*289*/ "\xf0\x9f\x9a\x91", /* U+1F691 */
    /*290*/ "\xf0\x9f\x9a\xb2", /* U+1F6B2 */
    /*291*/ "\xf0\x9f\x9a\xa0", /* U+1F6A0 */
    /*292*/ "\xf0\x9f\x9a\x9c", /* U+1F69C */
    /*293*/ "\xf0\x9f\x9a\xa6", /* U+1F6A6 */
    /*294*/ "\xe2\x9a\xa0", /* U+26A0 */
    /*295*/ "\xf0\x9f\x9a\xa7", /* U+1F6A7 */
    /*296*/ "\xe2\x9b\xbd", /* U+26FD */
    /*297*/ "\xf0\x9f\x8e\xb0", /* U+1F3B0 */
    /*298*/ "\xf0\x9f\x97\xbf", /* U+1F5FF */
    /*299*/ "\xf0\x9f\x8e\xaa", /* U+1F3AA */
    /*300*/ "\xf0\x9f\x8e\xad", /* U+1F3AD */
    /*301*/ "\xf0\x9f\x87\xaf\xf0\x9f\x87\xb5", /* U+1F1EF U+1F1F5 */
    /*302*/ "\xf0\x9f\x87\xb0\xf0\x9f\x87\xb7", /* U+1F1F0 U+1F1F7 */
    /*303*/ "\xf0\x9f\x87\xa9\xf0\x9f\x87\xaa", /* U+1F1E9 U+1F1EA */
    /*304*/ "\xf0\x9f\x87\xa8\xf0\x9f\x87\xb3", /* U+1F1E8 U+1F1F3 */
    /*305*/ "\xf0\x9f\x87\xba\xf0\x9f\x87\xb8", /* U+1F1FA U+1F1F8 */
    /*306*/ "\xf0\x9f\x87\xab\xf0\x9f\x87\xb7", /* U+1F1EB U+1F1F7 */
    /*307*/ "\xf0\x9f\x87\xaa\xf0\x9f\x87\xb8", /* U+1F1EA U+1F1F8 */
    /*308*/ "\xf0\x9f\x87\xae\xf0\x9f\x87\xb9", /* U+1F1EE U+1F1F9 */
    /*309*/ "\xf0\x9f\x87\xb7\xf0\x9f\x87\xba", /* U+1F1F7 U+1F1FA */
    /*310*/ "\xf0\x9f\x87\xac\xf0\x9f\x87\xa7", /* U+1F1EC U+1F1E7 */
    /*311*/ "\x31\xe2\x83\xa3", /* U+31 U+20E3 */
    /*312*/ "\x32\xe2\x83\xa3", /* U+32 U+20E3 */
    /*313*/ "\x33\xe2\x83\xa3", /* U+33 U+20E3 */
    /*314*/ "\x34\xe2\x83\xa3", /* U+34 U+20E3 */
    /*315*/ "\x35\xe2\x83\xa3", /* U+35 U+20E3 */
    /*316*/ "\x36\xe2\x83\xa3", /* U+36 U+20E3 */
    /*317*/ "\x37\xe2\x83\xa3", /* U+37 U+20E3 */
    /*318*/ "\x38\xe2\x83\xa3", /* U+38 U+20E3 */
    /*319*/ "\x39\xe2\x83\xa3", /* U+39 U+20E3 */
    /*320*/ "\x30\xe2\x83\xa3", /* U+30 U+20E3 */
    /*321*/ "\xf0\x9f\x94\x9f", /* U+1F51F */
    /*322*/ "\xe2\x9d\x97", /* U+2757 */
    /*323*/ "\xe2\x9d\x93", /* U+2753 */
    /*324*/ "\xe2\x99\xa5", /* U+2665 */
    /*325*/ "\xe2\x99\xa6", /* U+2666 */
    /*326*/ "\xf0\x9f\x92\xaf", /* U+1F4AF */
    /*327*/ "\xf0\x9f\x94\x97", /* U+1F517 */
    /*328*/ "\xf0\x9f\x94\xb1", /* U+1F531 */
    /*329*/ "\xf0\x9f\x94\xb4", /* U+1F534 */
    /*330*/ "\xf0\x9f\x94\xb5", /* U+1F535 */
    /*331*/ "\xf0\x9f\x94\xb6", /* U+1F536 */
    /*332*/ "\xf0\x9f\x94\xb7", /* U+1F537 */
};

/* 0 = Unicode <= 6.0 (Apple Color Emoji of iOS 6 covers it); 1 = Unicode 6.1 (U+1F61B, U+1F634,
 * U+1F62C: in the character map of the fonts of iOS 6.1.3 and 6.1.6 too); 2 = ZWJ sequence (iOS 6 draws three separate glyphs). Ages from Unicode 15.0 UCD (perl Unicode::UCD). */
static const uint8_t ios6[TGL_CALL_EMOJI_COUNT] = {
    0,0,1,0,0,0,0,1,0,0,1,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,2,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,
    0,0,0,
};

const char *tgl_call_emoji_utf8(unsigned idx)
{
    return idx < TGL_CALL_EMOJI_COUNT ? tbl[idx] : NULL;
}

int tgl_call_emoji_ios6_ok(unsigned idx)
{
    return idx < TGL_CALL_EMOJI_COUNT && ios6[idx] != 2;
}

int tgl_call_emoji_ios6_class(unsigned idx)
{
    return idx < TGL_CALL_EMOJI_COUNT ? ios6[idx] : -1;
}
