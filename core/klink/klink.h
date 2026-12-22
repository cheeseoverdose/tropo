// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// APRS on the Tropo link (docs/spec/tropo-link.md): the network of Tropo Deck radios (LilyGO T-Decks) on a
// 70 cm channel, on its shared level, which an FM radio makes and hears through its audio path. Transmit: an AX.25
// frame (APRS's, without its FCS) as one UI burst, its PCM made as the board's tones path asks for it (hal_afsk_t
// tx_pcm_start). Receive: the FM receive audio at 8 kHz searched for headers and blocks, each frame they carry handed
// back. The modem's state comes from the RTOS heap only while it works: while a burst goes out, and while the receive
// path listens. Built with CONFIG_TROPO_LINK; the files tl_* are the link's own (shared with Tropo Deck).
#ifndef KLINK_H
#define KLINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "klink/tl_smodem.h"	// TL_SMOD_TX_BLOCKS

#define KLINK_HZ_DEFAULT	432650000u	// the channel a Tropo Deck starts on
#define KLINK_FRAME_MAX		330u		// the longest frame sent or taken: an AX.25 UI frame without its FCS
#define KLINK_RATE		8000u		// the receive audio's rate it needs

// A transmission: one frame as a UI burst from src ("Q1TST-7") to everyone, after leadin_ms of preamble while the
// transmitter settles. now_ms seeds the message numbers the first time (a restart doesn't reuse the last ones). Then
// klink_tx_fill gives the PCM until it is done, and klink_tx_end gives the memory back
typedef enum {
	KLINK_TX_OK,
	KLINK_TX_NO_MEMORY,	// none just now: try again later
	KLINK_TX_REFUSED,	// a callsign the link can't carry, or a frame too long: never
} klink_tx_result_t;
klink_tx_result_t klink_tx_begin(const char *src, const uint8_t *frame, size_t n, uint16_t leadin_ms, uint32_t now_ms);
// hal_afsk_t's fill: up to n samples at peak amp; fewer at the end. May run in an interrupt
size_t klink_tx_fill(void *ctx, int16_t *out, size_t n, int16_t amp);
uint32_t klink_tx_ms(void);	// the transmission's length, 0 with none
void klink_tx_end(void);
// The tones path's level for the link: its deviation, 4 kHz, is 5/4 of APRS's nominal 3.2 kHz
static inline uint8_t klink_level(uint8_t aprs_level)
{
	uint32_t l = (uint32_t)aprs_level * 5u / 4u;
	return (uint8_t)(l > 100u ? 100u : l);
}

// Receive: false when there is no memory for it (tried again later). Frames come back through fn, from inside
// klink_rx_audio
typedef void (*klink_frame_fn)(const uint8_t *frame, size_t n, void *ctx);
bool klink_rx_start(klink_frame_fn fn, void *ctx);
void klink_rx_audio(const int16_t *s, size_t n);
void klink_rx_stop(void);
bool klink_rx_running(void);

typedef struct {
	uint32_t headers;	// speed headers read
	uint32_t blocks;	// blocks read (on the shared level)
	uint32_t frames;	// frames handed on
	uint32_t bad;		// blocks that didn't decode
	uint32_t sent;		// bursts sent
} klink_stats_t;
void klink_stats(klink_stats_t *out);

// ---- Data mode: the link's bursts for a computer on the cable (docs/spec/link-data.md) -----------------------------------
// The computer keeps data mode on by asking (the debug link's LINK). While it is on, and the receive path listens on
// the link's channel:
//  - every speed header heard is handed over ('H'): who is on the channel, how fast each can go, their
//    acknowledgements of the computer's bursts;
//  - a DATA burst to our callsign on the shared level is taken: each block that decodes and finds room is handed over
//    ('B'), and the radio itself acknowledges the burst at once (the blocks it took, and the shared level as the next
//    level: nobody sends this radio faster);
//  - a UI burst's blocks that aren't APRS frames (text, files to everyone) are handed over too.
// The computer's own bursts (DATA or UI, KLINK_DATA_BLOCKS blocks at most) go out as APRS's do, after a clear
// channel. The computer runs the protocol: which blocks to send again, what a message is.
#define KLINK_DATA_KEEP_MS	30000u	// on this long after the computer last asked
#define KLINK_DATA_RING		1280u	// records waiting for the computer, bytes: a burst of 8 full blocks and its header
#define KLINK_DATA_BLOCKS	TL_SMOD_TX_BLOCKS	// the computer's burst: blocks at most
#define KLINK_DATA_CAP		100u	// ... each block's data at most (a 127-byte block on the shared level)
#define KLINK_DATA_SLOT		112u	// ... and its place in the staging area: KLINK_SLOT_HEAD bytes, then the data
#define KLINK_SLOT_HEAD		10u	// idx, msg, ptype | mflags << 4, offset (3, little endian), total (3), dlen
#define KLINK_ACK_LEADIN_MS	200u	// an acknowledgement's lead-in: the transmitter settles, the sender turns around
#define KLINK_MSG_MAX		(256u * 1024u)	// a message's most bytes (the link's TL_MAX_MSG)

// The records klink_data_read gives: a type byte, a length byte, then
//  'H' 30 bytes: kind, level, top, nblk, blen, burst, flags, bitmap (2, little endian), rssi, src (10, NUL padded),
//      dst (10)
//  'B' 12 + dlen bytes: idx, burst (its low 4 bits), msg, ptype, mflags, offset (3, little endian), total (3), dlen,
//      the data. It belongs to the 'H' before it
#define KLINK_REC_HEADER	'H'
#define KLINK_REC_BLOCK		'B'
#define KLINK_REC_HEADER_LEN	30u

typedef enum {
	KLINK_SEND_QUEUED,
	KLINK_SEND_OFF,		// data mode is off
	KLINK_SEND_BAD,		// not a burst: the kind, the destination, the blocks
	KLINK_SEND_NO_CALL,	// no callsign set: nothing goes out without one
	KLINK_SEND_BUSY,	// the burst before it hasn't gone yet
} klink_send_result_t;
enum { KLINK_LAST_NONE, KLINK_LAST_SENT, KLINK_LAST_FAILED };	// how the computer's last burst went
enum { KLINK_JOB_NONE, KLINK_JOB_ACK, KLINK_JOB_BURST };		// what waits for the air

typedef struct {
	bool on;		// data mode
	bool queued;		// the computer's burst waits for the air or is on it
	bool ack_due;		// an acknowledgement of ours waits for the air
	uint16_t ring;		// bytes of records waiting for the computer
	uint8_t last;		// KLINK_LAST_*
	uint8_t serial;		// moves with each burst of the computer's that went or failed
	uint32_t taken;		// DATA bursts to us taken
	uint32_t acks;		// acknowledgements sent
	uint32_t lost;		// records with no room for them (a block's: not acknowledged, so it comes again)
} klink_data_status_t;

// Every call below takes the lock set here (short copies only): the host link task asks, the radio task works
void klink_set_lock(void (*lock)(void), void (*unlock)(void));
// The computer asks, any task: on with our callsign ("Q1TST-7"; "" none set) keeps data mode on for
// KLINK_DATA_KEEP_MS, off ends it. False: no memory for it just now
bool klink_data_ask(bool on, const char *mycall, uint32_t now_ms);
void klink_data_status(klink_data_status_t *out);
// Whole records, oldest first, as many as fit in max; their number in *count
size_t klink_data_read(uint8_t *out, size_t max, uint8_t *count);
// The computer's burst put together: bytes of the staging area (KLINK_DATA_BLOCKS slots of KLINK_DATA_SLOT). False
// outside it, or while a burst waits
bool klink_data_stage(uint16_t at, const uint8_t *p, size_t n);
// ... and sent: kind TL_K_DATA or TL_K_UI to dst ("QST": everyone), the burst's number, its flags, the first nblk slots
// as blocks of blen bytes on the air. Each block's data is the link's: min(blen's room, total - offset) bytes
klink_send_result_t klink_data_send(uint8_t kind, const char *dst, uint8_t burst, uint8_t flags, uint8_t nblk, uint8_t blen);
void klink_data_cancel(void);	// the burst waiting, unless it is on the air

// The radio task. On now (ends data mode when the computer stopped asking, its memory back to the heap)
bool klink_data_active(uint32_t now_ms);
bool klink_data_on(void);	// data mode is on, for the screen: asks only (klink_data_active also ends one nobody keeps)
uint8_t klink_data_pending(void);	// KLINK_JOB_*: an acknowledgement goes first, and at once
// The job's PCM made ready (klink_tx_fill gives it, klink_tx_ms its length, klink_tx_end frees it): KLINK_TX_REFUSED
// when there is none after all
klink_tx_result_t klink_data_take(uint8_t job, uint16_t leadin_ms, uint32_t now_ms);
void klink_data_done(uint8_t job, bool sent);

#endif
