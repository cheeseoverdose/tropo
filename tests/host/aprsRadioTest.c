// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// APRS through the radio core (docs/spec/aprs.md 6, 7, 9): the engine (core/aprs/aprs.c) and radio_sm.c's APRS block
// in an FM-only build, against a fake board with an AFSK transmitter whose tones are decoded back to AX.25 frames.
// Defaults (nothing sent), the amateur and callsign rules, beacon triggers and the hard minimum, CSMA on a busy
// channel, PTT cutting a transmission short, return to the channel, KISS frames from the host, NMEA from the host,
// messages with retries and acks, the station list, the digipeater and the iGate rules.
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "radio/radio_sm.h"
#include "settings/settings.h"
#include "aprs/aprs.h"
#include "aprs/aprs_host.h"
#include "aprs/aprs_beacon.h"
#include "aprs/aprs_fmt.h"
#include "aprs/aprs_int.h"	// configure(): the first beacon taken as sent
#include "aprs/ax25.h"
#include "aprs/hdlc.h"
#include "aprs/kiss.h"
#include "aprs/afsk.h"
#include "radio/tx_limit.h"
#include "codeplug/codeplug_kv.h"	// the settings area fakes
#include "fuzz.h"
#include "ui/ui_svc_aprs.h"
#include "ui/ui_svc.h"
#if CONFIG_WEATHER
#include "weather/weather.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "debuglink/dl_fmt.h"
#endif

static int failures;
static int checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

#define CH_HZ		146520000u
#define CH2_HZ		146050000u
#define APRS_HZ		144575000u	// the default region's (New Zealand)

// ---- fake board ----
static struct {
	uint32_t rx_hz;
	int tx_calls;
	uint32_t tx_hz;
	uint8_t tx_power;
	int tx_off_calls;
	bool keyed;
	uint16_t tone_hz;	// the TX tone in force (0 = the microphone)
	radio_bw_t tx_bw;	// the bandwidth the last key-up used
	subtone_t tx_sub;	// the subtone the last key-up sent
	uint8_t noise_on_aprs;	// noise reading on 144.390 (low = a carrier)
	uint8_t noise_on_ch;	// ... and on CH_HZ (0: none there, 120)
	uint8_t noise_else;	// ... and anywhere else (0: none there, 120): a carrier on the link's channel
	// AFSK
	uint8_t tones[600];
	uint16_t nbits;
	int starts, stops;
	uint32_t afsk_end_ms;
	bool afsk_busy;
	uint8_t level;
	// Faults
	bool tx_fail;		// the transmitter won't key
	bool afsk_fail;		// the AFSK transmitter won't start
	bool afsk_stuck;	// ... or never finishes
} hw;

static uint32_t now;
uint32_t hal_millis(void) { return now; }	// ui_svc_aprs.c

static ui_event_t last_ev;
static int n_ev;
bool ui_notify(const ui_event_t *ev) { last_ev = *ev; n_ev++; return true; }
static char frames[8][AX25_TNC2_MAX];	// what went out, decoded from the tones
static int nframes;

static void r_init(void) {}
static void r_set_mode(radio_mode_t m) { (void)m; }
// Tunes off the APRS frequency with APRS receive still holding the FM audio: on the HR_C7000 a P25, NXDN or YSF
// engine can't start then (dmr_glue.c air_take), so this must stay 0
static int retune_while_aprs;
static bool r_rx(uint32_t hz, radio_bw_t bw, const subtone_t *t)
{
	(void)bw;
	(void)t;
#if CONFIG_APRS_RX
	if (hz != APRS_HZ && aprs_rx_listening()) {
		retune_while_aprs++;
	}
#endif
	hw.rx_hz = hz;
	return true;
}
static bool r_tx(uint32_t hz, radio_bw_t bw, uint8_t p, const subtone_t *t)
{
	if (hw.tx_fail) {
		return false;
	}
	hw.tx_bw = bw;
	hw.tx_sub = *t;
	hw.tx_calls++;
	hw.tx_hz = hz;
	hw.tx_power = p;
	hw.keyed = true;
	return true;
}
static void r_tx_off(void)
{
	hw.tx_off_calls++;
	hw.keyed = false;
}
static void r_status(radio_status_t *st)
{
	st->noise = hw.rx_hz == APRS_HZ ? hw.noise_on_aprs : hw.rx_hz == CH_HZ && hw.noise_on_ch != 0 ? hw.noise_on_ch :
		    hw.noise_else != 0 ? hw.noise_else : 120;
	st->rssi_dbm = st->noise < 64 ? -80 : -120;	// a signal reads above the floor (a voice peak's noise doesn't drop it)
	st->carrier = false;
	st->tone_ok = true;
}
static bool spk_on;	// the board's FM speaker path (radio_sm.c outputs)
static bool spk_muted;	// speaker_mute, when test_mute gives the fake board one
static int spk_blips;	// the speaker audible on the APRS frequency while muted (on and unmuted at once)
static bool blip_watch;	// count spk_blips
static void blip_check(void)
{
	if (blip_watch && spk_on && !spk_muted && hw.rx_hz == APRS_HZ) {
		spk_blips++;
	}
}
static void r_audio(bool on) { spk_on = on; blip_check(); }
static void r_speaker_mute(bool mute) { spk_muted = mute; blip_check(); }
static bool r_tone(uint16_t hz)
{
	hw.tone_hz = hz;
	return true;
}
static hal_radio_t fake_radio = {	// not const: test_mute gives it speaker_mute
	.init = r_init, .set_mode = r_set_mode, .rx = r_rx, .tx = r_tx, .tx_off = r_tx_off, .status = r_status,
	.audio = r_audio, .tx_tone = r_tone,
};

static void p_led(uint8_t which, bool on) { (void)which; (void)on; }
static uint16_t p_battery_mv(void) { return 7600; }
static uint8_t p_battery_pct(void) { return 80; }
static uint8_t p_mic(void) { return 0; }
static const hal_power_t fake_power = {
	.led = p_led, .battery_mv = p_battery_mv, .battery_pct = p_battery_pct, .mic_level = p_mic,
};

// The tones back to frames, as a receiver would
static void decode_tones(void)
{
	hdlc_dec_t d;
	hdlc_dec_init(&d);
	for (uint32_t i = 0; i < hw.nbits; i++) {
		size_t n = hdlc_dec_bit(&d, hdlc_tone_bit(hw.tones, i));
		ax25_frame_t f;
		if (n != 0 && nframes < 8 && ax25_decode(d.buf, n, &f)) {
			ax25_to_tnc2(&f, frames[nframes++], AX25_TNC2_MAX);
		}
	}
}

static bool a_tx_start(const uint8_t *t, uint16_t n, uint16_t baud, uint16_t mark, uint16_t space, uint8_t level)
{
	if (hw.afsk_fail || !hw.keyed || baud != 1200 || mark != 1200 || space != 2200 || (n + 7u) / 8u > sizeof(hw.tones)) {
		return false;
	}
	memcpy(hw.tones, t, (n + 7u) / 8u);
	hw.nbits = n;
	hw.level = level;
	hw.starts++;
	hw.afsk_busy = true;
	hw.afsk_end_ms = now + (uint32_t)n * 1000u / 1200u;
	decode_tones();
	return true;
}
static bool a_tx_busy(void)
{
	if (hw.afsk_busy && !hw.afsk_stuck && (int32_t)(now - hw.afsk_end_ms) >= 0) {
		hw.afsk_busy = false;
	}
	return hw.afsk_busy;
}
static void a_tx_stop(void)
{
	hw.stops++;
	hw.afsk_busy = false;
}
static hal_afsk_t fake_afsk = { .tx_start = a_tx_start, .tx_busy = a_tx_busy, .tx_stop = a_tx_stop };	// a test swaps it

// The PCM stream (no receive path of the AFSK's own): FM receive audio on its input when the tap says so
static struct {
	audio_block_cb_t cb;
	void *ctx;
	int starts, stops;
} pcm;
static bool s_start(audio_block_cb_t cb, void *ctx)
{
	pcm.cb = cb;
	pcm.ctx = ctx;
	pcm.starts++;
	return true;
}
static void s_stop(void)
{
	pcm.cb = NULL;
	pcm.stops++;
}
static void s_speaker(bool on) { (void)on; }
static const hal_audio_t fake_audio = { .start = s_start, .stop = s_stop, .speaker_pcm = s_speaker };
static hal_audio_tap_t fake_tap;	// caps 0: the stream's input is the microphone

// A broadcast receiver on an empty frequency: an APRS job's carrier sense must read the channel receiver on 144.390
static bool bc_on;
static bool b_power(bool on) { bc_on = on; return true; }
static bool b_tune(uint32_t khz) { (void)khz; return bc_on; }
static bool b_seek(bool up) { (void)up; return false; }
static void b_volume(uint8_t level) { (void)level; }
static bool b_status(bcast_status_t *st)
{
	memset(st, 0, sizeof(*st));
	st->rssi = 5;
	return bc_on;
}
static void b_audio(bool on) { (void)on; }
static const hal_bcast_t fake_bcast = {
	.lo_khz = 65000, .hi_khz = 108000, .grid_khz = 50, .power = b_power, .tune = b_tune, .seek = b_seek,
	.volume = b_volume, .status = b_status, .audio = b_audio,
};

#if CONFIG_DUAL_WATCH
static struct {
	bool up, active;
	uint32_t hz;
	int tunes, stops;
} other_rx;

static bool x_tune(const rx2_tune_t *t)
{
	if (!other_rx.up) {
		return false;
	}
	other_rx.hz = t->rx_hz;
	other_rx.tunes++;
	return true;
}
static void x_stop(void) { other_rx.stops++; }
static void x_status(rx2_status_t *st)
{
	memset(st, 0, sizeof(*st));
	st->up = st->tuned = other_rx.up;
	st->active = other_rx.active;
}
static void x_audio(bool on) { (void)on; }
static const hal_rx2_t fake_rx2 = { .tune = x_tune, .stop = x_stop, .status = x_status, .audio = x_audio };
#endif

static const band_t bands[] = {
	{ 136000000, 174000000, true }, { 400000000, 480000000, true }, { 65000000, 108000000, false },
};
static const char *const power_names[] = { "L", "H" };

// A module that is always there and always on (hal_gps_t with no hooks)
static const hal_gps_t fake_gps = { 0 };

const board_t board = {
	.name = "fake",
	.caps = CAP_GPS | CAP_BCAST_FM,
	.gps = &fake_gps,
	.bands = bands,
	.band_count = 3,
	.power_count = 2,
	.power_names = power_names,
	.power_default = 0,
	.radio = &fake_radio,
	.power = &fake_power,
	.battery_low_mv = 6400,
	.battery_critical_mv = 6000,
	.afsk = &fake_afsk,
	.audio = &fake_audio,
	.audio_tap = &fake_tap,
	.bcast = &fake_bcast,
#if CONFIG_DUAL_WATCH
	.rx2 = &fake_rx2,
#endif
};

// ---- fake codeplug ----
static channel_t chan, chan2;
static zone_t zone;
static char cp_name[CODEPLUG_NAME_LEN + 1];
codeplug_source_t codeplug_source(void) { return CODEPLUG_OPENFW; }
static uint32_t cp_serial = 1;
static char cp_path[2][10];		// the APRS record's path entries
static uint8_t cp_ssid;			// ... and its SSID
static uint32_t cp_hz;			// ... and its frequency (0 = none)
uint32_t codeplug_serial(void) { return cp_serial; }
void codeplug_kv_begin(codeplug_kv_cursor_t *c, uint16_t lo, uint16_t hi) { (void)c; (void)lo; (void)hi; }	// no settings area
int codeplug_kv_next(codeplug_kv_cursor_t *c, uint16_t *key, void *buf, uint16_t max)
	{ (void)c; (void)key; (void)buf; (void)max; return -1; }
uint8_t codeplug_kv_serial(void) { return 0; }
int codeplug_kv_get(uint16_t key, void *buf, uint16_t max) { (void)key; (void)buf; (void)max; return -1; }
bool codeplug_kv_write(const codeplug_kv_op_t *ops, uint8_t n) { (void)ops; (void)n; return false; }
void storage_lock(void) {}
void storage_unlock(void) {}
void storage_quick_lock(void) {}
void storage_quick_unlock(void) {}
uint16_t codeplug_channel_count(void) { return 2; }
bool codeplug_channel(uint16_t n, channel_t *out)
{
	if (n == 1) {
		*out = chan;
		return true;
	}
	if (n == 2) {
		*out = chan2;
		return true;
	}
	return false;
}
uint16_t codeplug_zone_count(void) { return 1; }
bool codeplug_zones_stored(void) { return true; }
bool codeplug_zone(uint16_t i, zone_t *out)
{
	if (i != 0) {
		return false;
	}
	*out = zone;
	return true;
}
void codeplug_radio_name(char out[CODEPLUG_NAME_LEN + 1]) { memcpy(out, cp_name, sizeof(cp_name)); }
bool codeplug_aprs(uint8_t n, codeplug_aprs_t *out)
{
	memset(out, 0, sizeof(*out));
	if (n != 1) {
		return false;
	}
	strcpy(out->comment, "RadioFoundry test");
	strcpy(out->path[0], cp_path[0]);
	strcpy(out->path[1], cp_path[1]);
	out->ssid = cp_ssid;
	out->tx_hz = cp_hz;
	return true;
}
bool codeplug_set_aprs_path(uint8_t n, const char *path1, const char *path2)
{
	if (n != 1) {
		return false;
	}
	strcpy(cp_path[0], path1);
	strcpy(cp_path[1], path2);
	cp_serial++;
	return true;
}
static unsigned cp_ssid_writes;
bool codeplug_set_aprs_ssid(uint8_t n, uint8_t ssid)
{
	if (n != 1 || ssid > 15) {
		return false;
	}
	cp_ssid = ssid;
	cp_ssid_writes++;
	cp_serial++;
	return true;
}
static unsigned cp_hz_writes;
static void (*cp_hz_hook)(void);	// once, after a frequency write: what another task does meanwhile
bool codeplug_set_aprs_freq(uint8_t n, uint32_t hz)
{
	if (n != 1) {
		return false;
	}
	cp_hz = hz;
	cp_hz_writes++;
	cp_serial++;
	void (*hook)(void) = cp_hz_hook;
	cp_hz_hook = NULL;
	if (hook != NULL) {
		hook();
	}
	return true;
}
void codeplug_boot_text(char line1[CODEPLUG_NAME_LEN + 1], char line2[CODEPLUG_NAME_LEN + 1])
{
	line1[0] = line2[0] = '\0';
}

// The host link isn't here: aprs_host.c registers with it
#include "hostlink/hostlink.h"
void hostlink_set_tnc(const hostlink_tnc_t *tnc) { (void)tnc; }

// ---- helpers ----
static radio_sm_t sm;

static void run(uint32_t ms)
{
	for (uint32_t t = 0; t < ms; t += RADIO_POLL_MS) {
		now += RADIO_POLL_MS;
		radio_sm_poll(&sm, now);
	}
}

// Run until the AFSK transmitter has started n times in all (CSMA waits a random number of slots)
static bool wait_start(int n, uint32_t max_ms)
{
	for (uint32_t t = 0; t < max_ms && hw.starts < n; t += RADIO_POLL_MS) {
		run(RADIO_POLL_MS);
	}
	return hw.starts >= n;
}

// ... and until it is back on the channel
static void wait_idle(void)
{
	for (int i = 0; i < 400 && (sm.aprs_phase != 0 || hw.keyed); i++) {
		run(RADIO_POLL_MS);
	}
}

static void req(uint8_t type, int32_t arg)
{
	radio_req_t r = { type, arg, 0 };
	radio_sm_request(&sm, &r, now);
}

static void reset(void)
{
	memset(&hw, 0, sizeof(hw));
#if CONFIG_DUAL_WATCH
	memset(&other_rx, 0, sizeof(other_rx));
#endif
	hw.noise_on_aprs = 120;
	nframes = 0;
	memset(frames, 0, sizeof(frames));
	now = 1000;
	memset(&chan, 0, sizeof(chan));
	strcpy(chan.name, "Home");
	chan.rx_hz = chan.tx_hz = CH_HZ;
	chan.mode = RADIO_MODE_FM;
	chan.bw = RADIO_BW_25K;
	chan.power = CODEPLUG_POWER_DEFAULT;
	chan2 = chan;
	strcpy(chan2.name, "Other");
	chan2.rx_hz = chan2.tx_hz = CH2_HZ;
	memset(&zone, 0, sizeof(zone));
	strcpy(zone.name, "Z");
	zone.count = 1;
	zone.channels[0] = 1;
	strcpy(cp_name, "");
	strcpy(cp_path[0], "WIDE1-1");
	strcpy(cp_path[1], "WIDE2-1");
	cp_ssid = APRS_SSID_DEFAULT;
	cp_ssid_writes = 0;
	cp_hz = 0;
	cp_hz_writes = 0;
	cp_hz_hook = NULL;
	settings_init();
	radio_sm_init(&sm, now);
	aprs_set_test_call("");
}

// The fixed position (the position service's setting)
static void fixed_position(int32_t lat, int32_t lon)
{
	position_cfg_t pc;
	position_get_cfg(&pc);
	pc.fix_lat = lat;
	pc.fix_lon = lon;
	position_set_cfg(&pc, now);
}

// The settings read again, as the radio core does when they were replaced (RREQ_RELOAD)
static void reload_settings(void)
{
	settings_t st;
	settings_read(&st);
	position_load(&st);
	aprs_reload();
}

// Callsign, a fixed position, automatic beacons every interval_s
static void configure(uint16_t interval_s, bool smart)
{
	aprs_cfg_t c;
	fixed_position(490583333, -720291667);	// 49 03.50 N, 072 01.75 W
	aprs_get_cfg(&c);
	c.tx_on = true;
	c.interval_s = interval_s;
	c.smart = smart;
	c.compressed = false;
	aprs_set_cfg(&c, now);
	// Turning beacons on sends the first at once (test_first_beacon): the tests that use this time theirs from here
	aprs_s.bc.sent_once = true;
	aprs_s.bc.last_ms = now;
}

static bool host_out_has(const char *needle)
{
	static uint8_t buf[2048];
	size_t n = aprs_host_output(buf, sizeof(buf) - 1);
	buf[n] = 0;
	for (size_t i = 0; i + strlen(needle) <= n; i++) {
		if (memcmp(buf + i, needle, strlen(needle)) == 0) {
			return true;
		}
	}
	return false;
}

#if CONFIG_APRS_RX
// Messages heard for us (CONFIG_PACKET keeps ours in the same list)
static uint8_t inbox_count(void)
{
	uint8_t n = 0;
	aprs_msg_t m;
	for (uint8_t i = 0; aprs_msg_peek(i, &m); i++) {
		n = (uint8_t)(n + (m.state == APRS_MS_IN ? 1u : 0u));
	}
	return n;
}
#endif

static void rx_line(const char *tnc2)
{
	ax25_frame_t f;
	uint8_t buf[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(tnc2, strlen(tnc2), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, buf, sizeof(buf));
	aprs_rx_frame(buf, n, now);
}

// ---- tests ----

static void test_defaults(void)
{
	reset();
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.block == APRS_NO_CALL);		// no callsign in the settings or the codeplug
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	CHECK(!c.tx_on && c.region == APRS_REGION_NZ && aprs_cfg_freq(&c) == APRS_HZ && c.ssid == 7);
	// Callsign and a position, but transmit off: nothing in an hour
	strcpy(cp_name, "Q1TST");
	fixed_position(490583333, -720291667);
	aprs_set_cfg(&c, now);
	run(3600u * 1000u);
	CHECK(hw.tx_calls == 0 && hw.starts == 0);
	aprs_get_view(&v);
	CHECK(v.block == APRS_OK && strcmp(v.call, "Q1TST-7") == 0 && v.pos_valid && v.pos_src == POSITION_SRC_FIXED);
	CHECK(hw.rx_hz == CH_HZ);
	// N0CALL (refused by name) and a name without a digit are no callsign
	CHECK(!aprs_callsign_ok("N0CALL") && !aprs_callsign_ok("QTEST") && !aprs_callsign_ok("1ABC") &&
	      aprs_callsign_ok("Q1ABC") && aprs_callsign_ok("Q2Q0AB") && aprs_callsign_ok("QK2ABC"));
}

static void test_beacon_on_air(void)
{
	reset();
	aprs_set_test_call("q1tst");
	configure(60, false);
	run(59u * 1000u);
	CHECK(hw.starts == 0 && hw.rx_hz == CH_HZ);
	CHECK(wait_start(1, 5000));
	CHECK(hw.tx_calls == 1 && hw.tx_hz == APRS_HZ && hw.starts == 1);
	CHECK(sm.view.state == RS_TX);
	CHECK(sm.view.tx_auto && !radio_view_wakes(&sm.view));	// a timed beacon leaves the screen as it is
	CHECK(nframes == 1);
	CHECK(strcmp(frames[0], "Q1TST-7>" APRS_TOCALL ",WIDE1-1,WIDE2-1:!4903.50N/07201.75W[RadioFoundry test") == 0);
	if (nframes > 0) {
		printf("# on air: %s\n", frames[0]);
	}
	// preamble 300 ms = 45 flags: the first frame bit starts after 360 symbols
	CHECK(hw.nbits > 45u * 8u && hw.level == APRS_LEVEL_DEFAULT);
	wait_idle();
	CHECK(hw.stops == 1 && hw.tx_off_calls == 1 && !hw.keyed && hw.rx_hz == CH_HZ && sm.view.state == RS_IDLE);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.rf_sent == 1 && v.last_why == APRS_WHY_INTERVAL);
	// the next one a minute after that one
	run(55u * 1000u);
	CHECK(hw.starts == 1);
	CHECK(wait_start(2, 8000));
}

// The test TX limit refuses a beacon whose frequency isn't on its list at key-up (APRS_RF_NO_KEY): nothing keyed, the
// radio back on the channel. With the APRS frequency on it, the beacon goes
static void test_tx_limit(void)
{
#if CONFIG_DEBUGLINK
	static const uint32_t ch[] = { CH_HZ }, both[] = { CH_HZ, APRS_HZ };
	tx_limit_info_t l0, l;
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	tx_limit_get(&l0, NULL, 0);
	CHECK(tx_limit_set(false, ch, 1));
	CHECK(aprs_send_now());
	run(8000);
	tx_limit_get(&l, NULL, 0);
	CHECK(hw.tx_calls == 0 && !hw.keyed && hw.starts == 0 && hw.rx_hz == CH_HZ);
	CHECK(l.refused == l0.refused + 1 && l.last_hz == APRS_HZ);
	CHECK(tx_limit_set(false, both, 2));
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 8000) && hw.tx_hz == APRS_HZ);
	wait_idle();
	CHECK(tx_limit_set(false, NULL, 0));
#endif
}

static void test_min_interval(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(1, false);	// asks for every second: the hard minimum is 30 s
	run(10u * 60u * 1000u);
	CHECK(hw.starts >= 18 && hw.starts <= 21);
}

static void test_busy_channel(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	hw.noise_on_aprs = 30;	// a carrier on 144.390
	run(61u * 1000u);
	CHECK(hw.rx_hz == APRS_HZ && hw.tx_calls == 0);	// listening
	run(10u * 1000u);
	CHECK(hw.tx_calls == 0 && hw.rx_hz == CH_HZ);	// gave up, back on the channel
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.rf_busy == 1);
	hw.noise_on_aprs = 120;
	run(20u * 1000u);	// tried again after the retry wait
	CHECK(hw.starts == 1);
}

// On a broadcast channel the beacon's carrier sense reads the channel receiver on 144.390, not the broadcast one
static void test_bcast_channel(void)
{
	reset();
	chan.rx_hz = chan.tx_hz = 100100000u;
	radio_sm_init(&sm, now);
	aprs_set_test_call("Q1TST");
	configure(60, false);
	hw.noise_on_aprs = 30;	// a carrier on 144.390; the broadcast frequency is empty
	aprs_view_t v;
	aprs_get_view(&v);
	uint32_t busy = v.rf_busy;
	run(61u * 1000u);
	CHECK(sm.view.bcast && hw.rx_hz == APRS_HZ && hw.tx_calls == 0);	// listening, and holding off
	run(10u * 1000u);
	aprs_get_view(&v);
	CHECK(hw.tx_calls == 0 && v.rf_busy == busy + 1);
	CHECK(sm.view.bcast && sm.view.state == RS_RX);	// back on the broadcast channel, listening again
}

static void test_ptt_cuts(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	run(60u * 1000u + 100u);	// on the APRS frequency, listening or keyed
	CHECK(hw.rx_hz == APRS_HZ || hw.keyed);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && hw.tx_hz == CH_HZ);	// talking on the channel
	run(3000);
	CHECK(hw.starts == 0 || hw.stops >= 1);
	req(RREQ_PTT, 0);
	run(100);
	CHECK(sm.view.state == RS_IDLE && hw.rx_hz == CH_HZ);
	run(20u * 1000u);	// the beacon goes again later
	CHECK(hw.starts >= 1);
}

#if CONFIG_DUAL_WATCH
static void test_dual_watch_beacon(void)
{
	reset();
	zone.count = 2;
	zone.channels[1] = 2;
	radio_sm_init(&sm, now);
	aprs_set_test_call("N0TST");
	configure(0, false);
	radio_req_t watch = { RREQ_SCAN, RSCAN_DUAL, 1 };
	radio_sm_request(&sm, &watch, now);
	CHECK(sm.scan.kind == SCAN_DUAL);
	for (int i = 0; i < 100 && sm.dual_at != 1; i++) {
		run(RADIO_POLL_MS);
	}
	CHECK(sm.dual_at == 1 && hw.rx_hz == CH2_HZ);
	uint32_t steps = sm.scan.steps;
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 5000));
	CHECK(sm.scan.kind == SCAN_DUAL && hw.tx_hz == APRS_HZ && hw.starts == 1);
	wait_idle();
	CHECK(sm.scan.kind == SCAN_DUAL && sm.scan.phase == SCAN_PH_LISTEN &&
	      sm.dual_at == 1 && hw.rx_hz == CH2_HZ && !hw.keyed);
	run(RADIO_SCAN_DWELL_MS + RADIO_POLL_MS);
	CHECK(sm.dual_at == 0 && hw.rx_hz == CH_HZ);
	run(5000);
	CHECK(sm.scan.kind == SCAN_DUAL && sm.scan.steps > steps);
	// PTT still uses the selected channel after a beacon interrupted the watch.
	req(RREQ_PTT, 1);
	CHECK(sm.scan.kind == SCAN_DUAL && hw.tx_hz == CH_HZ);
	req(RREQ_PTT, 0);
	// A regular zone scan still holds a queued packet until the scan stops.
	req(RREQ_SCAN, RSCAN_STOP);
	req(RREQ_SCAN, RSCAN_ZONE);
	CHECK(sm.scan.kind == SCAN_ZONE && aprs_send_now());
	run(5000);
	CHECK(sm.scan.kind == SCAN_ZONE && hw.starts == 1);
	req(RREQ_SCAN, RSCAN_STOP);
	CHECK(wait_start(2, 5000) && hw.tx_hz == APRS_HZ);
	wait_idle();
}

static void test_dual_receiver_beacon(void)
{
	reset();
	zone.count = 2;
	zone.channels[1] = 2;
	radio_sm_init(&sm, now);
	aprs_set_test_call("N0TST");
	configure(0, false);
	other_rx.up = true;
	radio_req_t watch = { RREQ_SCAN, RSCAN_DUAL, 1 };
	radio_sm_request(&sm, &watch, now);
	CHECK(sm.rx2_on && other_rx.hz == CH2_HZ && hw.rx_hz == CH_HZ);
	other_rx.active = true;
	CHECK(aprs_send_now());
	run(5000);
	CHECK(hw.starts == 0 && sm.rx2_on && other_rx.stops == 0);
	int tunes = other_rx.tunes;
	other_rx.active = false;
	CHECK(wait_start(1, 5000));
	CHECK(!sm.rx2_on && other_rx.stops == 1 && hw.tx_hz == APRS_HZ);
	wait_idle();
	CHECK(sm.scan.kind == SCAN_DUAL && sm.scan.phase == SCAN_PH_LISTEN && sm.rx2_on && other_rx.tunes == tunes + 1 &&
	      other_rx.hz == CH2_HZ && hw.rx_hz == CH_HZ);
}

static void test_dual_watch_beacon_abort(void)
{
	reset();
	zone.count = 2;
	zone.channels[1] = 2;
	radio_sm_init(&sm, now);
	aprs_set_test_call("N0TST");
	configure(0, false);
	radio_req_t watch = { RREQ_SCAN, RSCAN_DUAL, 1 };
	radio_sm_request(&sm, &watch, now);
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 5000));
	uint8_t at = sm.dual_at;
	req(RREQ_POWER, 1);	// abort without ending the watch or keying PTT
	CHECK(sm.aprs_phase == 0 && sm.scan.kind == SCAN_DUAL && sm.scan.phase == SCAN_PH_LISTEN && !hw.keyed);
	CHECK(hw.rx_hz == (at == 0 ? CH_HZ : CH2_HZ));
	run(RADIO_SCAN_DWELL_MS + RADIO_POLL_MS);
	CHECK(sm.dual_at != at);
}
#endif
// PTT over a beacon on a channel with its tone burst on: the beacon gives way and the fresh key-up opens with the burst
// (the beacon's RS_TX is the radio's own transmission, not the user's)
static void test_ptt_cuts_burst(void)
{
#if CONFIG_FM_TX_TONES
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	chan.tone_burst = true;
	req(RREQ_ZONE_POS, 0);
	run(50);
	CHECK(sm.view.ch.tone_burst);
	run(59u * 1000u);
	CHECK(wait_start(1, 5000));
	CHECK(sm.view.state == RS_TX && sm.view.tx_auto && hw.tx_hz == APRS_HZ && hw.tone_hz == 0);
	req(RREQ_PTT, 1);
	CHECK(sm.view.state == RS_TX && !sm.view.tx_auto && hw.tx_hz == CH_HZ);
	CHECK(sm.view.tone_burst && hw.tone_hz == RADIO_BURST_HZ);
	run(RADIO_BURST_MIN_MS + 20);
	radio_sm_tick(&sm, now);	// the burst's timer runs on the tick, which run() doesn't drive
	CHECK(sm.view.state == RS_TX && !sm.view.tone_burst && hw.tone_hz == 0);	// the microphone follows
	req(RREQ_PTT, 0);
	run(300);
	CHECK(sm.view.state == RS_IDLE && hw.rx_hz == CH_HZ);
#endif
}

static void test_not_amateur(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.region = APRS_REGION_CUSTOM;
	c.freq_hz = 150000000u;		// in the radio's band, not amateur
	aprs_set_cfg(&c, now);
	run(10u * 60u * 1000u);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.block == APRS_NOT_AMATEUR && hw.tx_calls == 0);
	// The band edges, 33 cm included
	CHECK(aprs_amateur_hz(144000000u) && aprs_amateur_hz(450000000u) && !aprs_amateur_hz(450000001u));
	CHECK(aprs_amateur_hz(902000000u) && aprs_amateur_hz(927500000u) && aprs_amateur_hz(928000000u));
	CHECK(!aprs_amateur_hz(901999999u) && !aprs_amateur_hz(928000001u));
	c.freq_hz = 144800000u;
	aprs_set_cfg(&c, now);
	run(30u * 1000u);
	CHECK(wait_start(1, 40000) && hw.tx_calls == 1 && hw.tx_hz == 144800000u);
}

static void test_manual_and_ptt_trigger(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);	// no interval
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.tx_on = false;
	aprs_set_cfg(&c, now);
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 5000));
	wait_idle();
	// after PTT, with automatic beacons on: turning them on sends the first at once (a fixed position is good)
	c.tx_on = true;
	c.after_ptt = true;
	aprs_set_cfg(&c, now);
	CHECK(wait_start(2, 5000));
	wait_idle();
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.last_why == APRS_WHY_FIRST);
	run(200u * 1000u);
	CHECK(hw.starts == 2);	// no interval: no more
	req(RREQ_PTT, 1);
	run(2000);
	req(RREQ_PTT, 0);
	CHECK(wait_start(3, 6000));
	wait_idle();
	aprs_get_view(&v);
	CHECK(v.last_why == APRS_WHY_PTT);
	// again right away: the gap isn't reached
	req(RREQ_PTT, 1);
	run(2000);
	req(RREQ_PTT, 0);
	run(5000);
	CHECK(hw.starts == 3);
#if !CONFIG_APRS_DMR
	// A build without the DMR backend (this one) has one way out: "Send via: DMR" left in the settings by another
	// build is not asked, and the beacon goes out on RF
	c.tx_on = false;
	c.via = APRS_VIA_DMR;
	aprs_set_cfg(&c, now);
	run(200u * 1000u);
	CHECK(aprs_send_now());
	CHECK(wait_start(3, 5000));
	wait_idle();
	aprs_get_view(&v);
	CHECK(v.dmr_sent == 0 && v.dmr_failed == 0);
	c.via = APRS_VIA_RF;
	aprs_set_cfg(&c, now);
#endif
}

// APRS keys at the radio's current power level, a temporary change included (it used the settings' default, so a
// radio stepped down to its lowest level still sent APRS at the default power)
static void test_tx_power(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(sm.view.power == 0);
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 5000));
	CHECK(hw.tx_power == 0);
	CHECK(sm.view.aprs_tx && sm.view.state == RS_TX);
	wait_idle();
	CHECK(!sm.view.aprs_tx);
	req(RREQ_POWER, 1);		// temporary: H
	CHECK(sm.view.power == 1 && sm.view.temporary);
	run(6000);			// past the 5 s "send now" repeat guard
	CHECK(aprs_send_now());
	CHECK(wait_start(2, 5000));
	CHECK(hw.tx_power == 1);
	CHECK(sm.view.aprs_tx);
	wait_idle();
	CHECK(!sm.view.aprs_tx && sm.view.power == 1 && hw.rx_hz == CH_HZ);
}

// APRS's own power setting (aprs_power, 0 = the radio's level) overrides the radio's current level
static void test_tx_power_own(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.power = 2;			// level 2 of 2: H
	aprs_set_cfg(&c, now);
	CHECK(sm.view.power == 0);
	CHECK(aprs_send_now());
	CHECK(wait_start(1, 5000));
	CHECK(hw.tx_power == 1);
	CHECK(sm.view.aprs_tx);
	wait_idle();
	CHECK(!sm.view.aprs_tx && sm.view.power == 0);	// the radio's own level is untouched
	CHECK(aprs_tx_power(0) == 1);
	c.power = 1;
	aprs_set_cfg(&c, now);
	CHECK(aprs_tx_power(1) == 0);
	c.power = 0;
	aprs_set_cfg(&c, now);
	CHECK(aprs_tx_power(1) == 1);
}

static void test_host_kiss_nmea(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	c.to_is = true;
	c.tx_on = true;
	c.interval_s = 600;
	c.smart = true;
	c.compressed = true;
	aprs_set_cfg(&c, now);
	CHECK(aprs_host_claims(0xC0) && aprs_host_claims('$') && !aprs_host_claims('R'));
	// NMEA from the host: the position, moving at 22.4 kn
	const char *rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n";
	aprs_host_feed((const uint8_t *)rmc, strlen(rmc), now);
	run(100);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.pos_valid && v.pos_src == POSITION_SRC_HOST && v.lat == 481173000 && v.speed_kmh == 41 && v.course == 84);
	// the first beacon at once, from the host's position (a host's fix is good: no wait)
	CHECK(wait_start(1, 5000));
	wait_idle();
	aprs_get_view(&v);
	CHECK(v.last_why == APRS_WHY_FIRST && !v.fix_wait);
	// a KISS data frame from the host, from our call (another SSID)
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX], kiss[2 * AX25_FRAME_MAX];
	const char *line = "Q1TST-9>APRS,WIDE2-1:>from the host";
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	size_t k = kiss_encode(KISS_CMD_DATA, frame, n, kiss, sizeof(kiss));
	nframes = 0;
	aprs_host_feed(kiss, k, now);
	CHECK(wait_start(hw.starts + 1, 5000));
	wait_idle();
	bool seen = false;
	for (int i = 0; i < nframes; i++) {
		seen = seen || strcmp(frames[i], line) == 0;
	}
	CHECK(seen);
	run(3000);
	// someone else's call: refused
	line = "Q1ABC>APRS:>not ours";
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	n = ax25_encode(&f, frame, sizeof(frame));
	CHECK(!aprs_host_frame(frame, n, now));
	// the rate limit: a burst of 3, then one per 10 s
	line = "Q1TST>APRS:>burst";
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	n = ax25_encode(&f, frame, sizeof(frame));
	int ok = 0;
	for (int i = 0; i < 6; i++) {
		ok += aprs_host_frame(frame, n, now) ? 1 : 0;
		run(2000);
	}
	CHECK(ok >= 2 && ok <= 4);
	// our beacon also went to APRS-IS as a 'G' line
	host_out_has("");
	CHECK(aprs_send_now());
	run(1000);
	CHECK(host_out_has("GQ1TST-7>" APRS_TOCALL ",TCPIP*:!/"));	// compressed, no messaging (no receive path)
}

// The transmit queue is one pool: a frame of near the longest kind and the longest of ours fit, two long ones don't
static void test_queue_pool(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	aprs_set_cfg(&c, now);
	char big[400], info[AX25_INFO_MAX + 1];
	memset(info, 'x', AX25_INFO_MAX);
	info[AX25_INFO_MAX] = 0;
	snprintf(big, sizeof(big), "Q1TST>APRS,D1,D2,D3,D4,D5,D6,D7,D8:>%s", info + 2);	// a byte short: hdlc_dec's limit
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(big, strlen(big), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	CHECK(n == AX25_FRAME_MAX - 1u);
	CHECK(aprs_host_frame(frame, n, now));
	CHECK(!aprs_host_frame(frame, n, now));
	// Behind it, the longest of ours: a message (67 characters and an ID) with a 3-hop path
	const char *small = "Q1TST>APRS,WIDE1-1,WIDE2-2,WIDE3-3::Q1ABC-15 :"
			    "0123456789012345678901234567890123456789012345678901234567890123456{12345";
	CHECK(ax25_from_tnc2(small, strlen(small), &f));
	f.dst.h = true;
	size_t m = ax25_encode(&f, frame, sizeof(frame));
	CHECK(m == 121u);
	CHECK(aprs_host_frame(frame, m, now));
	nframes = 0;
	for (int i = 0; i < 3 && nframes < 2; i++) {
		CHECK(wait_start(hw.starts + 1, 15000));
		wait_idle();
	}
	CHECK(nframes == 2 && strcmp(frames[0], big) == 0 && strcmp(frames[1], small) == 0);
}

// The last try's ack wait ends while the frequency is blocked: the message is over, not pending forever
static void test_message_ends_blocked(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(aprs_send_message("Q1ABC-9", "Hello"));
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(wait_start(2, 35u * 1000u));
	wait_idle();
	CHECK(wait_start(3, 65u * 1000u));
	wait_idle();
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.region = APRS_REGION_CUSTOM;
	c.freq_hz = 150000000u;		// not amateur: nothing can be sent now
	aprs_set_cfg(&c, now);
	run(125u * 1000u);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.block == APRS_NOT_AMATEUR && !v.msg_pending && hw.starts == 3);
}

static void test_messages(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(!aprs_send_message("Q1ABC-9", ""));
	CHECK(!aprs_send_message("not a call", "Hello"));
	CHECK(!aprs_send_message("Q1ABC-9", "Line\nTwo"));
	CHECK(!aprs_send_message(NULL, "Hello"));
	aprs_cfg_t cfg;
	aprs_get_cfg(&cfg);
	aprs_cfg_t bad = cfg;
	bad.region = APRS_REGION_CUSTOM;
	bad.freq_hz = 150000000u;
	aprs_set_cfg(&bad, now);
	CHECK(!aprs_send_message("Q1ABC-9", "Hello"));
	aprs_set_cfg(&cfg, now);
	CHECK(aprs_send_message("Q1ABC-9", "Hello"));
	CHECK(aprs_send_message("Q1ABC-9", "Again"));	// newest message replaces the pending retry
	CHECK(wait_start(1, 5000));
	CHECK(nframes == 1);
	char msgno[8] = "";
	const char *brace = nframes > 0 ? strchr(frames[0], '{') : NULL;
	CHECK(brace != NULL && strstr(frames[0], "::Q1ABC-9  :Again{") != NULL);
	if (brace != NULL) {
		strncpy(msgno, brace + 1, sizeof(msgno) - 1);
	}
	wait_idle();
	run(28u * 1000u);
	CHECK(wait_start(2, 6000));	// no ack: tried again at 30 s
	wait_idle();
#if CONFIG_APRS_RX
	// the ack comes: no third try
	char ack[64];
	snprintf(ack, sizeof(ack), "Q1ABC-9>APRS::Q1TST-7  :ack%s", msgno);
	rx_line(ack);
	run(200u * 1000u);
	CHECK(hw.starts == 2);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.msg_acked || !v.msg_pending);
	// a message to us: kept and acked
	nframes = 0;
	rx_line("Q1ABC-9>APRS,WIDE1-1::Q1TST-7  :Hi there{42");
	CHECK(wait_start(3, 5000));
	wait_idle();
	CHECK(inbox_count() == 1);
	aprs_msg_t m;
	CHECK(aprs_msg(0, &m) && strcmp(m.from, "Q1ABC-9") == 0 && strcmp(m.text, "Hi there") == 0);
	CHECK(nframes == 1 && strstr(frames[0], "::Q1ABC-9  :ack42") != NULL);
	// its retry: acked again, not kept twice
	rx_line("Q1ABC-9>APRS,WIDE1-1::Q1TST-7  :Hi there{42");
	CHECK(wait_start(4, 5000));
	wait_idle();
	CHECK(inbox_count() == 1 && nframes == 2);
#else
	(void)rx_line;
#endif
}

// Messages from APRS-IS reach RF through an iGate as third-party packets ("}SRC>DST,TCPIP,IGATE*:info"): the message
// inside is from SRC, kept and acked to SRC; the station list holds the iGate, the station actually heard
static void test_third_party_messages(void)
{
#if CONFIG_APRS_RX
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	nframes = 0;
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1ABC-9>APQRX,TCPIP,Q1GTE*::Q1TST-7  :From the net{77");
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(aprs_msg_count() == 1);
	aprs_msg_t m;
	CHECK(aprs_msg(0, &m) && strcmp(m.from, "Q1ABC-9") == 0 && strcmp(m.text, "From the net") == 0 &&
	      strcmp(m.msgno, "77") == 0);
	CHECK(nframes == 1 && strstr(frames[0], "::Q1ABC-9  :ack77") != NULL);
	// its retry: acked again, not kept twice
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1ABC-9>APQRX,TCPIP,Q1GTE*::Q1TST-7  :From the net{77");
	CHECK(wait_start(2, 5000));
	wait_idle();
	CHECK(aprs_msg_count() == 1 && nframes == 2);
	// the station list: the iGate, not the Internet station (which must not count as heard on RF)
	aprs_station_t s;
	bool gate = false, inner = false;
	for (uint8_t i = 0; aprs_station(i, &s); i++) {
		gate |= strcmp(s.call, "Q1GTE") == 0;
		inner |= strcmp(s.call, "Q1ABC-9") == 0;
	}
	CHECK(gate && !inner);
	// to another station, malformed, our own message gated back, nested: ignored, nothing sent
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1ABC-9>APQRX,TCPIP,Q1GTE*::Q1XYZ    :Not ours{78");
	rx_line("Q1GTE>APDW17,WIDE2*:}garbage");
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1ABC>:");
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1TST-7>APZTST,TCPIP,Q1GTE*::Q1TST-7  :Echo{79");
	rx_line("Q1GTE>APDW17,WIDE2*:}Q1GTF>APDW17,TCPIP,Q1GTE*:}Q1ABC-9>APQRX,TCPIP,Q1GTF*::Q1TST-7  :Nested{80");
	run(10u * 1000u);
	CHECK(aprs_msg_count() == 1 && nframes == 2 && hw.starts == 2);
	// the ack of our message to an Internet station comes back wrapped too: no more retries
	CHECK(aprs_send_message("Q1ABC-9", "To the net"));
	CHECK(wait_start(3, 5000));
	char msgno[8] = "";
	const char *brace = strchr(frames[nframes - 1], '{');
	CHECK(brace != NULL);
	if (brace != NULL) {
		strncpy(msgno, brace + 1, sizeof(msgno) - 1);
	}
	wait_idle();
	char ack[96];
	snprintf(ack, sizeof(ack), "Q1GTE>APDW17,WIDE2*:}Q1ABC-9>APRS,TCPIP,Q1GTE*::Q1TST-7  :ack%s", msgno);
	rx_line(ack);
	run(200u * 1000u);
	CHECK(hw.starts == 3);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.msg_acked);
#endif
}

static void test_message_options(void)
{
	reset();
	aprs_set_test_call("N0TST");
	configure(0, false);
	fixed_position(0, 0);
	CHECK(!aprs_send_message_opts("K1ABC-9", "Here", APRS_MSG_POSITION));
	fixed_position(490583333, -720291667);
	char long_text[APRS_MSG_TEXT_MAX + 1];
	memset(long_text, 'x', sizeof(long_text) - 1u);
	long_text[sizeof(long_text) - 1u] = '\0';
	CHECK(!aprs_send_message_opts("K1ABC-9", long_text, APRS_MSG_POSITION));
	CHECK(aprs_send_message_opts("K1ABC-9", "Here", APRS_MSG_POSITION));
	CHECK(wait_start(1, 5000));
	CHECK(strstr(frames[0], "::K1ABC-9  :Here @49.0583N 072.0292W") != NULL);
	CHECK(strchr(frames[0], '{') == NULL);
	wait_idle();
	run(200u * 1000u);
	CHECK(hw.starts == 1);
	CHECK(aprs_send_message_opts("K1ABC-9", "Ack me", APRS_MSG_ACK));
	CHECK(wait_start(2, 5000));
	CHECK(strstr(frames[1], "::K1ABC-9  :Ack me{") != NULL);
}

static void test_message_replaces_pending(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(aprs_send_message("Q1ABC-9", "First"));
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(aprs_send_message("K1ABC-9", "Second"));
	CHECK(wait_start(2, 5000));
	CHECK(strstr(frames[1], "::K1ABC-9  :Second{") != NULL);
	wait_idle();
	run(28u * 1000u);
	CHECK(wait_start(3, 6000));
	CHECK(strstr(frames[2], "::K1ABC-9  :Second{") != NULL);
}

#if CONFIG_APRS_RX
static void test_message_rejection(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	CHECK(aprs_send_message("Q1ABC-9", "Hello"));
	CHECK(wait_start(1, 5000));
	const char *brace = strchr(frames[0], '{');
	CHECK(brace != NULL);
	char rej[64];
	snprintf(rej, sizeof(rej), "Q1ABC-9>APRS::Q1TST-7  :rej%s", brace != NULL ? brace + 1 : "");
	wait_idle();
	rx_line(rej);
	run(200u * 1000u);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(!v.msg_pending && !v.msg_acked);
	CHECK(hw.starts == 1);
	CHECK(aprs_send_message("Q1ABC-9", "Another"));
}
#endif

#if CONFIG_APRS_RX
static void test_stations_digi_igate(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.digi = 1;		// fill-in
	c.kiss = true;
	c.igate = true;
	c.igate_tx = true;
	aprs_set_cfg(&c, now);
	host_out_has("");
	rx_line("Q1ABC-9>APZTST,WIDE1-1,WIDE2-1:=4903.50N/07201.75W>Mobile");
	CHECK(aprs_station_count() == 1);
	aprs_station_t s;
	CHECK(aprs_station(0, &s) && strcmp(s.call, "Q1ABC-9") == 0 && s.has_pos && s.direct && s.sym_code == '>');
	// gated to APRS-IS with our q construct; the raw frame to the KISS host too
	CHECK(host_out_has("GQ1ABC-9>APZTST,WIDE1-1,WIDE2-1,qAR,Q1TST-7:=4903.50N/07201.75W>Mobile"));
	// digipeated (fill-in): our call in the path, used (TNC2 stars the last used entry)
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(nframes == 1 && strcmp(frames[0], "Q1ABC-9>APZTST,Q1TST-7,WIDE1*,WIDE2-1:=4903.50N/07201.75W>Mobile") == 0);
	// a message from APRS-IS for the station we just heard: to RF as a third-party packet
	nframes = 0;
	const char *is = "Q9WXY>APRS,TCPIP*,qAC,TIER2::Q1ABC-9  :From the net{7";
	aprs_host_is_line(is, strlen(is), now);
	CHECK(wait_start(2, 5000));
	wait_idle();
	CHECK(nframes == 1 && strcmp(frames[0], "Q1TST-7>" APRS_TOCALL ":}Q9WXY>APRS,TCPIP,Q1TST-7*::Q1ABC-9  :From the net{7") == 0);
	// RFONLY stays local
	rx_line("Q2DEF>APRS,RFONLY:>local only");
	CHECK(!host_out_has("Q2DEF"));
}
#endif

#if CONFIG_APRS_RX
// A frame the transmit queue has no room for is counted (aprs.txq_dropped): here a digipeat behind a host frame of
// near the longest kind. Dedup has marked it seen, so its repeat in the window is dropped without a try (aprs.md 6)
static void test_queue_refused_counted(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.digi = 1;		// fill-in
	c.kiss = true;
	aprs_set_cfg(&c, now);
	char big[400], info[AX25_INFO_MAX + 1];
	memset(info, 'x', AX25_INFO_MAX);
	info[AX25_INFO_MAX] = 0;
	snprintf(big, sizeof(big), "Q1TST>APRS,D1,D2,D3,D4,D5,D6,D7,D8:>%s", info + 2);
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(big, strlen(big), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	CHECK(aprs_host_frame(frame, n, now));
	aprs_view_t v0, v1;
	aprs_get_view(&v0);
	char heard[300];
	snprintf(heard, sizeof(heard), "Q1ABC-9>APZTST,WIDE1-1:=4903.50N/07201.75W>%.130s", info);	// 187 B digipeated
	rx_line(heard);
	aprs_get_view(&v1);
	CHECK(v1.txq_dropped == v0.txq_dropped + 1u && v1.digi_sent == v0.digi_sent);
	rx_line(heard);
	aprs_get_view(&v1);
	CHECK(v1.txq_dropped == v0.txq_dropped + 1u && v1.digi_sent == v0.digi_sent);
	CHECK(wait_start(1, 15000));
	wait_idle();
	CHECK(nframes == 1 && strcmp(frames[0], big) == 0);
	aprs_get_view(&v1);
	CHECK(v1.txq_dropped == v0.txq_dropped + 1u);
}

// The output ring holds plain frames: the serial port gets them KISS-escaped a byte at a time, net.c whole; a frame
// the serial port had begun is lost to the other, never passed on in part
static void test_host_output_framing(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	aprs_set_cfg(&c, now);
	host_out_has("");
	const char *line = "Q1ABC-9>APZTST:>a\xC0" "b\xDB" "c";
	ax25_frame_t f;
	uint8_t want[1 + AX25_FRAME_MAX], got[KISS_FRAME_MAX];
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	f.dst.h = true;
	want[0] = KISS_CMD_DATA;
	size_t wn = 1u + ax25_encode(&f, want + 1, sizeof(want) - 1u);
	// Serial, one byte per read: the same frame back from a decoder, FEND and FESC escaped
	rx_line(line);
	static kiss_dec_t k;
	kiss_dec_init(&k);
	size_t n = 0, wire = 0;
	uint8_t b;
	while (n == 0 && aprs_host_output(&b, 1) == 1) {
		wire++;
		n = kiss_dec_byte(&k, b);
	}
	CHECK(n == wn && memcmp(k.buf, want, wn) == 0 && wire == wn + 4u);	// two FENDs, two escapes
	CHECK(aprs_host_output(&b, 1) == 0);
	// Whole frames
	rx_line(line);
	rx_line(line);
	CHECK(aprs_host_frame_take(got, sizeof(got)) == wn && memcmp(got, want, wn) == 0);
	CHECK(aprs_host_frame_take(got, sizeof(got)) == wn && aprs_host_frame_take(got, sizeof(got)) == 0);
	// The serial port begins one, then net.c takes: the serial host gets that frame whole, net.c the next. Up to the
	// closing FEND, and on an escape's second byte, net.c waits
	rx_line(line);
	rx_line(line);
	kiss_dec_init(&k);
	n = 0;
	bool waited = true;
	while (n == 0 && aprs_host_output(&b, 1) == 1) {
		n = kiss_dec_byte(&k, b);
		waited = waited && (n != 0 || aprs_host_frame_take(got, sizeof(got)) == 0);
	}
	CHECK(waited && n == wn && memcmp(k.buf, want, wn) == 0);
	CHECK(aprs_host_frame_take(got, sizeof(got)) == wn && memcmp(got, want, wn) == 0);
	CHECK(aprs_host_frame_take(got, sizeof(got)) == 0 && aprs_host_output(&b, 1) == 0);
	// A frame longer than the caller's buffer is dropped and counted
	aprs_view_t v0, v1;
	aprs_get_view(&v0);
	rx_line(line);
	CHECK(aprs_host_frame_take(got, wn - 1u) == 0);
	aprs_get_view(&v1);
	CHECK(v1.host_dropped == v0.host_dropped + 1u);
}

static unsigned station_locks, station_unlocks;
static bool station_locked;

static void station_lock(void)
{
	CHECK(!station_locked);
	station_locked = true;
	station_locks++;
}

static void station_unlock(void)
{
	CHECK(station_locked);
	station_locked = false;
	if (++station_unlocks == 2) {
		// Trap for a lookup that locks more than once (the old count-then-rows scan): a packet moves A to the
		// front between reads, so that scan misses A and the find CHECK below fails. One locked copy never gets here.
		aprs_set_lock(NULL, NULL);
		rx_line("Q1ABC-9>APRS:>Moved");
	}
}

static void test_station_lookup(void)
{
	reset();
	rx_line("Q1ABC-9>APRS:>First");
	rx_line("Q1ABC-8>APRS:>Second");
	station_locks = station_unlocks = 0;
	station_locked = false;
	aprs_set_lock(station_lock, station_unlock);
	aprs_station_t s;
	CHECK(ui_svc_aprs_station_find("Q1ABC-9", &s) && strcmp(s.call, "Q1ABC-9") == 0);
	CHECK(station_locks == 1 && station_unlocks == 1 && !station_locked);
	aprs_set_lock(NULL, NULL);
	CHECK(aprs_station_count() == 2);
	CHECK(!ui_svc_aprs_station_find("Q1ABC", &s));
	CHECK(!ui_svc_aprs_station_find("Q1ABC-7", &s));
	CHECK(!ui_svc_aprs_station_find("q1abc-9", &s));
	// The 24-byte retained field holds 23 comment bytes and the terminator.
	rx_line("Q1ABC-9>APRS:=4903.50N/07201.75W>12345678901234567890123EXCESS");
	CHECK(ui_svc_aprs_station_find("Q1ABC-9", &s));
	CHECK(sizeof s.text == 24 && strlen(s.text) == 23);
	CHECK(strcmp(s.text, "12345678901234567890123") == 0);
}

static uint32_t hook_calls;
static char hook_call[16];
static int32_t hook_lat;
static uint16_t hook_course;
static bool hook_direct;

static void on_heard(const char *call, int32_t lat, int32_t lon, uint16_t course, bool direct, uint32_t now_ms)
{
	(void)lon;
	(void)now_ms;
	hook_calls++;
	snprintf(hook_call, sizeof hook_call, "%s", call);
	hook_lat = lat;
	hook_course = course;
	hook_direct = direct;
}

// Positions heard on RF go to navigation's map, direct or through digipeaters, each once until it moves, comes direct
// where it had come only through a digipeater, or ten minutes go by
static void test_heard_hook(void)
{
	aprs_station_t s;
	reset();
	aprs_set_test_call("Q1TST");
	hook_calls = 0;
	aprs_set_heard_hook(on_heard);
	rx_line("Q1ABC-9>APZTST,WIDE1-1,WIDE2-1:=4913.50N/07201.75W>088/036North");
	CHECK(hook_calls == 1 && strcmp(hook_call, "Q1ABC-9") == 0 && hook_lat > 491000000 && hook_course == 88 &&
	      hook_direct);
	CHECK(aprs_station(0, &s) && s.pos_direct);
	// The same packet again through a digipeater: no call, still direct
	rx_line("Q1ABC-9>APZTST,Q1DIG*,WIDE2-1:=4913.50N/07201.75W>North");
	CHECK(hook_calls == 1 && aprs_station(0, &s) && s.pos_direct && !s.direct);
	// The same position direct a minute on: no call; ten minutes on: one
	now += 60000u;
	rx_line("Q1ABC-9>APZTST:=4913.50N/07201.75W>North");
	CHECK(hook_calls == 1);
	now += APRS_HEARD_REPEAT_MS;
	rx_line("Q1ABC-9>APZTST:=4913.50N/07201.75W>North");
	CHECK(hook_calls == 2 && hook_direct);
	// Moved, heard only through a digipeater: a call that says so, and its position isn't direct any more
	rx_line("Q1ABC-9>APZTST,Q1DIG*:=4914.50N/07201.75W>North");
	CHECK(hook_calls == 3 && !hook_direct && aprs_station(0, &s) && !s.pos_direct);
	// The digipeater's copy again: no call. The same position heard direct after all: a call, direct
	rx_line("Q1ABC-9>APZTST,Q1DIG,Q1DG2*:=4914.50N/07201.75W>North");
	CHECK(hook_calls == 3);
	rx_line("Q1ABC-9>APZTST:=4914.50N/07201.75W>North");
	CHECK(hook_calls == 4 && hook_direct && aprs_station(0, &s) && s.pos_direct);
	// Another station heard only through digipeaters: its first position is a call
	rx_line("Q1XYZ-7>APZTST,Q1DIG*,WIDE2*:=4920.00N/07201.75W>Far");
	CHECK(hook_calls == 5 && strcmp(hook_call, "Q1XYZ-7") == 0 && !hook_direct);
	// An object, and an iGate's third-party packet: no call for the object or for the station inside
	rx_line("Q1ABC-8>APZTST:;CAMP     *111111z4903.50N/07201.75W-");
	rx_line("Q1IGT>APZTST:}Q1FAR>APRS,TCPIP,Q1IGT*:=4920.00N/07201.75W>Far");
	CHECK(hook_calls == 5);
	// A DMR caller's position lists the station, never direct, and is no call
	aprs_dmr_heard(1234567, "Q1DMR", 490583333, -720291667, now);
	CHECK(aprs_station_find("Q1DMR", &s) && s.has_pos && !s.pos_direct && hook_calls == 5);
	aprs_set_heard_hook(NULL);
}

// The range Stations heard shows (ui_svc_aprs_range): from our position as position_now gives it, to the
// station's. EP: our position none / fixed / GPS (GPS wins in Auto) x the station's none / valid. BVA: the same
// spot is 0 m; 10 minutes of latitude due north is 18.5 km at bearing 0
static void test_station_range(void)
{
	aprs_station_t far, here, nopos;
	uint32_t m = 1;
	uint16_t deg = 1;

	reset();
	aprs_set_test_call("Q1TST");
	rx_line("Q1ABC-9>APZTST:=4913.50N/07201.75W>North");	// 10' north of the fixed position
	rx_line("Q1ABC-8>APZTST:=4903.50N/07201.75W>Here");	// on it
	rx_line("Q1ABC-7>APZTST:>Status only");
	CHECK(aprs_station_count() == 3);
	CHECK(ui_svc_aprs_station_find("Q1ABC-9", &far) && far.has_pos);
	rx_line("Q1ABC-8>APZTST:>New packet");
	CHECK(aprs_station(0, &here) && strcmp(here.call, "Q1ABC-8") == 0);
	CHECK(ui_svc_aprs_station_find("Q1ABC-9", &far) && strcmp(far.call, "Q1ABC-9") == 0);
	CHECK(!ui_svc_aprs_station_find("Q1NONE", &nopos));
	rx_line("Q1ABC-7>APZTST:>Status only");
	CHECK(aprs_station(2, &far) && far.has_pos && aprs_station(1, &here) && here.has_pos);
	CHECK(aprs_station(0, &nopos) && !nopos.has_pos);
	// our position: none
	CHECK(!ui_svc_aprs_range(&far, &m, &deg) && !ui_svc_aprs_range(&nopos, &m, &deg));
	// fixed
	configure(0, false);
	CHECK(ui_svc_aprs_range(&far, &m, &deg) && m > 18450 && m < 18600 && deg == 0);
	CHECK(ui_svc_aprs_range(&here, &m, &deg) && m < 5);	// the APRS position's 0.01' rounding, about 1 m
	CHECK(!ui_svc_aprs_range(&nopos, &m, &deg));
	// GPS (48 07.038 N 011 31.000 E) wins over the fixed position: the station is across the Atlantic, to the west
	const char *rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A";
	position_nmea(rmc, strlen(rmc), true, now);
	run(100);
	CHECK(ui_svc_aprs_range(&here, &m, &deg) && m > 5814000 && m < 5816000 && deg == 305);	// haversine: 5815.2 km, 304.6
	CHECK(!ui_svc_aprs_range(&nopos, &m, &deg));
	// EP on the packet that carries a position: an object or an item is somewhere else than its sender. A station
	// with a position keeps it (and its range); one heard sending only objects and items has none
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	rx_line("Q1ABC-9>APZTST:=4913.50N/07201.75W>North");
	rx_line("Q1ABC-9>APZTST:;LEADER   *092345z4803.50N/07001.75W>Object far away");
	rx_line("Q1ABC-9>APZTST:)AID#2!4703.50N/07101.75W>Item far away");
	rx_line("Q1ABC-9>APZTST:;LEADER   _092345z4803.50N/07001.75W>Object deleted");
	rx_line("Q1OBJ>APZTST:;MARKER   *092345z4803.50N/07001.75W>Object only");
	rx_line("Q1OBJ>APZTST:)AID#3!4703.50N/07101.75W>Item only");
	CHECK(aprs_station_count() == 2 && aprs_station(1, &far) && strcmp(far.call, "Q1ABC-9") == 0);
	CHECK(far.count == 4 && far.has_pos && far.lat == 492250000);
	CHECK(ui_svc_aprs_range(&far, &m, &deg) && m > 18450 && m < 18600 && deg == 0);
	CHECK(aprs_station(0, &nopos) && strcmp(nopos.call, "Q1OBJ") == 0 && nopos.count == 2 && !nopos.has_pos);
	CHECK(!ui_svc_aprs_range(&nopos, &m, &deg));
	// The position's time: packets without one later move heard_ms on, not pos_ms (the row shows pos_ms's age)
	uint32_t t0 = now;
	now += 600000;
	rx_line("Q1ABC-9>APZTST:>Status, no position");
	CHECK(aprs_station(0, &far) && strcmp(far.call, "Q1ABC-9") == 0 && far.heard_ms == now && far.pos_ms == t0);
	CHECK(far.has_pos && ui_svc_aprs_range(&far, &m, &deg) && m > 18450 && m < 18600);
	rx_line("Q1ABC-9>APZTST:=4923.50N/07201.75W>Further north");
	CHECK(aprs_station(0, &far) && far.pos_ms == now && ui_svc_aprs_range(&far, &m, &deg) && m > 37000 && m < 37200);

	// BVA on the position's age (STATION_POS_MS, 24 h): packets without a position keep the entry fresh, the
	// position goes at 24 h (so its age never wraps at 2^32 ms), across the clock's own wrap too
	static const uint32_t starts[] = { 1000, 0xFFFFFFFFu - 3600000u };	// the 2nd wraps 1 h into the day
	for (size_t k = 0; k < sizeof starts / sizeof starts[0]; k++) {
		reset();
		aprs_set_test_call("Q1TST");
		configure(0, false);
		now = starts[k];
		rx_line("Q1ABC-9>APZTST:=4913.50N/07201.75W>North");
		t0 = now;
		for (int h = 1; h < 24; h++) {	// a status every hour
			now = t0 + (uint32_t)h * 3600000u;
			rx_line("Q1ABC-9>APZTST:>Status");
			run(RADIO_POLL_MS);
		}
		now = t0 + 24u * 3600000u - RADIO_POLL_MS - 1u;	// 1 ms inside the day after this poll
		run(RADIO_POLL_MS);
		CHECK(aprs_station(0, &far) && far.has_pos && ui_svc_aprs_range(&far, &m, &deg) && m > 18450 && m < 18600);
		run(RADIO_POLL_MS);				// a day old: gone
		CHECK(aprs_station(0, &far) && !far.has_pos && !ui_svc_aprs_range(&far, &m, &deg));
		now = t0 + 0x80000000u;				// still sending, the old position doesn't come back
		rx_line("Q1ABC-9>APZTST:>Status");
		run(RADIO_POLL_MS);
		CHECK(aprs_station_count() == 1 && aprs_station(0, &far) && !far.has_pos && far.heard_ms == now - RADIO_POLL_MS);
		rx_line("Q1ABC-9>APZTST:=4913.50N/07201.75W>North");	// a new one counts again
		CHECK(aprs_station(0, &far) && far.has_pos && far.pos_ms == now);
	}
}
#endif

// The position DMR GPS Info takes (position_now): the fixed position, the setting, ambiguity; and DMR callers'
// positions in the station list
static void test_dmr_position(void)
{
	aprs_cfg_t c;
	int32_t lat, lon;
	uint32_t err;
	bool send = true;

	reset();
	CHECK(!position_now(&lat, &lon, &err, &send, now) && !send);	// no position, setting off by default
	configure(0, false);
	CHECK(position_now(&lat, &lon, &err, &send, now) && lat == 490583333 && lon == -720291667 && err == 200 &&
	      !send);
	position_cfg_t pc;
	position_get_cfg(&pc);
	pc.dmr_gps = true;
	pc.ambiguity = 2;	// whole minutes: the middle of the minute, about 1.9 km
	position_set_cfg(&pc, now);
	CHECK(position_now(&lat, &lon, &err, &send, now) && send && err == 1852);
	CHECK(lat == 490583334 && lon == -720250000);	// 49 03.5 N (already mid-minute), 072 01.5 W
	// APRS over DMR blurs the exact position the same way (position_blur)
	int32_t blat = 490583333, blon = -720291667;
	uint32_t berr = 0;
	position_blur(&blat, &blon, POSITION_SRC_FIXED, &berr);
	CHECK(blat == lat && blon == lon && berr == 1852);
	// An APRS save leaves the position settings as they are, and both come back from the store
	aprs_get_cfg(&c);
	c.via = APRS_VIA_BOTH;
	aprs_set_cfg(&c, now);
	reload_settings();
	run(200);
	position_get_cfg(&pc);
	aprs_get_cfg(&c);
	CHECK(pc.dmr_gps && pc.ambiguity == 2 && pc.fix_lat == 490583333 && c.via == APRS_VIA_BOTH);
#if CONFIG_APRS_RX
	uint8_t n0 = aprs_station_count();
	aprs_dmr_heard(9997040, "qd9xyz Bob", 337490000, -843880000, now);
	aprs_dmr_heard(9997040, "qd9xyz Bob", 337490000, -843880000, now + 1000);	// the same: not counted again
	aprs_dmr_heard(9990001, "", 337000000, -843000000, now);
	aprs_dmr_heard(9990002, "Not a call", 337000000, -843000000, now);
	aprs_station_t st;
	CHECK(aprs_station_count() == n0 + 3);
	CHECK(aprs_station(0, &st) && strcmp(st.call, "9990002") == 0 && st.has_pos);
	CHECK(aprs_station(1, &st) && strcmp(st.call, "9990001") == 0);
	CHECK(aprs_station(2, &st) && strcmp(st.call, "QD9XYZ") == 0 && st.count == 1 && st.lat == 337490000 &&
	      st.pos_ms == now);	// the position's time, as for RF stations
#endif
}

// Settings > Location > GPS (position_gps_enable): a board fix is the position while the setting is on, and with it off
// the fix is gone at once (not 60 s later) and new sentences from the driver are ignored
static void test_gps_setting(void)
{
	const char *rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A";
	aprs_view_t v;

	reset();
	configure(0, false);
	position_nmea(rmc, strlen(rmc), true, now);
	run(100);
	aprs_get_view(&v);
	CHECK(v.pos_valid && v.pos_src == POSITION_SRC_GPS && v.lat == 481173000);
	position_gps_enable(false);
	run(100);
	aprs_get_view(&v);
	CHECK(v.pos_src == POSITION_SRC_FIXED);		// the fixed position, not the GPS fix
	position_nmea(rmc, strlen(rmc), true, now);	// a sentence that was already in the driver's queue
	run(100);
	aprs_get_view(&v);
	CHECK(v.pos_src == POSITION_SRC_FIXED);
	position_gps_enable(true);
	position_nmea(rmc, strlen(rmc), true, now);
	run(100);
	aprs_get_view(&v);
	CHECK(v.pos_src == POSITION_SRC_GPS);
}

// The Position screen's view of the board GPS (position_gps): nothing before a sentence, then satellites without a fix,
// then the fix; gone with the setting off and after a minute of silence
static void test_gps_status(void)
{
	const char *nofix = "$GPGGA,123519,,,,,0,05,,,M,,M,,*6E";
	const char *fix = "$GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47";
	position_gps_t g;

	reset();
	configure(0, false);
	CHECK(!position_gps(&g, now));			// never heard
	position_nmea(nofix, strlen(nofix), true, now);
	CHECK(position_gps(&g, now) && !g.fix && g.sats == 5);
	position_nmea(fix, strlen(fix), false, now);	// the host's GPS isn't the board's
	CHECK(position_gps(&g, now) && !g.fix);
	position_nmea(fix, strlen(fix), true, now);
	CHECK(position_gps(&g, now) && g.fix && g.sats == 8 && g.lat == 481173000 && g.lon == 115166666 && g.alt_m == 545);
	CHECK(!position_gps(&g, now + 61000));		// silent for a minute
	position_gps_enable(false);
	CHECK(!position_gps(&g, now));
	position_gps_enable(true);
	CHECK(!position_gps(&g, now));			// until the module speaks again
	position_nmea(nofix, strlen(nofix), true, now);
	CHECK(position_gps(&g, now) && !g.fix);		// the old fix was dropped with the setting
}

// One second of the board GPS: a fix (GGA with its satellites and HDOP, RMC standing still), then the time
static void gps_second(unsigned sats, unsigned hdop10)
{
	char body[2][96], line[112];
	snprintf(body[0], sizeof(body[0]), "GPGGA,123519,4903.500,N,07201.750,W,1,%02u,%u.%u,100.0,M,0.0,M,,", sats,
		 hdop10 / 10u, hdop10 % 10u);
	snprintf(body[1], sizeof(body[1]), "GPRMC,123519,A,4903.500,N,07201.750,W,000.0,000.0,230394,,");
	for (int i = 0; i < 2; i++) {
		uint8_t x = 0;
		for (const char *p = body[i]; *p != '\0'; p++) {
			x ^= (uint8_t)*p;
		}
		snprintf(line, sizeof(line), "$%s*%02X", body[i], x);
		position_nmea(line, strlen(line), true, now);
	}
	run(1000);
}

// Turning automatic beacons on sends the first at once, from the GPS once its fix is good: 6 satellites and an HDOP
// of 2.0 or better for 30 s. A rough fix waits APRS_FIX_WAIT_S at most, then goes (aprs.md 7)
static void test_first_beacon_good_fix(void)
{
	aprs_view_t v;
	aprs_cfg_t c;

	reset();
	aprs_set_test_call("Q1TST");
	for (int i = 0; i < 5; i++) {
		gps_second(4, 35);	// a rough fix: 4 satellites, HDOP 3.5
	}
	aprs_get_view(&v);
	CHECK(v.pos_valid && v.pos_src == POSITION_SRC_GPS && !v.fix_wait);
	aprs_get_cfg(&c);
	c.tx_on = true;
	c.compressed = false;
	aprs_set_cfg(&c, now);
	for (int i = 0; i < 60; i++) {
		gps_second(4, 35);
	}
	aprs_get_view(&v);
	CHECK(hw.starts == 0 && v.fix_wait);	// due, waiting for a good fix
	for (int i = 0; i < 29; i++) {
		gps_second(8, 9);	// good: 8 satellites, HDOP 0.9 ...
	}
	CHECK(hw.starts == 0);			// ... but not yet for 30 s
	gps_second(8, 9);
	gps_second(8, 9);
	CHECK(wait_start(1, 2000));
	wait_idle();
	aprs_get_view(&v);
	CHECK(v.rf_sent == 1 && v.last_why == APRS_WHY_FIRST && !v.fix_wait);
	CHECK(nframes == 1 && strstr(frames[0], ":!4903.50N/07201.75W") != NULL);
	// Walking pace: the interval (10 min), not SmartBeaconing's 30 min
	for (int i = 0; i < 595; i++) {
		gps_second(8, 9);
	}
	CHECK(hw.starts == 1);
	for (int i = 0; i < 10 && hw.starts < 2; i++) {
		gps_second(8, 9);
	}
	CHECK(hw.starts == 2);
	wait_idle();
	aprs_get_view(&v);
	CHECK(v.last_why == APRS_WHY_SMART);
	// Off and on with a rough fix: it goes after APRS_FIX_WAIT_S anyway
	c.tx_on = false;
	aprs_set_cfg(&c, now);
	c.tx_on = true;
	aprs_set_cfg(&c, now);
	for (int i = 0; i < APRS_FIX_WAIT_S - 2; i++) {
		gps_second(5, 25);
	}
	aprs_get_view(&v);
	CHECK(hw.starts == 2 && v.fix_wait);
	for (int i = 0; i < 4 && hw.starts < 3; i++) {
		gps_second(5, 25);
	}
	CHECK(hw.starts == 3);
	wait_idle();
	aprs_get_view(&v);
	CHECK(v.last_why == APRS_WHY_FIRST && !v.fix_wait);
	// "Send position now" never waits
	CHECK(aprs_send_now());
	gps_second(4, 35);
	CHECK(wait_start(4, 3000));
	wait_idle();
}

// DMR destination: EP the default and stored values (a stored 5057 is kept as stored), BVA at the ends of the
// 24-bit range (0 and above 16777215 load as the default), PBT random IDs survive store and reload
static uint32_t dst_after_reload(uint32_t id)
{
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.dmr_dst = id;
	aprs_set_cfg(&c, now);
	aprs_reload();
	run(200);
	aprs_get_cfg(&c);
	return c.dmr_dst;
}

static void test_dmr_dst(void)
{
	reset();
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	CHECK(c.dmr_dst == 310999u && APRS_DMR_DST_DEFAULT == 310999u);	// EP: never saved
	CHECK(dst_after_reload(5057) == 5057 && dst_after_reload(204999) == 204999);	// EP: stored values are kept
	CHECK(dst_after_reload(0) == APRS_DMR_DST_DEFAULT);			// BVA
	CHECK(dst_after_reload(1) == 1 && dst_after_reload(16777215u) == 16777215u);
	CHECK(dst_after_reload(16777216u) == APRS_DMR_DST_DEFAULT);
	fuzz_t f;
	fuzz_init(&f, 0xD57);			// PBT
	for (long i = 0; i < fuzz_iters(200); i++) {
		uint32_t id = 1u + fuzz_below(&f, 16777215u);
		CHECK(dst_after_reload(id) == id);
	}
}

// The configuration kept in the settings (settings_t aprs_*): back exactly after a reload, and a stored record with
// values out of range (another firmware's, a damaged one) loads field by field with the defaults for the bad ones
static void test_cfg_store(void)
{
	reset();
	aprs_cfg_t c, b;
	aprs_get_cfg(&c);
	c.tx_on = c.smart = c.compressed = c.after_ptt = c.boot = c.kiss = c.narrow = c.rx_on = true;
	c.igate = c.igate_tx = c.messaging = c.dmr_udt = c.to_is = true;
	c.region = APRS_REGION_CUSTOM;
	c.freq_hz = 145825000;
	c.ssid = 9;
	c.sym_table = '\\';
	c.sym_code = 'k';
	c.path = APRS_PATH_WIDE2_2;
	position_cfg_t pc = { .pref = POSITION_FIXED, .fix_lat = -337000000, .fix_lon = 1512000000, .fix_alt_m = -12,
			      .ambiguity = 3, .dmr_gps = true }, pb;
	position_set_cfg(&pc, now);
	c.interval_s = 900;
	c.distance_m = 2500;
	c.level = 63;
	c.txdelay = 45;
	c.via = APRS_VIA_BOTH;
	c.dmr_dst = 5057;
	c.digi = 2;
	aprs_set_cfg(&c, now);
	reload_settings();
	run(200);			// (taken on the radio task's next tick)
	aprs_get_cfg(&b);
	position_get_cfg(&pb);
	CHECK(b.tx_on && b.smart && b.compressed && b.after_ptt && b.boot && b.kiss && b.narrow && b.rx_on);
	CHECK(b.igate && b.igate_tx && b.messaging && b.dmr_udt && b.to_is && pb.dmr_gps);
	CHECK(b.region == APRS_REGION_CUSTOM && b.freq_hz == 145825000 && b.ssid == 9 && b.sym_table == '\\' &&
	      b.sym_code == 'k' && b.path == APRS_PATH_WIDE2_2 && pb.ambiguity == 3 && pb.pref == POSITION_FIXED);
	CHECK(pb.fix_lat == -337000000 && pb.fix_lon == 1512000000 && pb.fix_alt_m == -12 && b.interval_s == 900 &&
	      b.distance_m == 2500 && b.level == 63 && b.txdelay == 45 && b.via == APRS_VIA_BOTH && b.dmr_dst == 5057 &&
	      b.digi == 2);
	// Out of range on the way in: kept in range
	c.ssid = 40;
	c.level = 200;
	pc.ambiguity = 9;
	aprs_set_cfg(&c, now);
	position_set_cfg(&pc, now);
	aprs_get_cfg(&b);
	position_get_cfg(&pb);
	CHECK(b.ssid == 7 && b.level <= 100 && pb.ambiguity == 4);
	// A damaged record
	settings_t *st = settings_begin();
	st->aprs_region = 99;
	st->aprs_ssid = 77;
	st->aprs_dmr_dst = 0x1000000u;
	st->aprs_symbol[0] = '/';
	st->aprs_symbol[1] = 0x7F;
	st->aprs_path = 50;
	st->aprs_pos_src = 50;
	st->aprs_level = 101;
	st->aprs_txdelay = 0;
	st->aprs_misc = 3u | (3u << 2) | (7u << 4);	// via, digipeater mode and ambiguity all out of range
	settings_end(now);
	reload_settings();
	run(200);			// (taken on the radio task's next tick)
	aprs_get_cfg(&b);
	position_get_cfg(&pb);
	aprs_cfg_t d;
	aprs_cfg_default(&d);
	CHECK(b.region == APRS_REGION_DEFAULT && b.ssid == d.ssid && b.dmr_dst == d.dmr_dst && b.sym_code == d.sym_code &&
	      b.sym_table == d.sym_table);
	CHECK(b.path == APRS_PATH_WIDE1_WIDE2 && pb.pref == POSITION_AUTO && b.level == d.level &&
	      b.txdelay == d.txdelay && b.via == APRS_VIA_RF && b.digi == 0 && pb.ambiguity == 0);
	CHECK(b.tx_on && b.freq_hz == 145825000);	// the good fields stay
	// Not stored at all: the defaults
	st = settings_begin();
	st->aprs_stored = 0;
	settings_end(now);
	aprs_reload();
	run(200);			// (taken on the radio task's next tick)
	aprs_get_cfg(&b);
	CHECK(b.tx_on && b.region == d.region && b.interval_s == d.interval_s);	// automatic beacons as they were
	// A radio left on North America by a firmware from before the New Zealand default reads as New Zealand, and the
	// next save keeps that; North America chosen since is kept
	st = settings_begin();
	aprs_cfg_store_defaults(st);
	st->aprs_region = APRS_REGION_NA;
	st->aprs_flags2 &= (uint8_t)~SETTINGS_APRS2_REGION_SET;
	settings_end(now);
	aprs_reload();
	run(200);
	aprs_get_cfg(&b);
	CHECK(b.region == APRS_REGION_NZ && aprs_cfg_freq(&b) == 144575000u);
	aprs_set_cfg(&b, now);
	settings_t sr;
	settings_read(&sr);
	CHECK(sr.aprs_region == APRS_REGION_NZ && (sr.aprs_flags2 & SETTINGS_APRS2_REGION_SET) != 0);
	b.region = APRS_REGION_NA;
	aprs_set_cfg(&b, now);
	aprs_reload();
	run(200);
	aprs_get_cfg(&b);
	CHECK(b.region == APRS_REGION_NA);
	// Automatic beacons aren't stored: off at every power-up, whatever they were
	CHECK(b.tx_on);
	settings_read(&sr);
	CHECK((sr.aprs_flags & SETTINGS_APRS_TX) == 0);
	aprs_init(now);
	aprs_get_cfg(&b);
	CHECK(!b.tx_on && b.region == APRS_REGION_NA);
}

// The path lives in the settings and in the codeplug's APRS record; the one changed last wins (aprs.md 11)
static void test_codeplug_path(void)
{
	aprs_cfg_t c;
	reset();
	strcpy(cp_path[0], "WIDE2-1");		// a CPS wrote WIDE2-1
	cp_path[1][0] = '\0';
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE2);
	settings_t st;
	settings_read(&st);
	CHECK(st.aprs_stored == 1 && st.aprs_path == APRS_PATH_WIDE2 && settings_aprs_cp_path(&st) == APRS_PATH_WIDE2 + 1u);
	// The menu changes it: the codeplug's unchanged path doesn't take it back
	c.path = APRS_PATH_WIDE2_2;
	aprs_set_cfg(&c, now);
	aprs_reload();
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE2_2);
	// ... and the storage job writes it into the codeplug
	CHECK(aprs_to_codeplug());
	CHECK(strcmp(cp_path[0], "WIDE2-2") == 0 && cp_path[1][0] == '\0');
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.path == APRS_PATH_WIDE2_2 && settings_aprs_cp_path(&st) == APRS_PATH_WIDE2_2 + 1u);
	// Two entries go into both slots
	c.path = APRS_PATH_WIDE1_WIDE2;
	aprs_set_cfg(&c, now);
	CHECK(aprs_to_codeplug() && strcmp(cp_path[0], "WIDE1-1") == 0 && strcmp(cp_path[1], "WIDE2-1") == 0);
	// None: both empty
	c.path = APRS_PATH_NONE;
	aprs_set_cfg(&c, now);
	CHECK(aprs_to_codeplug() && cp_path[0][0] == '\0' && cp_path[1][0] == '\0');
	// The CPS writes a new path: taken
	strcpy(cp_path[0], "WIDE1-1");
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE1);
	// A path we don't offer is left alone
	strcpy(cp_path[0], "RELAY");
	strcpy(cp_path[1], "WIDE2-1");
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE1);
	strcpy(cp_path[0], "");			// a second entry without a first
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE1);
}

// The SSID too: a CPS write of a new SSID is taken (it used to stay at the settings' 7), a change on the radio stays
// and goes into the codeplug, and a later CPS change wins again
static void test_codeplug_ssid(void)
{
	aprs_cfg_t c;
	aprs_view_t v;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.ssid == APRS_SSID_DEFAULT);
	settings_read(&st);
	CHECK(settings_aprs_cp_ssid(&st) == APRS_SSID_DEFAULT + 1u && settings_aprs_cp_path(&st) == APRS_PATH_WIDE1_WIDE2 + 1u);
	cp_ssid = 9;				// the CPS writes 9
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	settings_read(&st);
	CHECK(c.ssid == 9 && st.aprs_ssid == 9 && settings_aprs_cp_ssid(&st) == 10u);
	CHECK(strcmp(v.call, "Q1TST-9") == 0);
	CHECK(settings_aprs_cp_path(&st) == APRS_PATH_WIDE1_WIDE2 + 1u);	// the path marker kept
	// The menu changes it: the codeplug's unchanged 9 doesn't take it back
	c.ssid = 5;
	aprs_set_cfg(&c, now);
	aprs_reload();
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	CHECK(c.ssid == 5 && strcmp(v.call, "Q1TST-5") == 0);
	// ... and the storage job writes it into the codeplug, leaving the path (unchanged) unwritten. The record had no
	// frequency: the one in use goes in with it
	uint32_t ser = cp_serial;
	CHECK(aprs_to_codeplug() && cp_ssid == 5 && cp_ssid_writes == 1u && cp_hz == APRS_HZ && cp_serial == ser + 2u);
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.ssid == 5 && settings_aprs_cp_ssid(&st) == 6u);
	CHECK(aprs_to_codeplug() && cp_ssid_writes == 1u);	// nothing differs: no write
	// SSID 0 (no suffix) both ways
	cp_ssid = 0;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	CHECK(c.ssid == 0 && strcmp(v.call, "Q1TST") == 0);
	// A path change on its own leaves the SSID alone
	strcpy(cp_path[0], "WIDE2-1");
	cp_path[1][0] = '\0';
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.path == APRS_PATH_WIDE2 && c.ssid == 0);
}

// The page picks Australia, as the UI task does while the storage job runs
static void pick_australia(void)
{
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.region = APRS_REGION_AU;
	aprs_set_cfg(&c, now);
}

// The APRS frequency lives in the codeplug record too (aprs.md 11): a CPS's new one is taken (a region's becomes that
// region, any other Custom), the radio's own change isn't taken back and is written into the record
static void test_codeplug_freq(void)
{
	aprs_cfg_t c;
	aprs_view_t v;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_DEFAULT && st.aprs_cp_freq == SETTINGS_APRS_FREQ_EMPTY);	// none in the record: seen
	cp_hz = 145570000u;			// a CPS writes 145.570 (Brazil)
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 145570000u && aprs_cfg_freq(&c) == 145570000u);
	CHECK(st.aprs_region == APRS_REGION_CUSTOM && st.aprs_freq_hz == 145570000u);
	CHECK(st.aprs_cp_freq == settings_aprs_freq_mark(145570000u) && v.block == APRS_OK);
	CHECK(c.ssid == APRS_SSID_DEFAULT && c.path == APRS_PATH_WIDE1_WIDE2);	// the rest unchanged
	// The menu picks Europe: the record's unchanged 145.570 doesn't take it back
	c.region = APRS_REGION_EU;
	aprs_set_cfg(&c, now);
	aprs_reload();
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_EU);
	// ... and the storage job writes Europe's frequency into the record, once
	CHECK(aprs_to_codeplug() && cp_hz == 144800000u && cp_hz_writes == 1u);
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_EU && st.aprs_cp_freq == settings_aprs_freq_mark(144800000u));
	CHECK(aprs_to_codeplug() && cp_hz_writes == 1u);	// nothing differs: no write
	// A region's frequency becomes that region; the custom frequency stays for the next Custom
	cp_hz = 144390000u;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_NA && c.freq_hz == 145570000u);
	// One outside the ham bands is taken, and the page says why nothing goes out
	cp_hz = 151000000u;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 151000000u && v.block == APRS_NOT_AMATEUR);
	// A record without a frequency leaves ours
	cp_hz = 0;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 151000000u);
	// A page change while the job writes the one before (the record holds it, its marker not yet) isn't taken back
	c.region = APRS_REGION_EU;
	aprs_set_cfg(&c, now);
	cp_hz_hook = pick_australia;
	CHECK(aprs_to_codeplug() && cp_hz == 145175000u);
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_AU && st.aprs_cp_freq == settings_aprs_freq_mark(145175000u));
}

// The first take after an upgrade (no frequency marker yet) leaves a region picked on the radio alone: the record's
// frequency may be a revert channel no one meant for APRS. A radio on the default keeps it too
// (test_codeplug_freq_first_take_default)
static void test_codeplug_freq_first_take(void)
{
	aprs_cfg_t c;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	run(200);
	aprs_get_cfg(&c);
	c.region = APRS_REGION_EU;		// picked on the radio
	aprs_set_cfg(&c, now);
	run(200);
	settings_t *s = settings_begin();	// settings from before the marker
	s->aprs_cp_freq = 0;
	settings_end(now);
	settings_read(&st);
	CHECK(st.aprs_stored == 1 && st.aprs_region == APRS_REGION_EU && st.aprs_cp_freq == 0);
	cp_hz = 145570000u;			// a record from before the marker holds a frequency
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_EU && st.aprs_region == APRS_REGION_EU);
	CHECK(st.aprs_cp_freq == settings_aprs_freq_mark(145570000u));	// marked as taken: not looked at again
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_EU);
	cp_hz = 146520000u;			// a later CPS write is taken
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 146520000u);
}

// The first take on a radio left on the default region with APRS settings of its own keeps that region: such a radio
// took a stray record frequency and stopped hearing its region's (144.390 then). A later CPS write is taken
static void test_codeplug_freq_first_take_default(void)
{
	aprs_cfg_t c;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	run(200);
	aprs_get_cfg(&c);
	c.ssid = 9;				// something else set on the radio: the settings are stored, the region not touched
	aprs_set_cfg(&c, now);
	run(200);
	settings_t *s = settings_begin();	// settings from before the marker
	s->aprs_cp_freq = 0;
	settings_end(now);
	settings_read(&st);
	CHECK(st.aprs_stored == 1 && st.aprs_region == APRS_REGION_DEFAULT && st.aprs_cp_freq == 0);
	cp_hz = 145570000u;			// ... and a record that holds another frequency
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_DEFAULT && aprs_cfg_freq(&c) == APRS_HZ && st.aprs_region == APRS_REGION_DEFAULT);
	CHECK(st.aprs_cp_freq == settings_aprs_freq_mark(145570000u));
	cp_hz = 146520000u;			// a later CPS write is taken
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 146520000u);
}

// The first look on a radio from before the marker: a record's revert channel is marked and left, the region stays; a
// later CPS write is taken (one outside the ham bands too: the page says why nothing is sent)
static void test_codeplug_freq_first_take_not_ham(void)
{
	aprs_cfg_t c;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	settings_t *s = settings_begin();	// settings from before the marker
	s->aprs_cp_freq = 0;
	settings_end(now);
	cp_hz = 462562500u;			// ... and a record with a revert channel
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	settings_read(&st);
	CHECK(c.region == APRS_REGION_DEFAULT && aprs_cfg_freq(&c) == APRS_HZ);
	CHECK(st.aprs_cp_freq == settings_aprs_freq_mark(462562500u));
	cp_hz = 151000000u;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.region == APRS_REGION_CUSTOM && c.freq_hz == 151000000u);
}

// The first take after an upgrade (no SSID marker yet) leaves a codeplug SSID of 0 alone: the radio keeps sending
// its own SSID, not the bare callsign. A later CPS write of another SSID is taken as usual
static void test_codeplug_ssid_first_zero(void)
{
	aprs_cfg_t c;
	aprs_view_t v;
	settings_t st;
	reset();
	strcpy(cp_name, "Q1TST");
	run(200);
	settings_t *s = settings_begin();	// a record from before the SSID marker
	settings_set_aprs_cp_ssid(s, 0);
	settings_end(now);
	cp_ssid = 0;				// ... and a codeplug that says 0
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	aprs_get_view(&v);
	settings_read(&st);
	CHECK(c.ssid == APRS_SSID_DEFAULT && strcmp(v.call, "Q1TST-7") == 0);
	CHECK(settings_aprs_cp_ssid(&st) == 1u);	// 0 marked as taken: not looked at again
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.ssid == APRS_SSID_DEFAULT);
	cp_ssid = 9;
	cp_serial++;
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.ssid == 9);
}

// The transmission's failures: the transmitter won't key, the AFSK won't start, the AFSK never finishes. Each time
// the radio goes back to its channel unkeyed, and the frame is tried again later, then given up
static void test_rf_failures(void)
{
	aprs_view_t v;
	reset();
	strcpy(cp_name, "Q1TST");
	configure(0, false);
	for (int fault = 0; fault < 3; fault++) {
		hw.tx_fail = fault == 0;
		hw.afsk_fail = fault == 1;
		hw.afsk_stuck = fault == 2;
		aprs_get_view(&v);
		uint32_t failed = v.rf_failed;
		CHECK(aprs_send_now());
		run(30000);
		aprs_get_view(&v);
		CHECK(v.rf_failed > failed && v.rf_sent == 0);
		static const uint8_t why[3] = { APRS_RF_NO_KEY, APRS_RF_NO_AFSK, APRS_RF_TIMEOUT };
		CHECK(v.rf_fail == why[fault]);
		CHECK(!hw.keyed && hw.rx_hz == CH_HZ && sm.view.state == RS_IDLE && sm.aprs_phase == 0 &&
		      !sm.view.aprs_tx);
		run(60000);		// the retries, then given up
		aprs_get_view(&v);
		CHECK(!aprs_rf_pending() && !v.rf_active && !hw.keyed && hw.rx_hz == CH_HZ);
	}
	hw.tx_fail = hw.afsk_fail = hw.afsk_stuck = false;
	// Working again: a status goes out; with the longest preamble a long one still fits (the preamble shortened)
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.txdelay = 255;
	aprs_set_cfg(&c, now);
	int starts = hw.starts;
	nframes = 0;
	CHECK(aprs_send_status("A status text long enough to make the frame and a 2.5 s preamble overflow the tones"));
	CHECK(wait_start(starts + 1, 20000));
	wait_idle();
	aprs_get_view(&v);
	CHECK(v.rf_sent >= 1 && nframes >= 1 && strstr(frames[0], ">A status text") != NULL);
	// No callsign: a status isn't sent
	strcpy(cp_name, "");
	aprs_set_cfg(&c, now);
	CHECK(!aprs_send_status("x"));
}

#if CONFIG_APRS_RX
// One 20 ms block of receive audio through the stream, then a radio poll
static void feed(const int16_t *s)
{
	int16_t spk[AUDIO_BLOCK_SAMPLES];
	if (pcm.cb != NULL) {
		pcm.cb(s, spk, pcm.ctx);
	}
	run(RADIO_POLL_MS);
}

// From a channel on the APRS frequency to another, and dual watch hopping off it: the receive path lets go of the FM
// audio before the board is tuned (a P25, NXDN or YSF engine needs it to start), not later in the same poll
static void test_rx_release_on_retune(void)
{
	fake_tap.caps = AUDIO_TAP_FM_RX;
	memset(&pcm, 0, sizeof(pcm));
	reset();
	retune_while_aprs = 0;
	zone.count = 2;
	zone.channels[1] = 2;
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	run(200);
	CHECK(aprs_rx_listening() && hw.rx_hz == APRS_HZ);
	req(RREQ_CH_STEP, 1);
	CHECK(hw.rx_hz == CH2_HZ && !aprs_rx_listening() && retune_while_aprs == 0);
	run(200);
	CHECK(!aprs_rx_listening());
	req(RREQ_CH_STEP, -1);	// back: it listens again
	run(200);
	CHECK(hw.rx_hz == APRS_HZ && aprs_rx_listening());
#if CONFIG_DUAL_WATCH
	// dual watch, one side on the APRS frequency: every hop off it is a retune
	radio_req_t watch = { RREQ_SCAN, RSCAN_DUAL, 1 };
	radio_sm_request(&sm, &watch, now);
	int starts = pcm.starts;
	run(3000);
	CHECK(sm.scan.kind == SCAN_DUAL && pcm.starts > starts + 3 && retune_while_aprs == 0);
	req(RREQ_SCAN, RSCAN_STOP);
#endif
	fake_tap.caps = 0;
}

// Mute APRS audio: a signal on the APRS frequency keeps the speaker silent (the decoder still listens), Monitor plays
// it, another channel isn't touched, and the setting is kept. A board with speaker_mute keeps the receive audio path
// open and silences the speaker; one without has the path closed
static void mute_case(bool hook)
{
	fake_radio.speaker_mute = hook ? r_speaker_mute : NULL;
	spk_muted = false;
	fake_tap.caps = AUDIO_TAP_FM_RX;
	memset(&pcm, 0, sizeof(pcm));
	reset();
	zone.count = 2;
	zone.channels[1] = 2;
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	hw.noise_on_aprs = 30;	// a carrier on 144.390
	run(200);
	CHECK(spk_on && !spk_muted && aprs_rx_listening());	// off by default: plays as before
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.mute = true;
	aprs_set_cfg(&c, now);
	run(100);
	CHECK(aprs_rx_listening());
	CHECK(hook ? spk_on && spk_muted : !spk_on);
	req(RREQ_MONITOR, 1);
	CHECK(spk_on && !spk_muted);
	req(RREQ_MONITOR, 0);
	run(100);
	CHECK(hook ? spk_on && spk_muted : !spk_on);
	// the end of a packet: the squelch closes and the speaker never plays for a moment on the way (with the hook,
	// speaker_mute(false) before audio(false) did), nor when the next carrier opens it
	spk_blips = 0;
	blip_watch = true;
	hw.noise_on_aprs = 120;
	run(300);
	CHECK(!spk_on && (!hook || spk_muted));
	hw.noise_on_aprs = 30;
	run(300);
	CHECK(hook ? spk_on && spk_muted : !spk_on);
	blip_watch = false;
	CHECK(spk_blips == 0);
	aprs_init(now);	// as at power-up: the setting comes back
	aprs_get_cfg(&c);
	CHECK(c.mute);
	hw.noise_on_aprs = 120;
	req(RREQ_CH_STEP, 1);	// another channel, the squelch held open: plays
	req(RREQ_MONITOR, 1);
	CHECK(hw.rx_hz == CH2_HZ && spk_on && !spk_muted);
	req(RREQ_MONITOR, 0);
	c.mute = false;
	aprs_set_cfg(&c, now);
	fake_tap.caps = 0;
	fake_radio.speaker_mute = NULL;
}

static void test_mute(void)
{
	mute_case(false);
	mute_case(true);
}

// FM receive audio on the PCM stream (AUDIO_TAP_FM_RX) into the demodulator: only on the APRS frequency, battery saving
// held off while it listens (docs/spec/aprs.md 5.3)
static void test_rx_stream(void)
{
	fake_tap.caps = AUDIO_TAP_FM_RX;
	memset(&pcm, 0, sizeof(pcm));
	reset();
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	CHECK(aprs_can_receive() && c.rx_on && c.messaging);	// a receive path: on by default
	// Not on the APRS frequency: the stream stays off
	run(500);
	CHECK(!aprs_rx_listening() && pcm.starts == 0);
	// A channel on 144.390
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	run(200);
	CHECK(aprs_rx_listening() && pcm.starts == 1 && pcm.cb != NULL);
	// A packet: silence, the tones (flags first, as a transmitter's TX delay), silence
	static uint8_t tones[256];
	static int16_t audio[24000];
	const char *line = "Q1ABC-9>APRS,WIDE2-1:!4903.50N/07201.75W-Heard on air";
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof(tones));
	CHECK(hdlc_enc_flags(&e, 30) && hdlc_enc_frame(&e, frame, n) && hdlc_enc_flags(&e, 3));
	afsk_mod_t m;
	afsk_mod_init(&m, 8000);
	memset(audio, 0, sizeof(audio));
	size_t k = afsk_mod(&m, tones, e.nbits, 8000, audio + 800, sizeof(audio) / sizeof(audio[0]) - 1600);
	CHECK(k > 0);
	CHECK(aprs_station_count() == 0);
	aprs_rx_stats_t r0;
	aprs_rx_stats(&r0);
	CHECK(r0.peak == 0 && r0.frames == 0);	// silence so far
	for (size_t i = 0; i + AUDIO_BLOCK_SAMPLES <= k + 1600; i += AUDIO_BLOCK_SAMPLES) {
		feed(audio + i);
	}
	run(100);
	aprs_station_t st;
	CHECK(aprs_station_count() == 1 && aprs_station(0, &st) && strcmp(st.call, "Q1ABC-9") == 0);
	aprs_rx_stats_t rs;
	aprs_rx_stats(&rs);
	CHECK(rs.peak > 7000 && rs.peak <= 8000 && rs.frames == 1 && rs.bits > 900);
	// A signal: the squelch holds through 100 ms of noise readings over the line (a packet's tones do that), closes
	// after 300 ms of them
	hw.noise_on_aprs = 30;
	run(100);
	CHECK(sm.view.state == RS_RX);
	hw.noise_on_aprs = 120;
	run(100);
	hw.noise_on_aprs = 30;
	run(50);
	CHECK(sm.view.state == RS_RX);
	hw.noise_on_aprs = 120;
	run(325);
	CHECK(sm.view.state == RS_IDLE);
	// Receive off: the stream stops
	aprs_get_cfg(&c);
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(!aprs_rx_listening() && pcm.stops == 1 && pcm.cb == NULL);
	// ... and the squelch closes after 50 ms again
	hw.noise_on_aprs = 30;
	run(100);
	CHECK(sm.view.state == RS_RX);
	hw.noise_on_aprs = 120;
	run(75);
	CHECK(sm.view.state == RS_IDLE);
	fake_tap.caps = 0;
}
// A board with its own receive path and no transmit one (tx_start NULL): its audio reaches the
// demodulator at its own rate, nothing is sent on RF and the transmitter is never keyed for APRS
static struct {
	const int16_t *s;
	size_t n, pos;
	int starts, stops, refuse;
} brx;
static bool b_rx_start(void)
{
	brx.starts++;
	if (brx.refuse > 0) {
		brx.refuse--;
		return false;
	}
	return true;
}
static void b_rx_stop(void) { brx.stops++; }
static uint16_t b_rx_read(int16_t *buf, uint16_t max)
{
	uint16_t k = 0;
	while (k < max && k < 200u && brx.pos < brx.n) {	// 25 ms at 8 kHz per poll
		buf[k++] = brx.s[brx.pos++];
	}
	return k;
}

static void test_rx_board_only(void)
{
	hal_afsk_t saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .rx_rate_hz = 8000, .rx_start = b_rx_start, .rx_read = b_rx_read, .rx_stop = b_rx_stop };
	memset(&brx, 0, sizeof(brx));
	reset();
	CHECK(aprs_can_receive());
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	strcpy(cp_name, "Q1TST");
	configure(60, false);
	run(200);
	CHECK(aprs_rx_listening() && brx.starts == 1);
	aprs_rx_stats_t rs;
	aprs_rx_stats(&rs);
	CHECK(rs.start_fails == 0);
	static uint8_t tones[256];
	static int16_t audio[24000];
	const char *line = "Q1ABC-9>APRS,WIDE2-1:!4903.50N/07201.75W-Own path";
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(line, strlen(line), &f));
	f.dst.h = true;
	size_t n = ax25_encode(&f, frame, sizeof(frame));
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof(tones));
	CHECK(hdlc_enc_flags(&e, 30) && hdlc_enc_frame(&e, frame, n) && hdlc_enc_flags(&e, 3));
	afsk_mod_t m;
	afsk_mod_init(&m, 8000);
	memset(audio, 0, sizeof(audio));
	size_t k = afsk_mod(&m, tones, e.nbits, 8000, audio + 800, sizeof(audio) / sizeof(audio[0]) - 1600);
	CHECK(k > 0);
	brx.s = audio;
	brx.n = k + 1600;
	run(3000);
	aprs_station_t st;
	CHECK(aprs_station_count() == 1 && aprs_station(0, &st) && strcmp(st.call, "Q1ABC-9") == 0);
	// A beacon can't go out on RF: blocked, never keyed
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.block == APRS_NO_AFSK);
	aprs_send_now();
	run(60000);
	CHECK(hw.tx_calls == 0 && !hw.keyed && hw.starts == 0);
	// Receive off: the path stops
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(!aprs_rx_listening() && brx.stops == 1);
	// A start the board refuses is tried again a second later, not on every tick
	brx.starts = 0;
	brx.refuse = 2;
	c.rx_on = true;
	aprs_set_cfg(&c, now);
	run(500);
	aprs_rx_stats(&rs);
	CHECK(!aprs_rx_listening() && brx.starts == 1 && rs.start_fails == 1);
	run(1000);
	aprs_rx_stats(&rs);
	CHECK(!aprs_rx_listening() && brx.starts == 2 && rs.start_fails == 2);
	run(1100);
	CHECK(aprs_rx_listening() && brx.starts == 3);
	// Receive off and on again after a refusal: the new start is at once, not after the refused one's wait
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	brx.refuse = 1;
	c.rx_on = true;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(!aprs_rx_listening() && brx.starts == 4);
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	c.rx_on = true;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(aprs_rx_listening() && brx.starts == 5);
	// A receive rate over the build's AFSK_RATE_MAX: the demodulator refuses, counted and tried again a second later
	c.rx_on = false;
	aprs_set_cfg(&c, now);
	run(200);
	fake_afsk.rx_rate_hz = AFSK_RATE_MAX + AFSK_BAUD;
	brx.starts = 0;
	aprs_rx_stats(&rs);
	uint32_t fails = rs.start_fails;
	c.rx_on = true;
	aprs_set_cfg(&c, now);
	run(2500);
	aprs_rx_stats(&rs);
	CHECK(!aprs_rx_listening() && brx.starts == 0 && rs.start_fails >= fails + 2u && rs.start_fails <= fails + 4u);
	fake_afsk = saved;
}
#endif

// ui_svc_aprs_msg_poll: fires UI_EV_APRS_MESSAGE on a new inbound message; does not re-fire for the same message;
// aprs_view_t carries last_msg_ms and last_msg_from after receipt
#if CONFIG_APRS_RX
static void test_msg_poll(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	n_ev = 0;

	// no message yet: poll is silent
	ui_svc_aprs_msg_poll();
	CHECK(n_ev == 0);

	// receive a message addressed to us
	rx_line("Q1ABC-9>APRS,WIDE1-1::Q1TST-7  :Hello poll{51");
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(aprs_msg_count() == 1);

	// first poll after receipt: fires one event with the right callsign and text
	ui_svc_aprs_msg_poll();
	CHECK(n_ev == 1);
	CHECK(last_ev.kind == UI_EV_APRS_MESSAGE);
	CHECK(strcmp(last_ev.name, "Q1ABC-9") == 0);
	CHECK(strcmp(last_ev.text, "Hello poll") == 0);

	// second poll with the same msg_serial: no new event
	ui_svc_aprs_msg_poll();
	CHECK(n_ev == 1);

	// the view carries the sender and the timestamp
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.msg_serial == 1);
	CHECK(v.last_msg_ms != 0);
	CHECK(strcmp(v.last_msg_from, "Q1ABC-9") == 0);

	// a second message from a different sender: poll fires again with the new message
	rx_line("Q1XYZ-3>APRS,WIDE1-1::Q1TST-7  :Second message{52");
	CHECK(wait_start(2, 5000));
	wait_idle();
	CHECK(aprs_msg_count() == 2);
	ui_svc_aprs_msg_poll();
	CHECK(n_ev == 2);
	CHECK(last_ev.kind == UI_EV_APRS_MESSAGE);
	// peek(0) is the newest message in the inbox
	aprs_msg_t m;
	CHECK(aprs_msg_peek(0, &m));
	CHECK(strcmp(last_ev.name, m.from) == 0);

	// duplicate of the second message: msg_serial stays the same, poll stays silent
	rx_line("Q1XYZ-3>APRS,WIDE1-1::Q1TST-7  :Second message{52");
	run(500);
	ui_svc_aprs_msg_poll();
	CHECK(n_ev == 2);

	aprs_get_view(&v);
	CHECK(v.msg_serial == 2);
}
#endif

// The serial port and KISS over TCP share one decoder: the source mid-frame keeps it, the other's bytes are dropped,
// and a source taking it over never passes on part of a frame. TXDELAY frames: decoded, then ignored
static void test_kiss_shared_decoder(void)
{
	static const uint8_t head[] = { KISS_FEND, KISS_CMD_TXDELAY, 5 };
	static const uint8_t tail[] = { 6, KISS_FEND };
	static const uint8_t whole[] = { KISS_FEND, KISS_CMD_TXDELAY, 7, KISS_FEND };
	static const uint8_t cut[] = { 8, 9, KISS_FEND, KISS_CMD_TXDELAY, 7, KISS_FEND };
	uint32_t t = 500000u;
	uint32_t c0 = aprs_host_kiss_contended();
	// The serial port's KISS bytes come with the KISS setting on (aprs_host_claims): with it off the port takes
	// weather lines only (docs/spec/weather.md 2)
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	aprs_set_cfg(&c, now);
	aprs_host_kiss_end(APRS_KISS_SERIAL);
	aprs_host_kiss_end(APRS_KISS_TCP);
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, head, sizeof(head), t) == 0);
	CHECK(!aprs_host_in_frame());	// TCP's frame doesn't hold the serial port
	CHECK(aprs_host_kiss_bytes(APRS_KISS_SERIAL, whole, sizeof(whole), t + 10u) == 0);
	CHECK(aprs_host_kiss_contended() == c0 + sizeof(whole));
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, tail, sizeof(tail), t + 20u) == 1);
	CHECK(aprs_host_kiss_bytes(APRS_KISS_SERIAL, whole, sizeof(whole), t + 30u) == 1);
	// The serial port mid-frame, then silent: TCP waits, then takes over after APRS_KISS_STALE_MS
	CHECK(aprs_host_kiss_bytes(APRS_KISS_SERIAL, head, sizeof(head), t + 40u) == 0 && aprs_host_in_frame());
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, whole, sizeof(whole), t + 50u) == 0);
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, whole, sizeof(whole), t + 40u + APRS_KISS_STALE_MS) == 1);
	// The serial port's rest after losing it: its tail is no frame; the next whole one is
	CHECK(aprs_host_kiss_bytes(APRS_KISS_SERIAL, cut, sizeof(cut), t + 60u + APRS_KISS_STALE_MS) == 1);
	// A TCP client gone mid-frame: its half frame doesn't block the serial port
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, head, sizeof(head), t + 3000u) == 0);
	aprs_host_kiss_end(APRS_KISS_TCP);
	CHECK(aprs_host_kiss_bytes(APRS_KISS_SERIAL, whole, sizeof(whole), t + 3010u) == 1);
	// The serial port mid-frame while TCP holds the decoder: still in its frame for the host link, and a '$' inside
	// starts no NMEA line (which would hold the port past the closing FEND)
	static const uint8_t ser_head[] = { KISS_FEND, KISS_CMD_DATA, '$', 'G' };
	static const uint8_t ser_tail[] = { 'P', KISS_FEND };
	CHECK(aprs_host_kiss_bytes(APRS_KISS_TCP, head, sizeof(head), t + 4000u) == 0);
	aprs_host_feed(ser_head, sizeof(ser_head), t + 4010u);
	CHECK(aprs_host_in_frame());
	aprs_host_feed(ser_tail, sizeof(ser_tail), t + 4020u);
	CHECK(!aprs_host_in_frame());
	aprs_host_kiss_end(APRS_KISS_TCP);
}

#if CONFIG_WEATHER
// A weather instrument's line on the host port, its checksum worked out here (docs/spec/weather.md 2)
static void wx_line(const char *body)
{
	char line[128];
	unsigned sum = 0;
	for (const char *c = body; *c; c++) {
		sum ^= (unsigned char)*c;
	}
	snprintf(line, sizeof line, "$%s*%02X\r\n", body, sum);
	CHECK(aprs_host_claims('$'));
	aprs_host_feed((const uint8_t *)line, strlen(line), now);
}

#define WX_DROP	"WIMDA,29.887,I,1.0121,B,22.57,C,,C,59.39,,14.26,C,,T,,M,,N,,M"	// a Kestrel DROP D3's reading

// The fixed position with a height, for the sea level pressure (37 m: /A=000121)
static void wx_height(int16_t alt_m)
{
	position_cfg_t pc;
	position_get_cfg(&pc);
	pc.fix_alt_m = alt_m;
	position_set_cfg(&pc, now);
}

static bool frame_is(int i, const char *want)
{
	bool ok = i < nframes && strcmp(frames[i], want) == 0;
	if (!ok) {
		printf("# frame %d: %s\n#  wanted: %s\n", i, i < nframes ? frames[i] : "(none)", want);
	}
	return ok;
}

// The port takes the instrument's lines with KISS off, and only those: no host position, no KISS frame. Our beacon's
// comment gets the reading first, the pressure reduced to sea level at the position's height; with the setting off,
// or the reading stale, the comment is the codeplug's alone
static void test_weather_comment(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	wx_height(37);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	CHECK(!c.kiss && c.wx == APRS_WX_COMMENT);
	CHECK(aprs_host_claims('$') && !aprs_host_claims(KISS_FEND));
	const char *rmc = "$GPRMC,123519,A,4807.038,N,01131.000,E,022.4,084.4,230394,003.1,W*6A\r\n";
	aprs_host_feed((const uint8_t *)rmc, strlen(rmc), now);
	wx_line(WX_DROP);
	weather_t w;
	CHECK(weather_local(&w, now) && w.press_hpa10 == 10121 && w.temp_c10 == 226 && w.rh10 == 594);
	CHECK(wait_start(1, 65000));
	wait_idle();
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.pos_src == POSITION_SRC_FIXED);		// the host's RMC wasn't taken: KISS is off
	CHECK(nframes == 1);
	CHECK(frame_is(0, "Q1TST-7>" APRS_TOCALL ",WIDE1-1,WIDE2-1:!4903.50N/07201.75W[/A=000121 22.6C 59% 1017hPa "
		       "RadioFoundry test"));
	CHECK(v.wx_sent == 0);
	// Off: the codeplug's comment alone
	c.wx = APRS_WX_OFF;
	aprs_set_cfg(&c, now);
	nframes = 0;
	wx_line(WX_DROP);
	CHECK(wait_start(2, 65000));
	wait_idle();
	CHECK(frame_is(0, "Q1TST-7>" APRS_TOCALL ",WIDE1-1,WIDE2-1:!4903.50N/07201.75W[/A=000121RadioFoundry test"));
	// Back in the comment, then the reading goes stale: no weather in the comment
	c.wx = APRS_WX_COMMENT;
	aprs_set_cfg(&c, now);
	run(WEATHER_STALE_MS);
	nframes = 0;
	int starts = hw.starts;
	CHECK(wait_start(starts + 1, 65000));
	wait_idle();
	CHECK(frame_is(0, "Q1TST-7>" APRS_TOCALL ",WIDE1-1,WIDE2-1:!4903.50N/07201.75W[/A=000121RadioFoundry test"));
	// Without a height: no pressure, and no space before the comment
	wx_height(INT16_MIN);
	wx_line(WX_DROP);
	nframes = 0;
	starts = hw.starts;
	CHECK(wait_start(starts + 1, 65000));
	wait_idle();
	CHECK(frame_is(0, "Q1TST-7>" APRS_TOCALL ",WIDE1-1,WIDE2-1:!4903.50N/07201.75W[22.6C 59% RadioFoundry test"));
	// The setting is stored
	settings_t st;
	settings_read(&st);
	CHECK(st.aprs_wx == SETTINGS_APRS_WX_COMMENT);
	c.wx = APRS_WX_STATION;
	aprs_set_cfg(&c, now);
	settings_read(&st);
	CHECK(st.aprs_wx == SETTINGS_APRS_WX_STATION);
	reload_settings();
	aprs_get_cfg(&c);
	CHECK(c.wx == APRS_WX_STATION);
}

// Send weather over the debug link (APRS SET field 27, docs/spec/debuglink.md 3.16), as a computer sets it before Send
// now: each value taken, saved, shown in the aprs_set view section; one out of range refused and nothing changed
static void test_weather_setting_debuglink(void)
{
	static const uint8_t vals[] = { APRS_WX_OFF, APRS_WX_STATION, APRS_WX_COMMENT };
	uint8_t req[6] = { DL_APRS_OP_SET, DL_APRS_F_WX, 0, 0, 0, 0 }, out[4];
	char text[1024], want[24];
	dl_text_t t;
	aprs_cfg_t c;
	settings_t st;

	CHECK(DL_APRS_F_WX == 27);
	for (size_t i = 0; i < sizeof vals; i++) {
		req[2] = vals[i];
		CHECK(debuglink_cmd_aprs(req, sizeof req, out, sizeof out) == 1 && out[0] == DL_ST_OK);
		aprs_get_cfg(&c);
		settings_read(&st);
		CHECK(c.wx == vals[i] && st.aprs_wx == vals[i]);
		dl_text_init(&t, text, sizeof text - 1);
		debuglink_view_aprs(1, &t);
		text[t.len] = '\0';
		snprintf(want, sizeof want, "\nset.aprs_wx=%u\n", vals[i]);
		CHECK(!t.full && strstr(text, want) != NULL);
	}
	req[2] = APRS_WX_COUNT;
	CHECK(debuglink_cmd_aprs(req, sizeof req, out, sizeof out) == 1 && out[0] == DL_ST_BAD_ARG);
	aprs_get_cfg(&c);
	CHECK(c.wx == APRS_WX_COMMENT);
	reload_settings();
	aprs_get_cfg(&c);
	CHECK(c.wx == APRS_WX_COMMENT);
}

// The weather station: once we have stood still for APRS_WX_STILL_S (a fixed position always stands), a beacon takes a
// weather report from our call with SSID 13 along, in the same transmission, at most every APRS_WX_MIN_S. With our own
// SSID 13 the beacon is the report
static void test_weather_station(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	wx_height(37);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.wx = APRS_WX_STATION;
	aprs_set_cfg(&c, now);
	uint32_t start = now;
	aprs_view_t v;
	int reports = 0, starts = 0;
	// Beacons every minute for 9 minutes, the instrument sending all along
	for (int b = 1; b <= 9; b++) {
		nframes = 0;
		wx_line(WX_DROP);
		CHECK(wait_start(++starts, 65000));
		wait_idle();
		bool report = false;
		for (int i = 0; i < nframes; i++) {
			report = report || strncmp(frames[i], "Q1TST-13>", 9) == 0;
		}
		if (report) {
			reports++;
			uint32_t at_s = (now - start) / 1000u;
			CHECK(at_s >= APRS_WX_STILL_S);		// not before we have stood still long enough
			CHECK(nframes == 2 && strncmp(frames[0], "Q1TST-7>", 8) == 0);	// with the beacon, after it
			CHECK(frame_is(1, "Q1TST-13>" APRS_TOCALL ",WIDE1-1,WIDE2-1:!4903.50N/07201.75W_.../...g...t073h59b10165"));
		} else {
			CHECK(nframes == 1);
		}
	}
	aprs_get_view(&v);
	CHECK(reports == 2 && v.wx_sent == 2);	// at 3 min and 8 min (APRS_WX_MIN_S apart)
	// No reading: no report (while it was fresh, the reports went on)
	run(WEATHER_STALE_MS);
	nframes = 0;
	starts = hw.starts;
	CHECK(wait_start(starts + 1, 65000));
	wait_idle();
	CHECK(nframes == 1);
	// Our own SSID 13: the beacon is the report, one frame
	aprs_get_view(&v);
	uint32_t sent = v.wx_sent;
	c.ssid = APRS_WX_SSID;
	aprs_set_cfg(&c, now);
	run(APRS_WX_MIN_S * 1000u);
	wx_line(WX_DROP);
	nframes = 0;
	starts = hw.starts;
	CHECK(wait_start(starts + 1, 65000));
	wait_idle();
	CHECK(nframes == 1);
	CHECK(frame_is(0, "Q1TST-13>" APRS_TOCALL ",WIDE1-1,WIDE2-1:!4903.50N/07201.75W_.../...g...t073h59b10165"));
	aprs_get_view(&v);
	CHECK(v.wx_sent == sent + 1u);
}

// One second of the board GPS: a good fix north_m meters north of the fixed position (49 03.50 N 072 01.75 W) at
// 100 m, reading speed_kn10 tenths of a knot
static void gps_north(int north_m, unsigned speed_kn10)
{
	char body[2][96], line[112];
	double min = 3.5 + north_m / 1852.0;
	snprintf(body[0], sizeof(body[0]), "GPGGA,123519,49%07.4f,N,07201.750,W,1,08,0.9,100.0,M,0.0,M,,", min);
	snprintf(body[1], sizeof(body[1]), "GPRMC,123519,A,49%07.4f,N,07201.750,W,%05.1f,000.0,230394,,", min,
		 speed_kn10 / 10.0);
	for (int i = 0; i < 2; i++) {
		uint8_t x = 0;
		for (const char *p = body[i]; *p != '\0'; p++) {
			x ^= (uint8_t)*p;
		}
		snprintf(line, sizeof(line), "$%s*%02X", body[i], x);
		position_nmea(line, strlen(line), true, now);
	}
	run(1000);
}

// Whether a weather report went since the last look
static bool wx_report_went(void)
{
	bool went = false;
	for (int i = 0; i < nframes; i++) {
		went = went || strncmp(frames[i], "Q1TST-13>", 9) == 0;
	}
	nframes = 0;
	return went;
}

// Standing still is staying within APRS_WX_STILL_M of where it began, not the GPS's speed (weather.md 4.2): a GPS at
// rest that wanders 9 m and reads 6.5 km/h every 20 s stands still, and the report goes once APRS_WX_STILL_S have
// passed. Walking off past APRS_WX_STILL_M starts the time again there
static void test_weather_still(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(60, false);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.wx = APRS_WX_STATION;
	aprs_set_cfg(&c, now);
	int first = -1;
	for (int s = 0; s < 400 && first < 0; s++) {
		if (s % 2 == 0) {
			wx_line(WX_DROP);
		}
		gps_north(s % 7 * 3 - 9, s % 20 == 10 ? 35u : 2u);
		if (wx_report_went()) {
			first = s;
		}
	}
	CHECK(first >= APRS_WX_STILL_S && first <= APRS_WX_STILL_S + 70);	// the first beacon after 3 minutes
	// 250 s on, a minute's walk 90 m north at 1.5 m/s, then at rest there: past 50 m (34 s into the walk) the time
	// starts again, so no report at 300 s from the first (their interval), but 3 minutes after the restart
	int walk = first + 250, second = -1;
	for (int s = first + 1; s < walk + 400 && second < 0; s++) {
		if (s % 2 == 0) {
			wx_line(WX_DROP);
		}
		int k = s - walk;
		gps_north(k < 0 ? 0 : k < 60 ? k * 3 / 2 : 90, k >= 0 && k < 60 ? 29u : 2u);
		if (wx_report_went()) {
			second = s;
		}
	}
	CHECK(second >= walk + 34 + APRS_WX_STILL_S && second <= walk + 34 + APRS_WX_STILL_S + 70);
}
#endif

#if CONFIG_WEATHER && CONFIG_APRS_RX
// Where the radio is for the weather service: the fixed position at 37 m
static weather_here_t wx_here(void)
{
	weather_here_t h = { true, 490583333, -720291667, 37 };
	return h;
}

// Heard weather (docs/spec/weather.md 2): a station's report reaches the weather service and is used while the
// instrument isn't; the settings' sources (stored with APRS's); "ours" is our callsign with any SSID; our own report
// from SSID 13 coming back isn't taken
static void test_weather_heard(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(600, false);
	wx_height(37);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	CHECK(c.wx_host && c.wx_heard == WEATHER_APRS_ALL);		// the defaults
	weather_here_t here = wx_here();
	weather_t w;
	CHECK(!weather_get(&w, now, &here));
	// 1.85 km north (one minute of latitude), then 12 km north, positionless after a position
	rx_line("Q2WX-13>APRS,WIDE1-1:!4904.50N/07201.75W_220/004g005t077h50b10130wRSW");
	CHECK(weather_get(&w, now, &here) && w.from == WEATHER_FROM_APRS && strcmp(w.call, "Q2WX-13") == 0 &&
	      w.temp_c10 == 250 && w.rh10 == 500 && w.baro_hpa10 == 10130 && w.wind_from == 220 && w.wind_dms == 18);
	CHECK(w.dist_m > 1800 && w.dist_m < 1900 && w.press_hpa10 == weather_station(10130, 37));
	rx_line("Q3FAR>APRS:!4910.00N/07201.75W[");
	rx_line("Q3FAR>APRS:_12161430c...s...g...t068h40b10120");
	CHECK(weather_get(&w, now, &here) && strcmp(w.call, "Q2WX-13") == 0);		// the nearer
	// The instrument, fresh, wins: it is where the radio is
	wx_line(WX_DROP);
	CHECK(weather_get(&w, now, &here) && w.from == WEATHER_FROM_HOST && w.temp_c10 == 226);
	// The instrument not taken: the nearest station, and our beacons send no weather
	c.wx_host = false;
	aprs_set_cfg(&c, now);
	CHECK(weather_get(&w, now, &here) && w.from == WEATHER_FROM_APRS && !weather_local(&w, now));
	aprs_s.bc.last_ms = now - 600000u;
	nframes = 0;
	int starts = hw.starts;
	CHECK(wait_start(starts + 1, 5000));
	wait_idle();
	CHECK(frame_is(0, "Q1TST-7>" APRS_TOCALL ",WIDE1-1,WIDE2-1:!4903.50N/07201.75W[/A=000121RadioFoundry test"));
	// Only ours: neither is; one of ours from another SSID is, though farther
	c.wx_heard = WEATHER_APRS_MINE;
	aprs_set_cfg(&c, now);
	CHECK(!weather_get(&w, now, &here));
	rx_line("Q1TST-5>APRS:!4920.00N/07201.75W_.../...g...t059");
	CHECK(weather_get(&w, now, &here) && strcmp(w.call, "Q1TST-5") == 0 && w.temp_c10 == 150);
	// A callsign change follows: Q1TST-5 isn't ours any more
	aprs_set_test_call("Q1NEW");
	CHECK(!weather_get(&w, now, &here));
	aprs_set_test_call("Q1TST");
	CHECK(weather_get(&w, now, &here));
	// None
	c.wx_heard = WEATHER_APRS_OFF;
	aprs_set_cfg(&c, now);
	CHECK(!weather_get(&w, now, &here));
	// Stored, and back after a reload
	settings_t st;
	settings_read(&st);
	CHECK(st.wx_src == (SETTINGS_WX_NO_HOST | (2u << SETTINGS_WX_HEARD_SHIFT)));
	reload_settings();
	run(200);
	aprs_get_cfg(&c);
	CHECK(!c.wx_host && c.wx_heard == WEATHER_APRS_OFF && !weather_get(&w, now, &here));
	// A record from before (0): the instrument and any station
	settings_t *sp = settings_begin();
	sp->wx_src = 0;
	settings_end(now);
	reload_settings();
	run(200);
	aprs_get_cfg(&c);
	CHECK(c.wx_host && c.wx_heard == WEATHER_APRS_ALL);
	CHECK(weather_get(&w, now, &here) && w.from == WEATHER_FROM_HOST);
	// Our own weather report from SSID 13, back through a digipeater: not a station's weather, while we send them
	c.wx_host = false;
	c.wx = APRS_WX_STATION;
	aprs_set_cfg(&c, now);
	weather_init();
	aprs_reload();
	rx_line("Q1TST-13>APRS,Q9DIG*,WIDE2-1:!4903.50N/07201.75W_.../...g...t073h59b10165");
	CHECK(!weather_get(&w, now, &here));
	c.wx = APRS_WX_COMMENT;		// we don't send them: a station of ours with SSID 13 is someone else's radio
	aprs_set_cfg(&c, now);
	rx_line("Q1TST-13>APRS,Q9DIG*,WIDE2-1:!4903.50N/07201.75W_.../...g...t073h59b10165");
	CHECK(weather_get(&w, now, &here) && strcmp(w.call, "Q1TST-13") == 0);
	// Another radio's beacon with the weather in its comment
	weather_init();
	aprs_reload();
	rx_line("Q4RAD-7>APRS:!4903.60N/07201.75W[/A=000121 21.0C 70% 1015hPa On the hill");
	CHECK(weather_get(&w, now, &here) && strcmp(w.call, "Q4RAD-7") == 0 && w.temp_c10 == 210 && w.rh10 == 700 &&
	      w.baro_hpa10 == 10150);
}

// The weather settings never start APRS: with automatic beacons off, every weather setting, a fresh reading and
// stations heard for 12 minutes send nothing (no beacon, no report from SSID 13); turning beacons on in the APRS
// settings is what does
static void test_weather_no_beacons(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	fixed_position(490583333, -720291667);
	wx_height(37);
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	CHECK(!c.tx_on);
	for (uint8_t wx = 0; wx < APRS_WX_COUNT; wx++) {
		for (uint8_t heard = 0; heard < WEATHER_APRS_COUNT; heard++) {
			c.wx = wx;
			c.wx_heard = heard;
			c.wx_host = (wx + heard) % 2u == 0;
			aprs_set_cfg(&c, now);
		}
	}
	c.wx = APRS_WX_STATION;
	c.wx_host = true;
	c.wx_heard = WEATHER_APRS_ALL;
	aprs_set_cfg(&c, now);
	nframes = 0;
	int starts = hw.starts;
	for (int i = 0; i < 12; i++) {		// past standing still and a report's interval, the reading fresh
		wx_line(WX_DROP);
		rx_line("Q2WX-13>APRS,WIDE1-1:!4904.50N/07201.75W_220/004g005t077h50b10130");
		run(60000);
	}
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(nframes == 0 && hw.starts == starts && v.wx_sent == 0);
	aprs_get_cfg(&c);
	CHECK(!c.tx_on);
	// Beacons on, from the APRS settings: now they go, with the weather
	c.tx_on = true;
	c.interval_s = 60;
	aprs_set_cfg(&c, now);
	wx_line(WX_DROP);
	CHECK(wait_start(starts + 1, 65000));
	wait_idle();
	CHECK(nframes >= 1 && strstr(frames[0], "22.6C") != NULL);
}
#endif

#if CONFIG_SSTV
// SSTV receive through the radio core (docs/spec/sstv.md 4): the screen opening takes the receive path (from APRS on
// the APRS frequency), a picture's rows reach the queue, closing gives the path and the memory back
#include <math.h>
#include <stdlib.h>
#include "sstv/sstv_rx.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
static int heap_allocs, heap_frees;
void *pvPortMalloc(size_t n)
{
	heap_allocs++;
	return malloc(n);
}
void vPortFree(void *p)
{
	heap_frees++;
	free(p);
}

static struct {
	int16_t s[160000];	// 20 s at 8 kHz
	size_t n, pos;
	double ph;
	uint32_t at;		// the poll the last read was in
	uint32_t given;		// samples given in it
} sa;

static void sa_tone(double hz, double ms)
{
	size_t k = (size_t)(ms * 8.0 + 0.5);
	for (size_t i = 0; i < k && sa.n < sizeof sa.s / sizeof sa.s[0]; i++) {
		sa.s[sa.n++] = (int16_t)(8000.0 * sin(sa.ph));
		sa.ph += 2.0 * M_PI * hz / 8000.0;
	}
}

// 200 samples a poll: the audio arrives in real time
static uint16_t sa_read(int16_t *buf, uint16_t max)
{
	if (sa.at != now) {
		sa.at = now;
		sa.given = 0;
	}
	uint16_t k = 0;
	while (k < max && sa.given < 200u && sa.pos < sa.n) {
		buf[k++] = sa.s[sa.pos++];
		sa.given++;
	}
	return k;
}

static void test_sstv(void)
{
	hal_afsk_t saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .rx_rate_hz = 8000, .rx_start = b_rx_start, .rx_read = sa_read, .rx_stop = b_rx_stop };
	memset(&brx, 0, sizeof(brx));
	memset(&sa, 0, sizeof(sa));
	reset();
	run(200);
	CHECK(!sstv_rx_listening() && brx.starts == 0);	// nothing listens until the screen opens
	CHECK(sstv_rx_open(220));
	CHECK(!sstv_rx_open(220));	// one at a time
	run(50);
	CHECK(sstv_rx_listening() && brx.starts == 1);
	sstv_rx_status_t st;
	sstv_rx_status(&st);
	CHECK(st.state == SSTV_RX_LISTENING && st.mode == SSTV_MODES);

	// Robot 36 (VIS 8): each line's left half black, its right half white
	sa_tone(1500, 200);
	sa_tone(1900, 300);
	sa_tone(1200, 10);
	sa_tone(1900, 300);
	sa_tone(1200, 30);
	for (int b = 0; b < 7; b++)
		sa_tone((8 >> b) & 1 ? 1100 : 1300, 30);
	sa_tone(1100, 30);	// parity: VIS 8 has one 1
	sa_tone(1200, 30);
	for (int y = 0; y < 40; y++) {
		sa_tone(1200, 9);
		sa_tone(1500, 3);
		sa_tone(1500, 44);
		sa_tone(2300, 44);
		sa_tone(1500, 4.5);
		sa_tone(1900, 1.5);
		sa_tone(1900, 44);
	}
	int rows = 0, good = 0;
	for (uint32_t t = 0; t < 7000; t += RADIO_POLL_MS) {
		run(RADIO_POLL_MS);
		uint16_t row;
		const uint8_t *px;
		while ((px = sstv_rx_row_peek(&row)) != NULL) {
			rows++;
			// 4-bit gray, two a byte: well inside each half
			uint8_t left = px[20] >> 4, right = px[90] & 0x0Fu;
			good += left <= 1u && right >= 14u;
			sstv_rx_row_done();
		}
	}
	sstv_rx_status(&st);
	CHECK(st.mode == SSTV_ROBOT36 && st.state == SSTV_RX_PICTURE && st.picture == 1);
	CHECK(st.lines >= 38 && st.lines <= 40 && st.lines_total == 240);
	CHECK(rows >= 25 && good >= rows - 3);	// 40 lines give 27 rows of 165; the first few settle
	CHECK(st.level > 20);

	// Closing: the path and the memory go back
	sstv_rx_close();
	run(50);
	CHECK(!sstv_rx_listening() && brx.stops == 1 && heap_allocs == 1 && heap_frees == 1);
	CHECK(sstv_rx_row_peek(&(uint16_t){ 0 }) == NULL);

	// On the APRS frequency APRS listens; the screen takes the path from it and gives it back
	reset();
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	settings_init();
	radio_sm_init(&sm, now);
	strcpy(cp_name, "Q1TST");
	configure(60, false);
	run(200);
	CHECK(aprs_rx_listening() && !sstv_rx_listening());
	CHECK(sstv_rx_open(220));
	run(50);
	CHECK(!aprs_rx_listening() && sstv_rx_listening());
	sstv_rx_close();
	run(200);
	CHECK(aprs_rx_listening() && !sstv_rx_listening() && heap_allocs == 2 && heap_frees == 2);
	fake_afsk = saved;
}

// --- SSTV sent (docs/spec/sstv.md 6): the board's PCM path pulled as an interrupt would, 8 samples a ms ---
static struct {
	size_t (*fill)(void *ctx, int16_t *out, size_t n, int16_t amp);
	void *ctx;
	uint8_t level;
	int starts, stops;
	bool busy;
	uint32_t at;
	size_t samples;
	uint32_t keyed_hz;
	subtone_t keyed_tone;
} ptx;
static bool p_tx_pcm_start(size_t (*fill)(void *ctx, int16_t *out, size_t n, int16_t amp), void *ctx, uint8_t level)
{
	if (!hw.keyed || ptx.busy)
		return false;
	ptx.fill = fill;
	ptx.ctx = ctx;
	ptx.level = level;
	ptx.starts++;
	ptx.busy = true;
	ptx.at = now;
	ptx.samples = 0;
	return true;
}
static sstv_dec_t *ptx_dec;	// a receiver hearing what goes out (NULL: none)
static int16_t *ptx_cap;	// what goes out, kept (NULL: not)
static size_t ptx_cap_n, ptx_cap_max;
static bool p_tx_busy(void)
{
	while (ptx.busy && ptx.at != now) {
		int16_t buf[8];
		size_t n = ptx.fill(ptx.ctx, buf, 8, 16000);
		if (ptx_dec != NULL)
			sstv_dec_feed(ptx_dec, buf, n);
		for (size_t i = 0; ptx_cap != NULL && i < n && ptx_cap_n < ptx_cap_max; i++)
			ptx_cap[ptx_cap_n++] = buf[i];
		if (n < 8)
			ptx.busy = false;
		ptx.samples += 8;
		ptx.at++;
	}
	return ptx.busy;
}
static void p_tx_stop(void)
{
	ptx.stops++;
	ptx.busy = false;
}

// A computer's picture: n bytes of the stream (all its values mid-gray, 32 of 63) from where the radio has them
static uint8_t gray6[56] = { 0 };
static void host_feed(uint32_t n)
{
	uint32_t wr, rd, total;
	while (n > 0 && sstv_host_where(&wr, &rd, &total) && wr < total) {
		uint16_t k = (uint16_t)(n < 54u ? n : 54u);
		uint32_t got = sstv_host_data(wr, gray6, k);
		if (got == wr)
			break;	// the ring is full
		n -= got - wr;
	}
}

static void test_sstv_tx(void)
{
	hal_afsk_t saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .rx_rate_hz = 8000, .rx_start = b_rx_start, .rx_read = sa_read, .rx_stop = b_rx_stop,
				  .tx_pcm_start = p_tx_pcm_start, .tx_busy = p_tx_busy, .tx_stop = p_tx_stop };
	for (int i = 0; i + 2 < 56; i += 3) {	// 32, 32, 32, 32: 100000 100000 100000 100000
		gray6[i] = 0x82;
		gray6[i + 1] = 0x08;
		gray6[i + 2] = 0x20;
	}
	memset(&brx, 0, sizeof(brx));
	memset(&sa, 0, sizeof(sa));
	memset(&ptx, 0, sizeof(ptx));
	reset();
	heap_allocs = heap_frees = 0;
	CHECK(!sstv_tx_pattern(SSTV_ROBOT36, SSTV_PAT_BARS, "Q1TST", false));	// the screen isn't open
	CHECK(sstv_rx_open(220));
	run(50);
	CHECK(sstv_rx_listening());
	// A pattern: keyed on the channel with its tone, the carrier up, then the PCM; the receiver lets go meanwhile
	chan.tx_tone = (subtone_t){ TONE_CTCSS, 1000 };
	req(RREQ_ZONE_POS, 0);
	run(100);
	CHECK(sstv_tx_pattern(SSTV_ROBOT36, SSTV_PAT_BARS, "Q1TST", false));
	CHECK(!sstv_tx_pattern(SSTV_ROBOT36, SSTV_PAT_GRAY, "Q1TST", false));	// one at a time
	run(50);
	CHECK(hw.keyed && hw.tx_hz == CH_HZ && sm.view.state == RS_TX && ptx.starts == 0);
	CHECK(hw.tx_sub.type == TONE_CTCSS && hw.tx_sub.value == 1000);
	run(200);
	CHECK(ptx.starts == 1 && ptx.level == APRS_LEVEL_DEFAULT && !sstv_rx_listening());
	sstv_rx_status_t st;
	sstv_rx_status(&st);
	CHECK(st.tx == SSTV_TX_SENDING && st.tx_mode == SSTV_ROBOT36 && st.tx_from == SSTV_FROM_PATTERN &&
	      st.tx_lines_total == 240 && st.picture == 1);
	run(20000);
	sstv_rx_status(&st);
	CHECK(st.tx == SSTV_TX_SENDING && st.tx_lines > 100 && st.tx_lines < 140);	// 150 ms a line
	run(20000);
	sstv_rx_status(&st);
	CHECK(st.tx == SSTV_TX_SENT && st.tx_lines == 240 && st.tx_misses == 0 && !hw.keyed && ptx.stops == 1);
	CHECK(sm.view.state == RS_IDLE && ptx.samples >= sstv_tx_ms(SSTV_ROBOT36, 5) * 8u - 8u);
	run(50);
	CHECK(sstv_rx_listening());	// receiving again
	// PTT stops one: the user talks instead
	int offs = hw.tx_off_calls;
	CHECK(sstv_tx_pattern(SSTV_MARTIN1, SSTV_PAT_GRID, "Q1TST", false));
	run(3000);
	CHECK(hw.keyed && ptx.busy);
	req(RREQ_PTT, 1);
	run(50);
	sstv_rx_status(&st);
	CHECK(st.tx == SSTV_TX_STOPPED && ptx.stops == 2 && hw.tx_off_calls > offs);
	req(RREQ_PTT, 0);
	run(500);
	// Back (the UI's cancel) stops one too, waiting or sending
	CHECK(sstv_tx_pattern(SSTV_ROBOT36, SSTV_PAT_GRAY, NULL, false));
	run(1000);
	sstv_tx_cancel();
	run(50);
	sstv_rx_status(&st);
	CHECK(st.tx == SSTV_TX_STOPPED && !hw.keyed && sm.view.state == RS_IDLE);
	// A receive only channel can't
	chan.rx_only = true;
	req(RREQ_ZONE_POS, 0);
	run(200);
	CHECK(sstv_tx_pattern(SSTV_ROBOT36, SSTV_PAT_BARS, NULL, false));
	run(50);
	sstv_rx_status(&st);
	CHECK(st.tx == SSTV_TX_REFUSED && !hw.keyed);
	chan.rx_only = false;
	req(RREQ_ZONE_POS, 0);
	run(200);

	// A computer's picture: its ring from the heap; nothing goes out until it says go and the ring is full
	int allocs = heap_allocs;
	CHECK(sstv_host_begin(SSTV_ROBOT36, "Q1TST") == SSTV_HOST_OK && heap_allocs == allocs + 1);
	CHECK(sstv_host_begin(SSTV_ROBOT36, "Q1TST") == SSTV_HOST_BUSY);
	host_feed(1000);
	run(500);
	CHECK(!hw.keyed);			// no go yet
	sstv_host_go();
	run(500);
	CHECK(!hw.keyed);			// the ring isn't full
	host_feed(SSTV_RING);
	run(500);
	CHECK(hw.keyed && ptx.busy);
	// The computer keeps up: 2400 bytes a second for Robot 36, fed every 100 ms
	for (int i = 0; i < 400 && ptx.busy; i++) {
		host_feed(400);
		run(100);
	}
	run(1000);
	sstv_rx_status(&st);
	CHECK(st.tx == SSTV_TX_SENT && st.tx_from == SSTV_FROM_HOST && st.tx_misses == 0 && st.tx_lines == 240);
	run(50);
	uint32_t w, r, t;
	CHECK(!sstv_host_where(&w, &r, &t) && heap_frees >= allocs + 1 - 1);	// the ring back to the heap
	// A computer that stops: SSTV_STARVED scans in a row gray, then the sending stops
	CHECK(sstv_host_begin(SSTV_MARTIN1, "Q1TST") == SSTV_HOST_OK);
	sstv_host_go();
	host_feed(SSTV_RING);
	run(1000);
	CHECK(hw.keyed);
	run(12000);
	sstv_rx_status(&st);
	CHECK(st.tx == SSTV_TX_STOPPED && st.tx_misses >= SSTV_STARVED && !hw.keyed);
	// Closing the screen while one goes out stops it, then the memory goes back
	CHECK(sstv_tx_pattern(SSTV_ROBOT36, SSTV_PAT_BARS, NULL, false));
	run(2000);
	CHECK(hw.keyed);
	sstv_rx_close();
	run(100);
	CHECK(!hw.keyed && sm.view.state == RS_IDLE && heap_allocs == heap_frees);
	chan.tx_tone = (subtone_t){ TONE_NONE, 0 };
	fake_afsk = saved;
}

// --- A computer's picture through the debug link (DL_CMD_SSTV, docs/spec/debuglink.md 3.32), as the Pi sends it ---

static uint8_t dl_out[1024];
static size_t dl(const uint8_t *req, uint16_t len)
{
	return debuglink_cmd_sstv(req, len, dl_out, sizeof dl_out);
}

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

// The test picture: eight bars of color across, darker toward the foot (each bar's three levels as RGB)
static void dl_rgb(uint32_t x, uint32_t w, uint32_t line, uint32_t lines, uint8_t rgb[3])
{
	static const uint8_t bars[8][3] = { { 255, 255, 255 }, { 230, 220, 40 }, { 40, 210, 220 }, { 30, 200, 40 },
					    { 210, 40, 200 }, { 220, 40, 30 }, { 40, 50, 210 }, { 20, 20, 20 } };
	uint32_t b = x * 8u / w, k = 256u - line * 128u / lines;	// 256 at the top to 128 at the foot
	for (int i = 0; i < 3; i++)
		rgb[i] = (uint8_t)(bars[b][i] * k / 256u);
}

static uint8_t clamp8i(int32_t v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }

// A value as the stream carries it (SSTV_TXS_*: JPEG's full range for the color differences), from BEGIN's layout alone
static uint8_t dl_value(uint8_t what, const uint8_t c[3])
{
	int32_t r = c[0], g = c[1], b = c[2];
	switch (what) {
	case SSTV_TXS_R: return c[0];
	case SSTV_TXS_G: return c[1];
	case SSTV_TXS_B: return c[2];
	case SSTV_TXS_RY: return clamp8i(128 + ((128 * r - 107 * g - 21 * b) >> 8));
	case SSTV_TXS_BY: return clamp8i(128 + ((-43 * r - 85 * g + 128 * b) >> 8));
	default: return clamp8i((77 * r + 150 * g + 29 * b) >> 8);
	}
}

static uint8_t dl_stream[400000];

// The stream, built as a computer would from BEGIN's reply: each period's scans in order, values packed 6 bits each
static uint32_t dl_build(const uint8_t *rep, uint8_t mode)
{
	uint16_t lines = rd16(&rep[7]), periods = rd16(&rep[9]);
	uint8_t per = rep[11], nscan = rep[12];
	uint32_t w = sstv_modes[mode].width, o = 0;
	for (uint32_t p = 0; p < periods; p++) {
		for (uint8_t s = 0; s < nscan; s++) {
			const uint8_t *sc = &rep[14u + 4u * s];
			uint32_t line = p * per + sc[0], n = rd16(&sc[2]);
			uint8_t what = sc[1] == SSTV_TXS_C ? (line & 1u ? SSTV_TXS_BY : SSTV_TXS_RY) : sc[1];
			for (uint32_t k = 0; k < n; k += 4) {
				uint32_t word = 0;
				for (uint32_t j = 0; j < 4; j++) {
					uint8_t c[3];
					dl_rgb(((k + j) * 2u + 1u) * w / (2u * n), w, line, lines, c);
					word = word << 6 | (uint32_t)((dl_value(what, c) * 63u + 127u) / 255u);
				}
				dl_stream[o++] = (uint8_t)(word >> 16);
				dl_stream[o++] = (uint8_t)(word >> 8);
				dl_stream[o++] = (uint8_t)word;
			}
		}
	}
	return o;
}

// DATA requests of up to 59 bytes from where the radio is written to, while the ring has room, as many as budget: each
// reply says how far the stream is written and read, so the next request needs no question first
static uint32_t dl_wr, dl_rd;
static uint32_t dl_feed(uint32_t total, int budget)
{
	for (int i = 0; i < budget; i++) {
		uint32_t room = SSTV_RING - (dl_wr - dl_rd), n = total - dl_wr < 59u ? total - dl_wr : 59u;
		n = n < room ? n : room;	// the ring's room: it fills exactly
		if (dl_wr >= total)
			break;
		// The ring full as far as the last reply knew: DATA without bytes asks how far it is read now
		uint8_t req[64] = { DL_SSTV_OP_DATA, (uint8_t)dl_wr, (uint8_t)(dl_wr >> 8), (uint8_t)(dl_wr >> 16),
				    (uint8_t)(dl_wr >> 24) };
		memcpy(&req[5], &dl_stream[dl_wr], n);
		uint32_t at = dl_wr;
		CHECK(dl(req, (uint16_t)(5u + n)) == 9 && dl_out[0] == DL_ST_OK);
		dl_wr = rd32(&dl_out[1]);
		dl_rd = rd32(&dl_out[5]);
		CHECK(dl_wr >= at + n || dl_wr >= dl_rd);	// taken, or the radio skipped on past it (the computer behind)
		if (n == 0 && SSTV_RING - (dl_wr - dl_rd) < 59u)
			break;	// still full: the next turn
	}
	return dl_wr;
}

static uint8_t dl_got[512][240];
static uint16_t dl_rows;
static void dl_on_row(void *ctx, uint16_t row, const uint8_t *gray, uint16_t w)
{
	(void)ctx;
	if (row < 512) {
		memcpy(dl_got[row], gray, w);
		dl_rows = row + 1u > dl_rows ? (uint16_t)(row + 1u) : dl_rows;
	}
}

// One mode sent by "the computer" a request every 12.5 ms (4.7 KB/s, as the cable carries them in turn) and heard
// by the radio's own decoder: the mean error from the picture's luminance, away from the bars' edges
static void dl_send(uint8_t mode)
{
	static sstv_dec_t dec;
	const char *name = sstv_modes[mode].name;
	uint8_t req[16] = { DL_SSTV_OP_BEGIN, mode, 5, 'Q', '1', 'T', 'S', 'T' };
	CHECK(dl(req, 8) == 14u + 4u * dl_out[12] && dl_out[0] == DL_ST_OK);
	uint8_t rep[64];
	memcpy(rep, dl_out, sizeof rep);
	uint32_t total = rd32(&rep[1]);
	CHECK(total == sstv_tx_stream_bytes(mode) && rd16(&rep[5]) == SSTV_RING && rd16(&rep[7]) == sstv_tx_lines(mode));
	CHECK(dl_build(rep, mode) == total);
	uint8_t st[1] = { DL_SSTV_OP_STATUS };
	CHECK(dl(st, 1) == 35 && (dl_out[2] & DL_SSTV_HOST) && dl_out[12] == SSTV_TX_WAITING && dl_out[14] == SSTV_FROM_HOST);
	uint8_t where[5] = { DL_SSTV_OP_DATA };
	CHECK(dl(where, 5) == 9 && rd32(&dl_out[1]) == 0 && rd32(&dl_out[5]) == 0);	// DATA without bytes: where it is
	dl_wr = dl_rd = 0;
	CHECK(dl_feed(total, 64) == SSTV_RING);	// the ring full
	uint8_t go[1] = { DL_SSTV_OP_GO };
	CHECK(dl(go, 1) == 1 && dl_out[0] == DL_ST_OK);
	sstv_dec_init(&dec, 240, dl_on_row, NULL);
	ptx_dec = &dec;
	dl_rows = 0;
	memset(dl_got, 0, sizeof dl_got);
	uint32_t ms = sstv_tx_ms(mode, 5) + 2000u;
	for (uint32_t t = 0; t < ms; t += RADIO_POLL_MS) {
		run(RADIO_POLL_MS);
		dl_feed(total, 2);
	}
	int16_t quiet[256] = { 0 };
	for (int i = 0; i < 32; i++)
		sstv_dec_feed(&dec, quiet, 256);	// the decoder finishes its last lines
	ptx_dec = NULL;
	sstv_rx_status_t s;
	sstv_rx_status(&s);
	CHECK(s.tx == SSTV_TX_SENT && s.tx_misses == 0 && s.tx_lines == sstv_tx_lines(mode));
	if (s.tx_misses != 0)
		printf("# %s: %u scans gray (the computer behind)\n", name, s.tx_misses);
	// The picture as the decoder saw it
	uint16_t rows = sstv_rows(mode, 240), lines = sstv_tx_lines(mode);
	double sum = 0;
	uint32_t n = 0;
	for (uint16_t r = 2; r + 2u < rows; r++) {
		uint32_t line = (uint32_t)r * lines / rows;
		for (uint32_t x = 0; x < 240; x++) {
			if ((x * 8u + 4u) % 240u < 16u || (x * 8u) % 240u > 224u)
				continue;	// near a bar's edge
			uint8_t c[3];
			dl_rgb(x * sstv_modes[mode].width / 240u, sstv_modes[mode].width, line, lines, c);
			int want = sstv_modes[mode].scans == 3 ?
				(int)(((c[1] * 150u + 128u) >> 8) + ((c[2] * 29u + 128u) >> 8) + ((c[0] * 77u + 128u) >> 8)) :
				(int)dl_value(SSTV_TXS_Y, c);
			sum += abs(want - (int)dl_got[r][x]);
			n++;
		}
	}
	double e = n != 0 ? sum / n : 255.0;
	printf("# %-10s through the cable: %u rows, mean error %.1f levels\n", name, dl_rows, e);
	CHECK(dl_rows + 1u >= rows && e < 4.0);
	// Gone: DATA has nothing to write to, STATUS says how it went
	uint8_t d[5] = { DL_SSTV_OP_DATA };
	CHECK(dl(d, 5) == 1 && dl_out[0] == DL_ST_UNAVAILABLE);
	CHECK(dl(st, 1) == 35 && !(dl_out[2] & DL_SSTV_HOST) && dl_out[12] == SSTV_TX_SENT && dl_out[13] == mode);
	run(100);
}

// --- The screen's frequency track forwarded (DL_SSTV_OP_TRACK, docs/spec/sstv.md 6.3), as a computer takes it ---

static uint8_t tk_buf[1024];
static double tk_phase;
// TRACK: the blocks (their numbers on from *seq), those with `flags` turned back into tones (dec, NULL: none) and their
// values kept (keep); returns the blocks, -1 unavailable
static int t_track(uint32_t *seq, uint8_t flags, sstv_dec_t *dec, uint8_t *keep, size_t *kept, size_t keep_max)
{
	uint8_t req[1] = { DL_SSTV_OP_TRACK };
	size_t n = debuglink_cmd_sstv(req, 1, tk_buf, sizeof tk_buf);
	if (n < 4 || tk_buf[0] != DL_ST_OK)
		return -1;
	int blocks = tk_buf[1];
	CHECK(n == 4u + (size_t)blocks * SSTV_TRK_BLOCK && blocks <= 7 && rd16(&tk_buf[2]) == 0);
	for (int i = 0; i < blocks; i++) {
		const uint8_t *b = &tk_buf[4 + i * SSTV_TRK_BLOCK];
		CHECK(*seq == 0xFFFFFFFFu || rd32(b) >= *seq);	// on from the last (a direction's turn drops a part block)
		*seq = rd32(b) + SSTV_TRK_VALUES;
		if ((b[4] & SSTV_TRK_SENT) != flags)
			continue;
		for (uint32_t k = 0; k < SSTV_TRK_VALUES; k++) {
			if (keep != NULL && *kept < keep_max)
				keep[(*kept)++] = b[8 + k];
			if (dec == NULL)
				continue;
			// The value as a tone again, two samples of 8 kHz each
			double hz = 900.0 + 6.25 * b[8 + k];
			int16_t two[2];
			for (int j = 0; j < 2; j++) {
				tk_phase += 2 * M_PI * hz / 8000.0;
				two[j] = (int16_t)(12000 * sin(tk_phase));
			}
			sstv_dec_feed(dec, two, 2);
		}
	}
	return blocks;
}

static uint8_t tk_heard[8000];

static void test_sstv_track(void)
{
	hal_afsk_t saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .rx_rate_hz = 8000, .rx_start = b_rx_start, .rx_read = sa_read, .rx_stop = b_rx_stop,
				  .tx_pcm_start = p_tx_pcm_start, .tx_busy = p_tx_busy, .tx_stop = p_tx_stop };
	memset(&brx, 0, sizeof(brx));
	memset(&sa, 0, sizeof(sa));
	memset(&ptx, 0, sizeof(ptx));
	reset();
	heap_allocs = heap_frees = 0;
	uint32_t seq = 0xFFFFFFFFu;
	CHECK(t_track(&seq, 0, NULL, NULL, NULL, 0) == -1);	// the screen closed
	CHECK(sstv_rx_open(240));
	run(50);
	int allocs = heap_allocs;
	CHECK(t_track(&seq, 0, NULL, NULL, NULL, 0) == 0);	// asked: the memory at the radio task's next poll
	run(RADIO_POLL_MS);
	CHECK(heap_allocs == allocs + 1);
	// Heard: 1900 Hz for a second, then 1200 Hz: 160 and 48 (900 Hz + 6.25 Hz a value)
	sa_tone(1900, 1000);
	sa_tone(1200, 1000);
	size_t kept = 0;
	for (int i = 0; i < 100; i++) {
		run(RADIO_POLL_MS);
		if (i % 4 == 3)
			(void)t_track(&seq, 0, NULL, tk_heard, &kept, sizeof tk_heard);	// every 100 ms
	}
	CHECK(kept >= 7500);
	int at1900 = 0, at1200 = 0;
	for (size_t i = 0; i < kept; i++) {
		at1900 += tk_heard[i] >= 159 && tk_heard[i] <= 161;
		at1200 += tk_heard[i] >= 47 && tk_heard[i] <= 49;
	}
	printf("# forwarded track: %zu values, %d at 1900 Hz, %d at 1200 Hz\n", kept, at1900, at1200);
	CHECK(at1900 > 3800 && at1200 > 3800);
	// Sent: a pattern going out comes too, marked sent; as tones again a decoder reads the picture from it
	static sstv_dec_t dec;
	sstv_dec_init(&dec, 240, dl_on_row, NULL);
	dl_rows = 0;
	memset(dl_got, 0, sizeof dl_got);
	CHECK(sstv_tx_pattern(SSTV_ROBOT36, SSTV_PAT_GRAY, "Q1TST", false));
	uint8_t mode_seen = SSTV_MODES;
	for (uint32_t t = 0; t < sstv_tx_ms(SSTV_ROBOT36, 5) + 2000u; t += 100) {
		run(100);
		(void)t_track(&seq, SSTV_TRK_SENT, &dec, NULL, NULL, 0);
		if (sstv_dec_state(&dec) == SSTV_PICTURE)
			mode_seen = sstv_dec_mode(&dec);
	}
	int16_t quiet[256] = { 0 };
	for (int i = 0; i < 32; i++)
		sstv_dec_feed(&dec, quiet, 256);
	sstv_rx_status_t st;
	sstv_rx_status(&st);
	CHECK(st.tx == SSTV_TX_SENT && mode_seen == SSTV_ROBOT36);
	// Its gray steps: the left of the picture dark, the right light, across the top half
	uint16_t rows = sstv_rows(SSTV_ROBOT36, 240);
	int good = 0;
	for (uint16_t r = 10; r < rows / 2; r++)
		good += dl_got[r][10] < 40 && dl_got[r][230] > 215;
	printf("# forwarded and decoded: %u rows, %d of %u with the steps\n", dl_rows, good, rows / 2 - 10);
	CHECK(dl_rows + 2u >= rows && good >= (int)(rows / 2 - 10) - 3);
	// A computer's picture needs the track's memory first: BEGIN is busy until the radio task gives it back
	uint8_t b[8] = { DL_SSTV_OP_BEGIN, SSTV_ROBOT36, 0 };
	CHECK(dl(b, 3) == 1 && dl_out[0] == DL_ST_BUSY);
	run(RADIO_POLL_MS);
	CHECK(heap_frees >= 1 && dl(b, 3) == 22 && dl_out[0] == DL_ST_OK);
	uint8_t cancel[1] = { DL_SSTV_OP_CANCEL };
	(void)dl(cancel, 1);
	run(200);
	// Asking again takes it again; not asking for SSTV_TRK_IDLE_MS gives it back
	CHECK(t_track(&seq, 0, NULL, NULL, NULL, 0) == 0);
	run(RADIO_POLL_MS);
	int frees = heap_frees;
	run(SSTV_TRK_IDLE_MS + 100);
	CHECK(heap_frees == frees + 1);
	sstv_rx_close();
	run(100);
	CHECK(heap_allocs == heap_frees);
	fake_afsk = saved;
}

static void test_sstv_dl(void)
{
	hal_afsk_t saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .rx_rate_hz = 8000, .rx_start = b_rx_start, .rx_read = sa_read, .rx_stop = b_rx_stop,
				  .tx_pcm_start = p_tx_pcm_start, .tx_busy = p_tx_busy, .tx_stop = p_tx_stop };
	memset(&brx, 0, sizeof(brx));
	memset(&sa, 0, sizeof(sa));
	memset(&ptx, 0, sizeof(ptx));
	reset();
	heap_allocs = heap_frees = 0;
	// The screen closed: STATUS says so, BEGIN is unavailable
	uint8_t st[1] = { DL_SSTV_OP_STATUS };
	CHECK(dl(st, 1) == 35 && dl_out[0] == DL_ST_OK && dl_out[1] == DL_SSTV_VERSION && dl_out[2] == 0);
	CHECK(rd16(&dl_out[33]) == SSTV_RING);
	uint8_t b[16] = { DL_SSTV_OP_BEGIN, SSTV_ROBOT36, 5, 'Q', '1', 'T', 'S', 'T' };
	CHECK(dl(b, 8) == 1 && dl_out[0] == DL_ST_UNAVAILABLE);
	CHECK(sstv_rx_open(240));
	run(50);
	CHECK(dl(st, 1) == 35 && dl_out[2] == DL_SSTV_OPEN && dl_out[12] == SSTV_TX_IDLE);
	// Arguments: no such mode, a callsign the FSK ID can't send or too long, a short request, no operation
	b[1] = SSTV_MODES;
	CHECK(dl(b, 8) == 1 && dl_out[0] == DL_ST_BAD_ARG);
	b[1] = SSTV_ROBOT36;
	b[4] = 'q';
	CHECK(dl(b, 8) == 1 && dl_out[0] == DL_ST_BAD_ARG);
	b[4] = '1';
	b[2] = 11;
	CHECK(dl(b, 16) == 1 && dl_out[0] == DL_ST_BAD_ARG);
	b[2] = 5;
	CHECK(dl(b, 7) == 1 && dl_out[0] == DL_ST_BAD_ARG);
	CHECK(dl(b, 0) == 1 && dl_out[0] == DL_ST_BAD_ARG);
	uint8_t bad[1] = { 9 };
	CHECK(dl(bad, 1) == 1 && dl_out[0] == DL_ST_BAD_ARG);
	bad[0] = DL_SSTV_OP_DATA;
	CHECK(dl(bad, 1) == 1 && dl_out[0] == DL_ST_BAD_ARG);	// no offset
	// No picture begun: DATA and GO unavailable; CANCEL always fine
	uint8_t d[8] = { DL_SSTV_OP_DATA, 0, 0, 0, 0, 1, 2, 3 }, go[1] = { DL_SSTV_OP_GO }, cancel[1] = { DL_SSTV_OP_CANCEL };
	CHECK(dl(d, 8) == 1 && dl_out[0] == DL_ST_UNAVAILABLE);
	CHECK(dl(go, 1) == 1 && dl_out[0] == DL_ST_UNAVAILABLE);
	CHECK(dl(cancel, 1) == 1 && dl_out[0] == DL_ST_OK);
	// BEGIN: the mode's scans in sending order (Robot 36: the luminance, then a color difference, a line a period)
	CHECK(dl(b, 8) == 22 && dl_out[0] == DL_ST_OK && rd32(&dl_out[1]) == sstv_tx_stream_bytes(SSTV_ROBOT36));
	CHECK(rd16(&dl_out[9]) == 240 && dl_out[11] == 1 && dl_out[12] == 2);
	CHECK(dl_out[15] == SSTV_TXS_Y && rd16(&dl_out[16]) == 320 && dl_out[19] == SSTV_TXS_C && rd16(&dl_out[20]) == 160);
	CHECK(dl(b, 8) == 1 && dl_out[0] == DL_ST_BUSY);	// one at a time
	// DATA: from where it is written; a gap is refused (written stays), an overlap takes the new part
	uint8_t p[64] = { DL_SSTV_OP_DATA };
	CHECK(dl(p, 64) == 9 && rd32(&dl_out[1]) == 59 && rd32(&dl_out[5]) == 0);
	p[1] = 200;
	CHECK(dl(p, 64) == 9 && rd32(&dl_out[1]) == 59);
	p[1] = 30;
	CHECK(dl(p, 64) == 9 && rd32(&dl_out[1]) == 89);
	// The ring full: no more taken; nothing goes out until GO
	for (int i = 0; i < 40; i++) {
		uint32_t wr = rd32(&dl_out[1]);
		p[1] = (uint8_t)wr;
		p[2] = (uint8_t)(wr >> 8);
		p[3] = 0;
		(void)dl(p, 64);
	}
	CHECK(rd32(&dl_out[1]) == SSTV_RING);
	run(1000);
	CHECK(!hw.keyed);
	// CANCEL: the picture goes, its ring back to the heap
	CHECK(dl(cancel, 1) == 1 && dl_out[0] == DL_ST_OK);
	run(100);
	CHECK(dl(st, 1) == 35 && dl_out[12] == SSTV_TX_STOPPED && !(dl_out[2] & DL_SSTV_HOST) && !hw.keyed);
	CHECK(heap_allocs == heap_frees + 1);	// the screen's block alone
	// Whole pictures, the cable's rate: a color difference a line, three colors, PD's two lines a period and its
	// narrower scans, Martin 2's narrower scans, Scottie's sync first, the fastest stream
	dl_send(SSTV_ROBOT36);
	dl_send(SSTV_MARTIN1);
	dl_send(SSTV_MARTIN2);
	dl_send(SSTV_SCOTTIE2);
	dl_send(SSTV_PD120);
	// The radio's own pattern going out: CANCEL from the cable stops it too
	CHECK(sstv_tx_pattern(SSTV_ROBOT36, SSTV_PAT_BARS, NULL, false));
	run(2000);
	CHECK(hw.keyed);
	CHECK(dl(cancel, 1) == 1 && dl_out[0] == DL_ST_OK);
	run(100);
	CHECK(!hw.keyed && dl(st, 1) == 35 && dl_out[12] == SSTV_TX_STOPPED);
	sstv_rx_close();
	run(100);
	CHECK(heap_allocs == heap_frees);
	fake_afsk = saved;
}
#endif

#if CONFIG_HOST_VOICE
// A computer's recording sent on the FM channel (docs/spec/host-voice.md, debuglink.md 3.34), as the Pi sends it: the
// SSTV block's PCM transmitter and heap stand in for the board's (this build has both)
#if !CONFIG_SSTV
#error "the recording's tests use the SSTV tests' PCM path and heap (build with CONFIG_SSTV)"
#endif
#include "hostvoice/host_voice.h"
#include "hostvoice/ima_adpcm.h"
#include "radio/morse.h"

static uint8_t vd_out[128];
static size_t vdl(const uint8_t *req, uint16_t len)
{
	return debuglink_cmd_voice(req, len, vd_out, sizeof vd_out);
}

// The stream: a tone at hz for ms, at 0.7 of full scale, as 6 kHz IMA ADPCM, low nibble first
static uint8_t vstream[90000];
static uint32_t vstream_len;
static void vtone(double hz, uint32_t ms)
{
	ima_adpcm_t e;
	ima_adpcm_init(&e);
	uint32_t n = ms * 6u;
	for (uint32_t i = 0; i < n; i++) {
		int16_t x = (int16_t)(0.7 * 32767.0 * sin(2.0 * M_PI * hz * i / 6000.0));
		uint8_t c = ima_adpcm_encode(&e, x);
		if (i % 2u == 0)
			vstream[i / 2u] = c;
		else
			vstream[i / 2u] |= (uint8_t)(c << 4);
	}
	vstream_len = (n + 1u) / 2u;
}

static uint8_t vstatus(void)
{
	uint8_t st[1] = { DL_VOICE_OP_STATUS };
	CHECK(vdl(st, 1) >= 43 && vd_out[0] == DL_ST_OK && vd_out[1] == DL_VOICE_VERSION);
	return vd_out[3];	// the state
}

static size_t vbegin(uint32_t bytes)
{
	uint8_t b[5] = { DL_VOICE_OP_BEGIN, (uint8_t)bytes, (uint8_t)(bytes >> 8), (uint8_t)(bytes >> 16), (uint8_t)(bytes >> 24) };
	return vdl(b, 5);
}

// DATA as the Pi sends it: 59 bytes at a time from where the radio has the stream to, as far as the ring has room
static uint32_t vfeed(uint32_t max)
{
	uint32_t sent = 0;
	while (sent < max) {
		uint8_t d[64] = { DL_VOICE_OP_DATA };
		uint8_t q[1] = { DL_VOICE_OP_STATUS };
		CHECK(vdl(q, 1) >= 43);
		uint32_t wr = rd32(&vd_out[8]), rd = rd32(&vd_out[12]), total = rd32(&vd_out[16]);
		uint32_t k = total - wr, room = HOST_VOICE_RING - (wr - rd);
		k = k < 59u ? k : 59u;
		k = k < max - sent ? k : max - sent;
		k = k < room ? k : room;
		if (k == 0)
			break;	// all of it there, or the ring full
		d[1] = (uint8_t)wr;
		d[2] = (uint8_t)(wr >> 8);
		d[3] = (uint8_t)(wr >> 16);
		d[4] = (uint8_t)(wr >> 24);
		memcpy(&d[5], &vstream[wr], k);
		if (vdl(d, (uint16_t)(5u + k)) != 9 || vd_out[0] != DL_ST_OK || rd32(&vd_out[1]) != wr + k)
			break;
		sent += k;
	}
	return sent;
}

// A tone's level in a stretch of samples at 8 kHz (Goertzel), as a fraction of full scale
static double vlevel(const int16_t *x, size_t n, double hz)
{
	double w = 2.0 * M_PI * hz / 8000.0, c = 2.0 * cos(w), s1 = 0, s2 = 0;
	for (size_t i = 0; i < n; i++) {
		double s0 = x[i] + c * s1 - s2;
		s2 = s1;
		s1 = s0;
	}
	double p = s1 * s1 + s2 * s2 - c * s1 * s2;
	return 2.0 * sqrt(p) / (double)n / 32768.0;
}

static hal_afsk_t voice_saved;
static void voice_setup(void)
{
	voice_saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .rx_rate_hz = 8000, .rx_start = b_rx_start, .rx_read = sa_read, .rx_stop = b_rx_stop,
				  .tx_pcm_start = p_tx_pcm_start, .tx_busy = p_tx_busy, .tx_stop = p_tx_stop };
	memset(&brx, 0, sizeof(brx));
	memset(&sa, 0, sizeof(sa));
	memset(&ptx, 0, sizeof(ptx));
	reset();
	heap_allocs = heap_frees = 0;
	run(50);
}

static void test_voice_dl(void)
{
	voice_setup();
	// Nothing begun yet: STATUS says the channel takes one, and there is no callsign
	CHECK(vstatus() == HOST_VOICE_IDLE);
	CHECK(vd_out[2] == 0 && rd16(&vd_out[28]) == HOST_VOICE_RING && rd16(&vd_out[30]) == HOST_VOICE_RATE);
	CHECK(rd16(&vd_out[32]) == HOST_VOICE_MAX_MS / 1000u && vd_out[34] == HOST_VOICE_WHY_NO_CALL);
	CHECK(rd32(&vd_out[36]) == CH_HZ && rd16(&vd_out[40]) == RADIO_TOT_DEFAULT_S && vd_out[42] == 0);
	// No callsign: refused (station identification)
	CHECK(vbegin(6000) == 3 && vd_out[0] == DL_ST_REFUSED && vd_out[1] == HOST_VOICE_WHY_NO_CALL);
	aprs_set_test_call("Q1TST");
	run(20);
	CHECK(vstatus() == HOST_VOICE_IDLE && vd_out[42] == 5 && memcmp(&vd_out[43], "Q1TST", 5) == 0);
	CHECK(vd_out[34] == HOST_VOICE_WHY_NONE);	// the channel takes one now
	// Arguments: none, longer than the most, a short request, no operation
	CHECK(vbegin(0) == 1 && vd_out[0] == DL_ST_BAD_ARG);
	CHECK(vbegin(HOST_VOICE_MAX_MS * 3u + 3u) == 1 && vd_out[0] == DL_ST_BAD_ARG);
	uint8_t shrt[3] = { DL_VOICE_OP_BEGIN, 1, 0 };
	CHECK(vdl(shrt, 3) == 1 && vd_out[0] == DL_ST_BAD_ARG);
	uint8_t none[1] = { 9 };
	CHECK(vdl(none, 1) == 1 && vd_out[0] == DL_ST_BAD_ARG);
	CHECK(vdl(none, 0) == 1 && vd_out[0] == DL_ST_BAD_ARG);
	// Nothing begun: DATA and GO unavailable, CANCEL fine
	uint8_t d[8] = { DL_VOICE_OP_DATA, 0, 0, 0, 0, 1, 2, 3 }, go[1] = { DL_VOICE_OP_GO }, cancel[1] = { DL_VOICE_OP_CANCEL };
	CHECK(vdl(d, 8) == 1 && vd_out[0] == DL_ST_UNAVAILABLE);
	CHECK(vdl(go, 1) == 1 && vd_out[0] == DL_ST_UNAVAILABLE);
	CHECK(vdl(cancel, 1) == 1 && vd_out[0] == DL_ST_OK);
	// BEGIN: the ring from the heap, the recording's length and its time on the air (key-up, the gap, the ID)
	CHECK(vbegin(6000) == 13 && vd_out[0] == DL_ST_OK && heap_allocs == 1);
	CHECK(rd16(&vd_out[1]) == HOST_VOICE_RING && rd16(&vd_out[3]) == HOST_VOICE_RATE && rd32(&vd_out[5]) == 2000);
	uint32_t id_ms = HOST_VOICE_ID_GAP_MS + (morse_units("Q1TST", 5) + 3u) * 60u;
	CHECK(rd32(&vd_out[9]) == 150u + 2000u + id_ms);
	CHECK(vbegin(6000) == 1 && vd_out[0] == DL_ST_BUSY);	// one at a time
	CHECK(vstatus() == HOST_VOICE_WAITING && (vd_out[2] & DL_VOICE_BEGUN) && rd16(&vd_out[6]) == 1);
	// DATA: in order only, no further than the ring holds
	vtone(1000, 2000);
	d[1] = 10;
	CHECK(vdl(d, 8) == 9 && rd32(&vd_out[1]) == 0);	// a gap: refused, written stays 0
	CHECK(vfeed(100000) == HOST_VOICE_RING);
	CHECK(vstatus() == HOST_VOICE_WAITING && rd32(&vd_out[8]) == HOST_VOICE_RING && rd32(&vd_out[16]) == 6000);
	run(500);
	CHECK(!hw.keyed);	// no go yet
	// CANCEL before it went out: stopped, the ring back to the heap
	CHECK(vdl(cancel, 1) == 1 && vd_out[0] == DL_ST_OK);
	run(50);
	CHECK(vstatus() == HOST_VOICE_STOPPED && vd_out[4] == HOST_VOICE_WHY_CANCEL && !hw.keyed);
	CHECK(heap_frees == 1 && vd_out[2] == 0);
	CHECK(vdl(go, 1) == 1 && vd_out[0] == DL_ST_UNAVAILABLE);
	// A computer that stops writing before GO has gone after HOST_VOICE_IDLE_MS
	CHECK(vbegin(6000) == 13);
	CHECK(vfeed(500) == 500);
	run(HOST_VOICE_IDLE_MS - 500u);
	CHECK(vstatus() == HOST_VOICE_WAITING);
	run(1000);
	CHECK(vstatus() == HOST_VOICE_STOPPED && vd_out[4] == HOST_VOICE_WHY_GONE && heap_frees == 2);
	// The channel decides: receive only, out of the amateur bands, longer than its time-out
	chan.rx_only = true;
	req(RREQ_ZONE_POS, 0);
	run(100);
	CHECK(vstatus() == HOST_VOICE_STOPPED && vd_out[34] == HOST_VOICE_WHY_TX_DENIED && vd_out[35] == TXDENY_RX_ONLY);
	CHECK(vbegin(6000) == 3 && vd_out[0] == DL_ST_REFUSED && vd_out[1] == HOST_VOICE_WHY_TX_DENIED &&
	      vd_out[2] == TXDENY_RX_ONLY);
	chan.rx_only = false;
	chan.rx_hz = chan.tx_hz = 156800000u;	// marine channel 16
	req(RREQ_ZONE_POS, 0);
	run(100);
	CHECK(vbegin(6000) == 3 && vd_out[0] == DL_ST_REFUSED && vd_out[1] == HOST_VOICE_WHY_NOT_AMATEUR);
	chan.rx_hz = chan.tx_hz = CH_HZ;
	chan.tot_s = 6;	// the channel's own time-out
	req(RREQ_ZONE_POS, 0);
	run(100);
	CHECK(vstatus() == HOST_VOICE_STOPPED && vd_out[34] == HOST_VOICE_WHY_NONE && rd16(&vd_out[40]) == 6);
	CHECK(vbegin(15000) == 3 && vd_out[0] == DL_ST_REFUSED && vd_out[1] == HOST_VOICE_WHY_TIMEOUT);	// 5 s and the ID
	CHECK(vbegin(3000) == 13);	// 1 s and the ID's 3.9 s fit
	CHECK(vdl(cancel, 1) == 1);
	run(50);
	chan.tot_s = 0;
	req(RREQ_ZONE_POS, 0);
	run(100);
	CHECK(heap_allocs == heap_frees && !hw.keyed);
	fake_afsk = voice_saved;
}

static int16_t vcap[200000];	// 25 s at 8 kHz

static void test_voice_send(void)
{
	voice_setup();
	aprs_set_test_call("Q1TST");
	chan.tx_tone = (subtone_t){ TONE_CTCSS, 1000 };
	req(RREQ_ZONE_POS, 0);
	run(100);
	// Two seconds of a 1 kHz tone: loaded, GO, then keyed on the channel with its tone and APRS's level
	vtone(1000, 2000);
	CHECK(vbegin(vstream_len) == 13);
	CHECK(vfeed(100000) == HOST_VOICE_RING);
	uint8_t go[1] = { DL_VOICE_OP_GO };
	CHECK(vdl(go, 1) == 1 && vd_out[0] == DL_ST_OK);
	ptx_cap = vcap;
	ptx_cap_n = 0;
	ptx_cap_max = sizeof vcap / sizeof vcap[0];
	run(50);
	CHECK(hw.keyed && hw.tx_hz == CH_HZ && sm.view.state == RS_TX && sm.view.pcm_tx && ptx.starts == 0);
	CHECK(hw.tx_sub.type == TONE_CTCSS && hw.tx_sub.value == 1000);
	run(200);
	CHECK(ptx.starts == 1 && ptx.level == APRS_LEVEL_DEFAULT && vstatus() == HOST_VOICE_SENDING);
	CHECK(vd_out[2] & DL_VOICE_ON_AIR);
	// The Pi keeps up: 3000 bytes a second, fed every 20 ms
	int guard = 0;
	while (vstatus() == HOST_VOICE_SENDING && guard++ < 400) {
		vfeed(100);
		run(20);
	}
	CHECK(vstatus() == HOST_VOICE_ID && rd32(&vd_out[20]) >= 1990 && rd32(&vd_out[24]) == 0);
	for (guard = 0; hw.keyed && guard < 100; guard++)
		run(100);
	CHECK(vstatus() == HOST_VOICE_SENT && vd_out[4] == HOST_VOICE_WHY_NONE && !hw.keyed && !sm.view.pcm_tx);
	CHECK(sm.view.state == RS_IDLE && ptx.stops == 1 && heap_allocs == 1 && heap_frees == 1);
	ptx_cap = NULL;
	// What went out: the tone at its level (the fake board's amplitude 16000, the stream's 0.7) for 2 s, then silence,
	// then our callsign at 800 Hz, half the level, a dot 480 samples
	CHECK(ptx_cap_n > 16000u);
	double lv = vlevel(&vcap[800], 8000, 1000.0);
	CHECK(lv > 0.7 * 16000.0 / 32768.0 * 0.94 && lv < 0.7 * 16000.0 / 32768.0 * 1.04);
	CHECK(vlevel(&vcap[800], 8000, 800.0) < lv / 100.0 && vlevel(&vcap[800], 8000, 3000.0) < lv / 30.0);	// clean
	uint32_t units = morse_units("Q1TST", 5);
	size_t id_at = 16000u + HOST_VOICE_ID_GAP_MS * 8u;
	CHECK(ptx_cap_n >= id_at + (units + 3u) * 480u - 16u && ptx_cap_n <= id_at + (units + 3u) * 480u + 400u);
	// Its elements: Q --.- 1 .---- T - S ... T -, 14 in all, key-down stretches 1 or 3 dots long (5 ms blocks whose peak
	// is over a quarter of the ID's)
	int elements = 0, dots = 0;
	bool down = false;
	size_t from = 0;
	for (size_t at = id_at; at + 40u <= ptx_cap_n; at += 40u) {
		int peak = 0;
		for (size_t k = 0; k < 40u; k++)
			peak = abs(vcap[at + k]) > peak ? abs(vcap[at + k]) : peak;
		bool on = peak > 2000;
		if (on && !down) {
			from = at;
		} else if (!on && down) {
			elements++;
			dots += (int)((at - from + 240u) / 480u);
		}
		down = on;
	}
	CHECK(!down && elements == 14 && dots == 10 + 13 + 3 + 3 + 3);	// Q 3+3+1+3, 1 1+3+3+3+3, T 3, S 1+1+1, T 3
	CHECK(vlevel(&vcap[id_at], (units + 3u) * 480u, 800.0) > 0.05);
	CHECK(vlevel(&vcap[16000u + 400u], 3000, 800.0) < 0.002 && vlevel(&vcap[16000u + 400u], 3000, 1000.0) < 0.002);
	chan.tx_tone = (subtone_t){ TONE_NONE, 0 };
	fake_afsk = voice_saved;
}

static void test_voice_stops(void)
{
	voice_setup();
	aprs_set_test_call("Q1TST");
	run(20);
	uint8_t go[1] = { DL_VOICE_OP_GO }, cancel[1] = { DL_VOICE_OP_CANCEL };
	// PTT on the radio stops it: the user talks instead
	vtone(500, 5000);
	CHECK(vbegin(vstream_len) == 13 && vfeed(100000) == HOST_VOICE_RING && vdl(go, 1) == 1);
	run(500);
	CHECK(hw.keyed && vstatus() == HOST_VOICE_SENDING);
	int offs = hw.tx_off_calls;
	req(RREQ_PTT, 1);
	run(50);
	CHECK(vstatus() == HOST_VOICE_STOPPED && vd_out[4] == HOST_VOICE_WHY_PTT && hw.tx_off_calls > offs);
	req(RREQ_PTT, 0);
	run(500);
	CHECK(!hw.keyed && heap_frees == 1);
	// The computer stops feeding: silence held, then stopped HOST_VOICE_STARVED_MS on
	CHECK(vbegin(vstream_len) == 13 && vfeed(100000) == HOST_VOICE_RING && vdl(go, 1) == 1);
	run(1000);
	CHECK(hw.keyed && vstatus() == HOST_VOICE_SENDING);
	run(HOST_VOICE_STARVED_MS);
	CHECK(vstatus() == HOST_VOICE_STOPPED && vd_out[4] == HOST_VOICE_WHY_STARVED && !hw.keyed);
	CHECK(rd32(&vd_out[24]) >= HOST_VOICE_STARVED_MS - 50u && heap_frees == 2);
	// CANCEL on the air stops it
	CHECK(vbegin(vstream_len) == 13 && vfeed(100000) == HOST_VOICE_RING && vdl(go, 1) == 1);
	run(600);
	CHECK(hw.keyed);
	CHECK(vdl(cancel, 1) == 1);
	run(50);
	CHECK(vstatus() == HOST_VOICE_STOPPED && vd_out[4] == HOST_VOICE_WHY_CANCEL && !hw.keyed && heap_frees == 3);
	// One at a time with SSTV: a pattern going out first, the recording after it
	CHECK(sstv_rx_open(240));
	run(50);
	CHECK(sstv_tx_pattern(SSTV_ROBOT36, SSTV_PAT_BARS, NULL, false));
	run(500);
	CHECK(hw.keyed && ptx.starts == 4);
	vtone(700, 1000);
	CHECK(vbegin(vstream_len) == 13 && vfeed(100000) == HOST_VOICE_RING && vdl(go, 1) == 1);
	run(5000);
	CHECK(vstatus() == HOST_VOICE_WAITING && ptx.starts == 4);	// waits: the channel is SSTV's
	sstv_tx_cancel();
	run(400);
	CHECK(ptx.starts == 5 && vstatus() == HOST_VOICE_SENDING);
	for (int g = 0; hw.keyed && g < 100; g++) {
		vfeed(200);
		run(100);
	}
	CHECK(vstatus() == HOST_VOICE_SENT);
	sstv_rx_close();
	run(100);
	CHECK(heap_allocs == heap_frees);
	fake_afsk = voice_saved;
}
#endif

#if CONFIG_PACKET
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#include "usbaudio/audio_mux.h"

// ---- Packet mode (docs/spec/packet.md) and the messages list with ours in it ----

// A frame with a TNC2 line's addresses and this control byte: an I or UI frame (info) takes the PID and the line's
// text, an S or U frame (RR, SABM ...) neither
static size_t pkt_frame(const char *tnc2, uint8_t control, bool info, uint8_t *out)
{
	ax25_frame_t f;
	CHECK(ax25_from_tnc2(tnc2, strlen(tnc2), &f));
	f.dst.h = true;
	f.control = control;
	f.pid = AX25_PID_NONE;
	if (!info) {
		f.info_len = 0;
	}
	size_t n = ax25_encode(&f, out, AX25_FRAME_MAX);
	return info ? n : n - 1u;
}

// The frame as a station on the channel sends it: tones in the FM receive audio, a TX delay of flags first
static void pkt_hear(const uint8_t *frame, size_t n)
{
	static uint8_t tones[512];
	static int16_t audio[40000];
	hdlc_enc_t e;
	hdlc_enc_init(&e, tones, sizeof(tones));
	CHECK(hdlc_enc_flags(&e, 30) && hdlc_enc_frame(&e, frame, n) && hdlc_enc_flags(&e, 3));
	afsk_mod_t m;
	afsk_mod_init(&m, 8000);
	memset(audio, 0, sizeof(audio));
	size_t k = afsk_mod(&m, tones, e.nbits, 8000, audio + 800, sizeof(audio) / sizeof(audio[0]) - 1600);
	CHECK(k > 0);
	for (size_t i = 0; i + AUDIO_BLOCK_SAMPLES <= k + 1600; i += AUDIO_BLOCK_SAMPLES) {
		feed(audio + i);
	}
}

static aprs_pkt_status_t pkt_status(void)
{
	aprs_pkt_status_t st;
	aprs_pkt_poll(APRS_PKT_ASK_ON, &st, now);	// as the computer asks: it stays on
	return st;
}

// The radio started again on the channel the test set, our callsign Q1TST-7, packet mode on
static void pkt_restart(void)
{
	settings_init();
	radio_sm_init(&sm, now);
	aprs_set_test_call("Q1TST");
	(void)pkt_status();
	run(100);
}

// The FM receive audio on the stream, then the radio as reset() leaves it, in packet mode
static void pkt_setup(void)
{
	fake_tap.caps = AUDIO_TAP_FM_RX;
	memset(&pcm, 0, sizeof(pcm));
	audio_mux_reset();	// an earlier test's stream may still count as running
	reset();
	aprs_set_test_call("Q1TST");
	(void)pkt_status();
	run(100);
}

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

// On while asked within APRS_PKT_KEEP_MS; ended on request or by KISS; the channel it listens on and sends on
static void test_pkt_mode(void)
{
	fake_tap.caps = AUDIO_TAP_FM_RX;
	memset(&pcm, 0, sizeof(pcm));
	audio_mux_reset();
	reset();
	aprs_set_test_call("Q1TST");
	run(200);
	CHECK(!aprs_rx_listening() && pcm.starts == 0 && !aprs_pkt_active());	// 146.52 MHz isn't APRS's: not without
	aprs_pkt_status_t st;
	aprs_pkt_poll(APRS_PKT_ASK_ON, &st, now);
	CHECK(st.on && !st.kiss && strcmp(st.call, "Q1TST-7") == 0 && st.tokens == APRS_PKT_BURST && st.ring == 0);
	run(100);
	CHECK(aprs_rx_listening() && pcm.starts == 1 && aprs_pkt_active());
	st = pkt_status();
	CHECK(st.rx && st.rx_hz == CH_HZ && st.tx_hz == CH_HZ && !st.narrow && !st.sending && st.queued == 0);
	// The computer stops asking: off after APRS_PKT_KEEP_MS, and the receive path with it
	run(APRS_PKT_KEEP_MS - 1000u);
	CHECK(aprs_pkt_active());
	run(1100);
	CHECK(!aprs_pkt_active() && !aprs_rx_listening() && pcm.stops == 1);
	// Ended on request
	(void)pkt_status();
	run(100);
	CHECK(aprs_rx_listening());
	aprs_pkt_poll(APRS_PKT_ASK_OFF, &st, now);
	CHECK(!st.on && !aprs_pkt_active());
	run(100);
	CHECK(!aprs_rx_listening());
	// KISS holds the host port: turned on, it ends packet mode, which can't start again while it is on
	(void)pkt_status();
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.kiss = true;
	aprs_set_cfg(&c, now);
	run(50);
	CHECK(!aprs_pkt_active());
	aprs_pkt_poll(APRS_PKT_ASK_ON, &st, now);
	CHECK(!st.on && st.kiss && !aprs_pkt_active());
	c.kiss = false;
	aprs_set_cfg(&c, now);
	// A repeater's channel (its input elsewhere): heard on, never sent on
	chan.tx_hz = CH_HZ + 600000u;
	pkt_restart();
	st = pkt_status();
	CHECK(st.on && st.rx && st.rx_hz == CH_HZ && st.tx_hz == 0);
	// Receive only: the same
	chan.tx_hz = CH_HZ;
	chan.rx_only = true;
	pkt_restart();
	st = pkt_status();
	CHECK(st.rx && st.tx_hz == 0);
	chan.rx_only = false;
	// The marine band: heard on, not an amateur band to send in
	chan.rx_hz = chan.tx_hz = 156800000u;
	pkt_restart();
	st = pkt_status();
	CHECK(st.rx && st.rx_hz == 156800000u && st.tx_hz == 0);
	// 12.5 kHz
	chan.rx_hz = chan.tx_hz = CH_HZ;
	chan.bw = RADIO_BW_12K5;
	pkt_restart();
	st = pkt_status();
	CHECK(st.rx && st.tx_hz == CH_HZ && st.narrow);
	fake_tap.caps = 0;
}

// Every frame heard on the channel to the computer, whole and oldest first: connected mode's (I, S, U) too. Off the
// APRS frequency none of them goes through APRS; on it, both. Nothing on the host port unasked
static void test_pkt_rx(void)
{
	pkt_setup();
	static uint8_t f[AX25_FRAME_MAX], g[AX25_FRAME_MAX], out[1024];
	uint8_t count;
	size_t n1 = pkt_frame("Q1BBS-1>Q1TST-7:[BBS] Welcome, 3 messages", 0x10, true, f);	// I, N(S) 0, P
	size_t n2 = pkt_frame("Q1BBS-1>Q1TST-7:", 0x73, false, g);				// UA, F
	pkt_hear(f, n1);
	pkt_hear(g, n2);
	run(100);
	aprs_pkt_status_t st = pkt_status();
	CHECK(st.rx_frames == 2 && st.ring == 6u + n1 + n2 && st.lost == 0);
	size_t k = aprs_pkt_read(out, sizeof(out), &count);
	CHECK(count == 2 && k == 4u + n1 + n2);
	CHECK(out[0] == n1 && out[1] == 0 && memcmp(out + 2, f, n1) == 0);
	CHECK(out[2u + n1] == n2 && out[3u + n1] == 0 && memcmp(out + 4u + n1, g, n2) == 0);
	CHECK(aprs_pkt_read(out, sizeof(out), &count) == 0 && count == 0);
	// The computer's alone off the APRS frequency: no station heard, nothing sent back
	CHECK(aprs_station_count() == 0 && hw.starts == 0);
	// Never out on the host port by itself, whatever waits
	pkt_hear(f, n1);
	run(100);
	CHECK(aprs_host_output(out, sizeof(out)) == 0 && aprs_host_frame_take(out, sizeof(out)) == 0);
	// A read takes whole frames, as many as fit; the rest wait
	pkt_hear(g, n2);
	run(100);
	k = aprs_pkt_read(out, 2u + n1, &count);
	CHECK(count == 1 && k == 2u + n1 && memcmp(out + 2, f, n1) == 0);
	CHECK(aprs_pkt_read(out, 1u + n2, &count) == 0 && count == 0);
	k = aprs_pkt_read(out, sizeof(out), &count);
	CHECK(count == 1 && k == 2u + n2 && memcmp(out + 2, g, n2) == 0);
	// An address field that isn't one (a lower case letter): not passed on
	memcpy(g, f, n1);
	g[0] = (uint8_t)('q' << 1);
	pkt_hear(g, n1);
	run(100);
	CHECK(pkt_status().rx_frames == 4 && aprs_pkt_read(out, sizeof(out), &count) == 0);
	// The computer behind: no room left in the ring, the next frame lost and counted
	char line[240];
	memset(line, 'x', sizeof(line));
	memcpy(line, "Q1BBS-1>Q1TST-7:", 16);
	line[16 + 180] = '\0';
	n1 = pkt_frame(line, 0x12, true, f);
	for (int i = 0; i < 3; i++) {
		pkt_hear(f, n1);
	}
	run(100);
	st = pkt_status();
	CHECK(st.lost == 1 && st.ring == 2u * (3u + n1));
	// Packet mode ends: what waits goes with it
	aprs_pkt_poll(APRS_PKT_ASK_OFF, &st, now);
	(void)pkt_status();
	CHECK(aprs_pkt_read(out, sizeof(out), &count) == 0 && pkt_status().ring == 0);
	// On the APRS frequency the frames are APRS's too: the station list, and the computer's copy
	chan.rx_hz = chan.tx_hz = APRS_HZ;
	pkt_restart();
	n1 = pkt_frame("Q1ABC-9>APRS,WIDE2-1:!4903.50N/07201.75W-Heard on air", AX25_CONTROL_UI, true, f);
	pkt_hear(f, n1);
	run(100);
	CHECK(aprs_station_count() == 1);
	CHECK(aprs_pkt_read(out, sizeof(out), &count) == 2u + n1 && count == 1 && memcmp(out + 2, f, n1) == 0);
	fake_tap.caps = 0;
}

// The computer's frames: on the channel itself with our callsign, a kind to a transmission, the rate, the queue,
// what drops them (the channel left, stale, a transmitter that won't key) and what refuses them
static void test_pkt_tx(void)
{
	pkt_setup();
	zone.count = 2;		// a second channel to go to (read when the radio starts)
	zone.channels[1] = 2;
	pkt_restart();
	static uint8_t f[AX25_FRAME_MAX];
	size_t n = pkt_frame("Q1TST-7>Q1BBS-1:L", 0x10, true, f);
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_QUEUED);
	CHECK(pkt_status().queued == 1);
	CHECK(wait_start(1, 5000));
	CHECK(hw.tx_hz == CH_HZ && nframes == 1 && strcmp(frames[0], "Q1TST-7>Q1BBS-1:L") == 0);
	CHECK(sm.view.aprs_tx && sm.view.pkt_tx);
	wait_idle();
	CHECK(!sm.view.pkt_tx && !sm.view.aprs_tx && hw.rx_hz == CH_HZ);
	aprs_pkt_status_t st = pkt_status();
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(st.tx_frames == 1 && st.queued == 0 && v.rf_sent == 0 && v.txq_dropped == 0);
	// An S frame (RR: no PID), from another SSID of ours
	n = pkt_frame("Q1TST-1>Q1BBS-1:", 0x31, false, f);
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_QUEUED);
	CHECK(wait_start(2, 5000) && hw.tx_hz == CH_HZ && hw.nbits > 8u * (n + 2u));
	wait_idle();
	// Refused: another station's, not a frame, too long, packet mode off, no callsign of ours
	n = pkt_frame("Q1XYZ>Q1BBS-1:L", 0x10, true, f);
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_NOT_OURS);
	CHECK(aprs_pkt_send((const uint8_t *)"junk", 4, now) == APRS_PKT_BAD);
	static uint8_t big[AX25_FRAME_MAX + 1];
	n = pkt_frame("Q1TST-7>Q1BBS-1:L", 0x10, true, f);
	memcpy(big, f, n);
	CHECK(aprs_pkt_send(big, sizeof(big), now) == APRS_PKT_BAD);
	aprs_pkt_poll(APRS_PKT_ASK_OFF, &st, now);
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_OFF);
	(void)pkt_status();
	aprs_set_test_call("");
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_NO_CALL);
	aprs_set_test_call("Q1TST");
	// The queue holds two: a third waits for room (the computer tries again)
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_QUEUED && aprs_pkt_send(f, n, now) == APRS_PKT_QUEUED);
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_FULL);
	int frames_before = nframes;
	CHECK(wait_start(3, 5000) && nframes == frames_before + 2);	// both in one transmission
	wait_idle();
	// The rate: APRS_PKT_BURST at once, then one every APRS_PKT_REFILL_MS
	aprs_s.pkt_tokens = 0;
	aprs_s.pkt_refill_ms = now;
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_FULL);
	run(APRS_PKT_REFILL_MS);
	CHECK(pkt_status().tokens == 1 && aprs_pkt_send(f, n, now) == APRS_PKT_QUEUED);
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_FULL);
	CHECK(wait_start(4, 5000));
	wait_idle();
	// A transmitter that won't key: the frames go at once (its protocol sends again), the next one isn't held back
	run(20u * APRS_PKT_REFILL_MS);
	uint32_t failed = pkt_status().tx_failed;
	hw.tx_fail = true;
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_QUEUED);
	run(2000);
	st = pkt_status();
	CHECK(st.tx_failed == failed + 1 && st.queued == 0);
	hw.tx_fail = false;
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_QUEUED);
	CHECK(wait_start(5, 3000));
	wait_idle();
	// A channel busy for long: the frame waits, then goes once stale; nothing keyed over the signal
	hw.noise_on_ch = 30;
	run(200);
	CHECK(sm.view.state == RS_RX);
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_QUEUED);
	run(10000);
	CHECK(pkt_status().queued == 1 && hw.starts == 5);
	run(6000);
	st = pkt_status();
	CHECK(st.queued == 0 && st.tx_failed == failed + 2 && hw.starts == 5);
	// The radio goes to another channel with ours queued: they go, never sent elsewhere
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_QUEUED);
	req(RREQ_CH_STEP, 1);
	run(200);
	st = pkt_status();
	CHECK(st.queued == 0 && st.tx_failed == failed + 3 && st.tx_hz == CH2_HZ);
	hw.noise_on_ch = 0;
	run(1000);
	CHECK(hw.starts == 5);
	// A beacon queued with ours: two transmissions, each on its own frequency
	configure(0, false);
	n = pkt_frame("Q1TST-7>Q1BBS-1:B", 0x10, true, f);
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_QUEUED);
	CHECK(aprs_send_now());
	frames_before = nframes;
	CHECK(wait_start(6, 5000) && hw.tx_hz == CH2_HZ && nframes == frames_before + 1);
	CHECK(strcmp(frames[nframes - 1], "Q1TST-7>Q1BBS-1:B") == 0);
	wait_idle();
	CHECK(wait_start(7, 5000) && hw.tx_hz == APRS_HZ && nframes == frames_before + 2);
	CHECK(strncmp(frames[nframes - 1], "Q1TST-7>APRDF", 13) == 0);
	wait_idle();
	CHECK(hw.rx_hz == CH2_HZ);
	// A repeater's channel: refused
	req(RREQ_CH_STEP, -1);
	chan.tx_hz = CH_HZ + 600000u;
	pkt_restart();
	CHECK(aprs_pkt_send(f, n, now) == APRS_PKT_CHANNEL);
	fake_tap.caps = 0;
}

// Ours in the messages list (CONFIG_PACKET), with how each went: waiting, delivered, refused, sent with no ack
// asked, not delivered (tries run out, or another took its place). A heard message stays one, whatever ours share
static void test_pkt_messages(void)
{
	reset();
	aprs_set_test_call("Q1TST");
	configure(0, false);
	uint32_t s0 = aprs_msg_serial();
	CHECK(aprs_send_message("Q1ABC-9", "Hello"));
	aprs_msg_t m;
	CHECK(aprs_msg_count() == 1 && aprs_msg_peek(0, &m) && m.state == APRS_MS_SENDING && m.read &&
	      strcmp(m.from, "Q1ABC-9") == 0 && strcmp(m.text, "Hello") == 0 && m.msgno[0] != '\0');
	CHECK(aprs_msg_serial() != s0);
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.unread == 0 && v.msg_serial == 0);	// ours: no new-message banner
	CHECK(wait_start(1, 5000));
	wait_idle();
	CHECK(aprs_msg_peek(0, &m) && m.state == APRS_MS_SENDING);
	// Its ack: delivered
	char line[96];
	snprintf(line, sizeof(line), "Q1ABC-9>APRS::Q1TST-7  :ack%s", m.msgno);
	uint32_t s1 = aprs_msg_serial();
	rx_line(line);
	CHECK(aprs_msg_peek(0, &m) && m.state == APRS_MS_DELIVERED && aprs_msg_serial() != s1);
	run(200u * 1000u);
	CHECK(hw.starts == 1 && aprs_msg_peek(0, &m) && m.state == APRS_MS_DELIVERED);
	// No ack after its tries: not delivered
	CHECK(aprs_send_message("Q1ABC-9", "Anyone?"));
	run(220u * 1000u);
	CHECK(hw.starts == 4 && aprs_msg_count() == 2 && aprs_msg_peek(0, &m) && strcmp(m.text, "Anyone?") == 0 &&
	      m.state == APRS_MS_FAILED);
	// Refused by the station
	CHECK(aprs_send_message("Q1ABC-9", "Hi"));
	CHECK(wait_start(5, 5000));
	wait_idle();
	CHECK(aprs_msg_peek(0, &m));
	snprintf(line, sizeof(line), "Q1ABC-9>APRS::Q1TST-7  :rej%s", m.msgno);
	rx_line(line);
	CHECK(aprs_msg_peek(0, &m) && m.state == APRS_MS_REJECTED);
	// No ack asked for: sent with its one try
	CHECK(aprs_send_message_opts("Q1ABC-9", "FYI", 0));
	CHECK(aprs_msg_peek(0, &m) && m.state == APRS_MS_SENDING && m.msgno[0] == '\0');
	CHECK(wait_start(6, 5000));
	wait_idle();
	CHECK(aprs_msg_peek(0, &m) && m.state == APRS_MS_SENT);
	// Another in its place: the first gets no more tries
	CHECK(aprs_send_message("Q1ABC-9", "One"));
	CHECK(aprs_send_message("K1XYZ", "Two"));
	CHECK(aprs_msg_peek(0, &m) && strcmp(m.text, "Two") == 0 && m.state == APRS_MS_SENDING);
	CHECK(aprs_msg_peek(1, &m) && strcmp(m.text, "One") == 0 && m.state == APRS_MS_FAILED);
	// A message heard with the number one of ours to the same station has: kept as heard, unread, the banner's
	aprs_msg_t ours;
	CHECK(aprs_send_message("Q1ABC-9", "Three") && aprs_msg_peek(0, &ours));
	snprintf(line, sizeof(line), "Q1ABC-9>APRS::Q1TST-7  :Hi back{%s", ours.msgno);
	rx_line(line);
	CHECK(aprs_msg_peek(0, &m) && m.state == APRS_MS_IN && !m.read && strcmp(m.text, "Hi back") == 0);
	aprs_get_view(&v);
	CHECK(v.unread == 1 && v.msg_serial == 1 && inbox_count() == 1);
	// Read and deleted: the list's serial moves
	s1 = aprs_msg_serial();
	CHECK(aprs_msg(0, &m) && aprs_msg_serial() != s1);
	s1 = aprs_msg_serial();
	uint8_t was = aprs_msg_count();
	CHECK(aprs_msg_delete(0) && aprs_msg_count() == was - 1u && aprs_msg_serial() != s1);
	// APRS_MESSAGES at most: the oldest goes
	for (int i = 0; i < APRS_MESSAGES + 2; i++) {
		char text[16];
		snprintf(text, sizeof(text), "N%d", i);
		CHECK(aprs_send_message_opts("Q1ABC-9", text, 0));
	}
	CHECK(aprs_msg_count() == APRS_MESSAGES && aprs_msg_peek(0, &m) && strcmp(m.text, "N9") == 0);
	CHECK(aprs_msg_peek(APRS_MESSAGES - 1u, &m) && strcmp(m.text, "N2") == 0);
}

// DL_CMD_PKT (docs/spec/debuglink.md 3.33) as a computer on the cable uses it
static void test_pkt_dl(void)
{
	pkt_setup();
	static uint8_t out[1024], f[AX25_FRAME_MAX];
	uint8_t req[64];
	// POLL: on, the channel, the counts, our callsign
	req[0] = DL_PKT_OP_POLL;
	req[1] = 1;
	size_t k = debuglink_cmd_pkt(req, 2, out, sizeof(out));
	CHECK(k == 36u + 7u && out[0] == DL_ST_OK && out[1] == DL_PKT_VERSION);
	CHECK((out[2] & (DL_PKT_ON | DL_PKT_RX | DL_PKT_CAN_SEND)) == (DL_PKT_ON | DL_PKT_RX | DL_PKT_CAN_SEND));
	CHECK((out[2] & (DL_PKT_KISS | DL_PKT_NARROW | DL_PKT_SENDING | DL_PKT_MSG_PENDING)) == 0);
	CHECK(le32(out + 3) == CH_HZ && le32(out + 7) == CH_HZ && out[13] == 0 && out[14] == APRS_PKT_BURST);
	CHECK(out[35] == 7 && memcmp(out + 36, "Q1TST-7", 7) == 0);
	req[1] = 3;
	CHECK(debuglink_cmd_pkt(req, 2, out, sizeof(out)) == 1 && out[0] == DL_ST_BAD_ARG);
	CHECK(debuglink_cmd_pkt(req, 1, out, sizeof(out)) == 1 && out[0] == DL_ST_BAD_ARG);
	// Status alone: packet mode as it was, on or off
	req[1] = 2;
	CHECK(debuglink_cmd_pkt(req, 2, out, sizeof(out)) == 43u && (out[2] & DL_PKT_ON) != 0);
	aprs_pkt_status_t st;
	aprs_pkt_poll(APRS_PKT_ASK_OFF, &st, now);
	CHECK(debuglink_cmd_pkt(req, 2, out, sizeof(out)) == 43u && (out[2] & DL_PKT_ON) == 0 && !aprs_pkt_active());
	req[1] = 1;
	CHECK(debuglink_cmd_pkt(req, 2, out, sizeof(out)) == 43u && (out[2] & DL_PKT_ON) != 0);
	req[0] = 99;
	CHECK(debuglink_cmd_pkt(req, 1, out, sizeof(out)) == 1 && out[0] == DL_ST_BAD_ARG);
	// PUT in two pieces, SEND: on the air as put
	size_t n = pkt_frame("Q1TST-7>Q1BBS-1:S Q1ABC Subject: a test with a line long enough for two pieces", 0x10,
			     true, f);
	CHECK(n > 61u && n < 120u);
	req[0] = DL_PKT_OP_PUT;
	req[1] = 0;
	req[2] = 0;
	memcpy(req + 3, f, 61);
	CHECK(debuglink_cmd_pkt(req, 64, out, sizeof(out)) == 1 && out[0] == DL_ST_OK);
	req[1] = 61;
	memcpy(req + 3, f + 61, n - 61u);
	CHECK(debuglink_cmd_pkt(req, (uint16_t)(3u + n - 61u), out, sizeof(out)) == 1 && out[0] == DL_ST_OK);
	req[0] = DL_PKT_OP_SEND;
	req[1] = (uint8_t)n;
	req[2] = 0;
	CHECK(debuglink_cmd_pkt(req, 3, out, sizeof(out)) == 2 && out[0] == DL_ST_OK && out[1] == APRS_PKT_QUEUED);
	CHECK(wait_start(1, 5000) && nframes == 1 && strncmp(frames[0], "Q1TST-7>Q1BBS-1:S Q1ABC", 23) == 0);
	wait_idle();
	// SEND of another station's frame: the result says why
	n = pkt_frame("Q1XYZ>Q1BBS-1:L", 0x10, true, f);
	req[0] = DL_PKT_OP_PUT;
	req[1] = req[2] = 0;
	memcpy(req + 3, f, n);
	CHECK(debuglink_cmd_pkt(req, (uint16_t)(3u + n), out, sizeof(out)) == 1 && out[0] == DL_ST_OK);
	req[0] = DL_PKT_OP_SEND;
	req[1] = (uint8_t)n;
	req[2] = 0;
	CHECK(debuglink_cmd_pkt(req, 3, out, sizeof(out)) == 2 && out[1] == APRS_PKT_NOT_OURS);
	// Out of bounds
	req[0] = DL_PKT_OP_PUT;
	req[1] = (uint8_t)(AX25_FRAME_MAX - 2u);
	req[2] = (uint8_t)((AX25_FRAME_MAX - 2u) >> 8);
	CHECK(debuglink_cmd_pkt(req, 6, out, sizeof(out)) == 1 && out[0] == DL_ST_BAD_ARG);
	req[0] = DL_PKT_OP_SEND;
	req[1] = (uint8_t)(AX25_FRAME_MAX + 1u);
	req[2] = (uint8_t)((AX25_FRAME_MAX + 1u) >> 8);
	CHECK(debuglink_cmd_pkt(req, 3, out, sizeof(out)) == 1 && out[0] == DL_ST_BAD_ARG);
	req[1] = req[2] = 0;
	CHECK(debuglink_cmd_pkt(req, 3, out, sizeof(out)) == 1 && out[0] == DL_ST_BAD_ARG);
	// READ: the frames heard
	n = pkt_frame("Q1BBS-1>Q1TST-7:Bye", 0x32, true, f);
	pkt_hear(f, n);
	run(100);
	req[0] = DL_PKT_OP_READ;
	k = debuglink_cmd_pkt(req, 1, out, sizeof(out));
	CHECK(k == 4u + n && out[0] == DL_ST_OK && out[1] == 1 && out[2] == n && out[3] == 0 && memcmp(out + 4, f, n) == 0);
	CHECK(debuglink_cmd_pkt(req, 1, out, sizeof(out)) == 2 && out[1] == 0);
	// MSG_SEND: "CALL text" put first, then sent with acks
	static const char msg[] = "Q1ABC-9 Hello from the Pi";
	req[0] = DL_PKT_OP_PUT;
	req[1] = req[2] = 0;
	memcpy(req + 3, msg, sizeof(msg) - 1u);
	CHECK(debuglink_cmd_pkt(req, (uint16_t)(3u + sizeof(msg) - 1u), out, sizeof(out)) == 1 && out[0] == DL_ST_OK);
	req[0] = DL_PKT_OP_MSG_SEND;
	req[1] = APRS_MSG_ACK;
	req[2] = (uint8_t)(sizeof(msg) - 1u);
	req[3] = 0;
	CHECK(debuglink_cmd_pkt(req, 4, out, sizeof(out)) == 1 && out[0] == DL_ST_OK);
	req[0] = DL_PKT_OP_POLL;
	req[1] = 1;
	CHECK(debuglink_cmd_pkt(req, 2, out, sizeof(out)) > 36u && (out[2] & DL_PKT_MSG_PENDING) != 0);
	// A message heard
	rx_line("Q1ABC-9>APRS::Q1TST-7  :Hello yourself{55");
	// MSGS: newest first, each with its state, read, time, age, station, number and text
	req[0] = DL_PKT_OP_MSGS;
	k = debuglink_cmd_pkt(req, 1, out, sizeof(out));
	CHECK(out[0] == DL_ST_OK && out[1] == 2);
	const uint8_t *e = out + 2;
	CHECK(e[0] == APRS_MS_IN && e[1] == 0 && e[10] == 7 && memcmp(e + 11, "Q1ABC-9", 7) == 0);
	CHECK(e[18] == 2 && memcmp(e + 19, "55", 2) == 0 && e[21] == 14 && memcmp(e + 22, "Hello yourself", 14) == 0);
	uint32_t heard_ms = le32(e + 2);
	e += 36;
	CHECK(e[0] == APRS_MS_SENDING && e[1] == 1 && e[10] == 7 && memcmp(e + 11, "Q1ABC-9", 7) == 0);
	CHECK(e[18] > 0 && e[19 + e[18]] == 17 && memcmp(e + 20 + e[18], "Hello from the Pi", 17) == 0);
	CHECK(k == (size_t)(e + 20 + e[18] + 17 - out));
	uint32_t ours_ms = le32(e + 2);
	// MSG_READ, MSG_DEL: the entry and its time, as MSGS gave them
	req[0] = DL_PKT_OP_MSG_READ;
	req[1] = 0;
	memcpy(req + 2, &heard_ms, 4);
	req[2] ^= 1u;
	CHECK(debuglink_cmd_pkt(req, 6, out, sizeof(out)) == 1 && out[0] == DL_ST_BAD_ARG);	// not its time
	req[2] ^= 1u;
	CHECK(debuglink_cmd_pkt(req, 6, out, sizeof(out)) == 1 && out[0] == DL_ST_OK);
	aprs_msg_t m;
	CHECK(aprs_msg_peek(0, &m) && m.read);
	req[0] = DL_PKT_OP_MSG_DEL;
	req[1] = 1;
	memcpy(req + 2, &ours_ms, 4);
	CHECK(debuglink_cmd_pkt(req, 6, out, sizeof(out)) == 1 && out[0] == DL_ST_OK && aprs_msg_count() == 1);
	CHECK(debuglink_cmd_pkt(req, 6, out, sizeof(out)) == 1 && out[0] == DL_ST_BAD_ARG);	// gone
	// MSG_SEND without a text, or with no callsign of ours
	static const char bad[] = "Q1ABC-9";
	req[0] = DL_PKT_OP_PUT;
	req[1] = req[2] = 0;
	memcpy(req + 3, bad, sizeof(bad) - 1u);
	CHECK(debuglink_cmd_pkt(req, (uint16_t)(3u + sizeof(bad) - 1u), out, sizeof(out)) == 1 && out[0] == DL_ST_OK);
	req[0] = DL_PKT_OP_MSG_SEND;
	req[1] = APRS_MSG_ACK;
	req[2] = (uint8_t)(sizeof(bad) - 1u);
	req[3] = 0;
	CHECK(debuglink_cmd_pkt(req, 4, out, sizeof(out)) == 1 && out[0] == DL_ST_BAD_ARG);
	req[0] = DL_PKT_OP_PUT;
	req[1] = req[2] = 0;
	memcpy(req + 3, msg, sizeof(msg) - 1u);
	CHECK(debuglink_cmd_pkt(req, (uint16_t)(3u + sizeof(msg) - 1u), out, sizeof(out)) == 1 && out[0] == DL_ST_OK);
	aprs_set_test_call("");
	req[0] = DL_PKT_OP_MSG_SEND;
	req[1] = APRS_MSG_ACK;
	req[2] = (uint8_t)(sizeof(msg) - 1u);
	req[3] = 0;
	CHECK(debuglink_cmd_pkt(req, 4, out, sizeof(out)) == 1 && out[0] == DL_ST_REFUSED);
	fake_tap.caps = 0;
}
#endif


#if CONFIG_TROPO_LINK
// APRS on the Tropo link (docs/spec/tropo-link.md): the setting, APRS's frames as the link's bursts through the
// board's PCM path on the link's channel, received on it by the link's modem, the modem's memory from the heap given
// back. What goes out is decoded as a radio with an FSK chip would; what comes in is such a radio's burst
#include <stdlib.h>
#include "klink/klink.h"
#include "klink/tl_frame.h"
#include "klink/tl_smodem.h"
#define LINK_HZ		APRS_LINK_HZ_DEFAULT
#if !CONFIG_SSTV
static int heap_allocs, heap_frees;
void *pvPortMalloc(size_t n)
{
	heap_allocs++;
	return malloc(n);
}
void vPortFree(void *p)
{
	heap_frees++;
	free(p);
}
#endif

// The board's PCM path, pulled as its interrupt would: 8 samples a ms, at the board's PCM for the level (9 a step)
static struct {
	size_t (*fill)(void *ctx, int16_t *out, size_t n, int16_t amp);
	void *ctx;
	uint8_t level;
	int starts, stops;
	bool busy;
	uint32_t at;
	int16_t cap[120000];
	size_t n;
} ktx;
static bool k_tx_pcm_start(size_t (*fill)(void *ctx, int16_t *out, size_t n, int16_t amp), void *ctx, uint8_t level)
{
	if (!hw.keyed || ktx.busy) {
		return false;
	}
	ktx.fill = fill;
	ktx.ctx = ctx;
	ktx.level = level;
	ktx.starts++;
	ktx.busy = true;
	ktx.at = now;
	ktx.n = 0;
	return true;
}
static bool k_tx_busy(void)
{
	while (ktx.busy && ktx.at != now) {
		int16_t buf[8];
		size_t k = ktx.fill(ktx.ctx, buf, 8, (int16_t)(ktx.level * 9));
		for (size_t i = 0; i < k && ktx.n < sizeof ktx.cap / sizeof ktx.cap[0]; i++) {
			ktx.cap[ktx.n++] = buf[i];
		}
		if (k < 8) {
			ktx.busy = false;
		}
		ktx.at++;
	}
	return ktx.busy;
}
static void k_tx_stop(void)
{
	ktx.stops++;
	ktx.busy = false;
}

// What went out, heard back: the bursts' headers and their frames as TNC2 lines
static struct {
	int headers;
	tl_hdr_t h;
	uint8_t frame[KLINK_FRAME_MAX];
	uint32_t have;
	char lines[4][AX25_TNC2_MAX];
	int nlines;
} kh;
static int k_event(void *ctx, const tl_smod_ev_t *ev, uint8_t *blen)
{
	(void)ctx;
	uint8_t b[255];
	memcpy(b, ev->buf, ev->len);
	if (ev->kind == TL_SMOD_EV_HEADER) {
		if (!tl_hdr_decode(b, ev->bad, &kh.h)) {
			return -1;
		}
		kh.headers++;
		kh.have = 0;
		*blen = kh.h.blen;
		return kh.h.nblk;
	}
	tl_blk_t k;
	if (!tl_blk_decode(b, TL_L_SHARED, kh.h.blen, ev->bad, &k) || k.offset + k.dlen > sizeof kh.frame) {
		return -1;
	}
	memcpy(kh.frame + k.offset, k.data, k.dlen);
	kh.have += k.dlen;
	ax25_frame_t f;
	if (kh.have == k.total && kh.nlines < 4 && ax25_decode(kh.frame, k.total, &f)) {
		ax25_to_tnc2(&f, kh.lines[kh.nlines++], AX25_TNC2_MAX);
	}
	return 0;
}
static void k_hear_sent(void)
{
	static tl_smod_rx_t rx;
	memset(&kh, 0, sizeof kh);
	tl_smod_rx_init(&rx);
	tl_smod_rx_push(&rx, ktx.cap, ktx.n, k_event, NULL);
}

static bool wait_pcm(int n, uint32_t max_ms)
{
	for (uint32_t t = 0; t < max_ms && ktx.starts < n; t += RADIO_POLL_MS) {
		run(RADIO_POLL_MS);
	}
	return ktx.starts >= n;
}

static void link_on(uint32_t hz)
{
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.link = true;
	c.link_hz = hz;
	aprs_set_cfg(&c, now);
}

static void test_klink_cfg(void)
{
	reset();
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	CHECK(!c.link && c.link_hz == LINK_HZ && aprs_cfg_freq(&c) == APRS_HZ);
	link_on(433500000u);
	aprs_get_cfg(&c);
	CHECK(c.link && aprs_cfg_freq(&c) == 433500000u && aprs_cfg_afsk_freq(&c) == APRS_HZ);
	settings_t st;
	settings_read(&st);
	CHECK(st.aprs_link == 1 && st.aprs_link_hz == 433500000u);
	reload_settings();
	aprs_get_cfg(&c);
	CHECK(c.link && c.link_hz == 433500000u);
	run(RADIO_POLL_MS);	// the view's half is the next service's
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.freq_hz == 433500000u);
	link_on(LINK_HZ);	// the default channel is stored as 0, as a record from before reads
	settings_read(&st);
	CHECK(st.aprs_link == 1 && st.aprs_link_hz == 0);
	c.link_hz = 0;	// none: the default
	aprs_set_cfg(&c, now);
	aprs_get_cfg(&c);
	CHECK(c.link_hz == LINK_HZ);
	// The codeplug's APRS record keeps APRS's own frequency, link or not
	strcpy(cp_name, "Q1TST");
	aprs_ax25_identity();
	CHECK(aprs_to_codeplug() && cp_hz == APRS_HZ);
	c.link = false;
	aprs_set_cfg(&c, now);
	settings_read(&st);
	CHECK(st.aprs_link == 0);
}

static void test_klink_beacon(void)
{
	hal_afsk_t saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .tx_start = a_tx_start, .tx_pcm_start = k_tx_pcm_start, .tx_busy = k_tx_busy,
				  .tx_stop = k_tx_stop };
	memset(&ktx, 0, sizeof ktx);
	reset();
	heap_allocs = heap_frees = 0;
	aprs_set_test_call("q1tst");
	configure(60, false);
	link_on(LINK_HZ);
	run(59u * 1000u);
	CHECK(ktx.starts == 0 && hw.starts == 0);
	CHECK(wait_pcm(1, 5000));
	// The link's channel, 25 kHz, its level (4 kHz), PCM and no tones
	CHECK(hw.tx_calls == 1 && hw.tx_hz == LINK_HZ && hw.tx_bw == RADIO_BW_25K && hw.starts == 0);
	CHECK(ktx.level == klink_level(APRS_LEVEL_DEFAULT) && sm.view.state == RS_TX);
	wait_idle();
	CHECK(!ktx.busy && ktx.stops == 1 && !hw.keyed && hw.rx_hz == CH_HZ && sm.view.state == RS_IDLE);
	CHECK(heap_allocs >= 1 && heap_allocs == heap_frees);	// the burst's memory, back
	k_hear_sent();
	// One burst from us to everyone, on the shared level, which is all we have; the frame without a path
	CHECK(kh.headers == 1 && kh.h.kind == TL_K_UI && strcmp(kh.h.src, "Q1TST-7") == 0);
	CHECK(strcmp(kh.h.dst, TL_CALL_ALL) == 0 && kh.h.level == TL_L_SHARED && kh.h.top == TL_L_SHARED);
	CHECK(kh.nlines == 1 && strcmp(kh.lines[0], "Q1TST-7>" APRS_TOCALL ":!4903.50N/07201.75W[RadioFoundry test") == 0);
	if (kh.nlines > 0) {
		printf("# on the link: %s\n", kh.lines[0]);
	}
	aprs_view_t v;
	aprs_get_view(&v);
	CHECK(v.rf_sent == 1);
	// Off again: AFSK on the APRS frequency, with its path
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.link = false;
	aprs_set_cfg(&c, now);
	run(55u * 1000u);
	CHECK(wait_start(1, 8000) && hw.tx_hz == APRS_HZ && ktx.starts == 1);
	CHECK(nframes == 1 && strstr(frames[0], ",WIDE1-1,WIDE2-1:") != NULL);
	wait_idle();
	fake_afsk = saved;
}

// A radio's burst with an FSK chip, as 8 kHz receive audio: its preamble, the header, the blocks
static int16_t kin[60000];
static size_t kin_n, kin_pos;
static void k_burst_in(const char *tnc2)
{
	ax25_frame_t f;
	uint8_t frame[AX25_FRAME_MAX];
	CHECK(ax25_from_tnc2(tnc2, strlen(tnc2), &f));
	size_t n = ax25_encode(&f, frame, sizeof frame);
	unsigned over = TL_BLK_HEAD + 2u + TL_BLK_PAR, blen = n + over < 127 ? (unsigned)n + over : 127, cap = blen - over;
	unsigned nblk = ((unsigned)n + cap - 1) / cap;
	tl_hdr_t h = { .kind = TL_K_UI, .level = TL_L_SHARED, .top = TL_L_FSK15K, .nblk = (uint8_t)nblk,
		       .blen = (uint8_t)blen, .burst = 3 };
	strcpy(h.src, f.src.call);
	if (f.src.ssid) {
		snprintf(h.src + strlen(h.src), sizeof h.src - strlen(h.src), "-%u", f.src.ssid);
	}
	strcpy(h.dst, TL_CALL_ALL);
	static uint8_t hb[TL_HDR_LEN], blk[4][127];
	const uint8_t *bl[4];
	tl_hdr_encode(&h, hb);
	for (unsigned b = 0; b < nblk; b++) {
		uint32_t off = b * cap, dl = (uint32_t)n - off < cap ? (uint32_t)n - off : cap;
		tl_blk_t k = { (uint8_t)b, 3, 21, TL_PT_AX25, 0, off, (uint32_t)n, frame + off, (uint16_t)dl };
		tl_blk_encode(&k, TL_L_SHARED, (uint8_t)blen, blk[b]);
		bl[b] = blk[b];
	}
	static tl_smod_tx_t tx;
	tl_smod_tx_cfg_t cfg = { .amp = 6000, .deemph = false, .invert = false, .leadin = TL_HDR_PREAMBLE };
	CHECK(tl_smod_tx_begin(&tx, &cfg, hb, bl, nblk, blen));
	kin_n = 800;	// 100 ms of silence first
	memset(kin, 0, sizeof kin);
	kin_n += tl_smod_tx_read(&tx, kin + kin_n, sizeof kin / sizeof kin[0] - kin_n - 800);
	kin_n += 800;
	kin_pos = 0;
}
static uint16_t k_rx_read(int16_t *buf, uint16_t max)
{
	uint16_t k = 0;
	while (k < max && k < 200u && kin_pos < kin_n) {	// 25 ms at 8 kHz a poll: real time
		buf[k++] = kin[kin_pos++];
	}
	return k;
}
static int k_rx_starts, k_rx_stops;
static bool k_rx_start(void) { k_rx_starts++; return true; }
static void k_rx_stop(void) { k_rx_stops++; }

static void test_klink_rx(void)
{
	hal_afsk_t saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .tx_start = a_tx_start, .tx_pcm_start = k_tx_pcm_start, .tx_busy = k_tx_busy,
				  .tx_stop = k_tx_stop, .rx_rate_hz = 8000, .rx_start = k_rx_start, .rx_read = k_rx_read,
				  .rx_stop = k_rx_stop };
	memset(&ktx, 0, sizeof ktx);
	kin_n = kin_pos = 0;
	k_rx_starts = k_rx_stops = 0;
	reset();
	heap_allocs = heap_frees = 0;
	chan.rx_hz = chan.tx_hz = LINK_HZ;	// the radio on the link's channel
	settings_init();
	radio_sm_init(&sm, now);
	strcpy(cp_name, "Q1TST");
	aprs_ax25_identity();
	run(200);
	CHECK(!aprs_rx_listening());	// APRS's frequency is 144.575 until the link is on
	link_on(LINK_HZ);
	run(200);
	CHECK(aprs_rx_listening() && klink_rx_running() && heap_allocs == 1 && k_rx_starts == 1);
	// A message to us and a position, each a burst from a Tropo Deck
	k_burst_in("ZL0TDK-7>APZTDK::Q1TST-7  :Tea on at the hut{12");
	for (int i = 0; i < 400 && kin_pos < kin_n; i++) {
		run(RADIO_POLL_MS);
	}
	CHECK(inbox_count() == 1);
	aprs_station_t st;
	CHECK(aprs_station_find("ZL0TDK-7", &st));
	k_burst_in("ZL0TDK-7>APZTDK:=3911.40S/17535.70E[T-Deck in the valley");
	for (int i = 0; i < 400 && kin_pos < kin_n; i++) {
		run(RADIO_POLL_MS);
	}
	CHECK(aprs_station_find("ZL0TDK-7", &st) && st.pos_ms != 0);
	klink_stats_t ks;
	klink_stats(&ks);
	CHECK(ks.frames == 2);
	// Our ack goes back on the link
	CHECK(wait_pcm(1, 10000));
	wait_idle();
	k_hear_sent();
	CHECK(kh.nlines == 1 && strcmp(kh.lines[0], "Q1TST-7>" APRS_TOCALL "::ZL0TDK-7 :ack12") == 0);
	run(500);
	CHECK(aprs_rx_listening() && klink_rx_running());	// listening again after sending
	// The link off: APRS back on 144.575, the link's modem stopped and its memory back
	aprs_cfg_t c;
	aprs_get_cfg(&c);
	c.link = false;
	aprs_set_cfg(&c, now);
	run(200);
	CHECK(!aprs_rx_listening() && !klink_rx_running() && heap_allocs == heap_frees);
	fake_afsk = saved;
}

// ---- The link's data mode (docs/spec/link-data.md): a computer on the cable through the debug link's LINK ----------
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"

// Another radio's burst as receive audio: its header, then its blocks (bad: one block's chips spoiled, -1 none)
static void k_burst_raw(const tl_hdr_t *h, const tl_blk_t *blocks, int bad)
{
	static uint8_t hb[TL_HDR_LEN], blk[4][127];
	const uint8_t *bl[4];
	tl_hdr_encode(h, hb);
	for (unsigned b = 0; b < h->nblk; b++) {
		tl_blk_encode(&blocks[b], TL_L_SHARED, h->blen, blk[b]);
		if ((int)b == bad) {
			for (unsigned i = 20; i < 70; i++) {
				blk[b][i] ^= 0xA5u;	// 50 bytes wrong: past the parity's reach
			}
		}
		bl[b] = blk[b];
	}
	static tl_smod_tx_t tx;
	tl_smod_tx_cfg_t cfg = { .amp = 6000, .deemph = false, .invert = false, .leadin = TL_HDR_PREAMBLE };
	CHECK(tl_smod_tx_begin(&tx, &cfg, hb, bl, h->nblk, h->blen));
	kin_n = 800;	// 100 ms of silence first
	memset(kin, 0, sizeof kin);
	kin_n += tl_smod_tx_read(&tx, kin + kin_n, sizeof kin / sizeof kin[0] - kin_n - 2400);
	kin_n += 2400;	// and 300 ms after it: the acknowledgement's time
	kin_pos = 0;
}

static uint8_t file_bytes[400];
// A message of total bytes as a burst's blocks from offset on, blen bytes each on the air
static uint8_t k_blocks(tl_blk_t *out, uint8_t msg, uint8_t ptype, uint32_t offset, uint32_t total, uint8_t blen,
			uint8_t burst)
{
	uint32_t cap = tl_blk_cap(TL_L_SHARED, blen);
	uint8_t n = 0;
	for (; n < 4 && offset < total; n++) {
		uint32_t dl = total - offset < cap ? total - offset : cap;
		out[n] = (tl_blk_t){ n, (uint8_t)(burst & 15u), msg, ptype, 0, offset, total, file_bytes + offset, (uint16_t)dl };
		offset += dl;
	}
	return n;
}

static uint8_t lk_out[DL_REPLY_MAX];
static size_t lk(const uint8_t *req, uint16_t len)
{
	return debuglink_cmd_link(req, len, lk_out, sizeof lk_out);
}
static uint8_t lk_poll(uint8_t ask)
{
	uint8_t req[2] = { DL_LINK_OP_POLL, ask };
	size_t k = lk(req, 2);
	CHECK(k >= 45u && lk_out[0] == DL_ST_OK && lk_out[1] == DL_LINK_VERSION);
	return lk_out[2];
}
// The records waiting, read: their bytes in lk_out from 2, their number
static uint8_t lk_read(size_t *n)
{
	uint8_t req[1] = { DL_LINK_OP_READ };
	size_t k = lk(req, 1);
	CHECK(k >= 2u && lk_out[0] == DL_ST_OK);
	*n = k - 2u;
	return lk_out[1];
}
// Runs until the receive path has taken the audio
static void k_play(void)
{
	for (int i = 0; i < 2000 && kin_pos < kin_n; i++) {
		run(RADIO_POLL_MS);
	}
}

// The replies and requests here are also the Pi's test vectors (Tropo Pi's tests/test_tlink_firmware.py holds this
// test's POLL, READ and acknowledgement replies byte for byte, and makes the same PUT and SEND requests): when the
// command's format changes, take them again from here
static void test_klink_data(void)
{
	hal_afsk_t saved = fake_afsk;
	fake_afsk = (hal_afsk_t){ .tx_start = a_tx_start, .tx_pcm_start = k_tx_pcm_start, .tx_busy = k_tx_busy,
				  .tx_stop = k_tx_stop, .rx_rate_hz = 8000, .rx_start = k_rx_start, .rx_read = k_rx_read,
				  .rx_stop = k_rx_stop };
	memset(&ktx, 0, sizeof ktx);
	kin_n = kin_pos = 0;
	k_rx_starts = k_rx_stops = 0;
	reset();
	heap_allocs = heap_frees = 0;
	for (unsigned i = 0; i < sizeof file_bytes; i++) {
		file_bytes[i] = (uint8_t)(i * 7u + 3u);
	}
	chan.rx_hz = chan.tx_hz = LINK_HZ;	// the radio on the link's channel; APRS's own link switch stays off
	settings_init();
	radio_sm_init(&sm, now);
	strcpy(cp_name, "Q1TST");
	aprs_ax25_identity();
	run(200);
	CHECK(!aprs_rx_listening());
	// Off until asked for; a status ask alone starts nothing
	CHECK((lk_poll(APRS_LINK_ASK_STATUS) & DL_LINK_ON) == 0);
	CHECK(!klink_data_on());
	uint8_t bad_req[3] = { DL_LINK_OP_POLL, 3, 0 };
	CHECK(lk(bad_req, 2) == 1 && lk_out[0] == DL_ST_BAD_ARG);
	CHECK(lk(bad_req, 3) == 1 && lk_out[0] == DL_ST_BAD_ARG);
	uint8_t send0[] = { DL_LINK_OP_SEND, TL_K_DATA, 1, 0, 1, 127, 'Z', 'L', '0', 'T', 'D', 'K', '-', '7' };
	CHECK(lk(send0, sizeof send0) == 2 && lk_out[1] == KLINK_SEND_OFF);
	// On: the link's modem listens on its channel, though APRS isn't on the link
	uint8_t f = lk_poll(APRS_LINK_ASK_ON);
	CHECK((f & DL_LINK_ON) != 0 && lk_out[11] == KLINK_DATA_BLOCKS && lk_out[12] == KLINK_DATA_CAP &&
	      lk_out[41] == TL_L_SHARED && lk_out[44] == 7 && memcmp(&lk_out[45], "Q1TST-7", 7) == 0);
	run(200);
	f = lk_poll(APRS_LINK_ASK_STATUS);
	CHECK((f & DL_LINK_RX) != 0 && (f & DL_LINK_ON_CHANNEL) != 0 && aprs_rx_listening() && klink_rx_running());
	CHECK(klink_data_on());		// what the screen's DATA word asks

	// A file's first three blocks from a faster radio, to us: taken, and acknowledged at once though the squelch is
	// still open on its carrier
	tl_blk_t bl[4];
	tl_hdr_t h = { .kind = TL_K_DATA, .level = TL_L_SHARED, .top = TL_L_FSK15K, .blen = 127, .burst = 5 };
	strcpy(h.src, "ZL0TDK-7");
	strcpy(h.dst, "Q1TST-7");
	h.nblk = k_blocks(bl, 9, TL_PT_FILE, 0, 250, 127, 5);
	CHECK(h.nblk == 3);
	k_burst_raw(&h, bl, -1);
	hw.noise_else = 30;	// its carrier, still there as the burst ends: no wait for a clear channel, no slots
	k_play();
	CHECK(wait_pcm(1, 100));
	hw.noise_else = 0;
	wait_idle();
	k_hear_sent();
	CHECK(kh.headers == 1 && kh.h.kind == TL_K_ACK && strcmp(kh.h.src, "Q1TST-7") == 0 &&
	      strcmp(kh.h.dst, "ZL0TDK-7") == 0 && kh.h.burst == 5 && kh.h.bitmap == 0x7 && kh.h.level == TL_L_SHARED &&
	      kh.h.top == TL_L_SHARED);
	// ... its lead-in the acknowledgement's own 200 ms, then the header alone
	CHECK(ktx.n == (KLINK_ACK_LEADIN_MS * 2u + 32u + 16u * TL_HDR_LEN) * 4u + 40u);
	// The computer reads the header and the blocks
	size_t n;
	CHECK(lk_read(&n) == 4 && n == 32u + 3u * 14u + 250u);
	const uint8_t *r = &lk_out[2];
	CHECK(r[0] == KLINK_REC_HEADER && r[1] == 30 && r[2] == TL_K_DATA && r[3] == TL_L_SHARED && r[4] == TL_L_FSK15K &&
	      r[5] == 3 && r[6] == 127 && r[7] == 5 && strcmp((const char *)&r[12], "ZL0TDK-7") == 0 &&
	      strcmp((const char *)&r[22], "Q1TST-7") == 0);
	r += 32;
	CHECK(r[0] == KLINK_REC_BLOCK && r[1] == 112 && r[2] == 0 && r[4] == 9 && r[5] == TL_PT_FILE && r[7] == 0 &&
	      r[10] == 250 && r[13] == 100 && memcmp(&r[14], file_bytes, 100) == 0);
	r += 114;
	CHECK(r[2] == 1 && r[7] == 100 && r[13] == 100 && memcmp(&r[14], file_bytes + 100, 100) == 0);
	r += 114;
	CHECK(r[2] == 2 && r[7] == 200 && r[13] == 50 && memcmp(&r[14], file_bytes + 200, 50) == 0);
	CHECK(lk_read(&n) == 0 && n == 0);
	f = lk_poll(APRS_LINK_ASK_STATUS);
	CHECK((f & (DL_LINK_ACK_DUE | DL_LINK_QUEUED)) == 0 && lk_out[29] == 1 && lk_out[33] == 1 && lk_out[37] == 0);
	// asked the moment our acknowledgement ended, before the receive path is back: still on the link's channel
	CHECK((f & DL_LINK_ON) != 0 && (f & DL_LINK_ON_CHANNEL) != 0);
	run(300);
	CHECK(klink_rx_running());	// listening again after the acknowledgement

	// A block lost: the acknowledgement comes when the burst's time is up, without it
	h.burst = 6;
	h.nblk = k_blocks(bl, 10, TL_PT_FILE, 0, 250, 127, 6);
	k_burst_raw(&h, bl, 1);
	k_play();
	CHECK(wait_pcm(2, 300));
	wait_idle();
	k_hear_sent();
	CHECK(kh.headers == 1 && kh.h.kind == TL_K_ACK && kh.h.burst == 6 && kh.h.bitmap == 0x5);
	CHECK(lk_read(&n) == 3 && n == 32u + 114u + 64u);

	// A burst to another station: its header is handed over, nothing is taken or acknowledged
	strcpy(h.dst, "ZL0OTH-9");
	h.burst = 7;
	k_burst_raw(&h, bl, -1);
	k_play();
	run(600);
	CHECK(ktx.starts == 2);
	CHECK(lk_read(&n) == 1 && n == 32u && lk_out[2] == KLINK_REC_HEADER &&
	      strcmp((const char *)&lk_out[24], "ZL0OTH-9") == 0);
	// Text to everyone (a UI burst that is no APRS frame): handed over, not acknowledged
	h.kind = TL_K_UI;
	strcpy(h.dst, TL_CALL_ALL);
	h.burst = 8;
	h.blen = 60;
	h.nblk = k_blocks(bl, 11, TL_PT_TEXT, 0, 20, 60, 8);
	k_burst_raw(&h, bl, -1);
	k_play();
	run(600);
	CHECK(ktx.starts == 2 && inbox_count() == 0);
	CHECK(lk_read(&n) == 2 && n == 32u + 14u + 20u && lk_out[2 + 32 + 5] == TL_PT_TEXT);

	// The computer's own burst: two blocks of a 150-byte file to the other radio, as any frame of ours goes
	uint8_t put[64];
	for (unsigned b = 0; b < 2; b++) {
		uint8_t slot[KLINK_DATA_SLOT];
		uint32_t off = b * 100u, dl = b == 0 ? 100u : 50u;
		memset(slot, 0, sizeof slot);
		slot[0] = (uint8_t)b;
		slot[1] = 33;
		slot[2] = TL_PT_FILE;
		slot[3] = (uint8_t)off;
		slot[6] = 150;
		slot[9] = (uint8_t)dl;
		memcpy(&slot[KLINK_SLOT_HEAD], file_bytes + off, dl);
		for (unsigned at = 0; at < KLINK_SLOT_HEAD + dl; at += 60) {
			unsigned k = KLINK_SLOT_HEAD + dl - at < 60 ? KLINK_SLOT_HEAD + dl - at : 60;
			uint16_t where = (uint16_t)(b * KLINK_DATA_SLOT + at);
			put[0] = DL_LINK_OP_PUT;
			put[1] = (uint8_t)where;
			put[2] = (uint8_t)(where >> 8);
			memcpy(&put[3], slot + at, k);
			CHECK(lk(put, (uint16_t)(3 + k)) == 1 && lk_out[0] == DL_ST_OK);
		}
	}
	put[1] = (uint8_t)(KLINK_DATA_BLOCKS * KLINK_DATA_SLOT - 1u);
	put[2] = (uint8_t)((KLINK_DATA_BLOCKS * KLINK_DATA_SLOT - 1u) >> 8);
	CHECK(lk(put, 5) == 1 && lk_out[0] == DL_ST_REFUSED);	// past the staging area
	uint8_t snd[] = { DL_LINK_OP_SEND, TL_K_DATA, 0x21, 0, 2, 127, 'Z', 'L', '0', 'T', 'D', 'K', '-', '7' };
	snd[4] = 3;
	CHECK(lk(snd, sizeof snd) == 2 && lk_out[1] == KLINK_SEND_BAD);	// the third slot holds no block
	snd[4] = 2;
	snd[5] = 100;
	CHECK(lk(snd, sizeof snd) == 2 && lk_out[1] == KLINK_SEND_BAD);	// 100 bytes on the air don't hold 100 of data
	snd[5] = 127;
	CHECK(lk(snd, sizeof snd) == 2 && lk_out[1] == KLINK_SEND_QUEUED);
	CHECK(lk(snd, sizeof snd) == 2 && lk_out[1] == KLINK_SEND_BUSY);
	CHECK(lk(put, 4) == 1 && lk_out[0] == DL_ST_REFUSED);	// its blocks are still wanted
	CHECK((lk_poll(APRS_LINK_ASK_ON) & DL_LINK_QUEUED) != 0);
	uint8_t serial = lk_out[10];
	CHECK(wait_pcm(3, 10000));
	wait_idle();
	k_hear_sent();
	CHECK(kh.headers == 1 && kh.h.kind == TL_K_DATA && strcmp(kh.h.src, "Q1TST-7") == 0 &&
	      strcmp(kh.h.dst, "ZL0TDK-7") == 0 && kh.h.burst == 0x21 && kh.h.nblk == 2 && kh.h.blen == 127 &&
	      kh.h.level == TL_L_SHARED && kh.h.top == TL_L_SHARED);
	CHECK(kh.have == 150 && memcmp(kh.frame, file_bytes, 150) == 0);
	f = lk_poll(APRS_LINK_ASK_STATUS);
	CHECK((f & DL_LINK_QUEUED) == 0 && lk_out[9] == KLINK_LAST_SENT && lk_out[10] == (uint8_t)(serial + 1u));
	// ... and the other radio's acknowledgement of it comes back as a header for the computer
	tl_hdr_t ack = { .kind = TL_K_ACK, .level = TL_L_SHARED, .top = TL_L_FSK15K, .burst = 0x21, .bitmap = 0x3,
			 .rssi = 71 };
	strcpy(ack.src, "ZL0TDK-7");
	strcpy(ack.dst, "Q1TST-7");
	k_burst_raw(&ack, bl, -1);
	k_play();
	CHECK(lk_read(&n) == 1 && n == 32u && lk_out[4] == TL_K_ACK && lk_out[9] == 0x21 && lk_out[11] == 0x3 &&
	      lk_out[13] == 71 && ktx.starts == 3);

	// Off the link's channel nothing of the computer's goes out: it waits, and CANCEL drops it
	chan.rx_hz = chan.tx_hz = CH_HZ;
	req(RREQ_RELOAD, 0);
	run(300);
	f = lk_poll(APRS_LINK_ASK_ON);
	CHECK((f & DL_LINK_ON_CHANNEL) == 0 && (f & DL_LINK_RX) == 0);
	snd[2] = 0x22;
	CHECK(lk(snd, sizeof snd) == 2 && lk_out[1] == KLINK_SEND_QUEUED);
	run(3000);
	CHECK(ktx.starts == 3);
	uint8_t cancel[1] = { DL_LINK_OP_CANCEL };
	CHECK(lk(cancel, 1) == 1 && lk_out[0] == DL_ST_OK);
	f = lk_poll(APRS_LINK_ASK_STATUS);
	CHECK((f & DL_LINK_QUEUED) == 0 && lk_out[9] == KLINK_LAST_FAILED && lk_out[10] == (uint8_t)(serial + 2u));

	// Ended: the modem stops and every byte is back on the heap; left alone it ends by itself too
	(void)lk_poll(APRS_LINK_ASK_OFF);
	run(300);
	CHECK((lk_poll(APRS_LINK_ASK_STATUS) & DL_LINK_ON) == 0 && !klink_rx_running() && heap_allocs == heap_frees);
	CHECK(!klink_data_on());
	(void)lk_poll(APRS_LINK_ASK_ON);
	run(KLINK_DATA_KEEP_MS - 1000u);
	CHECK((lk_poll(APRS_LINK_ASK_STATUS) & DL_LINK_ON) != 0);
	CHECK(klink_data_on());
	run(1500);
	CHECK(!klink_data_on());	// asking alone ends nothing: the radio's own service did, when nobody kept it
	CHECK((lk_poll(APRS_LINK_ASK_STATUS) & DL_LINK_ON) == 0 && heap_allocs == heap_frees);
	fake_afsk = saved;
}
#endif

int main(void)
{
	test_defaults();
	test_beacon_on_air();
	test_tx_limit();
	test_min_interval();
	test_busy_channel();
	test_bcast_channel();
	test_ptt_cuts();
#if CONFIG_DUAL_WATCH
	test_dual_watch_beacon();
	test_dual_receiver_beacon();
	test_dual_watch_beacon_abort();
#endif
	test_ptt_cuts_burst();
	test_not_amateur();
	test_manual_and_ptt_trigger();
	test_tx_power();
	test_tx_power_own();
	test_host_kiss_nmea();
#if CONFIG_WEATHER
	test_weather_comment();
	test_weather_setting_debuglink();
	test_weather_station();
	test_weather_still();
#if CONFIG_APRS_RX
	test_weather_heard();
	test_weather_no_beacons();
#endif
#endif
	test_kiss_shared_decoder();
	test_queue_pool();
	test_messages();
	test_message_ends_blocked();
	test_third_party_messages();
	test_message_options();
	test_message_replaces_pending();
#if CONFIG_APRS_RX
	test_message_rejection();
	test_msg_poll();
#endif
	test_dmr_position();
	test_gps_setting();
	test_gps_status();
	test_first_beacon_good_fix();
	test_cfg_store();
	test_dmr_dst();
	test_codeplug_path();
	test_codeplug_ssid();
	test_codeplug_ssid_first_zero();
	test_codeplug_freq();
	test_codeplug_freq_first_take();
	test_codeplug_freq_first_take_default();
	test_codeplug_freq_first_take_not_ham();
	test_rf_failures();
#if CONFIG_APRS_RX
	test_stations_digi_igate();
	test_queue_refused_counted();
	test_host_output_framing();
	test_rx_stream();
	test_rx_release_on_retune();
	test_mute();
	test_rx_board_only();
#if CONFIG_SSTV
	test_sstv();
	test_sstv_tx();
	test_sstv_dl();
	test_sstv_track();
#endif
#if CONFIG_HOST_VOICE
	test_voice_dl();
	test_voice_send();
	test_voice_stops();
#endif
	test_station_lookup();
	test_station_range();
	test_heard_hook();
#endif
#if CONFIG_TROPO_LINK
	test_klink_cfg();
	test_klink_beacon();
	test_klink_rx();
	test_klink_data();
#endif
#if CONFIG_PACKET
	test_pkt_mode();
	test_pkt_rx();
	test_pkt_tx();
	test_pkt_messages();
	test_pkt_dl();
#endif
	printf("# aprsRadioTest: %d checks, %s\n", checks, failures ? "FAILED" : "PASSED");
	return failures ? 1 : 0;
}
