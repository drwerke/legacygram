/* SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Legacygram contributors */
/* Voice messages: OGG/Opus muxer + hardened demuxer, streaming encoder and decoder, Telegram waveform.
 * Pure C on top of libopus (fixed point, see ios/tools/build_opus.sh). No libogg, no own codec, no network, no disk, no logging.
 * Thread safety: an encoder or decoder object belongs to ONE thread at a time; different objects are independent.
 *
 * Why a hand-written OGG layer: voice files come from the network (any contact can send one), so the parser is small, checks
 * every size and every CRC, and never allocates from a size announced in the file (only from bytes actually present, and only
 * inside the hard limits below).
 *
 * ---- Format produced (what Telegram's own clients write and read) ----
 * OGG pages, one logical stream, serial fixed; page 1 = OpusHead (version 1, 1 channel, input rate 16000, pre-skip = encoder
 * lookahead in 48 kHz samples, gain 0, mapping family 0), page 2 = OpusTags (vendor only, no comments), then audio pages with
 * whole 20 ms packets (at most 50 per page), granule positions in 48 kHz samples INCLUDING the pre-skip, last page flagged EOS
 * with the granule trimmed to the real end (the final partial frame is zero padded, the decoder cuts it off).
 *
 * ---- Memory ownership (summary) ----
 *  - tgl_voice_enc_new() object: freed with tgl_voice_enc_free(). tgl_voice_enc_data() points into it: valid until the next
 *    feed/finish/free call, never free() it. tgl_voice_enc_take() hands the finished file to the caller (free() it) .
 *  - tgl_voice_dec_open() COPIES what it needs: the input buffer may be freed right after it returns. Free the decoder with
 *    tgl_voice_dec_free().
 *  - Waveform functions write into caller buffers only.
 *
 * ---- Typical use by the UI ----
 *   recording:  e = tgl_voice_enc_new(0, 0);  loop: tgl_voice_enc_feed(e, pcm16k, n);  (UI meter: tgl_voice_enc_peak)
 *               tgl_voice_enc_finish(e, &info);  tgl_voice_enc_take(e, &file, &len);  tgl_voice_enc_free(e);
 *               info.waveform (63 bytes, ready for documentAttributeAudio) and info.duration_ms go to tgl_chats_send_voice.
 *   playing:    tgl_voice_dec_open(file, len, 16000, &d);  tgl_voice_dec_read(d, buf, n) from the audio callback thread
 *               (never both read and seek at once); tgl_voice_dec_seek_ms(d, ms); tgl_voice_dec_free(d).
 *   bars:       tgl_voice_waveform_unpack(bytes, nbytes, values, 100) -> 0..31 per bar.
 */
#ifndef TGL_VOICE_H
#define TGL_VOICE_H
#include <stddef.h>
#include <stdint.h>
#include "tgl_common.h"

#define TGL_VOICE_RATE          16000            /* encoder input: mono int16 at 16 kHz */
#define TGL_VOICE_FRAME         320              /* samples per 20 ms frame at 16 kHz */
#define TGL_VOICE_MAX_MS        (30 * 60 * 1000) /* hard limit of a recording / of an accepted file */
#define TGL_VOICE_DEFAULT_MS    (10 * 60 * 1000) /* default limit when enc_new gets 0 */
#define TGL_VOICE_MAX_FILE      (16 << 20)       /* a file above this is refused without being looked at */
#define TGL_VOICE_WAVE_VALUES   100              /* samples of the Telegram waveform */
#define TGL_VOICE_WAVE_BYTES    63               /* 100 * 5 bits, rounded up */

enum {
    TGL_VOICE_ERR_LIMIT = -60,       /* duration or size limit exceeded (encoder stays valid: finish still works) */
    TGL_VOICE_ERR_EMPTY = -61,       /* nothing recorded / no audio in the file */
    TGL_VOICE_ERR_FORMAT = -62,      /* not OGG/Opus, bad CRC, bad header, broken lacing, bad page order */
    TGL_VOICE_ERR_TRUNCATED = -63,   /* a page or packet is cut in the middle (a file ending exactly on a page boundary without EOS is accepted) */
    TGL_VOICE_ERR_UNSUPPORTED = -64, /* valid Ogg but not something we play (more than 2 channels, bad version, ...) */
    TGL_VOICE_ERR_CODEC = -65,       /* libopus refused a packet */
    TGL_VOICE_ERR_STATE = -66        /* call after finish / before finish */
};

/* ---- encoder ---- */
typedef struct tgl_voice_enc tgl_voice_enc;
typedef struct {
    int duration_ms;                                 /* real length of the speech */
    uint8_t waveform[TGL_VOICE_WAVE_BYTES];          /* packed Telegram waveform (5 bits x 100) */
    uint8_t wave_values[TGL_VOICE_WAVE_VALUES];      /* the same, unpacked 0..31 */
    size_t bytes;                                    /* size of the OGG file */
} tgl_voice_info;

/* max_ms: recording limit (0 = TGL_VOICE_DEFAULT_MS, clamped to TGL_VOICE_MAX_MS). bitrate in bit/s (0 = 24000, clamped
 * 6000..64000). NULL on memory error. */
tgl_voice_enc *tgl_voice_enc_new(int max_ms, int bitrate);
void tgl_voice_enc_free(tgl_voice_enc *e);           /* NULL ok; wipes the audio it holds */
/* Feeds n mono int16 samples at 16 kHz (any n, chunks need not be multiples of a frame). TGL_OK, TGL_VOICE_ERR_LIMIT (the
 * samples that did not fit were dropped; call finish), TGL_ERR_MEM, TGL_VOICE_ERR_STATE (after finish). */
int tgl_voice_enc_feed(tgl_voice_enc *e, const int16_t *pcm, size_t n);
int tgl_voice_enc_ms(const tgl_voice_enc *e);        /* milliseconds fed so far */
int tgl_voice_enc_peak(tgl_voice_enc *e);            /* largest |sample| fed since the previous call (0..32768), for a level meter */
/* Complete pages produced so far (growing; a valid prefix of the final file, NOT playable before finish). */
const uint8_t *tgl_voice_enc_data(const tgl_voice_enc *e, size_t *len);
/* Flushes the last partial frame and the last page (EOS). TGL_VOICE_ERR_EMPTY if less than 100 ms were fed. */
int tgl_voice_enc_finish(tgl_voice_enc *e, tgl_voice_info *info);
/* After finish: moves the file out (malloc'ed, caller free()s); the encoder then holds nothing. */
int tgl_voice_enc_take(tgl_voice_enc *e, uint8_t **data, size_t *len);

/* ---- decoder / demuxer ---- */
typedef struct tgl_voice_dec tgl_voice_dec;
/* Validates the whole file (every page CRC, header, lacing, page order, packet sizes, limits) and builds the packet index; no
 * audio is decoded yet. rate: output rate, one of 8000 12000 16000 24000 48000. Errors: TGL_ERR_ARG, TGL_ERR_MEM and the
 * TGL_VOICE_ERR_* above; on error *out is NULL. The input is copied, free it at will. */
int tgl_voice_dec_open(const uint8_t *data, size_t len, int rate, tgl_voice_dec **out);
void tgl_voice_dec_free(tgl_voice_dec *d);           /* NULL ok */
int tgl_voice_dec_duration_ms(const tgl_voice_dec *d);
int tgl_voice_dec_channels(const tgl_voice_dec *d);  /* channels in the file (output is always mono: stereo is downmixed) */
int tgl_voice_dec_position_ms(const tgl_voice_dec *d);
/* Pulls up to max_frames mono int16 frames at the open rate. Returns the number written (> 0), 0 at the end, < 0 on error
 * (TGL_VOICE_ERR_CODEC). Never writes more than max_frames. */
int tgl_voice_dec_read(tgl_voice_dec *d, int16_t *pcm, int max_frames);
/* Moves to ms (clamped to 0..duration). Decodes ~80 ms of pre-roll so the first samples are clean. */
int tgl_voice_dec_seek_ms(tgl_voice_dec *d, int ms);

/* ---- waveform ---- */
/* Packs n values (each 0..31, higher bits ignored) 5 bits each, least significant bit first, into out; returns the byte count
 * ((n*5+7)/8) or TGL_ERR_ARG if cap is too small. Same layout as Telegram clients. */
int tgl_voice_waveform_pack(const uint8_t *values, size_t n, uint8_t *out, size_t cap);
/* Unpacks up to max values from nbytes bytes (nbytes*8/5 values available); returns how many were written. */
int tgl_voice_waveform_unpack(const uint8_t *packed, size_t nbytes, uint8_t *values, size_t max);
/* Resamples any number of values (e.g. a waveform of another length) to exactly `bars` values by taking the maximum of each bin. */
void tgl_voice_waveform_fit(const uint8_t *values, size_t n, uint8_t *out, size_t bars);
#endif
