// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// Inside the APRS engine: what aprs.c (the engine: settings, beacon triggers, the view) and aprs_ax25.c (everything
// AX.25: frames, AFSK jobs, messages, KISS, receive; CONFIG_APRS_AFSK) share. One state block, aprs_s: the radio task
// changes it in aprs_tick / aprs_rf_* / aprs_rx_*, other tasks through the any-task calls; every access is under
// LOCK() (the scheduler held: short copies only). Not for other modules: they use aprs.h.
#ifndef RFOUNDRY_APRS_INT_H
#define RFOUNDRY_APRS_INT_H

#include "aprs/aprs.h"
#include "aprs/aprs_beacon.h"
#include "aprs/aprs_fmt.h"
#include "codeplug/codeplug.h"
#include "settings/settings.h"
#include "aprs/aprs_igate.h"	// the digipeater modes are a setting
#if CONFIG_APRS_AFSK
#include "aprs/afsk.h"

#define QUEUE_LEN	2		// frames waiting for the air
#define QUEUE_HDR	4u		// each frame in the pool: length (16 bits), kind, tries, then the frame
#define QUEUE_POOL	(2u * QUEUE_HDR + AX25_FRAME_MAX + 144u)	// the longest frame, then one of ours: a message
					// with a 3-hop path is 121 B
#define TONES_BYTES	512		// one transmission: preamble, frames, tail (4096 symbols, 3.4 s)
#if CONFIG_APRS_RX
#define OUT_RING	512		// frames for the host: received frames, iGate lines
#else
#define OUT_RING	256		// only our own lines to APRS-IS
#endif

#endif

typedef struct {
	aprs_cfg_t cfg;
	aprs_beacon_cfg_t bcfg;
	aprs_beacon_t bc;
	uint32_t now;
	bool dmr_due;		// a digital beacon to send (outside the lock)
	uint32_t good_ms;	// the GPS fix has been good since (0: it isn't)
#if CONFIG_WEATHER
	uint32_t still_ms;	// we have stood still since (0: no position)
	int32_t still_lat, still_lon;	// where (the fix then)
	uint32_t still_fix_ms;	// the fix last measured from there (position_fix_t.ms)
	uint32_t wx_ms;		// our last weather report (0: none yet)
#endif
	bool reload;
	aprs_view_t v;
#if CONFIG_APRS_AFSK
	// The AX.25 half (aprs_ax25.c)
	char comment[CODEPLUG_APRS_COMMENT + 1];	// from the codeplug's APRS configuration 1
	char test_call[AX25_CALL_LEN + 4];
	ax25_addr_t me;
	bool me_ok;
	uint8_t block;
	bool cp_writing;	// aprs_to_codeplug runs: the record and its markers in settings may differ for a moment
	uint8_t q[QUEUE_POOL];	// the queue's frames back to back (QUEUE_HDR each), oldest first
	uint16_t q_used;
	uint8_t qn;
	uint8_t taken;		// frames in the transmission under way
	uint32_t rf_next_ms;	// no transmission before
	uint8_t tones[TONES_BYTES];
	struct {
		bool active;
		char to[AX25_CALL_LEN + 4];
		char text[APRS_MSG_TEXT_MAX + 1];
		char msgno[APRS_MSGNO_MAX + 1];
		uint8_t tries;
		uint32_t next_ms;
		bool acked;
		bool want_ack;
		uint32_t ms;	// its entry in the messages list (CONFIG_PACKET): the entry's ms
	} out;
	uint16_t msg_seq;
	uint8_t ring[OUT_RING];		// frames for the host, each a 16-bit length, the type byte and the data
	uint16_t r_head, r_len;
	uint16_t o_left;		// aprs_host_output: bytes of the frame under way still to encode
	uint8_t o_esc;			// its escape's second byte, still to send (0: none)
	bool o_mid;			// its closing FEND still to send
	uint8_t host_tokens;
	uint32_t host_refill_ms;
	uint32_t ident_ms;
	uint32_t cp_serial;
	// Scratch, under the lock: each use ends before the next starts (aprs_rx_frame queues its ack before it builds
	// the gate line), so the two share the space
	union {
		char info[AX25_INFO_MAX + 1];	// an information field
#if CONFIG_APRS_RX
		char gate[AX25_TNC2_MAX + 20];	// a received frame as an APRS-IS line
#endif
	};
#if CONFIG_APRS_RX
	aprs_station_t st[APRS_STATIONS];
	uint8_t nst;
	aprs_msg_t msgs[APRS_MESSAGES];
	uint8_t nmsg;
	aprs_dedup_t dedup_gate, dedup_digi, dedup_is;
	afsk_demod_t demod;
	bool rx_running;
	bool rx_aprs;		// ... on the APRS frequency with receive on: its frames go through APRS (else packet mode's only)
	uint16_t rx_peak;
	uint32_t rx_start_fails, rx_retry_ms;	// starts the board refused; the next try (RX_RETRY_MS later)
	bool rx_retry_wait;			// the last start was refused: wait for rx_retry_ms
#if CONFIG_TROPO_LINK
	bool rx_link;		// the receive path runs the Tropo link's modem (else AFSK's)
	bool link_on_ch;	// the radio sits on the link's channel, FM (data mode hears what is sent to it there)
	uint8_t link_job;	// data mode's job the radio core has now: KLINK_JOB_* (klink.h; 0: none)
	uint32_t link_next_ms;	// data mode's burst not before this (no memory for it a moment ago)
#endif
#endif
#if CONFIG_PACKET
	// Packet mode (docs/spec/packet.md)
	uint32_t pkt_ms;		// the computer's last ask to keep it on (0: off)
	uint32_t pkt_rx_hz, pkt_tx_hz;	// the channel as the radio task last gave it: FM receive, where frames could go
	bool pkt_narrow;
	uint32_t pkt_q_hz;		// the channel our queued frames are for, and its bandwidth
	bool pkt_q_narrow;
	uint8_t pkt_tokens;
	uint32_t pkt_refill_ms;
	uint32_t pkt_rx, pkt_tx, pkt_failed, pkt_lost;
	uint32_t msg_serial;		// the messages list changed (aprs_msg_serial)
#endif
#endif
} aprs_state_t;

extern aprs_state_t aprs_s;
extern void (*aprs_lock_fn)(void);
extern void (*aprs_unlock_fn)(void);
#define LOCK()		aprs_lock_fn()
#define UNLOCK()	aprs_unlock_fn()

// Lock held: something worth a redraw changed
static inline void aprs_changed(void)
{
	aprs_s.v.serial++;
}

static inline uint16_t aprs_kmh_to_kn(uint16_t kmh)
{
	return kmh == 0xFFFFu ? APRS_SPEED_NONE : (uint16_t)(((uint32_t)kmh * 1000u + 926u) / 1852u);
}

// A settings record being changed that holds no APRS settings yet gets the defaults, marked stored, so one field can
// be saved into it
void aprs_cfg_store_defaults(settings_t *s);

#if CONFIG_WEATHER
// The weather service's sources (weather.h): the settings' and our callsign, after either changed (outside the lock)
void aprs_wx_sources(void);
#else
static inline void aprs_wx_sources(void) {}
#endif

// --- What the engine asks of the AX.25 half; nothing when it isn't built ---
#if CONFIG_APRS_AFSK
// Start-up, after aprs_s was cleared (no lock)
void aprs_ax25_init(uint32_t now_ms);
// Who we are, from the settings and the codeplug (reads storage: outside the lock)
void aprs_ax25_identity(void);
// Every tick, outside the lock: the identity again when the codeplug changed, and now and then
void aprs_ax25_poll(uint32_t now_ms);
// Every tick, lock held, before the beacon triggers: the host's rate limit, old station positions, what blocks RF
void aprs_ax25_tick(uint32_t now_ms);
// A beacon is due (lock held): the packet is built, queued for RF when rf says so and RF isn't blocked, and sent to
// APRS-IS when that is on. True when it went anywhere
bool aprs_ax25_beacon(const position_fix_t *f, bool rf);
// Every tick, lock held, after the beacon triggers: the message waiting for its ack, and this half's view fields
void aprs_ax25_service(void);
// "Send now" has somewhere to go on this half (lock held)
bool aprs_ax25_can_send(void);
// This half's part of a view copy (lock held)
void aprs_ax25_view(aprs_view_t *v);
#if CONFIG_PACKET
// Every tick, lock held, before aprs_ax25_tick: the channel packet mode uses, its time running out, our frames for a
// channel the radio has left
void aprs_ax25_pkt_tick(const aprs_radio_t *r, uint32_t now_ms);
#endif
#if CONFIG_APRS_RX
// The receive path: on while receiving FM with the setting on (radio task, outside the lock)
void aprs_ax25_rx_service(const aprs_radio_t *r, uint32_t now_ms);
#endif
#else
static inline void aprs_ax25_init(uint32_t now_ms) { (void)now_ms; }
static inline void aprs_ax25_identity(void) { aprs_wx_sources(); }
static inline void aprs_ax25_poll(uint32_t now_ms) { (void)now_ms; }
static inline void aprs_ax25_tick(uint32_t now_ms) { (void)now_ms; }
static inline bool aprs_ax25_beacon(const position_fix_t *f, bool rf) { (void)f; (void)rf; return false; }
static inline void aprs_ax25_service(void) {}
static inline bool aprs_ax25_can_send(void) { return false; }
static inline void aprs_ax25_view(aprs_view_t *v) { (void)v; }
#endif

#endif
