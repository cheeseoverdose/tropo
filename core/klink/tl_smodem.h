// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Kerchunk Deck Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
//
// The shared level as audio: a software modem for radios that make and hear FSK through their FM audio path at
// 8000 samples a second. Integer only. 2000 chips a second, 4 samples a chip; Manchester keeps it clear
// of the audio filters' low cut.
//
// Transmit: tl_smod_tx_* turns a header and its blocks into PCM, with a lead-in for the transmitter to settle and an
// optional de-emphasis that cancels a transmitter's rising audio response.
// Receive: tl_smod_rx_push takes PCM (any block size) and hands back headers and blocks as they decode. It removes
// hum below about 420 Hz, tracks the chip timing, finds either sync in either polarity and marks doubtful bytes as
// erasures for the Reed-Solomon.
#ifndef TL_SMODEM_H
#define TL_SMODEM_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "tl_frame.h"

#define TL_SMOD_RATE	8000
#define TL_SMOD_SPC	4		// samples a chip
// The most blocks one transmission holds (their chips are kept; the lead-in is made as it goes): a radio that sends
// only short messages (APRS frames, 4 blocks at most) sets fewer in a tl_config.h beside this file, so every file
// that includes it sees the same
#if defined(__has_include)
#if __has_include("tl_config.h")
#include "tl_config.h"
#endif
#endif
#ifndef TL_SMOD_TX_BLOCKS
#define TL_SMOD_TX_BLOCKS TL_MAX_BLK
#endif
#define TL_SMOD_MAX_BITS (32 + 16 * TL_HDR_LEN + TL_SMOD_TX_BLOCKS * (TL_MANCH_GAP_CHIPS + 32 + 16 * 127))

typedef struct {
	int16_t amp;		// PCM peak: the board's for about 4 kHz deviation
	bool deemph;		// pre-shape for a transmitter with pre-emphasis
	bool invert;		// flip the sign (a transmitter whose deviation runs the other way)
	uint16_t leadin;	// chips of preamble first, while the transmitter settles (600: 300 ms)
} tl_smod_tx_cfg_t;

typedef struct {
	tl_smod_tx_cfg_t cfg;
	uint8_t bits[(TL_SMOD_MAX_BITS + 7) / 8];
	uint32_t nbits, pos;
	uint32_t lead;		// lead-in chips sent so far
	uint8_t sub;		// sample within the chip
	int32_t lp;		// de-emphasis state
	int32_t z[4];		// smoothing
	uint32_t tail;		// samples of silence after the last chip
} tl_smod_tx_t;

// Builds the chip stream: lead-in, header (its sync and 24 bytes), then each block with its gap and sync.
// blocks: nblk pointers to blen bytes (already encoded by tl_blk_encode). False if it doesn't fit (more than
// TL_SMOD_TX_BLOCKS blocks). cfg.amp may be changed between reads (a board's tones path gives it with each request)
bool tl_smod_tx_begin(tl_smod_tx_t *t, const tl_smod_tx_cfg_t *cfg, const uint8_t hdr[TL_HDR_LEN],
		      const uint8_t *const *blocks, unsigned nblk, unsigned blen);
// Fills up to n samples; returns how many (0: done, key down)
size_t tl_smod_tx_read(tl_smod_tx_t *t, int16_t *pcm, size_t n);
uint32_t tl_smod_tx_samples(const tl_smod_tx_t *t);	// the whole transmission

// ---- Receive -------------------------------------------------------------------------------------------------------
enum { TL_SMOD_EV_NONE, TL_SMOD_EV_HEADER, TL_SMOD_EV_BLOCK };

typedef struct {
	uint8_t kind;			// TL_SMOD_EV_*
	uint8_t buf[255];		// decoded (not yet Reed-Solomon corrected) bytes
	uint8_t bad[255];		// erasure flags
	uint16_t len;
	int16_t level;			// signal amplitude, PCM
	bool inverted;			// heard in inverted polarity
} tl_smod_ev_t;

// One demodulator: its filter, chip timing, sync hunt and byte collection. Three run side by side (as received, a
// gentle high pass and a steep one against strong hum) and a frame any of them finds is delivered once, as in the
// APRS decoder.
#define TL_SMOD_PATHS 3
typedef struct {
	uint8_t hp;			// 0 as received, 1 two first-order stages at 600 Hz, 2 4th-order Butterworth at 600 Hz
	int32_t hx[2][2], hy[2][2];
	int32_t prev, acc, phase, lockq, amp, first, ccount;
	uint32_t shreg;
	enum { TL_SMOD_HUNT, TL_SMOD_BYTES } st;
	bool inverted;
	uint16_t need, got;
	uint8_t bitn, cur, curbad, half;
	tl_smod_ev_t ev;
} tl_smod_path_t;

typedef struct {
	bool preemph;			// undo a receiver's de-emphasis first (tl_smod_rx_set_preemph)
	int32_t pe_prev;
	tl_smod_path_t p[TL_SMOD_PATHS];
	bool want_block;
	uint8_t blocks_left, blen;
	uint32_t block_window;		// chips left to find the next block's sync
	uint32_t chips;			// chips so far (path 0's count)
	uint32_t last_ok_chip;		// when a frame last decoded: the other path's copy is dropped
	uint8_t last_ok_kind;
} tl_smod_rx_t;

void tl_smod_rx_init(tl_smod_rx_t *r);
// For receive audio that was de-emphasized (most FM speaker paths): a first-order lift brings the chips back square
void tl_smod_rx_set_preemph(tl_smod_rx_t *r, bool on);
// After a header: expect nblk blocks of blen bytes (0 blocks: back to hunting headers)
void tl_smod_rx_expect(tl_smod_rx_t *r, unsigned nblk, unsigned blen);
// Feeds n samples; each header or block found calls cb with its bytes and erasure flags. cb decodes it and returns
// -1 when it doesn't decode; for a header, the number of blocks to listen for (their length in *blen); for a block, 0
typedef int (*tl_smod_cb_t)(void *ctx, const tl_smod_ev_t *ev, uint8_t *blen);
void tl_smod_rx_push(tl_smod_rx_t *r, const int16_t *pcm, size_t n, tl_smod_cb_t cb, void *ctx);

#endif
