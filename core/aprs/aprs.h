// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// The APRS engine (docs/spec/aprs.md): who we are, where we are, when to beacon, what to send, and what was heard.
// It runs in the radio task (aprs_tick from radio_sm_poll); the radio core does the RF part of a transmission
// (aprs_rf_*: CSMA on the APRS frequency, keying, back to the user's channel). The UI, the debug link and the host
// link reach it through the calls marked "any task", which take the lock set with aprs_set_lock.
//
// CONFIG_APRS is the engine: the settings, the beacon triggers, the view. It sends through two backends, each built
// by its own switch and working without the other: AX.25 / AFSK on FM with everything packet (CONFIG_APRS_AFSK:
// messages, KISS, APRS-IS, receive) and position reports over DMR (CONFIG_APRS_DMR).
//
// Nothing is transmitted until the user turns APRS transmit on (or presses "send now"), the callsign is set and the
// APRS frequency is in an amateur band the radio may transmit in (docs/spec/aprs.md 3).
#ifndef RFOUNDRY_APRS_H
#define RFOUNDRY_APRS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "config.h"
#include "aprs/ax25.h"
#include "position/position.h"

// Destination: our registered tocall APRDF?, the sixth character the board's (board.toml aprs_tocall, passed in by the
// build; docs/spec/aprs.md 4.2). "0" is no radio: the host tests
#ifndef APRS_TOCALL_ID
#define APRS_TOCALL_ID		"0"
#endif
#define APRS_TOCALL		"APRDF" APRS_TOCALL_ID
#define APRS_SSID_DEFAULT	7		// handheld
#define APRS_DMR_DST_DEFAULT	310999u		// BrandMeister's APRS gateway, <master MCC>999 (310999 for US masters); 5057 retired 2019-03-01
#define APRS_LEVEL_DEFAULT	50
#define APRS_TXDELAY_DEFAULT	30		// 300 ms of flags
#define APRS_INTERVAL_DEFAULT	600		// s, when automatic beacons are turned on without SmartBeaconing
// The Tropo link's channel when none was set (CONFIG_TROPO_LINK, docs/spec/tropo-link.md): a Tropo Deck's
// first one
#define APRS_LINK_HZ_DEFAULT	432650000u
#define APRS_STATUS_MAX		40
#define APRS_STATIONS		12
#if CONFIG_PACKET
#define APRS_MESSAGES		8		// ours kept too (aprs_msg_t.state)
#else
#define APRS_MESSAGES		4
#endif
#define APRS_MSG_TRIES		3

typedef enum {
	APRS_REGION_NA, APRS_REGION_EU, APRS_REGION_AU, APRS_REGION_NZ, APRS_REGION_JP, APRS_REGION_CN,
	APRS_REGION_CUSTOM, APRS_REGION_COUNT,
} aprs_region_t;
// A new radio's region, and the one a radio left on North America from before this default moves to once
// (settings_t SETTINGS_APRS2_REGION_SET)
#define APRS_REGION_DEFAULT	APRS_REGION_NZ

typedef enum {
	APRS_PATH_NONE, APRS_PATH_WIDE1, APRS_PATH_WIDE1_WIDE2, APRS_PATH_WIDE2, APRS_PATH_WIDE2_2, APRS_PATH_COUNT,
} aprs_path_t;

typedef enum { APRS_VIA_RF, APRS_VIA_DMR, APRS_VIA_BOTH, APRS_VIA_COUNT } aprs_via_t;
// The weather from an instrument on the host port in our beacons (CONFIG_WEATHER, docs/spec/weather.md 4): in the
// comment, not at all, or in the comment and a weather report from our call with SSID 13 while we stand still. The
// order is the settings store's (settings_t.aprs_wx)
typedef enum { APRS_WX_COMMENT, APRS_WX_OFF, APRS_WX_STATION, APRS_WX_COUNT } aprs_wx_t;
#define APRS_WX_SSID		13		// a weather station's
#define APRS_WX_STILL_M		50		// standing still: within this of where it began ...
#define APRS_WX_STILL_S		180		// ... for this long, or a fixed position
#define APRS_WX_MIN_S		300		// weather reports at most this often (they go with a beacon)

typedef struct {
	bool tx_on;		// automatic beacons (manual "send now" works without); off at every power-up, not stored
	uint8_t region;		// aprs_region_t
	uint32_t freq_hz;	// APRS_REGION_CUSTOM's frequency
	bool narrow;		// 12.5 kHz on the APRS frequency
	uint8_t ssid;
	char sym_table, sym_code;
	uint8_t path;		// aprs_path_t
	bool compressed;
	bool messaging;		// we take messages
	uint16_t interval_s;	// 0 = none
	bool smart;
	uint16_t distance_m;	// 0 = off
	bool after_ptt;
	bool boot;
	uint8_t level;		// AFSK level 0-100
	uint8_t power;		// RF power: 0 = the radio's current level (as for PTT), n = the board's level n - 1
	uint8_t txdelay;	// 10 ms units
	uint8_t via;		// aprs_via_t
	bool dmr_udt;		// ETSI UDT location, else Motorola LRRP
	uint32_t dmr_dst;	// destination ID (private call)
	bool kiss;		// KISS TNC on the host port
	bool to_is;		// our beacons to APRS-IS through the host helper
	bool rx_on;		// receive on the APRS frequency (boards with a receive path)
	bool igate;		// RF -> APRS-IS
	bool igate_tx;		// APRS-IS -> RF
	uint8_t digi;		// aprs_digi_mode_t
	bool mute;		// the speaker stays off on the APRS frequency in FM; decoding goes on, Monitor plays it
	uint8_t wx;		// aprs_wx_t: the weather in our beacons (CONFIG_WEATHER)
	bool wx_host;		// the weather service takes the host port instrument's readings (CONFIG_WEATHER)
	uint8_t wx_heard;	// and which APRS stations' weather: WEATHER_APRS_* (any, our callsign's, none)
	bool link;		// APRS on the Tropo link instead of AFSK (CONFIG_TROPO_LINK, tropo-link.md)
	uint32_t link_hz;	// ... on this channel
} aprs_cfg_t;	// where our position comes from and its ambiguity: the position service's settings (position.h)

void aprs_cfg_default(aprs_cfg_t *c);
// The APRS frequency c selects (0 = none): the Tropo link's with the link on
uint32_t aprs_cfg_freq(const aprs_cfg_t *c);
// The AFSK APRS frequency, link or not: the region's, or the custom one (what the codeplug's APRS record holds)
uint32_t aprs_cfg_afsk_freq(const aprs_cfg_t *c);
// Frequency of a region (0 for APRS_REGION_CUSTOM)
uint32_t aprs_region_hz(uint8_t region);
const char *aprs_region_name(uint8_t region);
// In a 2 m, 1.25 m or 70 cm amateur band
bool aprs_amateur_hz(uint32_t hz);
// A plausible amateur callsign (letters and digits, 3-6 characters, a digit after the first character, not N0CALL)
bool aprs_callsign_ok(const char *call);
// Our callsign without its SSID, the one our frames carry (the radio's name, when it is a callsign): copied into out
// (cap bytes with the NUL; out may be NULL). False when none is set
bool aprs_own_call(char *out, size_t cap);

// Why nothing can be sent now (aprs_view_t.block)
typedef enum {
	APRS_OK, APRS_NO_CALL, APRS_NO_FREQ, APRS_NOT_AMATEUR, APRS_NO_POSITION, APRS_NO_AFSK, APRS_BUSY,
} aprs_block_t;

// How an RF transmission ended (aprs_rf_done). The failures name the step that stopped it
typedef enum {
	APRS_RF_SENT, APRS_RF_BUSY, APRS_RF_ABORTED, APRS_RF_NO_KEY, APRS_RF_NO_AFSK, APRS_RF_TIMEOUT,
} aprs_rf_result_t;

typedef struct {
	char call[AX25_CALL_LEN + 4];	// "Q0TST-7", "" = none
	uint8_t block;		// aprs_block_t for RF
	uint32_t freq_hz;
	uint8_t pos_src;	// position_src_t in use
	bool pos_valid;
	int32_t lat, lon;
	uint16_t speed_kmh;	// 0xFFFF unknown
	uint16_t course;	// 0xFFFF unknown
	uint32_t pos_age_s;
	uint16_t next_s;	// to the next time based beacon, 0xFFFF none
	bool fix_wait;		// a beacon is due and waits for a good fix (APRS_FIX_WAIT_S at most)
	uint8_t last_why;	// aprs_why_t of the last beacon
	uint32_t last_ms;	// when (0 = none yet)
	uint32_t rf_sent, rf_failed, rf_busy;	// RF transmissions done, failed, given up on a busy channel
	uint8_t rf_fail;	// aprs_rf_result_t of the last failed one (APRS_RF_SENT: none yet)
	uint32_t dmr_sent, dmr_failed;
	uint32_t rx_frames, rx_bad;	// frames decoded, rejected (RX builds)
	uint32_t host_in, host_out, host_dropped;	// KISS frames from / to the host, host frames refused
	uint32_t txq_dropped;	// frames the full RF transmit queue refused (any source; a message waits instead)
	uint32_t igated, is_to_rf, digi_sent;
	uint32_t wx_sent;	// weather reports from SSID 13 queued (CONFIG_WEATHER)
	uint8_t stations, messages, unread;
	bool rf_active;		// the radio is on the APRS frequency for us now
	bool msg_pending;	// our message waiting for its ack / its next try
	uint8_t msg_tries;
	bool msg_acked;
	char last_info[48];	// the information field of our last beacon (truncated)
	uint32_t serial;	// bumped on every change worth a redraw
#if CONFIG_APRS_RX
	uint32_t msg_serial;		// bumped on each new (non-dup) inbound message addressed to us
	uint32_t last_msg_ms;		// hal_millis() when the newest such message arrived (0 = none yet)
	char last_msg_from[AX25_CALL_LEN + 4];	// who sent it
#endif
} aprs_view_t;

// Widest members first and the flags in bits: no padding (APRS_STATIONS of them live in aprs_s)
typedef struct {
	uint32_t heard_ms;
	int32_t lat, lon;
	uint32_t pos_ms;	// when the position was heard (heard_ms moves on with every packet; the position only with one)
	uint16_t course, speed_kn;
	uint16_t count;
	char call[AX25_CALL_LEN + 4];	// with SSID
	char sym_table, sym_code;
	uint8_t type;		// aprs_type_t of the last packet
	bool direct : 1;	// heard without a digipeater
	bool has_pos : 1;
	bool pos_direct : 1;	// the position came heard without a digipeater (a digipeater's copy of it leaves this)
	char text[24];		// comment / status (truncated)
} aprs_station_t;

// A message's place in the list (aprs_msg_t.state): one heard for us, or one of ours (CONFIG_PACKET keeps them) and how
// it went: still being sent (its tries), delivered (acked), sent with no ack asked for, not delivered (no ack after
// its tries, or another message took its place), refused by the station
typedef enum {
	APRS_MS_IN, APRS_MS_SENDING, APRS_MS_DELIVERED, APRS_MS_SENT, APRS_MS_FAILED, APRS_MS_REJECTED,
} aprs_msg_state_t;

typedef struct {
	char from[AX25_CALL_LEN + 4];	// who sent it; for one of ours, who it is to
	char text[68];
	char msgno[6];
	uint32_t ms;		// when it was heard, or first sent
	bool read;		// ours: always
	uint8_t state;		// aprs_msg_state_t
} aprs_msg_t;

// --- The radio task ---

typedef struct {
	bool can_rf;		// an FM APRS transmission could start now (nothing else on the air, no PTT, no scan ...)
	bool can_ack;		// ... or while FM is being received too: the link's acknowledgement goes the moment a burst
				// to us ends, before the squelch has closed (CONFIG_TROPO_LINK)
	bool fm_rx;		// receiving FM (the receive path's audio is worth demodulating)
	bool fm_ch;		// the channel is FM, whatever the radio does on it just now (a transmission of ours, SSTV):
				// where the link's data mode is concerned, the radio is on that channel (CONFIG_TROPO_LINK)
	uint32_t rx_hz;		// on this frequency: APRS receive runs only on the APRS frequency (and packet mode's)
	bool on_dmr;		// the channel is DMR with the call stack running (digital positions can go out)
	uint32_t own_dmr_id;
	uint32_t tx_hz;		// packet mode's (CONFIG_PACKET): the channel's frequency when it is FM simplex and may send
	bool narrow;		// ... at 12.5 kHz
} aprs_radio_t;

// Start-up (radio_sm_init), after the settings are loaded
void aprs_init(uint32_t now_ms);
// Every radio poll
void aprs_tick(const aprs_radio_t *r, uint32_t now_ms);
// Our own transmission (PTT, not APRS) ended: the "after PTT" trigger
void aprs_ptt_end(uint32_t now_ms);
// The settings changed underneath (RREQ_RELOAD): read them again
void aprs_reload(void);


// RF job for the radio core
typedef struct {
	uint32_t hz;
	bool narrow;
	bool pkt;		// packet mode's frames (CONFIG_PACKET): hz is the channel's
	uint8_t level;
	const uint8_t *tones;
	uint16_t nbits;
	// PCM instead of the tones (the Tropo link's burst): the board's tx_pcm_start fill, NULL for the tones
	size_t (*pcm)(void *ctx, int16_t *out, size_t n, int16_t amp);
	void *pcm_ctx;
	bool at_once;		// no wait for a clear channel or a slot: the link's acknowledgement, due as the burst ends
} aprs_rf_job_t;
// The link's acknowledgement waits for the air (data mode, CONFIG_TROPO_LINK): the radio core starts it where
// can_ack allows, not only from idle
bool aprs_rf_ack_pending(void);
// The radio core starts it: fills job (tones stay valid until aprs_rf_done). False: nothing after all
bool aprs_rf_take(aprs_rf_job_t *job, uint32_t now_ms);
// It went out, or not: a busy channel, or a failure (aprs_rf_result_t)
void aprs_rf_done(aprs_rf_result_t r, uint32_t now_ms);
// Seconds a pending job may wait for a clear channel before it is dropped
#define APRS_CSMA_GIVE_UP_MS	10000u


#if CONFIG_APRS_RX
// The receive path's diagnostics (debug link): the largest sample since it started (0: only silence, the squelch never
// opened or no audio arrives), tone decisions, the HDLC decoder's good frames, FCS errors and aborts, and the starts
// the board's receive path refused
typedef struct {
	uint16_t peak;
	uint32_t bits, frames, fcs_errors, aborts, start_fails;
} aprs_rx_stats_t;
void aprs_rx_stats(aprs_rx_stats_t *out);
// Received audio (the radio task reads it from the board's receive path or the PCM stream while receiving FM)
void aprs_rx_audio(const int16_t *s, size_t n, uint32_t now_ms);
// A decoded AX.25 frame (without the FCS): from the demodulator, or the tests
void aprs_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms);
// Called with a station's position heard on RF (FM; not an iGate's third-party packet, not DMR) when it moved, came
// direct where it had come only through a digipeater, or APRS_HEARD_REPEAT_MS after the last one, with the course it
// sent (1-360, or APRS_COURSE_NONE) and whether it came direct (no digipeater marked as used in its path):
// navigation's map, navigate_aprs_heard. The radio task, under the lock
#define APRS_HEARD_REPEAT_MS	600000u
void aprs_set_heard_hook(void (*fn)(const char *call, int32_t lat, int32_t lon, uint16_t course, bool direct,
				   uint32_t now_ms));
// A DMR caller's position (ETSI GPS Info) for the station list: named by its alias's callsign, else its DMR ID.
// Any task. Not gated or sent anywhere: the list only
void aprs_dmr_heard(uint32_t id, const char *alias, int32_t lat, int32_t lon, uint32_t now_ms);
#endif

// --- Any task ---

void aprs_set_lock(void (*lock)(void), void (*unlock)(void));
void aprs_get_view(aprs_view_t *v);
void aprs_get_cfg(aprs_cfg_t *c);
// Settings in effect now and saved (core/settings)
void aprs_set_cfg(const aprs_cfg_t *c, uint32_t now_ms);
// "Send now": a position beacon at once (on the configured paths)
bool aprs_send_now(void);
// Message options. Position appends a coordinate snapshot to the text; ACK adds a message number and retries.
#define APRS_MSG_ACK		0x01u
#define APRS_MSG_POSITION	0x02u
#if CONFIG_APRS_RX
uint8_t aprs_station_count(void);
bool aprs_station(uint8_t i, aprs_station_t *out);	// 0 = most recent
bool aprs_station_find(const char *call, aprs_station_t *out);	// exact callsign, one locked copy
uint8_t aprs_msg_count(void);
bool aprs_msg(uint8_t i, aprs_msg_t *out);		// 0 = newest; marks it read
bool aprs_msg_peek(uint8_t i, aprs_msg_t *out);	// leaves unread state alone
bool aprs_msg_delete(uint8_t i);
#endif

#if CONFIG_PACKET
// --- Packet mode (aprs_ax25.c, docs/spec/packet.md): a computer on the cable runs AX.25 through the radio ---
// The computer asks for it (the debug link's PKT POLL) and it stays on while the computer asks again within
// APRS_PKT_KEEP_MS. Meanwhile the receive path runs on the FM channel the radio is on, whatever its frequency, and every
// frame heard goes to the computer (I, S and U frames too). The computer's frames go out on that channel when it is FM
// simplex in an amateur band the radio may send in, with our callsign as their source: CSMA, the APRS level and power,
// APRS_PKT_BURST of them at once, then one every APRS_PKT_REFILL_MS. Never while the KISS setting holds the port
#define APRS_PKT_KEEP_MS	30000u
#define APRS_PKT_BURST		8
#define APRS_PKT_REFILL_MS	2000u

typedef struct {
	bool on;		// packet mode on
	bool kiss;		// the KISS setting holds the host port: packet mode can't start
	bool rx;		// the receive path runs on the channel
	bool sending;		// our frames are on the air now
	bool msg_pending;	// our APRS message still waits for its ack or next try
	uint32_t rx_hz;		// the channel, when it is FM (0: not)
	uint32_t tx_hz;		// where our frames go: the channel when it can take them, else 0
	bool narrow;
	char call[AX25_CALL_LEN + 4];	// our callsign with the APRS SSID ("" none set)
	uint16_t ring;		// bytes of frames waiting for the computer
	uint8_t queued;		// our frames waiting for the air
	uint8_t tokens;		// frames that may go at once now
	uint32_t rx_frames, tx_frames, tx_failed, lost;	// heard, sent, dropped unsent, heard with no room for them
	uint32_t msg_serial;	// the APRS messages list changed
} aprs_pkt_status_t;

// What packet mode's frames for the air came to (aprs_pkt_send)
typedef enum {
	APRS_PKT_QUEUED, APRS_PKT_OFF, APRS_PKT_BAD, APRS_PKT_NOT_OURS, APRS_PKT_NO_CALL, APRS_PKT_CHANNEL, APRS_PKT_FULL,
} aprs_pkt_result_t;

// Any task (the debug link). What the computer asks of packet mode (APRS_PKT_ASK_*): to end it, to keep it on for
// APRS_PKT_KEEP_MS more, or nothing (its status alone, the messages list's serial). The status in st
enum { APRS_PKT_ASK_OFF, APRS_PKT_ASK_ON, APRS_PKT_ASK_STATUS };
void aprs_pkt_poll(uint8_t ask, aprs_pkt_status_t *st, uint32_t now_ms);
// The frames heard, oldest first, each whole: its length (u16 little endian) and its bytes, as many as fit in max.
// Their count in *count; the bytes used returned. The rest wait for the next call
size_t aprs_pkt_read(uint8_t *out, size_t max, uint8_t *count);
// A frame for the air (AX.25 without the FCS): checked and queued, or why not (aprs_pkt_result_t)
uint8_t aprs_pkt_send(const uint8_t *frame, size_t n, uint32_t now_ms);
// Radio task: packet mode is on (the receive path stays with the channel)
bool aprs_pkt_active(void);
// The APRS messages list changed: bumped on each change to it (one heard, ours sent, acked, deleted)
uint32_t aprs_msg_serial(void);
#else
static inline bool aprs_pkt_active(void) { return false; }
#endif

#if CONFIG_TROPO_LINK
// --- The link's data mode for a computer on the cable (klink.h, docs/spec/link-data.md; the debug link's LINK) ---
#include "klink/klink.h"
typedef struct {
	klink_data_status_t d;
	bool rx;		// the link's modem listens on the channel now
	bool on_channel;	// the radio sits on the link's channel, FM: it hears what is sent to it, and may send
	uint32_t hz;		// the link's channel
	char call[AX25_CALL_LEN + 4];	// our callsign with the APRS SSID ("" none set)
	uint32_t headers, blocks, bad, sent;	// the link's counters (klink_stats_t)
} aprs_link_status_t;
// Any task. ask as packet mode's (APRS_PKT_ASK_*): end data mode, keep it on, or the status alone
enum { APRS_LINK_ASK_OFF, APRS_LINK_ASK_ON, APRS_LINK_ASK_STATUS };
void aprs_link_poll(uint8_t ask, aprs_link_status_t *st, uint32_t now_ms);
#endif

// --- The host link (aprs_host.c) ---

// The KISS setting is on: the host port is APRS's (KISS frames with the AX.25 half, NMEA positions in any build)
bool aprs_host_enabled(void);

// --- Calls into the AX.25 half (aprs_ax25.c, CONFIG_APRS_AFSK) that callers outside it use. Built without it they
// answer "nothing there", so a caller needs no switch of its own ---
#if CONFIG_APRS_AFSK
const char *aprs_path_text(uint8_t path);
// A storage job (it writes flash; not the radio or UI task): our path, SSID and frequency into the codeplug's APRS
// record 1, so the CPS reads what the radio uses. False when there is no such record or the write failed
bool aprs_to_codeplug(void);
// The level an RF transmission keys at: APRS's own setting (aprs_cfg_t.power: n = the board's level n - 1, capped at
// its highest) or, with none (0), the radio's current level
uint8_t aprs_tx_power(uint8_t current);
// A transmission is waiting (the radio core then checks it can start)
bool aprs_rf_pending(void);
// The radio can receive APRS: a build with CONFIG_APRS_RX on a board with an AFSK receive path (board.afsk->rx_*) or
// FM receive audio on its PCM stream (AUDIO_TAP_FM_RX)
bool aprs_can_receive(void);
// The receive path is running (the receiver must stay awake: no battery saving)
bool aprs_rx_listening(void);
// The frequency the receive path decodes on, 0 when receiving is off or the radio can't (radio task)
uint32_t aprs_rx_freq(void);
// Stop the receive path at once (radio task): before tuning away from the APRS frequency (aprs_ax25.c)
void aprs_rx_release(void);
// The APRS frequency while its audio is muted (aprs_cfg_t mute), else 0 (radio task)
uint32_t aprs_mute_hz(void);
// A status packet (">text")
bool aprs_send_status(const char *text);
// A message with acks and retries; false when one is still waiting or the text is unusable
bool aprs_send_message(const char *to, const char *text);
bool aprs_send_message_opts(const char *to, const char *text, uint8_t flags);
// RAM-only override for bench tests (debug link): the callsign ("" = back to the settings / codeplug)
void aprs_set_test_call(const char *call);
// A KISS data frame (AX.25 without FCS) from the host for RF: checked (our callsign as the source, rate limit)
bool aprs_host_frame(const uint8_t *frame, size_t n, uint32_t now_ms);
// An APRS-IS line from the host helper (KISS SetHardware 'G')
void aprs_host_is_line(const char *line, size_t n, uint32_t now_ms);
// KISS-encoded bytes for the host: copies up to max, returns the count (0 = nothing waiting)
size_t aprs_host_output(uint8_t *out, size_t max);
// Or the same output a frame at a time, not KISS-encoded (type byte first): the next frame into out, its length (0
// = none waiting). Waits while a frame aprs_host_output has begun is still under way (0); one longer than max is
// dropped and counted
size_t aprs_host_frame_take(uint8_t *out, size_t max);
#else
static inline bool aprs_host_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	(void)frame;
	(void)n;
	(void)now_ms;
	return false;
}
static inline void aprs_host_is_line(const char *line, size_t n, uint32_t now_ms) { (void)line; (void)n; (void)now_ms; }
static inline size_t aprs_host_output(uint8_t *out, size_t max) { (void)out; (void)max; return 0; }
static inline size_t aprs_host_frame_take(uint8_t *out, size_t max) { (void)out; (void)max; return 0; }
static inline const char *aprs_path_text(uint8_t path) { (void)path; return ""; }
static inline bool aprs_to_codeplug(void) { return false; }
static inline uint8_t aprs_tx_power(uint8_t current) { return current; }
static inline bool aprs_rf_pending(void) { return false; }
static inline bool aprs_can_receive(void) { return false; }
static inline bool aprs_rx_listening(void) { return false; }
static inline uint32_t aprs_rx_freq(void) { return 0u; }
static inline void aprs_rx_release(void) {}
static inline uint32_t aprs_mute_hz(void) { return 0u; }
static inline bool aprs_send_status(const char *text) { (void)text; return false; }
static inline bool aprs_send_message(const char *to, const char *text) { (void)to; (void)text; return false; }
static inline bool aprs_send_message_opts(const char *to, const char *text, uint8_t flags)
{
	(void)to;
	(void)text;
	(void)flags;
	return false;
}
static inline void aprs_set_test_call(const char *call) { (void)call; }
#endif

#endif
