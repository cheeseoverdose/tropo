// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// A computer's recording sent on the FM channel (docs/spec/host-voice.md). The computer on the cable streams it (the
// debug link's VOICE, debuglink.md 3.34) as IMA ADPCM at 6 kHz, ahead of what goes out; the radio core keys the
// channel with its transmit checks, in an amateur band only (radio_sm.c); the board's PCM path pulls the audio
// (host_voice_fill, an interrupt on the radio), 8 kHz made from the 6 kHz stream; and a Morse ID of our callsign (the
// one APRS and packet frames carry) follows the recording.
//
// The stream's ring (HOST_VOICE_RING bytes) comes from the RTOS heap at BEGIN and goes back to it from the radio task
// when the sending ends. The debug link's task writes the ring and moves wr, the interrupt reads it and moves rd.
#ifndef RFOUNDRY_HOST_VOICE_H
#define RFOUNDRY_HOST_VOICE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"

#define HOST_VOICE_RATE		6000u	// the stream's samples a second, two to a byte: 3000 bytes a second
#define HOST_VOICE_OUT_RATE	8000u	// the board's PCM path
#define HOST_VOICE_RING		2048u	// the stream ahead of what is sent: 0.68 s
#define HOST_VOICE_MAX_MS	140000u	// the longest recording BEGIN takes
#define HOST_VOICE_AIR_MAX_MS	150000u	// ... and the most it may take on the air, with the key-up and the ID: 2 min 30 s
#define HOST_VOICE_STARVED_MS	2000u	// the computer this far behind: it has stopped, so does the sending
#define HOST_VOICE_IDLE_MS	10000u	// begun, not on the air yet, no new bytes this long: the computer has gone
#define HOST_VOICE_ID_WPM	20u	// the Morse ID after the recording
#define HOST_VOICE_ID_HZ	800u	// its tone: ten samples a cycle at 8 kHz
#define HOST_VOICE_ID_GAP_MS	500u	// silence between the recording and the ID
#define HOST_VOICE_CALL_MAX	10u

typedef enum {
	HOST_VOICE_IDLE,	// nothing begun since the radio started
	HOST_VOICE_WAITING,	// begun: waiting for the stream, GO or a clear channel
	HOST_VOICE_SENDING,	// the recording on the air
	HOST_VOICE_ID,		// the Morse ID after it
	HOST_VOICE_SENT,	// the last one went out whole, its ID too
	HOST_VOICE_STOPPED,	// cut short (why)
	HOST_VOICE_REFUSED,	// the channel can't send it (why)
} host_voice_state_t;

// Why it stopped or was refused (STATUS), and why the channel can't send now
typedef enum {
	HOST_VOICE_WHY_NONE,
	HOST_VOICE_WHY_CANCEL,		// the computer cancelled
	HOST_VOICE_WHY_PTT,		// PTT on the radio: its user talks instead
	HOST_VOICE_WHY_STARVED,		// the computer fell HOST_VOICE_STARVED_MS behind
	HOST_VOICE_WHY_GONE,		// begun, never sent: the computer stopped writing
	HOST_VOICE_WHY_LIMIT,		// the time limit (the recording and its ID, the gaps allowed)
	HOST_VOICE_WHY_BUSY,		// the channel busy (STATUS's channel: it goes once clear); 30 s of it stops one
	HOST_VOICE_WHY_NOT_FM,		// not an FM channel
	HOST_VOICE_WHY_SCAN,		// scanning
	HOST_VOICE_WHY_NO_PATH,		// the radio has no PCM path to its transmitter
	HOST_VOICE_WHY_NOT_AMATEUR,	// the channel transmits outside the amateur bands
	HOST_VOICE_WHY_NO_CALL,		// no callsign set for the ID
	HOST_VOICE_WHY_TIMEOUT,		// longer than the channel's transmit time-out
	HOST_VOICE_WHY_TX_DENIED,	// the radio's transmit checks (deny: radio_txdeny_t)
} host_voice_why_t;

typedef struct {
	uint8_t state;		// host_voice_state_t
	uint8_t why;		// host_voice_why_t
	uint8_t deny;		// radio_txdeny_t, with HOST_VOICE_WHY_TX_DENIED
	bool begun;		// BEGIN taken, not yet ended
	bool on_air;		// the interrupt plays it
	uint16_t serial;	// recordings begun since the radio started
	uint32_t wr, rd, total;	// the stream's bytes written, read and freed, its length
	uint32_t played_ms;	// of the recording, sent
	uint32_t silence_ms;	// silence sent while the computer was behind
	// The channel, as the radio core saw it at its last poll
	uint8_t chan_why;	// host_voice_why_t: NONE it can send now, BUSY once clear, else not on it
	uint8_t chan_deny;
	bool chan_narrow;	// 12.5 kHz
	uint32_t chan_hz;	// its transmit frequency
	uint16_t chan_tot_s;	// its transmit time-out, 0 none
	char call[HOST_VOICE_CALL_MAX + 1];	// the ID's (the recording's, else ours now)
} host_voice_status_t;

#if CONFIG_HOST_VOICE
// --- The debug link ---

typedef enum {
	HOST_VOICE_E_OK, HOST_VOICE_E_BUSY, HOST_VOICE_E_NO_MEMORY, HOST_VOICE_E_BAD, HOST_VOICE_E_REFUSED,
} host_voice_err_t;
// A recording of bytes stream bytes. E_REFUSED: *why says why (no callsign, the channel can't, too long for its
// time-out); E_BUSY: one is begun, or being sent; E_BAD: none, or longer than the most
uint8_t host_voice_begin(uint32_t bytes, uint8_t *why, uint8_t *deny);
// Bytes of the stream from offset off: what fits in the ring after what it holds (bytes before that are there
// already, a gap after it is refused). Returns how far the stream is written now
uint32_t host_voice_data(uint32_t off, const uint8_t *p, uint16_t n);
// Send it once the ring is full (or holds the whole recording)
void host_voice_go(void);
// Stop it, begun or on the air
void host_voice_cancel(void);
// How far the stream is written and read, and its length; false: no recording begun
bool host_voice_where(uint32_t *wr, uint32_t *rd, uint32_t *total);
void host_voice_status(host_voice_status_t *s);
// A recording's milliseconds, from its stream bytes
uint32_t host_voice_rec_ms(uint32_t bytes);

// --- The radio task ---

// Every poll: the channel as the core sees it (what STATUS and BEGIN tell the computer), and the recording's upkeep
void host_voice_service(uint8_t why, uint8_t deny, uint32_t tx_hz, bool narrow, uint16_t tot_s, uint32_t now_ms);
// Begun and not on the air yet; ready to go (GO, the ring full)
bool host_voice_asked(void);
bool host_voice_ready(void);
// The recording begun's time on the air, with the key-up, the gap and the ID (0: none begun)
uint32_t host_voice_air_now(void);
// The radio core keyed for it: the interrupt may pull it now. False: it went meanwhile
bool host_voice_tx_begin(void);
// The board's PCM path (an interrupt): up to n samples at 8 kHz, the recording's peaks at amp; fewer once it and its
// ID are done
size_t host_voice_fill(void *ctx, int16_t *out, size_t n, int16_t amp);
// It should stop now: cancelled, the computer behind or gone
bool host_voice_stop_wanted(void);
// How long it may take on the air, ms (the radio core's limit)
uint32_t host_voice_limit_ms(void);
// It ended: state SENT, STOPPED or REFUSED, why (NONE: the recording's own reason, if it had one) and deny. The ring
// goes back to the heap
void host_voice_end(uint8_t state, uint8_t why, uint8_t deny);
#endif

#endif
