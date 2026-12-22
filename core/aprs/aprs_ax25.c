// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// APRS on FM (aprs.h, aprs_int.h): everything AX.25. Who we are (the callsign), the frame queue and the AFSK jobs the
// radio core sends, our packets (position, status, messages with acks), the KISS TNC and APRS-IS lines on the host
// port, and receive (the demodulator, station list, messages to us, digipeater, iGate). Built with CONFIG_APRS_AFSK;
// the engine (aprs.c) calls in through the aprs_ax25_* functions.
#include "config.h"
#if CONFIG_APRS_AFSK
#include <string.h>
#include "aprs/aprs_int.h"
#include "aprs/hdlc.h"
#include "aprs/kiss.h"
#include "board.h"
#if CONFIG_APRS_RX
#include "usbaudio/audio_mux.h"
#endif
#include "settings/settings.h"
#if CONFIG_WEATHER
#include "weather/weather.h"
#endif
#if CONFIG_TROPO_LINK
#include "klink/klink.h"
#endif

#define TAIL_FLAGS	3
#define MIN_FLAGS	8
#define RX_SPAN		160u		// mux samples demodulated before they are released (20 ms at 8 kHz)
#define RF_TRIES	3		// a frame given up after this many failed transmissions
#define RF_RETRY_MS	15000u		// after a failed transmission
// A heard station's position older than this is dropped: other packets keep the entry, and its age would wrap at
// 2^32 ms (49.7 days)
#define STATION_POS_MS	(24u * 3600000u)
#define HOST_BURST	3		// KISS frames from the host: a burst of 3, then one per HOST_REFILL_MS
#define HOST_REFILL_MS	10000u
#define MSG_RETRY_MS	30000u		// message retries at 30, 60, 120 s
#define MSG_DUP_MS	30000u
#define IDENT_CHECK_MS	5000u

enum { K_BEACON, K_STATUS, K_MSG, K_ACK, K_HOST, K_GATE, K_DIGI, K_PKT };

static uint8_t rf_block(void);

// --- Configuration ---

static const uint32_t region_hz[APRS_REGION_COUNT] = {
	144390000u, 144800000u, 145175000u, 144575000u, 144660000u, 144640000u, 0u,
};
static const char *const region_names[APRS_REGION_COUNT] = { "N America", "Europe", "Australia", "New Zealand",
							      "Japan", "China", "Custom" };
static const char *const path_texts[APRS_PATH_COUNT] = { "", "WIDE1-1", "WIDE1-1,WIDE2-1", "WIDE2-1", "WIDE2-2" };

uint32_t aprs_region_hz(uint8_t region)
{
	return region < APRS_REGION_COUNT ? region_hz[region] : 0u;
}

const char *aprs_region_name(uint8_t region)
{
	return region < APRS_REGION_COUNT ? region_names[region] : "?";
}

const char *aprs_path_text(uint8_t path)
{
	return path < APRS_PATH_COUNT ? path_texts[path] : "";
}

uint32_t aprs_cfg_afsk_freq(const aprs_cfg_t *c)
{
	return c->region == APRS_REGION_CUSTOM ? c->freq_hz : aprs_region_hz(c->region);
}

uint32_t aprs_cfg_freq(const aprs_cfg_t *c)
{
	return CONFIG_TROPO_LINK && c->link ? c->link_hz : aprs_cfg_afsk_freq(c);
}

bool aprs_amateur_hz(uint32_t hz)
{
	return (hz >= 144000000u && hz <= 148000000u) || (hz >= 222000000u && hz <= 225000000u) ||
	       (hz >= 420000000u && hz <= 450000000u) || (hz >= 902000000u && hz <= 928000000u);
}

bool aprs_own_call(char *out, size_t cap)
{
	LOCK();
	bool ok = aprs_s.me_ok;
	if (out != NULL && cap > 0) {
		size_t n = ok ? strnlen(aprs_s.me.call, sizeof(aprs_s.me.call)) : 0u;
		n = n < cap ? n : cap - 1u;
		memcpy(out, aprs_s.me.call, n);
		out[n] = '\0';
	}
	UNLOCK();
	return ok;
}

bool aprs_callsign_ok(const char *call)
{
	size_t n = strlen(call);
	bool digit = false, letter = false;
	if (n < 3 || n > AX25_CALL_LEN || strcmp(call, "N0CALL") == 0 || strcmp(call, "NOCALL") == 0) {
		return false;
	}
	for (size_t i = 0; i < n; i++) {
		char c = call[i];
		if (c >= '0' && c <= '9') {
			digit = digit || i > 0;
		} else if (c >= 'A' && c <= 'Z') {
			letter = true;
		} else {
			return false;
		}
	}
	return digit && letter;
}

// The codeplug record's two path entries as an aprs_path_t, APRS_PATH_COUNT for a path we don't offer
static uint8_t path_from_codeplug(const codeplug_aprs_t *cp)
{
	char t[sizeof(cp->path[0]) * 2u + 1u];
	strcpy(t, cp->path[0]);
	if (cp->path[1][0] != '\0') {
		if (t[0] == '\0') {
			return APRS_PATH_COUNT;
		}
		strcat(t, ",");
		strcat(t, cp->path[1]);
	}
	for (uint8_t i = 0; i < APRS_PATH_COUNT; i++) {
		if (strcmp(t, path_texts[i]) == 0) {
			return i;
		}
	}
	return APRS_PATH_COUNT;
}

// A path or SSID in the codeplug we haven't taken yet (a CPS wrote it) replaces ours: they live in both places and the
// last one changed wins (aprs.md 11). Outside the lock. noinline: inlined, its frame sits under the codeplug read in
// aprs_ax25_identity, the start-up task's deepest path
static void __attribute__((noinline)) take_codeplug(const settings_t *st, const codeplug_aprs_t *cp)
{
	uint8_t path = path_from_codeplug(cp);
	bool new_path = path < APRS_PATH_COUNT && settings_aprs_cp_path(st) != path + 1u;
	bool new_ssid = cp->ssid <= 15 && settings_aprs_cp_ssid(st) != cp->ssid + 1u;
	// None taken yet (a record from before the marker) and the codeplug says 0: most likely a byte no CPS user ever set,
	// and taking it would drop our SSID from every packet. Mark it taken and keep ours; a later CPS write of another
	// SSID is taken as usual, and 0 can still be set on the radio
	bool keep_ssid = new_ssid && cp->ssid == 0 && settings_aprs_cp_ssid(st) == 0;
	// A frequency becomes the region that has it, else Custom; one outside the ham bands is taken too, and the page
	// says why nothing is sent
	uint8_t mark = settings_aprs_freq_mark(cp->tx_hz);
	bool new_freq = mark != 0 && st->aprs_cp_freq != mark;
	// None seen yet (a record from before the marker): the record's frequency may be one no one meant for APRS (a
	// CPS's revert channel; the radio ignored the field before). The radio keeps its own, the default region too (a
	// radio left on N America took a stray frequency and went deaf on 144.390), and marks the record's taken. A
	// record seen without a frequency is marked too, so a frequency a CPS writes there later is taken as a change
	bool keep_freq = new_freq && st->aprs_cp_freq == 0;
	bool empty_seen = cp->tx_hz == 0 && st->aprs_cp_freq == 0;
	uint8_t region = APRS_REGION_CUSTOM;
	for (uint8_t r = 0; r < APRS_REGION_CUSTOM; r++) {
		if (region_hz[r] == cp->tx_hz) {
			region = r;
		}
	}
	if (!new_path && !new_ssid && !new_freq && !empty_seen) {
		return;
	}
	settings_t *s = settings_begin();
	if (s->aprs_stored != 1) {
		aprs_cfg_store_defaults(s);	// so they can be stored
	}
	if (new_path) {
		s->aprs_path = path;
		settings_set_aprs_cp_path(s, (uint8_t)(path + 1u));
	}
	if (new_ssid) {
		if (!keep_ssid) {
			s->aprs_ssid = cp->ssid;
		}
		settings_set_aprs_cp_ssid(s, (uint8_t)(cp->ssid + 1u));
	}
	if (new_freq) {
		if (!keep_freq) {
			s->aprs_region = region;
			s->aprs_flags2 |= SETTINGS_APRS2_REGION_SET;	// the codeplug's choice, not the old default
			if (region == APRS_REGION_CUSTOM) {
				s->aprs_freq_hz = cp->tx_hz;
			}
		}
		s->aprs_cp_freq = mark;
	}
	if (empty_seen) {
		s->aprs_cp_freq = SETTINGS_APRS_FREQ_EMPTY;
	}
	settings_end(aprs_s.now);
	LOCK();
	if (new_freq && !keep_freq) {
		aprs_s.cfg.region = region;
		if (region == APRS_REGION_CUSTOM) {
			aprs_s.cfg.freq_hz = cp->tx_hz;
		}
		aprs_s.block = rf_block();
	}
	if (new_path) {
		aprs_s.cfg.path = path;
	}
	if (new_ssid && !keep_ssid) {
		aprs_s.cfg.ssid = cp->ssid;
		if (aprs_s.me_ok) {
			aprs_s.me.ssid = cp->ssid;
		}
	}
	aprs_changed();
	UNLOCK();
}

// One write of the path, the SSID and the frequency into record 1 (only what differs), taken as seen when it lands
static bool write_codeplug(uint8_t path, uint8_t ssid, uint32_t hz)
{
	codeplug_aprs_t cp;
	if (!codeplug_aprs(1, &cp)) {
		return false;
	}
	if (path_from_codeplug(&cp) != path) {
		char p1[16], p2[16];
		const char *t = path_texts[path];
		const char *comma = strchr(t, ',');
		size_t n = comma != NULL ? (size_t)(comma - t) : strlen(t);
		memcpy(p1, t, n);
		p1[n] = '\0';
		strcpy(p2, comma != NULL ? comma + 1 : "");
		if (!codeplug_set_aprs_path(1, p1, p2)) {
			return false;
		}
	}
	if (cp.ssid != ssid && !codeplug_set_aprs_ssid(1, ssid)) {
		return false;
	}
	if (hz >= 1000000000u) {
		hz = 0;		// past the record's 8 BCD digits of 10 Hz: the record keeps its own
	}
	if (hz != 0 && cp.tx_hz != hz && !codeplug_set_aprs_freq(1, hz)) {
		return false;
	}
	settings_t *s = settings_begin();
	settings_set_aprs_cp_path(s, (uint8_t)(path + 1u));
	settings_set_aprs_cp_ssid(s, (uint8_t)(ssid + 1u));
	if (hz != 0) {
		s->aprs_cp_freq = settings_aprs_freq_mark(hz);
	}
	settings_end(aprs_s.now);
	return true;
}

bool aprs_to_codeplug(void)
{
	// Between a record write and its marker's, take_codeplug would see a CPS change and take back what was just
	// written over a newer change on the page: it waits for the job (aprs_ax25_identity)
	LOCK();
	aprs_s.cp_writing = true;
	UNLOCK();
	// A change that came while the job waited or ran couldn't post a job of its own: write again until the
	// codeplug holds the path, SSID and frequency in use (a few times at most)
	bool ok = true;
	for (uint8_t tries = 0; tries < 3u; tries++) {
		LOCK();
		uint8_t path = aprs_s.cfg.path < APRS_PATH_COUNT ? aprs_s.cfg.path : APRS_PATH_WIDE1_WIDE2;
		uint8_t ssid = aprs_s.cfg.ssid <= 15 ? aprs_s.cfg.ssid : APRS_SSID_DEFAULT;
		uint32_t hz = aprs_cfg_afsk_freq(&aprs_s.cfg);	// the record's: the Tropo link's channel isn't APRS's
		UNLOCK();
		if (!write_codeplug(path, ssid, hz)) {
			ok = false;
			break;
		}
		LOCK();
		bool same = aprs_s.cfg.path == path && aprs_s.cfg.ssid == ssid && aprs_cfg_afsk_freq(&aprs_s.cfg) == hz;
		UNLOCK();
		if (same) {
			break;
		}
	}
	LOCK();
	aprs_s.cp_writing = false;
	UNLOCK();
	return ok;
}

// Who we are: the debug link's test call, the settings' radio name, the codeplug's callsign; its first word, upper
// case, without an SSID (ours comes from the configuration). Reads storage: outside the lock
void aprs_ax25_identity(void)
{
	char name[CODEPLUG_NAME_LEN + 1];
	settings_t st;
	codeplug_aprs_t cp;
	settings_read(&st);
	bool have_cp = codeplug_aprs(1, &cp);
	LOCK();
	memcpy(name, aprs_s.test_call, sizeof(aprs_s.test_call));
	UNLOCK();
	if (name[0] == '\0') {
		memcpy(name, st.radio_name, SETTINGS_NAME_LEN);
		name[SETTINGS_NAME_LEN] = '\0';
	}
	if (name[0] == '\0') {
		codeplug_radio_name(name);
	}
	char call[AX25_CALL_LEN + 1];
	size_t n = 0;
	const char *p = name;
	while (*p == ' ') {
		p++;
	}
	while (p[n] != '\0' && p[n] != ' ' && p[n] != '-' && n < sizeof(call) - 1u) {
		char ch = p[n];
		call[n++] = (ch >= 'a' && ch <= 'z') ? (char)(ch - 'a' + 'A') : ch;
	}
	call[n] = '\0';
	bool long_name = p[n] != '\0' && p[n] != ' ' && p[n] != '-';
	LOCK();
	aprs_s.me_ok = !long_name && aprs_callsign_ok(call);
	memset(&aprs_s.me, 0, sizeof(aprs_s.me));
	if (aprs_s.me_ok) {
		memcpy(aprs_s.me.call, call, n + 1u);
		aprs_s.me.ssid = aprs_s.cfg.ssid;
	}
	aprs_s.comment[0] = '\0';
	if (have_cp) {
		memcpy(aprs_s.comment, cp.comment, sizeof(aprs_s.comment));
	}
	aprs_s.block = rf_block();
	aprs_changed();
	bool writing = aprs_s.cp_writing;
	UNLOCK();
	aprs_wx_sources();	// "only our callsign's" weather follows the callsign
	aprs_s.ident_ms = aprs_s.now;
	if (writing) {
		return;		// the serial stays unseen: the next service tick looks again, after the job
	}
	aprs_s.cp_serial = codeplug_serial();
	if (have_cp) {
		take_codeplug(&st, &cp);
	}
}

// --- Small helpers (lock held) ---

static bool band_tx(uint32_t hz)
{
	for (uint8_t i = 0; i < board_band_count(); i++) {
		if (board.bands[i].tx && hz >= board.bands[i].lo_hz && hz <= board.bands[i].hi_hz) {
			return true;
		}
	}
	return false;
}

static uint8_t rf_block(void)
{
	uint32_t hz = aprs_cfg_freq(&aprs_s.cfg);
	if (!aprs_s.me_ok) {
		return APRS_NO_CALL;
	}
	if (hz == 0) {
		return APRS_NO_FREQ;
	}
	if (!aprs_amateur_hz(hz) || !band_tx(hz)) {
		return APRS_NOT_AMATEUR;
	}
	if (board.afsk == NULL || board.afsk->tx_start == NULL) {
		return APRS_NO_AFSK;
	}
#if CONFIG_TROPO_LINK
	if (aprs_s.cfg.link && board.afsk->tx_pcm_start == NULL) {
		return APRS_NO_AFSK;	// the link's burst goes as PCM on the tones' path
	}
#endif
	return APRS_OK;
}

// The digipeater path our frames carry: none on the Tropo link, which has no digipeaters (fewer bytes on the air)
static const char *rf_path(void)
{
	return CONFIG_TROPO_LINK && aprs_s.cfg.link ? "" : aprs_path_text(aprs_s.cfg.path);
}


// --- The queue: frames packed in one pool, so a short frame takes only its own size (lock held) ---

static uint16_t q_len(size_t at)
{
	return (uint16_t)(aprs_s.q[at] | (aprs_s.q[at + 1u] << 8));
}

// Offset of frame i (i == qn: the end)
static size_t q_at(uint8_t i)
{
	size_t at = 0;
	while (i-- > 0u) {
		at += QUEUE_HDR + q_len(at);
	}
	return at;
}

static void q_commit(size_t len, uint8_t kind)
{
	uint8_t *h = &aprs_s.q[aprs_s.q_used];
	h[0] = (uint8_t)(len & 0xFFu);
	h[1] = (uint8_t)(len >> 8);
	h[2] = kind;
	h[3] = 0;		// tries
	aprs_s.q_used = (uint16_t)(aprs_s.q_used + QUEUE_HDR + len);
	aprs_s.qn++;
	aprs_changed();
}

// Room for the next frame's data, after its header: 0 when the queue is full
static size_t q_room(void)
{
	size_t left = QUEUE_POOL - aprs_s.q_used;
	return (aprs_s.qn >= QUEUE_LEN || left <= QUEUE_HDR) ? 0u : left - QUEUE_HDR;
}

// A frame the queue had no room for is lost, except our message: aprs_ax25_service offers it again on the next
// tick, so counting each try would count one message many times. Dedup has already marked a digipeated or IS -> RF
// frame seen, so a repeat in its window is dropped too (aprs.md 6)
static bool q_refused(uint8_t kind)
{
	if (kind != K_MSG && kind != K_PKT) {	// packet mode's computer is told, and sends it again
		aprs_s.v.txq_dropped++;
	}
	return false;
}

// Queue an AX.25 UI frame from us (lock held) with SSID ssid; path: a comma list or "" / NULL
static bool queue_frame_ssid(uint8_t kind, uint8_t ssid, const char *path, const char *info, size_t n)
{
	if (!aprs_s.me_ok) {
		return false;
	}
	if (q_room() == 0u) {
		return q_refused(kind);
	}
	ax25_frame_t f;
	memset(&f, 0, sizeof(f));
	ax25_addr_parse(APRS_TOCALL, sizeof(APRS_TOCALL) - 1u, &f.dst);
	f.dst.h = true;		// command (AX.25 2.2 6.1.2: C bit set in the destination, clear in the source)
	f.src = aprs_s.me;
	f.src.ssid = ssid;
	f.src.h = false;
	while (path != NULL && *path != '\0' && f.ndigi < AX25_MAX_DIGIS) {
		const char *e = strchr(path, ',');
		size_t l = e != NULL ? (size_t)(e - path) : strlen(path);
		if (ax25_addr_parse(path, l, &f.digi[f.ndigi])) {
			f.digi[f.ndigi].h = false;
			f.ndigi++;
		}
		path = e != NULL ? e + 1 : NULL;
	}
	f.control = AX25_CONTROL_UI;
	f.pid = AX25_PID_NONE;
	f.info = (const uint8_t *)info;
	f.info_len = (uint16_t)n;
	size_t len = ax25_encode(&f, &aprs_s.q[aprs_s.q_used + QUEUE_HDR], q_room());
	if (len == 0) {
		return q_refused(kind);	// no room for it
	}
	q_commit(len, kind);
	return true;
}

// Queue an AX.25 UI frame from us, our own SSID (lock held)
static bool queue_frame(uint8_t kind, const char *path, const char *info, size_t n)
{
	return queue_frame_ssid(kind, aprs_s.me.ssid, path, info, n);
}

// Raw frame (digipeated, from the host) into the queue (lock held)
static bool queue_raw(uint8_t kind, const uint8_t *frame, size_t n)
{
	if (n == 0 || n > AX25_FRAME_MAX) {
		return false;
	}
	if (n > q_room()) {
		return q_refused(kind);
	}
	memcpy(&aprs_s.q[aprs_s.q_used + QUEUE_HDR], frame, n);
	q_commit(n, kind);
	return true;
}

static void queue_drop(uint8_t count)
{
	if (count > aprs_s.qn) {
		count = aprs_s.qn;
	}
	size_t at = q_at(count);
	memmove(&aprs_s.q[0], &aprs_s.q[at], aprs_s.q_used - at);
	aprs_s.q_used = (uint16_t)(aprs_s.q_used - at);
	aprs_s.qn = (uint8_t)(aprs_s.qn - count);
}

// --- Host output (lock held) ---

static bool ring_put(uint8_t b)
{
	if (aprs_s.r_len >= OUT_RING) {
		return false;
	}
	aprs_s.ring[(aprs_s.r_head + aprs_s.r_len) % OUT_RING] = b;
	aprs_s.r_len++;
	return true;
}

static uint8_t ring_get(void)
{
	uint8_t b = aprs_s.ring[aprs_s.r_head];
	aprs_s.r_head = (uint16_t)((aprs_s.r_head + 1u) % OUT_RING);
	aprs_s.r_len--;
	return b;
}

static void ring_skip(size_t n)
{
	aprs_s.r_head = (uint16_t)((aprs_s.r_head + n) % OUT_RING);
	aprs_s.r_len = (uint16_t)(aprs_s.r_len - n);
}

// One frame into the ring, whole or not at all: its length (type and data), the type, the data. KISS escaping is
// done on the way out, so a frame takes its own size here, not up to twice that
static bool ring_frame(uint8_t type, const uint8_t *data, size_t n)
{
	if (3u + n > (size_t)(OUT_RING - aprs_s.r_len)) {
		return false;
	}
	ring_put((uint8_t)((n + 1u) & 0xFFu));
	ring_put((uint8_t)((n + 1u) >> 8));
	ring_put(type);
	for (size_t i = 0; i < n; i++) {
		ring_put(data[i]);
	}
	return true;
}

static void host_emit(uint8_t type, const uint8_t *data, size_t n)
{
	if (!aprs_s.cfg.kiss) {
		return;
	}
	if (!ring_frame(type, data, n)) {
		aprs_s.v.host_dropped++;
		return;
	}
	aprs_s.v.host_out++;
}

// An APRS-IS line to the host helper: SetHardware, 'G', the line
static void host_is_line(const char *line, size_t n)
{
	uint8_t buf[1 + AX25_TNC2_MAX];
	if (n + 1u > sizeof(buf)) {
		return;
	}
	buf[0] = KISS_TAG_IS_LINE;
	memcpy(buf + 1, line, n);
	host_emit(KISS_CMD_SETHW, buf, n + 1u);
}

// Our own packet straight to APRS-IS: "CALL>APRDF?,TCPIP*:info"
static void own_to_is(const char *info, size_t n)
{
	if (!aprs_s.cfg.to_is || !aprs_s.cfg.kiss || !aprs_s.me_ok) {
		return;
	}
	char line[AX25_CALL_LEN + 4 + 20 + AX25_INFO_MAX];
	size_t k = ax25_addr_format(&aprs_s.me, false, line);
	static const char mid[] = ">" APRS_TOCALL ",TCPIP*:";
	if (k + sizeof(mid) - 1u + n > sizeof(line)) {
		return;
	}
	memcpy(line + k, mid, sizeof(mid) - 1u);
	k += sizeof(mid) - 1u;
	memcpy(line + k, info, n);
	host_is_line(line, k + n);
}

#if CONFIG_PACKET
// --- Packet mode's core (docs/spec/packet.md; lock held unless said). The calls are further on ---

// On while the computer keeps asking: the tick ends it when it stops, or the KISS setting takes the port
static bool pkt_on(void)
{
	return aprs_s.pkt_ms != 0;
}

// Nothing waiting for the host: frames and a KISS frame half written alike
static void ring_clear(void)
{
	aprs_s.r_head = aprs_s.r_len = 0;
	aprs_s.o_left = 0;
	aprs_s.o_esc = 0;
	aprs_s.o_mid = false;
}

static uint8_t q_kind(size_t at)
{
	return aprs_s.q[at + 2u];
}

// A frame of ours older than this is the computer's no longer: its protocol has timed out and sent it again (a channel
// busy that long, a receiver holding it). The queue's tries byte holds the second it was queued, mod 256
#define PKT_STALE_S	15u

static uint8_t pkt_second(void)
{
	return (uint8_t)(aprs_s.now / 1000u);
}

// Our frames leave the queue: all of them (the channel they were for is gone, packet mode ended) or those gone stale.
// Not while a transmission is under way (its frames are the queue's first, and aprs_rf_done drops them): the next tick
static void pkt_unqueue(bool stale_only)
{
	if (aprs_s.taken != 0) {
		return;
	}
	size_t rd = 0, wr = 0;
	uint8_t keep = 0;
	for (uint8_t i = 0; i < aprs_s.qn; i++) {
		size_t sz = QUEUE_HDR + q_len(rd);
		if (q_kind(rd) == K_PKT && (!stale_only || (uint8_t)(pkt_second() - aprs_s.q[rd + 3u]) >= PKT_STALE_S)) {
			aprs_s.pkt_failed++;
		} else {
			memmove(&aprs_s.q[wr], &aprs_s.q[rd], sz);
			wr += sz;
			keep++;
		}
		rd += sz;
	}
	if (keep != aprs_s.qn) {
		aprs_s.q_used = (uint16_t)wr;
		aprs_s.qn = keep;
		aprs_changed();
	}
}

static uint8_t pkt_queued(void)
{
	uint8_t n = 0;
	size_t at = 0;
	for (uint8_t i = 0; i < aprs_s.qn; i++) {
		n = (uint8_t)(n + (q_kind(at) == K_PKT ? 1u : 0u));
		at += QUEUE_HDR + q_len(at);
	}
	return n;
}

static void pkt_end(void)
{
	aprs_s.pkt_ms = 0;
	ring_clear();
	pkt_unqueue(false);
	aprs_changed();
}

// The channel can take our frames: FM simplex (the radio task's tx_hz), an amateur band the radio may send in, a
// transmitter for the tones
static bool pkt_channel_ok(void)
{
	uint32_t hz = aprs_s.pkt_tx_hz;
	return hz != 0 && aprs_amateur_hz(hz) && band_tx(hz) && board.afsk != NULL && board.afsk->tx_start != NULL;
}

#if CONFIG_APRS_RX
// A frame the receive path heard, for the computer: any AX.25 frame, connected mode's too (radio task, outside the
// lock). noinline: its frame stays off aprs_rx_frame's, which the demodulator calls next
static void __attribute__((noinline)) pkt_heard(const uint8_t *frame, size_t n)
{
	ax25_frame_t f;
	bool ok = n <= AX25_FRAME_MAX && ax25_decode_addrs(frame, n, &f) != 0;
	LOCK();
	if (pkt_on() && ok) {
		if (ring_frame(KISS_CMD_DATA, frame, n)) {
			aprs_s.pkt_rx++;
		} else {
			aprs_s.pkt_lost++;	// the computer is behind: the ring is full
		}
	}
	UNLOCK();
}
#endif
#endif

// --- Beacons (lock held) ---

#if CONFIG_WEATHER
// The pressure a weather report gives: reduced to sea level at the position's height (none without one)
static uint16_t wx_baro(const weather_t *w, const position_fix_t *f)
{
	return w->press_hpa10 != 0 && f->alt_m != POSITION_ALT_NONE ? weather_sea_level(w->press_hpa10, f->alt_m) : 0;
}

// Our beacon's comment: the weather from the host port's instrument first when there is a fresh reading and the
// setting wants it ("22.6C 59% 1016hPa", docs/spec/weather.md 4), then the codeplug's comment
static const char *beacon_comment(const position_fix_t *f, char *buf, size_t max)
{
	weather_t w;
	if (aprs_s.cfg.wx == APRS_WX_OFF || !weather_local(&w, aprs_s.now)) {
		return aprs_s.comment;
	}
	// After a height's "/A=000121" a space: its six digits would run into the temperature
	size_t sp = f->alt_m != POSITION_ALT_NONE ? 1u : 0u;
	buf[0] = ' ';
	aprs_build_wx_text(w.temp_c10, w.rh10, wx_baro(&w, f), aprs_s.comment, buf + sp, max - sp);
	return buf;
}
#endif

static size_t build_beacon(const position_fix_t *f)
{
	aprs_report_t r;
	memset(&r, 0, sizeof(r));
	r.pos.lat = f->lat;
	r.pos.lon = f->lon;
	r.pos.course = f->course == 0xFFFFu ? APRS_COURSE_NONE : (f->course == 0 ? 360u : f->course);
	r.pos.speed_kn = aprs_kmh_to_kn(f->speed_kmh);
	r.pos.alt_m = f->alt_m;
	r.pos.sym_table = aprs_s.cfg.sym_table;
	r.pos.sym_code = aprs_s.cfg.sym_code;
	r.compressed = aprs_s.cfg.compressed;
	r.messaging = aprs_s.cfg.messaging;
	r.ambiguity = aprs_s.cfg.compressed ? 0 : position_ambiguity();
#if CONFIG_WEATHER
	char comment[APRS_COMMENT_MAX + 1];
	r.comment = beacon_comment(f, comment, sizeof(comment));
#else
	r.comment = aprs_s.comment;
#endif
	return aprs_build_position(&r, aprs_s.info, sizeof(aprs_s.info));
}

#if CONFIG_WEATHER
// A weather report from our call with SSID 13 goes with a beacon on RF (lock held, docs/spec/weather.md 4): when the
// setting asks for it, a fresh reading has a temperature, we have stood still for APRS_WX_STILL_S and the last one is
// APRS_WX_MIN_S old. With our own SSID 13 the beacon is the report: the beacon's frame is built as one
static bool wx_due(weather_t *w)
{
	uint32_t now = aprs_s.now;
	return aprs_s.cfg.wx == APRS_WX_STATION && weather_local(w, now) && w->temp_c10 != WEATHER_TEMP_NONE &&
	       aprs_s.still_ms != 0 && now - aprs_s.still_ms >= APRS_WX_STILL_S * 1000u &&
	       (aprs_s.wx_ms == 0 || now - aprs_s.wx_ms >= APRS_WX_MIN_S * 1000u);
}

static size_t build_wx(const position_fix_t *f, const weather_t *w)
{
	aprs_wx_report_t r;
	memset(&r, 0, sizeof(r));
	r.lat = f->lat;
	r.lon = f->lon;
	r.wind_from = w->wind_from == WEATHER_U16_NONE || w->wind_dms == WEATHER_U16_NONE ? APRS_COURSE_NONE :
		      w->wind_from;
	r.wind_mph = w->wind_dms == WEATHER_U16_NONE ? APRS_SPEED_NONE :
		     (uint16_t)(((uint32_t)w->wind_dms * 2237u + 5000u) / 10000u);	// 0.1 m/s to mph
	r.gust_mph = APRS_SPEED_NONE;
	r.temp_c10 = w->temp_c10;
	r.rh10 = w->rh10;
	r.baro_hpa10 = wx_baro(w, f);
	return aprs_build_weather(&r, aprs_s.info, sizeof(aprs_s.info));
}
#endif

static void note_info(size_t n)
{
	size_t k = n < sizeof(aprs_s.v.last_info) - 1u ? n : sizeof(aprs_s.v.last_info) - 1u;
	memcpy(aprs_s.v.last_info, aprs_s.info, k);
	aprs_s.v.last_info[k] = '\0';
}

bool aprs_ax25_beacon(const position_fix_t *f, bool rf)
{
	bool any;
#if CONFIG_WEATHER
	weather_t w;
	bool wx = rf && aprs_s.block == APRS_OK && wx_due(&w);
	bool wx_own = wx && aprs_s.me.ssid == APRS_WX_SSID;	// we are the weather station: the beacon is the report
	size_t n = wx_own ? build_wx(f, &w) : build_beacon(f);
#else
	size_t n = build_beacon(f);
#endif
	if (n == 0) {
		return false;
	}
	note_info(n);
	bool queued = rf && aprs_s.block == APRS_OK &&
		      queue_frame(K_BEACON, rf_path(), aprs_s.info, n);
	any = queued;
	if (aprs_s.cfg.to_is && aprs_s.cfg.kiss && aprs_s.me_ok) {
		own_to_is(aprs_s.info, n);
		any = true;
	}
#if CONFIG_WEATHER
	// The weather report beside the beacon, in the same transmission (the queue holds two frames)
	if (wx && (wx_own ? queued : ((n = build_wx(f, &w)) != 0 &&
				      queue_frame_ssid(K_BEACON, APRS_WX_SSID, rf_path(),
						       aprs_s.info, n)))) {
		aprs_s.wx_ms = aprs_s.now != 0 ? aprs_s.now : 1;
		aprs_s.v.wx_sent++;
		any = true;
	}
#endif
	return any;
}

bool aprs_ax25_can_send(void)
{
	return aprs_s.block == APRS_OK || (aprs_s.cfg.to_is && aprs_s.cfg.kiss);
}

void aprs_ax25_view(aprs_view_t *v)
{
	v->block = aprs_s.block;
	v->call[0] = '\0';
	if (aprs_s.me_ok) {
		ax25_addr_format(&aprs_s.me, false, v->call);
	}
	v->stations = 0;
	v->messages = 0;
	v->unread = 0;
#if CONFIG_APRS_RX
	v->stations = aprs_s.nst;
	v->messages = aprs_s.nmsg;
	for (uint8_t i = 0; i < aprs_s.nmsg; i++) {
		v->unread = (uint8_t)(v->unread + (aprs_s.msgs[i].read ? 0u : 1u));
	}
#endif
}

void aprs_ax25_init(uint32_t now_ms)
{
	aprs_s.host_tokens = HOST_BURST;
	aprs_s.host_refill_ms = now_ms;
	aprs_s.msg_seq = (uint16_t)(now_ms % 900u);
}

void aprs_ax25_poll(uint32_t now_ms)
{
	LOCK();
	bool writing = aprs_s.cp_writing;
	UNLOCK();
	if (writing) {
		return;		// the serial it moves is looked at once the job is done
	}
	if (codeplug_serial() != aprs_s.cp_serial || now_ms - aprs_s.ident_ms >= IDENT_CHECK_MS * 12u) {
		aprs_ax25_identity();
	}
}

void aprs_ax25_tick(uint32_t now_ms)
{
	while (aprs_s.host_tokens < HOST_BURST && now_ms - aprs_s.host_refill_ms >= HOST_REFILL_MS) {
		aprs_s.host_tokens++;
		aprs_s.host_refill_ms += HOST_REFILL_MS;
	}
	if (aprs_s.host_tokens >= HOST_BURST) {
		aprs_s.host_refill_ms = now_ms;
	}
#if CONFIG_APRS_RX
	aprs_dedup_expire(&aprs_s.dedup_gate, now_ms, APRS_DEDUP_MS);
	aprs_dedup_expire(&aprs_s.dedup_digi, now_ms, APRS_DEDUP_MS);
	aprs_dedup_expire(&aprs_s.dedup_is, now_ms, APRS_DEDUP_MS);
	bool expired = false;
	for (uint8_t i = 0; i < aprs_s.nst; i++) {
		if (aprs_s.st[i].has_pos && now_ms - aprs_s.st[i].pos_ms >= STATION_POS_MS) {
			aprs_s.st[i].has_pos = false;
			expired = true;
		}
	}
	if (expired) {
		aprs_changed();
	}
#endif
	uint8_t block = rf_block();
	if (block != aprs_s.block) {
		aprs_s.block = block;
		aprs_changed();
	}
}

// --- The messages list (lock held). Heard messages for us; with CONFIG_PACKET ours too, with how they went ---

static void msg_changed(void)
{
#if CONFIG_PACKET
	aprs_s.msg_serial++;
#endif
}

#if CONFIG_APRS_RX
// A new entry at the top, cleared; the oldest goes when the list is full
static aprs_msg_t *msg_new(void)
{
	if (aprs_s.nmsg < APRS_MESSAGES) {
		aprs_s.nmsg++;
	}
	memmove(&aprs_s.msgs[1], &aprs_s.msgs[0], (size_t)(aprs_s.nmsg - 1u) * sizeof(aprs_msg_t));
	aprs_msg_t *m = &aprs_s.msgs[0];
	memset(m, 0, sizeof(*m));
	msg_changed();
	return m;
}
#endif

// Our message's entry, still being sent, gets how it went
static void out_state(uint8_t state)
{
#if CONFIG_PACKET
	for (uint8_t i = 0; i < aprs_s.nmsg; i++) {
		aprs_msg_t *m = &aprs_s.msgs[i];
		if (m->state == APRS_MS_SENDING && m->ms == aprs_s.out.ms && strcmp(m->from, aprs_s.out.to) == 0) {
			m->state = state;
			msg_changed();
			return;
		}
	}
#else
	(void)state;
#endif
}

void aprs_ax25_service(void)
{
	// This half's view fields first: the returns below leave them set
	aprs_s.v.freq_hz = aprs_cfg_freq(&aprs_s.cfg);
	aprs_s.v.block = aprs_s.block;
	aprs_s.v.msg_pending = aprs_s.out.active;
	aprs_s.v.msg_tries = aprs_s.out.tries;
	aprs_s.v.msg_acked = aprs_s.out.acked;
	if (!aprs_s.out.active || (int32_t)(aprs_s.now - aprs_s.out.next_ms) < 0) {
		return;
	}
	if (aprs_s.out.acked || aprs_s.out.tries >= APRS_MSG_TRIES) {	// even when blocked: nothing is left to send
		aprs_s.out.active = false;
		out_state(aprs_s.out.acked ? APRS_MS_DELIVERED : APRS_MS_FAILED);
		aprs_changed();
		return;
	}
	if (aprs_s.block != APRS_OK) {
		return;
	}
	size_t n = aprs_build_message(aprs_s.out.to, aprs_s.out.text, aprs_s.out.msgno, aprs_s.info, sizeof(aprs_s.info));
	if (n != 0 && queue_frame(K_MSG, rf_path(), aprs_s.info, n)) {
		own_to_is(aprs_s.info, n);
		aprs_s.out.tries++;
		aprs_s.out.next_ms = aprs_s.now + (MSG_RETRY_MS << (aprs_s.out.tries - 1u));
		if (!aprs_s.out.want_ack) {
			aprs_s.out.active = false;
			out_state(APRS_MS_SENT);
		}
		aprs_changed();
	}
}

// --- Receive ---

#if CONFIG_APRS_RX
static void addr_text(const ax25_addr_t *x, char *out)
{
	ax25_addr_format(x, false, out);
}

_Static_assert(sizeof(aprs_station_t) <= 60u, "aprs_station_t has padding again");

static aprs_station_t *station_find(const char *call)
{
	for (uint8_t i = 0; i < aprs_s.nst; i++) {
		if (strcmp(aprs_s.st[i].call, call) == 0) {
			return &aprs_s.st[i];
		}
	}
	return NULL;
}

#if CONFIG_APRS_IGATE
// The iGate rules' view of the station list
static bool heard(const char *call, uint8_t ssid, uint32_t secs, bool direct_only)
{
	char key[AX25_CALL_LEN + 4];
	ax25_addr_t x;
	memset(&x, 0, sizeof(x));
	memcpy(x.call, call, strnlen(call, AX25_CALL_LEN));
	x.ssid = ssid;
	addr_text(&x, key);
	const aprs_station_t *s = station_find(key);
	return s != NULL && (!direct_only || s->direct) && (aprs_s.now - s->heard_ms) / 1000u < secs;
}

static bool heard_direct(const char *call, uint8_t ssid, uint32_t secs, void *ctx)
{
	(void)ctx;
	return heard(call, ssid, secs, true);
}

static bool heard_rf(const char *call, uint8_t ssid, uint32_t secs, void *ctx)
{
	(void)ctx;
	return heard(call, ssid, secs, false);
}
#endif

// The station's entry, moved to the top (a new one at the top, the oldest dropped when full)
static aprs_station_t *station_touch(const char *call)
{
	aprs_station_t *s = station_find(call);
	if (s == NULL) {
		if (aprs_s.nst < APRS_STATIONS) {
			aprs_s.nst++;
		}
		memmove(&aprs_s.st[1], &aprs_s.st[0], (size_t)(aprs_s.nst - 1u) * sizeof(aprs_station_t));
		s = &aprs_s.st[0];
		memset(s, 0, sizeof(*s));
		memcpy(s->call, call, strnlen(call, sizeof(s->call) - 1u));
	} else if (s != &aprs_s.st[0]) {
		aprs_station_t t = *s;	// most recent first
		memmove(&aprs_s.st[1], &aprs_s.st[0], (size_t)(s - &aprs_s.st[0]) * sizeof(aprs_station_t));
		aprs_s.st[0] = t;
		s = &aprs_s.st[0];
	}
	return s;
}

static void (*heard_hook)(const char *call, int32_t lat, int32_t lon, uint16_t course, bool direct, uint32_t now_ms);

void aprs_set_heard_hook(void (*fn)(const char *call, int32_t lat, int32_t lon, uint16_t course, bool direct,
				   uint32_t now_ms))
{
	heard_hook = fn;
}

#if CONFIG_WEATHER
// A heard station's weather for the weather service (lock held, after station_update): its report, and where the
// station is: the report's position, else the last one heard from it. Not our own reports from SSID 13 coming back
// through a digipeater
static bool wx_heard(const ax25_frame_t *f, const aprs_parsed_t *p, weather_report_t *r)
{
	aprs_wx_report_t w;
	if (!aprs_parse_weather(p, &w)) {
		return false;
	}
	if (aprs_s.me_ok && aprs_s.cfg.wx == APRS_WX_STATION && f->src.ssid == APRS_WX_SSID &&
	    strcmp(f->src.call, aprs_s.me.call) == 0) {
		return false;
	}
	char call[AX25_CALL_LEN + 4];
	addr_text(&f->src, call);
	memset(r, 0, sizeof(*r));
	size_t k = strnlen(call, sizeof(r->call) - 1u);
	memcpy(r->call, call, k);
	r->alt_m = WEATHER_ALT_NONE;
	const aprs_station_t *s = station_find(call);
	if (p->has_pos) {
		r->pos = true;
		r->lat = p->pos.lat;
		r->lon = p->pos.lon;
		r->alt_m = p->pos.alt_m == APRS_ALT_NONE ? WEATHER_ALT_NONE : p->pos.alt_m;
	} else if (s != NULL && s->has_pos) {
		r->pos = true;
		r->lat = s->lat;
		r->lon = s->lon;
	}
	r->temp_c10 = w.temp_c10;	// both INT16_MIN when unknown
	r->rh10 = w.rh10;
	r->baro_hpa10 = w.baro_hpa10;
	r->wind_from = w.wind_from == APRS_COURSE_NONE ? WEATHER_U16_NONE : w.wind_from;
	r->wind_dms = w.wind_mph == APRS_SPEED_NONE ? WEATHER_U16_NONE :
		      (uint16_t)(((uint32_t)w.wind_mph * 44704u + 5000u) / 10000u);	// mph to 0.1 m/s
	return true;
}
#endif

static void station_update(const ax25_frame_t *f, const aprs_parsed_t *p)
{
	char call[AX25_CALL_LEN + 4];
	addr_text(&f->src, call);
	aprs_station_t *s = station_touch(call);
	bool direct = true;
	for (uint8_t i = 0; i < f->ndigi; i++) {
		if (f->digi[i].h) {
			direct = false;
		}
	}
	bool pos = p->has_pos && p->type != APRS_T_OBJECT && p->type != APRS_T_ITEM;
	bool moved = pos && (!s->has_pos || s->lat != p->pos.lat || s->lon != p->pos.lon);
	bool again = pos && (moved || aprs_s.now - s->pos_ms >= APRS_HEARD_REPEAT_MS);
	bool now_direct = pos && direct && !s->pos_direct;	// heard direct where it had come only through a digipeater
	if (pos && (direct || moved)) {
		s->pos_direct = direct;	// a digipeater's copy of a position heard direct keeps it
	}
	s->heard_ms = aprs_s.now;
	s->direct = direct;
	s->type = p->type;
	s->count++;
	if (p->has_pos && p->type != APRS_T_OBJECT && p->type != APRS_T_ITEM) {	// an object's position isn't its sender's
		s->has_pos = true;
		s->lat = p->pos.lat;
		s->lon = p->pos.lon;
		s->pos_ms = aprs_s.now;
		s->sym_table = p->pos.sym_table;
		s->sym_code = p->pos.sym_code;
		s->course = p->pos.course;
		s->speed_kn = p->pos.speed_kn;
	}
	if (p->text != NULL && p->type != APRS_T_MESSAGE) {
		size_t k = p->text_len < sizeof(s->text) - 1u ? p->text_len : sizeof(s->text) - 1u;
		memcpy(s->text, p->text, k);
		s->text[k] = '\0';
	}
	if ((again || now_direct) && heard_hook != NULL) {
		heard_hook(s->call, s->lat, s->lon, s->course, direct, aprs_s.now);
	}
}

void aprs_dmr_heard(uint32_t id, const char *alias, int32_t lat, int32_t lon, uint32_t now_ms)
{
	// The alias's first word when it is a callsign, else the DMR ID (AX.25 calls are 6 characters plus the SSID)
	char call[AX25_CALL_LEN + 4];
	size_t n = 0;
	while (alias != NULL && alias[n] != '\0' && alias[n] != ' ' && n < AX25_CALL_LEN) {
		call[n] = alias[n] >= 'a' && alias[n] <= 'z' ? (char)(alias[n] - 32) : alias[n];
		n++;
	}
	call[n] = '\0';
	if (n == 0 || (alias[n] != '\0' && alias[n] != ' ') || !aprs_callsign_ok(call)) {
		uint32_t v = id % 100000000u;
		char d[9];
		uint8_t k = 0;
		do {
			d[k++] = (char)('0' + v % 10u);
			v /= 10u;
		} while (v != 0 && k < 8);
		for (n = 0; n < k; n++) {
			call[n] = d[k - 1u - n];
		}
		call[n] = '\0';
	}
	LOCK();
	aprs_s.now = now_ms;
	aprs_station_t *s = station_find(call);
	bool same = s != NULL && s->has_pos && s->lat == lat && s->lon == lon && now_ms - s->heard_ms < 30000u;
	if (!same) {
		s = station_touch(call);
		s->heard_ms = now_ms;
		s->direct = true;
		s->type = APRS_T_POSITION;
		s->count++;
		s->has_pos = true;
		s->pos_direct = false;	// DMR, not APRS heard on RF
		s->lat = lat;
		s->lon = lon;
		s->pos_ms = now_ms;
		s->sym_table = '/';
		s->sym_code = '[';
		s->course = s->speed_kn = 0xFFFFu;
		memcpy(s->text, "DMR", 4);
		aprs_s.v.stations = aprs_s.nst;
		aprs_changed();
	}
	UNLOCK();
}

static void message_in(const ax25_frame_t *f, const aprs_parsed_t *p)
{
	char from[AX25_CALL_LEN + 4], me[AX25_CALL_LEN + 4];
	addr_text(&f->src, from);
	addr_text(&aprs_s.me, me);
	if (strcmp(p->addressee, me) != 0) {
		return;
	}
	if (p->ack || p->rej) {
		if (aprs_s.out.active && strcmp(aprs_s.out.to, from) == 0 && strcmp(aprs_s.out.msgno, p->msgno) == 0) {
			aprs_s.out.acked = p->ack;
			if (p->rej) {
				aprs_s.out.active = false;
				out_state(APRS_MS_REJECTED);
			} else {
				aprs_s.out.next_ms = aprs_s.now;
				out_state(APRS_MS_DELIVERED);
			}
			aprs_changed();
		}
		return;
	}
	bool dup = false;
	for (uint8_t i = 0; i < aprs_s.nmsg; i++) {
		if (aprs_s.msgs[i].state == APRS_MS_IN && strcmp(aprs_s.msgs[i].from, from) == 0 && p->msgno[0] != '\0' &&
		    strcmp(aprs_s.msgs[i].msgno, p->msgno) == 0 && aprs_s.now - aprs_s.msgs[i].ms < MSG_DUP_MS * 20u) {
			dup = true;	// a retry: acked again, not stored again
		}
	}
	if (!dup) {
		aprs_msg_t *m = msg_new();
		memcpy(m->from, from, sizeof(from));
		size_t k = p->text_len < sizeof(m->text) - 1u ? p->text_len : sizeof(m->text) - 1u;
		memcpy(m->text, p->text, k);
		memcpy(m->msgno, p->msgno, sizeof(m->msgno));
		m->ms = aprs_s.now;
		aprs_s.v.msg_serial++;
		aprs_s.v.last_msg_ms = aprs_s.now;
		memcpy(aprs_s.v.last_msg_from, from, sizeof(aprs_s.v.last_msg_from));
		aprs_changed();
	}
	if (p->msgno[0] != '\0' && aprs_s.block == APRS_OK) {
		size_t n = aprs_build_ack(from, p->msgno, false, aprs_s.info, sizeof(aprs_s.info));
		if (n != 0) {
			queue_frame(K_ACK, rf_path(), aprs_s.info, n);
		}
	}
}

// A third-party packet ("}SRC>DST,PATH:info", APRS101 chapter 17): how an iGate puts APRS-IS traffic on RF, so
// messages from Internet stations and the acks of ours to them arrive this way. The message inside is from SRC: kept,
// matched and acked as SRC's. Only messages are taken; the station list keeps the iGate, the station actually heard,
// since an Internet station must not count as heard on RF for the iGate rules. One level, no nesting
static void third_party_in(const ax25_frame_t *f)
{
	ax25_frame_t in;
	aprs_parsed_t q;
	if (f->info_len < 2 || !ax25_from_tnc2((const char *)f->info + 1, f->info_len - 1u, &in) || in.info_len == 0 ||
	    ax25_addr_equal(&in.src, &aprs_s.me)) {
		return;
	}
	aprs_parse(&in.dst, in.info, in.info_len, &q);
	if (q.type == APRS_T_MESSAGE) {
		message_in(&in, &q);
	}
}

void aprs_rx_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	ax25_frame_t f;
	aprs_parsed_t p;
	bool ok = ax25_decode(frame, n, &f) && f.control == AX25_CONTROL_UI && f.pid == AX25_PID_NONE;
	LOCK();
	aprs_s.now = now_ms;
	if (!ok) {
		aprs_s.v.rx_bad++;
		UNLOCK();
		return;
	}
	aprs_s.v.rx_frames++;
	host_emit(KISS_CMD_DATA, frame, n);
	if (aprs_s.me_ok && ax25_addr_equal(&f.src, &aprs_s.me)) {
		UNLOCK();
		return;		// our own packet, digipeated back
	}
	aprs_parse(&f.dst, f.info, f.info_len, &p);
	station_update(&f, &p);
#if CONFIG_WEATHER
	weather_report_t wr;
	bool wx = wx_heard(&f, &p, &wr);
#endif
	if (p.type == APRS_T_MESSAGE && aprs_s.me_ok) {
		message_in(&f, &p);
	}
	if (p.type == APRS_T_THIRD_PARTY && aprs_s.me_ok) {
		third_party_in(&f);
	}
	if (aprs_s.cfg.igate && aprs_s.cfg.kiss && aprs_s.me_ok && CONFIG_APRS_IGATE &&
	    aprs_igate_rf_to_is(&aprs_s.dedup_gate, &f, &aprs_s.me, now_ms, aprs_s.gate, sizeof(aprs_s.gate)) == APRS_GATE_OK) {
		host_is_line(aprs_s.gate, strlen(aprs_s.gate));
		aprs_s.v.igated++;
	}
	if (aprs_s.cfg.digi != APRS_DIGI_OFF && aprs_s.me_ok && aprs_s.block == APRS_OK) {
		ax25_frame_t out;
		uint8_t buf[AX25_FRAME_MAX];
		if (aprs_digi(&aprs_s.dedup_digi, &f, &out, &aprs_s.me, aprs_s.cfg.digi, now_ms)) {
			size_t k = ax25_encode(&out, buf, sizeof(buf));
			if (k != 0 && queue_raw(K_DIGI, buf, k)) {
				aprs_s.v.digi_sent++;
			}
		}
	}
	aprs_changed();
	UNLOCK();
#if CONFIG_WEATHER
	if (wx) {
		weather_aprs(&wr, now_ms);
	}
#endif
}

static void demod_frame(const uint8_t *frame, size_t n, void *ctx)
{
	(void)ctx;
#if CONFIG_PACKET
	pkt_heard(frame, n);
	if (!aprs_s.rx_aprs) {
		return;		// packet mode's channel: its frames are the computer's alone
	}
#endif
	aprs_rx_frame(frame, n, aprs_s.now);
}

#if CONFIG_TROPO_LINK
static void link_frame(const uint8_t *frame, size_t n, void *ctx)
{
	(void)ctx;
	if (aprs_s.rx_aprs && aprs_s.cfg.link) {	// not while the modem runs for data mode alone
		aprs_rx_frame(frame, n, aprs_s.now);
	}
}
#endif

void aprs_rx_audio(const int16_t *s, size_t n, uint32_t now_ms)
{
	aprs_s.now = now_ms;
	for (size_t i = 0; i < n; i++) {
		uint16_t m = (uint16_t)(s[i] < 0 ? -(int32_t)s[i] : s[i]);
		if (m > aprs_s.rx_peak) {
			aprs_s.rx_peak = m;
		}
	}
#if CONFIG_TROPO_LINK
	if (aprs_s.rx_link) {
		klink_rx_audio(s, n);
		return;
	}
#endif
	afsk_demod(&aprs_s.demod, s, n);
}

// The receive audio: the board's own AFSK receive path, else FM receive audio on the shared PCM stream (boards whose
// audio tap has AUDIO_TAP_FM_RX: 8 kHz, audio_mux.h)
static bool rx_by_board(void)
{
	const hal_afsk_t *h = board.afsk;
	return h != NULL && h->rx_start != NULL && h->rx_read != NULL;
}

static bool rx_by_stream(void)
{
	return board.audio != NULL && board.audio_tap != NULL && (board.audio_tap->caps & AUDIO_TAP_FM_RX) != 0;
}

// A start the board refused (no memory, its audio path busy) is tried again this much later, not on every tick: each
// try routes the receiver and back
#define RX_RETRY_MS	1000u

// Stop the receive path now (radio task). The radio core calls it before it tunes away from the APRS frequency: the
// path holds the board's FM receive audio (on the HR_C7000 the copy interrupt, which air_take refuses to share), and
// the service below would only let go of it later in the same poll, after a P25, NXDN or YSF engine's start had failed
void aprs_rx_release(void)
{
	if (!aprs_s.rx_running) {
		return;
	}
	if (rx_by_board()) {
		if (board.afsk->rx_stop != NULL) {
			board.afsk->rx_stop();
		}
	} else {
		audio_mux_aprs_rx(false);
	}
#if CONFIG_TROPO_LINK
	klink_rx_stop();	// its memory back to the heap
#endif
	aprs_s.rx_running = false;
}

uint32_t aprs_rx_freq(void)
{
	return aprs_s.cfg.rx_on && aprs_can_receive() ? aprs_cfg_freq(&aprs_s.cfg) : 0u;
}

uint32_t aprs_mute_hz(void)
{
	return aprs_s.cfg.mute ? aprs_cfg_freq(&aprs_s.cfg) : 0u;
}

// The receive path: on while receiving FM with the setting on (radio task, outside the lock)
void aprs_ax25_rx_service(const aprs_radio_t *r, uint32_t now_ms)
{
	const hal_afsk_t *h = board.afsk;
	bool own = rx_by_board();
	bool on_aprs = aprs_s.cfg.rx_on && r->rx_hz == aprs_cfg_freq(&aprs_s.cfg);
	// Packet mode listens on the FM channel the radio is on, whatever its frequency (docs/spec/packet.md)
	bool want = r->fm_rx && r->rx_hz != 0 && (on_aprs || aprs_pkt_active()) && (own || rx_by_stream());
	aprs_s.rx_aprs = on_aprs;
	uint32_t rate = own ? h->rx_rate_hz : 8000u;
#if CONFIG_TROPO_LINK
	// Data mode (a computer on the cable keeps it on): the link's modem on the link's channel whatever APRS's own
	// switches say. The frames it hears go to APRS only where APRS listens on the link itself (link_frame)
	// "On the link's channel" is the channel's doing, not the moment's: it holds through our own transmissions (an
	// acknowledgement, a burst) and the return from them, so a computer asking then isn't told the radio has left
	aprs_s.link_on_ch = r->fm_ch && r->rx_hz == aprs_s.cfg.link_hz;
	bool data = klink_data_active(now_ms) && aprs_s.link_on_ch && r->fm_rx;
	want = want || (data && (own || rx_by_stream()));
	// The Tropo link's modem on its channel, unless packet mode wants AFSK's on the channel the radio is on
	bool link = ((on_aprs && aprs_s.cfg.link) || data) && !aprs_pkt_active();
	if (aprs_s.rx_running && aprs_s.rx_link != link) {
		aprs_rx_release();	// the other modem: started below
	}
#endif
	// The wait only after a refusal: an old rx_retry_ms compared 24.8 days later would read as in the future
	if (want && !aprs_s.rx_running && (!aprs_s.rx_retry_wait || (int32_t)(now_ms - aprs_s.rx_retry_ms) >= 0)) {
		aprs_s.rx_peak = 0;
		bool ok;
#if CONFIG_TROPO_LINK
		aprs_s.rx_link = link;
		if (link) {
			// Its modem runs at 8 kHz only; its memory from the heap, as long as it listens
			ok = rate == KLINK_RATE && klink_rx_start(link_frame, NULL);
		} else
#endif
		{
			// A rate over AFSK_RATE_MAX fails the init: counted and retried later, as a refused start
			ok = afsk_demod_init(&aprs_s.demod, rate, demod_frame, NULL);
		}
		if (ok && own) {
			ok = h->rx_start();
		} else if (ok) {
			audio_mux_aprs_rx(true);
		}
		aprs_s.rx_running = ok;
		aprs_s.rx_retry_wait = !ok;
		if (!ok) {
#if CONFIG_TROPO_LINK
			klink_rx_stop();
#endif
			aprs_s.rx_start_fails++;
			aprs_s.rx_retry_ms = now_ms + RX_RETRY_MS;
		}
	} else if (!want && aprs_s.rx_running) {
		aprs_rx_release();
	}
	if (!want) {
		aprs_s.rx_retry_wait = false;	// a refusal's wait is for the try it followed, not a later one
	}
	if (aprs_s.rx_running && own) {
		int16_t buf[64];	// 8 ms at 8 kHz; the mux's audio is read in place
		uint16_t k;
		while ((k = h->rx_read(buf, (uint16_t)(sizeof(buf) / sizeof(buf[0])))) != 0) {
			aprs_rx_audio(buf, k, now_ms);
		}
	} else if (aprs_s.rx_running) {
		const int16_t *pcm;
		uint32_t k;
		while ((k = audio_mux_aprs_peek(&pcm)) != 0) {
			k = k < RX_SPAN ? k : RX_SPAN;	// the writer gets the space back a span at a time, as before
			aprs_rx_audio(pcm, k, now_ms);
			audio_mux_aprs_consume(k);
		}
	}
}
#endif

bool aprs_can_receive(void)
{
#if CONFIG_APRS_RX
	return rx_by_board() || rx_by_stream();
#else
	return false;
#endif
}

#if CONFIG_APRS_RX
void aprs_rx_stats(aprs_rx_stats_t *out)
{
	out->peak = aprs_s.rx_peak;
	out->bits = aprs_s.demod.bits;
	out->frames = aprs_s.demod.frames;
	out->fcs_errors = afsk_demod_fcs_errors(&aprs_s.demod);
	out->aborts = afsk_demod_aborts(&aprs_s.demod);
	out->start_fails = aprs_s.rx_start_fails;
}
#endif

bool aprs_rx_listening(void)
{
#if CONFIG_APRS_RX
	return aprs_s.rx_running;
#else
	return false;
#endif
}

// The queue's first frame is packet mode's (lock held): a transmission carries one kind, on its own channel
static bool head_pkt(void)
{
#if CONFIG_PACKET
	return aprs_s.qn > 0 && q_kind(0) == K_PKT;
#else
	return false;
#endif
}

// The queue's first frame may go (lock held): APRS's when nothing blocks APRS, packet mode's on the channel it was
// queued for (the tick takes it out when the radio left it)
static bool head_ready(void)
{
	if (aprs_s.qn == 0) {
		return false;
	}
#if CONFIG_PACKET
	if (head_pkt()) {
		return aprs_s.me_ok && aprs_s.pkt_q_hz != 0;
	}
#endif
	return aprs_s.block == APRS_OK;
}

#if CONFIG_TROPO_LINK
// Data mode's job waiting for the air (klink.h), while the radio core has none of ours
static uint8_t link_waiting(void)
{
	return aprs_s.taken == 0 && aprs_s.link_job == KLINK_JOB_NONE ? klink_data_pending() : (uint8_t)KLINK_JOB_NONE;
}
#endif

bool aprs_rf_pending(void)
{
	LOCK();
	bool p = head_ready() && aprs_s.taken == 0 && (int32_t)(aprs_s.now - aprs_s.rf_next_ms) >= 0;
#if CONFIG_TROPO_LINK
	p = p && aprs_s.link_job == KLINK_JOB_NONE;
	// The computer's burst: with the radio on the link's channel, where its acknowledgement will come
	if (!p && aprs_s.link_on_ch && (int32_t)(aprs_s.now - aprs_s.link_next_ms) >= 0 &&
	    link_waiting() == KLINK_JOB_BURST) {
		p = true;
	}
#endif
	UNLOCK();
	return p;
}

bool aprs_rf_ack_pending(void)
{
#if CONFIG_TROPO_LINK
	LOCK();
	bool p = link_waiting() == KLINK_JOB_ACK;
	UNLOCK();
	return p;
#else
	return false;
#endif
}

#if CONFIG_TROPO_LINK
// The computer asks for the link's data mode, or how it stands (any task). The callsign is APRS's: with none set
// nothing is taken for us and nothing of the computer's goes out
void aprs_link_poll(uint8_t ask, aprs_link_status_t *st, uint32_t now_ms)
{
	memset(st, 0, sizeof(*st));
	LOCK();
	if (aprs_s.me_ok) {
		ax25_addr_format(&aprs_s.me, false, st->call);
	}
	st->hz = aprs_s.cfg.link_hz;
	st->on_channel = aprs_s.link_on_ch;
	st->rx = aprs_s.rx_running && aprs_s.rx_link;
	UNLOCK();
	if (ask == APRS_LINK_ASK_ON) {
		(void)klink_data_ask(true, st->call, now_ms);	// no memory just now: the status says it is off
	} else if (ask == APRS_LINK_ASK_OFF) {
		(void)klink_data_ask(false, NULL, now_ms);
	}
	klink_data_status(&st->d);
	klink_stats_t k;
	klink_stats(&k);
	st->headers = k.headers;
	st->blocks = k.blocks;
	st->bad = k.bad;
	st->sent = k.sent;
}
#endif

#if CONFIG_TROPO_LINK
// The queue's first frame as a Tropo link burst (lock held): one frame a transmission, its PCM made as the tones'
// path asks (klink.h). A frame the link can't carry is dropped, as one too long for the tones; with no memory just now
// it waits a second
static bool link_take(aprs_rf_job_t *job, uint32_t now_ms)
{
	uint16_t len = q_len(0);
	const uint8_t *frame = &aprs_s.q[QUEUE_HDR];
	ax25_frame_t f;
	char src[AX25_CALL_LEN + 4];
	klink_tx_result_t r = KLINK_TX_REFUSED;
	if (ax25_decode(frame, len, &f)) {
		ax25_addr_format(&f.src, false, src);	// the frame's own source: a weather report's SSID too
		r = klink_tx_begin(src, frame, len, (uint16_t)(aprs_s.cfg.txdelay * 10u), now_ms);
	}
	if (r != KLINK_TX_OK) {
		if (r == KLINK_TX_NO_MEMORY) {
			aprs_s.rf_next_ms = now_ms + 1000u;
		} else {
			queue_drop(1);
			aprs_s.v.rf_failed++;
			aprs_changed();
		}
		return false;
	}
	aprs_s.taken = 1;
	job->hz = aprs_s.cfg.link_hz;
	job->narrow = false;	// +-4 kHz: a 25 kHz channel
	job->pkt = false;
	job->level = klink_level(aprs_s.cfg.level);
	job->tones = NULL;
	job->nbits = 0;
	job->pcm = klink_tx_fill;
	job->pcm_ctx = NULL;
	aprs_s.v.rf_active = true;
	aprs_changed();
	return true;
}
#endif

#if CONFIG_TROPO_LINK
// Data mode's job as the radio core's (lock held): the acknowledgement at once, the computer's burst as any frame of
// ours. With no memory for it just now a burst waits a second; an acknowledgement is dropped (its sender asks again)
static bool link_data_take(aprs_rf_job_t *job, uint8_t which, uint32_t now_ms)
{
	uint16_t leadin = which == KLINK_JOB_ACK ? (uint16_t)KLINK_ACK_LEADIN_MS : (uint16_t)(aprs_s.cfg.txdelay * 10u);
	klink_tx_result_t r = klink_data_take(which, leadin, now_ms);
	if (r != KLINK_TX_OK) {
		if (r == KLINK_TX_NO_MEMORY && which == KLINK_JOB_BURST) {
			aprs_s.link_next_ms = now_ms + 1000u;
		} else if (r == KLINK_TX_NO_MEMORY) {
			klink_data_done(which, false);
		}
		return false;
	}
	aprs_s.link_job = which;
	job->hz = aprs_s.cfg.link_hz;
	job->narrow = false;	// +-4 kHz: a 25 kHz channel
	job->pkt = false;
	job->level = klink_level(aprs_s.cfg.level);
	job->tones = NULL;
	job->nbits = 0;
	job->pcm = klink_tx_fill;
	job->pcm_ctx = NULL;
	job->at_once = which == KLINK_JOB_ACK;
	aprs_s.v.rf_active = true;
	aprs_changed();
	return true;
}
#endif

bool aprs_rf_take(aprs_rf_job_t *job, uint32_t now_ms)
{
	LOCK();
	aprs_s.now = now_ms;
	job->at_once = false;
#if CONFIG_TROPO_LINK
	// Data mode: its acknowledgement before anything; its burst when no frame of APRS's is ready
	uint8_t which = link_waiting();
	bool aprs_ready = head_ready() && aprs_s.taken == 0 && (int32_t)(now_ms - aprs_s.rf_next_ms) >= 0;
	if (which == KLINK_JOB_ACK || (which == KLINK_JOB_BURST && !aprs_ready && aprs_s.link_on_ch &&
				       (int32_t)(now_ms - aprs_s.link_next_ms) >= 0)) {
		bool ok = link_data_take(job, which, now_ms);
		UNLOCK();
		return ok;
	}
	if (aprs_s.link_job != KLINK_JOB_NONE) {
		UNLOCK();
		return false;
	}
#endif
	if (!head_ready() || aprs_s.taken != 0) {
		UNLOCK();
		return false;
	}
	bool pkt = head_pkt();
#if CONFIG_TROPO_LINK
	if (!pkt && aprs_s.cfg.link) {	// packet mode's frames stay AFSK, on their own channel
		bool ok = link_take(job, now_ms);
		UNLOCK();
		return ok;
	}
#endif
	uint16_t flags = hdlc_flags_for_ms((uint16_t)(aprs_s.cfg.txdelay * 10u), AFSK_BAUD, MIN_FLAGS);
	hdlc_enc_t e;
	uint8_t n = 0;
	for (;;) {
		hdlc_enc_init(&e, aprs_s.tones, sizeof(aprs_s.tones));
		bool ok = hdlc_enc_flags(&e, flags);
		n = 0;
		// Frames back to back, one flag between them, as many as fit with the tail. A flag leaves the NRZI level as
		// it found it and resets the stuffing count, so taking the tail's extra flags back off is exact
		size_t at = 0;
		while (ok && n < aprs_s.qn) {
#if CONFIG_PACKET
			if ((q_kind(at) == K_PKT) != pkt) {
				break;		// another kind: another channel, another transmission
			}
#endif
			hdlc_enc_t keep = e;
			uint16_t len = q_len(at);
			if (!hdlc_enc_frame(&e, &aprs_s.q[at + QUEUE_HDR], len) || !hdlc_enc_flags(&e, TAIL_FLAGS)) {
				e = keep;
				break;
			}
			e.nbits -= 8u * (TAIL_FLAGS - 1u);
			at += QUEUE_HDR + len;
			n++;
		}
		if (n > 0 || flags <= MIN_FLAGS) {
			break;
		}
		flags = MIN_FLAGS;	// a long preamble and a long frame: shorten the preamble
	}
	if (n == 0) {
		queue_drop(1);		// can't fit at all
#if CONFIG_PACKET
		if (pkt) {
			aprs_s.pkt_failed++;
		} else
#endif
		{
			aprs_s.v.rf_failed++;
		}
		aprs_changed();
		UNLOCK();
		return false;
	}
	hdlc_enc_flags(&e, TAIL_FLAGS - 1u);	// room checked above
	aprs_s.taken = n;
	job->hz = aprs_cfg_freq(&aprs_s.cfg);
	job->narrow = aprs_s.cfg.narrow;
	job->pkt = pkt;
#if CONFIG_PACKET
	if (pkt) {
		job->hz = aprs_s.pkt_q_hz;	// the channel packet mode queued them for
		job->narrow = aprs_s.pkt_q_narrow;
	}
#endif
	job->level = aprs_s.cfg.level;
	job->tones = aprs_s.tones;
	job->nbits = (uint16_t)e.nbits;
	job->pcm = NULL;
	job->pcm_ctx = NULL;
	aprs_s.v.rf_active = true;
	aprs_changed();
	UNLOCK();
	return true;
}

void aprs_rf_done(aprs_rf_result_t r, uint32_t now_ms)
{
	LOCK();
	aprs_s.now = now_ms;
#if CONFIG_TROPO_LINK
	klink_tx_end();		// a link burst's memory (the tones' path has stopped)
	if (aprs_s.link_job != KLINK_JOB_NONE) {
		// Data mode's: the computer hears how its burst went and sends again itself; APRS's queue is as it was
		klink_data_done(aprs_s.link_job, r == APRS_RF_SENT);
		aprs_s.link_job = KLINK_JOB_NONE;
		aprs_s.v.rf_active = false;
		aprs_changed();
		UNLOCK();
		return;
	}
#endif
	// Packet mode's frames are the computer's: one that didn't go out is dropped, its protocol sends again
	bool pkt = aprs_s.taken != 0 && head_pkt();
	if (r == APRS_RF_SENT) {
#if CONFIG_PACKET
		if (pkt) {
			aprs_s.pkt_tx += aprs_s.taken;
		} else
#endif
		{
			aprs_s.v.rf_sent++;
		}
		queue_drop(aprs_s.taken);
	} else {
		if (pkt) {
			// counted as each frame is dropped below
		} else if (r == APRS_RF_BUSY) {
			aprs_s.v.rf_busy++;
		} else {
			aprs_s.v.rf_failed++;
			aprs_s.v.rf_fail = (uint8_t)r;
		}
		// The frames sent keep their places unless out of tries; the rest move up behind them
		uint8_t keep = 0, i = 0;
		size_t rd = 0, wr = 0;
		for (; i < aprs_s.qn; i++) {
			size_t sz = QUEUE_HDR + q_len(rd);
			bool stay = i >= aprs_s.taken || (!pkt && ++aprs_s.q[rd + 3u] < RF_TRIES);
			if (stay) {
				memmove(&aprs_s.q[wr], &aprs_s.q[rd], sz);
				wr += sz;
				keep++;
			}
#if CONFIG_PACKET
			else if (pkt) {
				aprs_s.pkt_failed++;
			}
#endif
			rd += sz;
		}
		aprs_s.q_used = (uint16_t)wr;
		aprs_s.qn = keep;
		if (!pkt) {
			aprs_s.rf_next_ms = now_ms + RF_RETRY_MS;
		}
	}
	aprs_s.taken = 0;
	aprs_s.v.rf_active = false;
	aprs_changed();
	UNLOCK();
}

uint8_t aprs_tx_power(uint8_t current)
{
	uint8_t p = aprs_s.cfg.power;	// one byte: no lock
	if (p == 0 || board.power_count == 0) {
		return current;
	}
	return p <= board.power_count ? (uint8_t)(p - 1u) : (uint8_t)(board.power_count - 1u);
}

bool aprs_send_status(const char *text)
{
	LOCK();
	size_t n = aprs_build_status(text, aprs_s.info, sizeof(aprs_s.info));
	bool ok = n != 0 && aprs_s.block == APRS_OK && queue_frame(K_STATUS, rf_path(), aprs_s.info, n);
	if (n != 0) {
		own_to_is(aprs_s.info, n);
	}
	UNLOCK();
	return ok;
}

static char *message_coord(char *p, int32_t value, bool lon)
{
	uint32_t n = (uint32_t)(value < 0 ? -(int64_t)value : value);
	uint32_t d = (n + 500u) / 1000u;
	uint32_t degrees = d / 10000u;
	uint32_t fraction = d % 10000u;
	if (lon)
		*p++ = (char)('0' + degrees / 100u % 10u);
	*p++ = (char)('0' + degrees / 10u % 10u);
	*p++ = (char)('0' + degrees % 10u);
	*p++ = '.';
	for (uint32_t div = 1000u; div != 0; div /= 10u)
		*p++ = (char)('0' + fraction / div % 10u);
	*p++ = lon ? (value < 0 ? 'W' : 'E') : (value < 0 ? 'S' : 'N');
	return p;
}

bool aprs_send_message_opts(const char *to, const char *text, uint8_t flags)
{
	if (to == NULL || text == NULL)
		return false;
	ax25_addr_t x;
	size_t tl = strlen(to), xl = strlen(text);
	if (!ax25_addr_parse(to, tl, &x) || xl == 0 || xl > APRS_MSG_TEXT_MAX ||
	    (flags & ~(APRS_MSG_ACK | APRS_MSG_POSITION)) != 0) {
		return false;
	}
	for (size_t i = 0; i < xl; i++) {
		if ((uint8_t)text[i] < 0x20u || (uint8_t)text[i] > 0x7eu)
			return false;
	}
	char composed[APRS_MSG_TEXT_MAX + 1];
	if (flags & APRS_MSG_POSITION) {
		int32_t lat, lon;
		uint32_t err_m;
		bool dmr_gps;
		if (!position_now(&lat, &lon, &err_m, &dmr_gps, aprs_s.now))
			return false;
		char coord[24];
		char *end = coord;
		*end++ = ' ';
		*end++ = '@';
		end = message_coord(end, lat, false);
		*end++ = ' ';
		end = message_coord(end, lon, true);
		size_t cn = (size_t)(end - coord);
		if (xl + cn > APRS_MSG_TEXT_MAX)
			return false;
		memcpy(composed, text, xl);
		memcpy(composed + xl, coord, cn);
		composed[xl + cn] = '\0';
		text = composed;
		xl += cn;
	}
	LOCK();
	if (rf_block() != APRS_OK) {
		UNLOCK();
		return false;
	}
	if (aprs_s.out.active) {
		out_state(APRS_MS_FAILED);	// this one takes its place: no more tries
	}
	memset(&aprs_s.out, 0, sizeof(aprs_s.out));
	aprs_s.out.active = true;
	aprs_s.out.want_ack = (flags & APRS_MSG_ACK) != 0;
	ax25_addr_format(&x, false, aprs_s.out.to);
	memcpy(aprs_s.out.text, text, xl + 1u);
	if (aprs_s.out.want_ack) {
		aprs_s.msg_seq = (uint16_t)(aprs_s.msg_seq % 999u + 1u);
		uint16_t s = aprs_s.msg_seq;
		char d[4];
		uint8_t k = 0;
		do {
			d[k++] = (char)('0' + s % 10u);
			s = (uint16_t)(s / 10u);
		} while (s != 0);
		for (uint8_t i = 0; i < k; i++) {
			aprs_s.out.msgno[i] = d[k - 1u - i];
		}
		aprs_s.out.msgno[k] = '\0';
	}
	aprs_s.out.next_ms = aprs_s.now;
#if CONFIG_PACKET
	// Ours in the list, as the messenger shows it: to whom, the text, then how it goes
	aprs_msg_t *m = msg_new();
	memcpy(m->from, aprs_s.out.to, sizeof(m->from));
	size_t k = xl < sizeof(m->text) - 1u ? xl : sizeof(m->text) - 1u;
	memcpy(m->text, text, k);
	memcpy(m->msgno, aprs_s.out.msgno, sizeof(m->msgno));
	m->ms = aprs_s.now;
	m->read = true;
	m->state = APRS_MS_SENDING;
	aprs_s.out.ms = m->ms;
#endif
	aprs_changed();
	UNLOCK();
	return true;
}

bool aprs_send_message(const char *to, const char *text)
{
	return aprs_send_message_opts(to, text, APRS_MSG_ACK);
}

void aprs_set_test_call(const char *call)
{
	LOCK();
	size_t n = strnlen(call, sizeof(aprs_s.test_call) - 1u);
	memcpy(aprs_s.test_call, call, n);
	aprs_s.test_call[n] = '\0';
	UNLOCK();
	aprs_ax25_identity();
}

#if CONFIG_APRS_RX
uint8_t aprs_station_count(void)
{
	LOCK();
	uint8_t n = aprs_s.nst;
	UNLOCK();
	return n;
}

bool aprs_station(uint8_t i, aprs_station_t *out)
{
	LOCK();
	bool ok = i < aprs_s.nst;
	if (ok) {
		*out = aprs_s.st[i];
	}
	UNLOCK();
	return ok;
}

bool aprs_station_find(const char *call, aprs_station_t *out)
{
	LOCK();
	const aprs_station_t *s = station_find(call);
	bool ok = s != NULL;
	if (ok) {
		*out = *s;
	}
	UNLOCK();
	return ok;
}

uint8_t aprs_msg_count(void)
{
	LOCK();
	uint8_t n = aprs_s.nmsg;
	UNLOCK();
	return n;
}

static bool message_get(uint8_t i, aprs_msg_t *out, bool read)
{
	LOCK();
	bool ok = i < aprs_s.nmsg;
	if (ok) {
		*out = aprs_s.msgs[i];
		if (read && !aprs_s.msgs[i].read) {
			aprs_s.msgs[i].read = true;
			msg_changed();
			aprs_changed();
		}
	}
	UNLOCK();
	return ok;
}

bool aprs_msg(uint8_t i, aprs_msg_t *out) { return message_get(i, out, true); }
bool aprs_msg_peek(uint8_t i, aprs_msg_t *out) { return message_get(i, out, false); }

bool aprs_msg_delete(uint8_t i)
{
	LOCK();
	bool ok = i < aprs_s.nmsg;
	if (ok) {
		memmove(&aprs_s.msgs[i], &aprs_s.msgs[i + 1u], (aprs_s.nmsg - i - 1u) * sizeof aprs_s.msgs[0]);
		aprs_s.nmsg--;
		msg_changed();
		aprs_changed();
	}
	UNLOCK();
	return ok;
}
#endif

// --- Host link and GPS ---

bool aprs_host_frame(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	ax25_frame_t f;
	bool ok = ax25_decode(frame, n, &f) && f.control == AX25_CONTROL_UI;
	LOCK();
	aprs_s.v.host_in++;
	// Station identification: the source must be our callsign (any SSID); the APRS rules (amateur frequency,
	// callsign) apply as to our own packets; a burst of HOST_BURST, then one per HOST_REFILL_MS
	ok = ok && aprs_s.cfg.kiss && aprs_s.me_ok && strcmp(f.src.call, aprs_s.me.call) == 0 && aprs_s.host_tokens > 0 &&
	     aprs_s.block == APRS_OK && queue_raw(K_HOST, frame, n);
	if (ok) {
		aprs_s.host_tokens--;
	} else {
		aprs_s.v.host_dropped++;
	}
	(void)now_ms;
	UNLOCK();
	return ok;
}

void aprs_host_is_line(const char *line, size_t n, uint32_t now_ms)
{
#if CONFIG_APRS_IGATE
	LOCK();
	aprs_s.now = now_ms;
	if (aprs_s.cfg.igate_tx && aprs_s.cfg.kiss && aprs_s.me_ok && aprs_s.block == APRS_OK) {
		aprs_igate_env_t env = { heard_direct, heard_rf, NULL };
		size_t len;
		if (aprs_igate_is_to_rf(&aprs_s.dedup_is, line, n, &aprs_s.me, &env, now_ms, aprs_s.info, sizeof(aprs_s.info), &len) &&
		    queue_frame(K_GATE, NULL, aprs_s.info, len)) {
			aprs_s.v.is_to_rf++;
			aprs_changed();
		}
	}
	UNLOCK();
#else
	(void)line;
	(void)n;
	(void)now_ms;
#endif
}

// The KISS setting alone puts frames on the host port: in packet mode the ring holds the computer's frames, for the
// debug link to hand over when asked (with the cable's line as the radio's PTT, both ends sending at once can latch it)
static bool kiss_reads(void)
{
#if CONFIG_PACKET
	return aprs_s.cfg.kiss && !pkt_on();
#else
	return true;
#endif
}

size_t aprs_host_output(uint8_t *out, size_t max)
{
	LOCK();
	size_t n = 0;
	while (kiss_reads() && n < max) {
		if (aprs_s.o_esc != 0) {
			out[n++] = aprs_s.o_esc;
			aprs_s.o_esc = 0;
		} else if (aprs_s.o_left > 0) {
			uint8_t b = ring_get();
			aprs_s.o_left--;
			if (b == KISS_FEND || b == KISS_FESC) {
				out[n++] = KISS_FESC;
				aprs_s.o_esc = b == KISS_FEND ? KISS_TFEND : KISS_TFESC;
			} else {
				out[n++] = b;
			}
		} else if (aprs_s.o_mid) {
			out[n++] = KISS_FEND;
			aprs_s.o_mid = false;
		} else if (aprs_s.r_len >= 2u) {
			aprs_s.o_left = ring_get();
			aprs_s.o_left = (uint16_t)(aprs_s.o_left | (ring_get() << 8));
			aprs_s.o_mid = true;
			out[n++] = KISS_FEND;
		} else {
			break;
		}
	}
	UNLOCK();
	return n;
}

size_t aprs_host_frame_take(uint8_t *out, size_t max)
{
	LOCK();
	size_t n = 0;
	// A frame aprs_host_output has begun is the serial host's to finish: cut there, the host would take the next
	// FEND as the end of a short frame
	bool begun = aprs_s.o_left > 0 || aprs_s.o_esc != 0 || aprs_s.o_mid || !kiss_reads();
	while (!begun && n == 0 && aprs_s.r_len >= 2u) {
		size_t len = ring_get();
		len |= (size_t)ring_get() << 8;
		if (len > max) {
			ring_skip(len);
			aprs_s.v.host_dropped++;
			continue;
		}
		for (size_t i = 0; i < len; i++) {
			out[i] = ring_get();
		}
		n = len;
	}
	UNLOCK();
	return n;
}

#if CONFIG_PACKET
// --- Packet mode (aprs.h, docs/spec/packet.md) ---

void aprs_ax25_pkt_tick(const aprs_radio_t *r, uint32_t now_ms)
{
	// Its time ran out (the computer stopped asking: unplugged, its program ended), or KISS took the port. Signed: the
	// debug link's task may have asked after this poll began
	if (pkt_on() && (aprs_s.cfg.kiss || (int32_t)(now_ms - aprs_s.pkt_ms) >= (int32_t)APRS_PKT_KEEP_MS)) {
		pkt_end();
	}
	aprs_s.pkt_rx_hz = r->rx_hz;
	aprs_s.pkt_tx_hz = r->tx_hz;
	aprs_s.pkt_narrow = r->narrow;
	// Our frames wait for one channel: once the radio leaves it (or it can't send there now), they go; and once stale
	if (aprs_s.pkt_q_hz != r->tx_hz || aprs_s.pkt_q_narrow != r->narrow) {
		pkt_unqueue(false);
		if (pkt_queued() == 0) {
			aprs_s.pkt_q_hz = r->tx_hz;
			aprs_s.pkt_q_narrow = r->narrow;
		}
	} else {
		pkt_unqueue(true);
	}
	while (aprs_s.pkt_tokens < APRS_PKT_BURST && now_ms - aprs_s.pkt_refill_ms >= APRS_PKT_REFILL_MS) {
		aprs_s.pkt_tokens++;
		aprs_s.pkt_refill_ms += APRS_PKT_REFILL_MS;
	}
	if (aprs_s.pkt_tokens >= APRS_PKT_BURST) {
		aprs_s.pkt_refill_ms = now_ms;
	}
	// No one to read the ring (no KISS, no packet mode): what is left there goes, rather than out on the port later
	if (!aprs_s.cfg.kiss && !pkt_on() && aprs_s.r_len != 0) {
		ring_clear();
	}
}

bool aprs_pkt_active(void)
{
	return aprs_s.pkt_ms != 0;	// one word: no lock
}

uint32_t aprs_msg_serial(void)
{
	LOCK();
	uint32_t s = aprs_s.msg_serial;
	UNLOCK();
	return s;
}

void aprs_pkt_poll(uint8_t ask, aprs_pkt_status_t *st, uint32_t now_ms)
{
	LOCK();
	if (ask == APRS_PKT_ASK_ON && !aprs_s.cfg.kiss) {
		if (!pkt_on()) {
			ring_clear();		// frames from before are no one's
			aprs_s.pkt_tokens = APRS_PKT_BURST;
			aprs_s.pkt_refill_ms = now_ms;
			aprs_changed();
		}
		aprs_s.pkt_ms = now_ms != 0 ? now_ms : 1u;
	} else if (ask == APRS_PKT_ASK_OFF && pkt_on()) {
		pkt_end();
	}
	memset(st, 0, sizeof(*st));
	st->on = pkt_on();
	st->kiss = aprs_s.cfg.kiss;
	st->rx = aprs_s.rx_running;
	st->sending = aprs_s.taken != 0 && head_pkt();
	st->msg_pending = aprs_s.out.active;
	st->rx_hz = aprs_s.pkt_rx_hz;
	st->tx_hz = pkt_channel_ok() ? aprs_s.pkt_tx_hz : 0u;
	st->narrow = aprs_s.pkt_narrow;
	if (aprs_s.me_ok) {
		ax25_addr_format(&aprs_s.me, false, st->call);
	}
	st->ring = aprs_s.r_len;
	st->queued = pkt_queued();
	st->tokens = aprs_s.pkt_tokens;
	st->rx_frames = aprs_s.pkt_rx;
	st->tx_frames = aprs_s.pkt_tx;
	st->tx_failed = aprs_s.pkt_failed;
	st->lost = aprs_s.pkt_lost;
	st->msg_serial = aprs_s.msg_serial;
	UNLOCK();
}

static uint8_t ring_at(size_t i)
{
	return aprs_s.ring[(aprs_s.r_head + i) % OUT_RING];
}

size_t aprs_pkt_read(uint8_t *out, size_t max, uint8_t *count)
{
	size_t n = 0;
	uint8_t c = 0;
	LOCK();
	while (pkt_on() && aprs_s.r_len >= 3u && c < 0xFFu) {
		size_t len = ring_at(0) | (size_t)ring_at(1) << 8;	// the type and the frame
		if (ring_at(2) != KISS_CMD_DATA || len < 1u) {
			ring_skip(2u + len);	// nothing else goes there in packet mode
			continue;
		}
		size_t k = len - 1u;
		if (n + 2u + k > max) {
			break;		// the next call takes it
		}
		ring_skip(3);
		out[n++] = (uint8_t)k;
		out[n++] = (uint8_t)(k >> 8);
		for (size_t i = 0; i < k; i++) {
			out[n++] = ring_get();
		}
		c++;
	}
	UNLOCK();
	*count = c;
	return n;
}

uint8_t aprs_pkt_send(const uint8_t *frame, size_t n, uint32_t now_ms)
{
	(void)now_ms;
	ax25_frame_t f;
	if (n > AX25_FRAME_MAX || ax25_decode_addrs(frame, n, &f) == 0) {
		return APRS_PKT_BAD;
	}
	uint8_t r;
	LOCK();
	if (aprs_s.pkt_q_hz != aprs_s.pkt_tx_hz || aprs_s.pkt_q_narrow != aprs_s.pkt_narrow) {
		pkt_unqueue(false);	// the tick hasn't seen the channel change yet
		if (pkt_queued() == 0) {
			aprs_s.pkt_q_hz = aprs_s.pkt_tx_hz;
			aprs_s.pkt_q_narrow = aprs_s.pkt_narrow;
		}
	}
	if (!pkt_on()) {
		r = APRS_PKT_OFF;
	} else if (!aprs_s.me_ok) {
		r = APRS_PKT_NO_CALL;
	} else if (strcmp(f.src.call, aprs_s.me.call) != 0) {
		r = APRS_PKT_NOT_OURS;	// station identification: our callsign, any SSID
	} else if (!pkt_channel_ok() || aprs_s.pkt_q_hz != aprs_s.pkt_tx_hz) {
		r = APRS_PKT_CHANNEL;
	} else if (aprs_s.pkt_tokens == 0 || !queue_raw(K_PKT, frame, n)) {
		r = APRS_PKT_FULL;
	} else {
		aprs_s.q[aprs_s.q_used - n - QUEUE_HDR + 3u] = pkt_second();	// when, in its tries byte
		aprs_s.pkt_tokens--;
		r = APRS_PKT_QUEUED;
	}
	UNLOCK();
	return r;
}
#endif
#endif
