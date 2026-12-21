// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// APRS on the Kerchunk link (docs/spec/kerchunk-link.md): the network of Kerchunk Deck radios (LilyGO T-Decks) on a
// 70 cm channel, on its shared level, which an FM radio makes and hears through its audio path. Transmit: an AX.25
// frame (APRS's, without its FCS) as one UI burst, its PCM made as the board's tones path asks for it (hal_afsk_t
// tx_pcm_start). Receive: the FM receive audio at 8 kHz searched for headers and blocks, each frame they carry handed
// back. The modem's state comes from the RTOS heap only while it works: while a burst goes out, and while the receive
// path listens. Built with CONFIG_KERCHUNK_LINK; the files tl_* are the link's own (shared with Kerchunk Deck).
#ifndef KLINK_H
#define KLINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define KLINK_HZ_DEFAULT	432650000u	// the channel a Kerchunk Deck starts on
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

#endif
