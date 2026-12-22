// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// APRS on the Tropo link (klink.h, docs/spec/tropo-link.md): a frame into a UI burst and its PCM, and the
// receive audio back into frames. The radio task calls it (APRS's transmit job and receive service); the PCM fill may
// run in the tones path's interrupt, which only reads the burst built before it started.
// Data mode (docs/spec/link-data.md): DATA bursts to our callsign taken and acknowledged, every header and those
// blocks handed to a computer on the cable, and the computer's own bursts sent. The host link task asks and reads;
// what the two tasks share is behind the lock.
#include "config.h"
#if CONFIG_TROPO_LINK
#include <string.h>
#include "klink/klink.h"
#include "klink/tl_frame.h"
#include "klink/tl_smodem.h"
#include "FreeRTOS.h"

// ---- Transmit ------------------------------------------------------------------------------------------------------
typedef struct {
	tl_smod_tx_t mod;
	uint8_t hdr[TL_HDR_LEN];
	uint8_t blk[TL_SMOD_TX_BLOCKS][127];
} tx_t;

static tx_t *tx;
static bool seeded;
static uint8_t msg_no, burst_no;
static klink_stats_t st;

// ---- Data mode's state: from the heap while the computer keeps it on ---------------------------------------------------
typedef struct {
	uint8_t ring[KLINK_DATA_RING];	// records for the computer, oldest at rd
	uint16_t rd, used;
	uint8_t stage[KLINK_DATA_BLOCKS][KLINK_DATA_SLOT];	// the computer's burst as it puts it together
	bool queued, on_air;		// ... sent: waiting for the air, on it
	uint8_t kind, burst, flags, nblk, blen;
	char dst[TL_CALL_LEN];
	bool ack_due, ack_on_air;	// our acknowledgement of a burst taken
	uint8_t ack[TL_HDR_LEN];
	uint32_t until_ms;		// data mode's end unless the computer asks again
	char mycall[TL_CALL_LEN];
	uint8_t last, serial;
	uint32_t taken, acks, lost;
} data_t;

static data_t *dm;
static void (*lock_fn)(void);
static void (*unlock_fn)(void);

static void LOCK(void)
{
	if (lock_fn != NULL) {
		lock_fn();
	}
}

static void UNLOCK(void)
{
	if (unlock_fn != NULL) {
		unlock_fn();
	}
}

void klink_set_lock(void (*lock)(void), void (*unlock)(void))
{
	lock_fn = lock;
	unlock_fn = unlock;
}

// A callsign into a header's field, terminated
static void call_copy(char dst[TL_CALL_LEN], const char *s)
{
	size_t i = 0;
	for (; s[i] != '\0' && i < TL_CALL_LEN - 1u; i++) {
		dst[i] = s[i];
	}
	dst[i] = '\0';
}

klink_tx_result_t klink_tx_begin(const char *src, const uint8_t *frame, size_t n, uint16_t leadin_ms, uint32_t now_ms)
{
	uint8_t packed[5];
	if (n == 0 || n > KLINK_FRAME_MAX || !tl_call_pack(src, packed)) {
		return KLINK_TX_REFUSED;
	}
	// The block length that holds the frame, the shared level's 127 bytes at most, and the blocks it takes
	unsigned over = TL_BLK_HEAD + 2u + TL_BLK_PAR;
	unsigned blen = n + over < 127u ? (unsigned)n + over : 127u;
	unsigned cap = blen - over;
	unsigned nblk = ((unsigned)n + cap - 1u) / cap;
	if (nblk > TL_SMOD_TX_BLOCKS) {
		return KLINK_TX_REFUSED;
	}
	klink_tx_end();
	tx = pvPortMalloc(sizeof *tx);
	if (tx == NULL) {
		return KLINK_TX_NO_MEMORY;
	}
	if (!seeded) {
		seeded = true;	// after a restart, numbers a receiver hasn't just seen from us
		msg_no = (uint8_t)(now_ms ^ (now_ms >> 8) ^ (now_ms >> 16));
		burst_no = (uint8_t)(msg_no * 7u + 3u);
	}
	tl_hdr_t h;
	memset(&h, 0, sizeof h);
	h.kind = TL_K_UI;
	call_copy(h.src, src);
	call_copy(h.dst, TL_CALL_ALL);
	h.level = TL_L_SHARED;
	h.top = TL_L_SHARED;	// the shared level is all we have: nobody sends us faster
	h.nblk = (uint8_t)nblk;
	h.blen = (uint8_t)blen;
	h.burst = burst_no++;
	tl_hdr_encode(&h, tx->hdr);
	uint8_t msg = msg_no++;
	const uint8_t *blocks[TL_SMOD_TX_BLOCKS];
	for (unsigned i = 0; i < nblk; i++) {
		uint32_t off = i * cap;
		uint32_t dl = (uint32_t)n - off < cap ? (uint32_t)n - off : cap;
		tl_blk_t b = { (uint8_t)i, (uint8_t)(h.burst & 15u), msg, TL_PT_AX25, 0, off, (uint32_t)n, frame + off,
			       (uint16_t)dl };
		tl_blk_encode(&b, TL_L_SHARED, (uint8_t)blen, tx->blk[i]);
		blocks[i] = tx->blk[i];
	}
	tl_smod_tx_cfg_t cfg = { .amp = 0, .deemph = false, .invert = false, .leadin = (uint16_t)(leadin_ms * 2u) };
	if (!tl_smod_tx_begin(&tx->mod, &cfg, tx->hdr, blocks, nblk, blen)) {
		klink_tx_end();
		return KLINK_TX_REFUSED;
	}
	st.sent++;
	return KLINK_TX_OK;
}

size_t klink_tx_fill(void *ctx, int16_t *out, size_t n, int16_t amp)
{
	(void)ctx;
	if (tx == NULL) {
		return 0;
	}
	tx->mod.cfg.amp = amp;
	return tl_smod_tx_read(&tx->mod, out, n);
}

uint32_t klink_tx_ms(void)
{
	return tx != NULL ? tl_smod_tx_samples(&tx->mod) / (TL_SMOD_RATE / 1000u) : 0u;
}

void klink_tx_end(void)
{
	if (tx != NULL) {
		vPortFree(tx);
		tx = NULL;
	}
}

// ---- Receive -------------------------------------------------------------------------------------------------------
typedef struct {
	tl_smod_rx_t mod;
	bool in_burst;		// a UI burst's header was read: its blocks follow
	tl_hdr_t h;
	bool asm_on;		// a frame being put together from the burst's blocks
	uint8_t asm_msg;
	uint16_t asm_mask;	// the blocks that came
	uint32_t asm_total, asm_got;
	uint8_t frame[KLINK_FRAME_MAX];
	uint8_t blk[127];	// a block decoded in place (not on the radio task's stack)
	klink_frame_fn fn;
	void *ctx;
	bool data;		// the burst is DATA to us (data mode): acknowledged when it ends
	uint16_t bitmap;	// ... its blocks handed to the computer
	uint8_t seen;		// ... and how many decoded
	uint32_t left;		// ... samples until it is over, heard or not
} rx_t;

static rx_t *rx;

// ---- Data mode: the records, the acknowledgement (the lock held) ------------------------------------------------------
static void ring_put(const uint8_t *p, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		dm->ring[(dm->rd + dm->used) % KLINK_DATA_RING] = p[i];
		dm->used++;
	}
}

static bool ring_room(size_t n)
{
	if ((size_t)dm->used + n > KLINK_DATA_RING) {
		dm->lost++;
		return false;
	}
	return true;
}

static void rec_header(const tl_hdr_t *h)
{
	uint8_t r[2u + KLINK_REC_HEADER_LEN];
	if (!ring_room(sizeof r)) {
		return;
	}
	memset(r, 0, sizeof r);
	r[0] = KLINK_REC_HEADER;
	r[1] = KLINK_REC_HEADER_LEN;
	r[2] = h->kind;
	r[3] = h->level;
	r[4] = h->top;
	r[5] = h->nblk;
	r[6] = h->blen;
	r[7] = h->burst;
	r[8] = h->flags;
	r[9] = (uint8_t)h->bitmap;
	r[10] = (uint8_t)(h->bitmap >> 8);
	r[11] = h->rssi;
	memcpy(&r[12], h->src, strnlen(h->src, TL_CALL_LEN - 1u));
	memcpy(&r[22], h->dst, strnlen(h->dst, TL_CALL_LEN - 1u));
	ring_put(r, sizeof r);
}

static bool rec_block(const tl_blk_t *k)
{
	uint8_t r[14];
	if (k->dlen > 255u || !ring_room(sizeof r + k->dlen)) {
		return false;
	}
	r[0] = KLINK_REC_BLOCK;
	r[1] = (uint8_t)(12u + k->dlen);
	r[2] = k->idx;
	r[3] = k->burst4;
	r[4] = k->msg;
	r[5] = k->ptype;
	r[6] = k->mflags;
	r[7] = (uint8_t)k->offset;
	r[8] = (uint8_t)(k->offset >> 8);
	r[9] = (uint8_t)(k->offset >> 16);
	r[10] = (uint8_t)k->total;
	r[11] = (uint8_t)(k->total >> 8);
	r[12] = (uint8_t)(k->total >> 16);
	r[13] = (uint8_t)k->dlen;
	ring_put(r, sizeof r);
	ring_put(k->data, k->dlen);
	return true;
}

// A DATA burst to us is over: its acknowledgement, for the radio core to send at once. The next level it asks for is
// the shared level, the only one this radio has
static void burst_end(rx_t *r)
{
	r->in_burst = false;
	if (!r->data) {
		return;
	}
	r->data = false;
	LOCK();
	if (dm != NULL) {
		tl_hdr_t a;
		memset(&a, 0, sizeof a);
		a.kind = TL_K_ACK;
		memcpy(a.src, dm->mycall, sizeof a.src);
		memcpy(a.dst, r->h.src, sizeof a.dst);
		a.level = TL_L_SHARED;
		a.top = TL_L_SHARED;
		a.burst = r->h.burst;
		a.bitmap = r->bitmap;
		tl_hdr_encode(&a, dm->ack);
		dm->ack_due = true;
		dm->taken++;
	}
	UNLOCK();
}

static void deliver(rx_t *r, const uint8_t *f, size_t n)
{
	st.frames++;
	if (r->fn != NULL) {
		r->fn(f, n, r->ctx);
	}
}

static int header(rx_t *r, const tl_smod_ev_t *ev, uint8_t *blen)
{
	uint8_t b[TL_HDR_LEN];
	tl_hdr_t h;
	if (ev->len < TL_HDR_LEN) {
		return -1;
	}
	memcpy(b, ev->buf, TL_HDR_LEN);
	if (!tl_hdr_decode(b, ev->bad, &h)) {
		return -1;
	}
	st.headers++;
	r->in_burst = false;
	r->data = false;
	// Data mode: every header to the computer, and a DATA burst to our callsign is ours to take
	bool data = false;
	LOCK();
	if (dm != NULL) {
		rec_header(&h);
		data = h.kind == TL_K_DATA && dm->mycall[0] != '\0' && tl_call_equal(h.dst, dm->mycall);
	}
	UNLOCK();
	// A UI burst on the shared level is for everyone and carries APRS. The rest isn't for us: acknowledgements, a burst
	// of another level (LoRa or faster FSK, which an FM receiver can't read) and DATA between two other radios
	if ((h.kind != TL_K_UI && !data) || h.level != TL_L_SHARED || h.nblk == 0 || h.blen < TL_BLK_MIN) {
		return 0;
	}
	r->h = h;
	r->in_burst = true;
	r->asm_on = false;
	r->data = data;
	r->bitmap = 0;
	r->seen = 0;
	// The burst's blocks end this many samples from here, whatever is heard of them (and 40 ms for the sender's clock)
	r->left = (tl_blocks_airtime_us(TL_L_SHARED, h.nblk, h.blen) / 1000u + 40u) * (KLINK_RATE / 1000u);
	*blen = h.blen;
	return h.nblk;
}

static int block(rx_t *r, const tl_smod_ev_t *ev)
{
	tl_blk_t k;
	if (!r->in_burst || ev->len < r->h.blen) {
		return -1;
	}
	memcpy(r->blk, ev->buf, r->h.blen);
	if (!tl_blk_decode(r->blk, TL_L_SHARED, r->h.blen, ev->bad, &k)) {
		st.bad++;
		return -1;
	}
	st.blocks++;
	if (k.total == 0 || k.offset + k.dlen > k.total || k.idx >= 16u) {
		return 0;
	}
	if (r->data || k.ptype != TL_PT_AX25) {
		// Data mode's: a block of a burst to us counts as taken once the computer's ring has it (one with no room
		// isn't acknowledged, so it comes again); text and files to everyone are handed over the same way
		LOCK();
		bool kept = dm != NULL && rec_block(&k);
		UNLOCK();
		if (r->data) {
			if (kept) {
				r->bitmap = (uint16_t)(r->bitmap | (1u << k.idx));
			}
			if (++r->seen >= r->h.nblk) {
				burst_end(r);	// all of them came: no need to wait the burst out
			}
		}
		return 0;
	}
	if (k.total > KLINK_FRAME_MAX) {
		return 0;	// no APRS frame
	}
	if (k.offset == 0 && k.dlen == k.total) {
		deliver(r, k.data, k.total);	// the whole frame in one block: most of them
		return 0;
	}
	if (!r->asm_on || r->asm_msg != k.msg || r->asm_total != k.total) {
		r->asm_on = true;
		r->asm_msg = k.msg;
		r->asm_total = k.total;
		r->asm_mask = 0;
		r->asm_got = 0;
	}
	if ((r->asm_mask & (1u << k.idx)) == 0) {
		memcpy(r->frame + k.offset, k.data, k.dlen);
		r->asm_mask = (uint16_t)(r->asm_mask | (1u << k.idx));
		r->asm_got += k.dlen;
	}
	if (r->asm_got >= r->asm_total) {
		r->asm_on = false;
		deliver(r, r->frame, r->asm_total);
	}
	return 0;
}

static int event(void *ctx, const tl_smod_ev_t *ev, uint8_t *blen)
{
	rx_t *r = ctx;
	return ev->kind == TL_SMOD_EV_HEADER ? header(r, ev, blen) : block(r, ev);
}

bool klink_rx_start(klink_frame_fn fn, void *ctx)
{
	if (rx == NULL) {
		rx = pvPortMalloc(sizeof *rx);
		if (rx == NULL) {
			return false;
		}
	}
	memset(rx, 0, sizeof *rx);
	tl_smod_rx_init(&rx->mod);
	rx->fn = fn;
	rx->ctx = ctx;
	return true;
}

void klink_rx_audio(const int16_t *s, size_t n)
{
	if (rx != NULL) {
		tl_smod_rx_push(&rx->mod, s, n, event, rx);
		if (rx->in_burst && rx->data) {
			if (rx->left <= n) {
				burst_end(rx);	// its time is up: acknowledge what came
			} else {
				rx->left -= (uint32_t)n;
			}
		}
	}
}

void klink_rx_stop(void)
{
	if (rx != NULL) {
		if (rx->in_burst && rx->data) {
			burst_end(rx);	// the path let go mid-burst: what came is acknowledged
		}
		vPortFree(rx);
		rx = NULL;
	}
}

bool klink_rx_running(void)
{
	return rx != NULL;
}

void klink_stats(klink_stats_t *out)
{
	*out = st;
}

// ---- Data mode: the computer's side (any task) -------------------------------------------------------------------------
bool klink_data_ask(bool on, const char *mycall, uint32_t now_ms)
{
	bool ok = true;
	if (on) {
		data_t *fresh = NULL;
		LOCK();
		bool have = dm != NULL;
		UNLOCK();
		if (!have) {
			fresh = pvPortMalloc(sizeof *fresh);	// outside the lock: the heap has its own
			if (fresh != NULL) {
				memset(fresh, 0, sizeof *fresh);
			}
		}
		LOCK();
		if (dm == NULL) {
			dm = fresh;
			fresh = NULL;
		}
		if (dm != NULL) {
			dm->until_ms = now_ms + KLINK_DATA_KEEP_MS;
			memset(dm->mycall, 0, sizeof dm->mycall);
			if (mycall != NULL) {
				call_copy(dm->mycall, mycall);
			}
		} else {
			ok = false;
		}
		UNLOCK();
		if (fresh != NULL) {
			vPortFree(fresh);	// another asker made it meanwhile
		}
	} else {
		LOCK();
		if (dm != NULL) {
			dm->until_ms = now_ms;	// the radio task ends it (klink_data_active)
		}
		UNLOCK();
	}
	return ok;
}

void klink_data_status(klink_data_status_t *out)
{
	memset(out, 0, sizeof *out);
	LOCK();
	if (dm != NULL) {
		out->on = true;
		out->queued = dm->queued;
		out->ack_due = dm->ack_due;
		out->ring = dm->used;
		out->last = dm->last;
		out->serial = dm->serial;
		out->taken = dm->taken;
		out->acks = dm->acks;
		out->lost = dm->lost;
	}
	UNLOCK();
}

size_t klink_data_read(uint8_t *out, size_t max, uint8_t *count)
{
	size_t n = 0;
	uint8_t c = 0;
	LOCK();
	while (dm != NULL && dm->used >= 2u && c < 255u) {
		size_t len = 2u + dm->ring[(dm->rd + 1u) % KLINK_DATA_RING];
		if (len > dm->used || n + len > max) {
			break;
		}
		for (size_t i = 0; i < len; i++) {
			out[n++] = dm->ring[(dm->rd + i) % KLINK_DATA_RING];
		}
		dm->rd = (uint16_t)((dm->rd + len) % KLINK_DATA_RING);
		dm->used = (uint16_t)(dm->used - len);
		c++;
	}
	UNLOCK();
	*count = c;
	return n;
}

bool klink_data_stage(uint16_t at, const uint8_t *p, size_t n)
{
	bool ok = false;
	LOCK();
	if (dm != NULL && !dm->queued && (size_t)at + n <= sizeof dm->stage) {
		memcpy((uint8_t *)dm->stage + at, p, n);
		ok = true;
	}
	UNLOCK();
	return ok;
}

static uint32_t get24(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16;
}

// A slot of the staging area as a block of blen bytes on the air: false when it isn't one
static bool slot_block(const uint8_t *s, uint8_t blen, tl_blk_t *b)
{
	uint32_t cap = tl_blk_cap(TL_L_SHARED, blen);
	b->idx = s[0];
	b->msg = s[1];
	b->ptype = (uint8_t)(s[2] & 15u);
	b->mflags = (uint8_t)(s[2] >> 4);
	b->offset = get24(&s[3]);
	b->total = get24(&s[6]);
	b->dlen = s[9];
	b->data = &s[KLINK_SLOT_HEAD];
	if (b->idx >= TL_MAX_BLK || b->ptype == 0 || b->total == 0 || b->total > KLINK_MSG_MAX || b->offset >= b->total ||
	    b->dlen > KLINK_DATA_CAP) {
		return false;
	}
	uint32_t want = b->total - b->offset < cap ? b->total - b->offset : cap;	// the link's rule for a block's data
	return b->dlen == want;
}

klink_send_result_t klink_data_send(uint8_t kind, const char *dst, uint8_t burst, uint8_t flags, uint8_t nblk, uint8_t blen)
{
	uint8_t packed[5];
	klink_send_result_t r = KLINK_SEND_QUEUED;
	LOCK();
	if (dm == NULL) {
		r = KLINK_SEND_OFF;
	} else if (dm->mycall[0] == '\0' || !tl_call_pack(dm->mycall, packed)) {
		r = KLINK_SEND_NO_CALL;
	} else if (dm->queued) {
		r = KLINK_SEND_BUSY;
	} else if ((kind != TL_K_DATA && kind != TL_K_UI) || dst == NULL || !tl_call_pack(dst, packed) || nblk == 0 ||
		   nblk > KLINK_DATA_BLOCKS || blen < TL_BLK_MIN || blen > 127u) {
		r = KLINK_SEND_BAD;
	} else {
		uint16_t seen = 0;
		for (uint8_t i = 0; i < nblk && r == KLINK_SEND_QUEUED; i++) {
			tl_blk_t b;
			if (!slot_block(dm->stage[i], blen, &b) || (seen & (1u << b.idx)) != 0) {
				r = KLINK_SEND_BAD;	// no block, or a place in the burst used twice
			}
			seen = (uint16_t)(seen | (1u << b.idx));
		}
		if (r == KLINK_SEND_QUEUED) {
			dm->kind = kind;
			dm->burst = burst;
			dm->flags = (uint8_t)(flags & 7u);
			dm->nblk = nblk;
			dm->blen = blen;
			call_copy(dm->dst, dst);
			dm->queued = true;
			dm->on_air = false;
		}
	}
	UNLOCK();
	return r;
}

void klink_data_cancel(void)
{
	LOCK();
	if (dm != NULL && dm->queued && !dm->on_air) {
		dm->queued = false;
		dm->last = KLINK_LAST_FAILED;
		dm->serial++;
	}
	UNLOCK();
}

// ---- Data mode: the radio task ----------------------------------------------------------------------------------------
bool klink_data_active(uint32_t now_ms)
{
	data_t *gone = NULL;
	LOCK();
	if (dm != NULL && (int32_t)(now_ms - dm->until_ms) >= 0 && !dm->on_air && !dm->ack_on_air) {
		gone = dm;	// the computer stopped asking: what waited is dropped with it
		dm = NULL;
	}
	bool on = dm != NULL;
	UNLOCK();
	if (gone != NULL) {
		vPortFree(gone);
	}
	return on;
}

bool klink_data_on(void)
{
	LOCK();
	bool on = dm != NULL;
	UNLOCK();
	return on;
}

uint8_t klink_data_pending(void)
{
	uint8_t job = KLINK_JOB_NONE;
	LOCK();
	if (dm != NULL && !dm->on_air && !dm->ack_on_air) {
		job = dm->ack_due ? KLINK_JOB_ACK : dm->queued ? KLINK_JOB_BURST : KLINK_JOB_NONE;
	}
	UNLOCK();
	return job;
}

klink_tx_result_t klink_data_take(uint8_t job, uint16_t leadin_ms, uint32_t now_ms)
{
	(void)now_ms;
	klink_tx_end();
	tx_t *t = pvPortMalloc(sizeof *t);
	if (t == NULL) {
		return KLINK_TX_NO_MEMORY;
	}
	const uint8_t *blocks[TL_SMOD_TX_BLOCKS];
	unsigned nblk = 0, blen = 0;
	bool ok = false;
	LOCK();
	if (dm != NULL && job == KLINK_JOB_ACK && dm->ack_due) {
		memcpy(t->hdr, dm->ack, TL_HDR_LEN);	// a header alone
		dm->ack_on_air = true;
		ok = true;
	} else if (dm != NULL && job == KLINK_JOB_BURST && dm->queued && !dm->on_air) {
		tl_hdr_t h;
		memset(&h, 0, sizeof h);
		h.kind = dm->kind;
		memcpy(h.src, dm->mycall, sizeof h.src);
		memcpy(h.dst, dm->dst, sizeof h.dst);
		h.level = TL_L_SHARED;
		h.top = TL_L_SHARED;	// the shared level is all we have: nobody sends us faster
		h.nblk = dm->nblk;
		h.blen = dm->blen;
		h.burst = dm->burst;
		h.flags = dm->flags;
		tl_hdr_encode(&h, t->hdr);
		nblk = dm->nblk;
		blen = dm->blen;
		ok = true;
		for (unsigned i = 0; i < nblk; i++) {
			tl_blk_t b;
			if (!slot_block(dm->stage[i], (uint8_t)blen, &b)) {
				ok = false;	// checked when it was queued: never here
				break;
			}
			b.burst4 = (uint8_t)(dm->burst & 15u);
			tl_blk_encode(&b, TL_L_SHARED, (uint8_t)blen, t->blk[i]);
			blocks[i] = t->blk[i];
		}
		dm->on_air = ok;
	}
	UNLOCK();
	tl_smod_tx_cfg_t cfg = { .amp = 0, .deemph = false, .invert = false, .leadin = (uint16_t)(leadin_ms * 2u) };
	if (!ok || !tl_smod_tx_begin(&t->mod, &cfg, t->hdr, blocks, nblk, blen)) {
		vPortFree(t);
		klink_data_done(job, false);
		return KLINK_TX_REFUSED;
	}
	tx = t;
	st.sent++;
	return KLINK_TX_OK;
}

void klink_data_done(uint8_t job, bool sent)
{
	LOCK();
	if (dm != NULL && job == KLINK_JOB_ACK) {
		// Sent or not, it is over: an acknowledgement that didn't go has the sender send its burst again
		dm->ack_due = false;
		dm->ack_on_air = false;
		if (sent) {
			dm->acks++;
		}
	} else if (dm != NULL && job == KLINK_JOB_BURST && dm->queued) {
		dm->queued = false;
		dm->on_air = false;
		dm->last = sent ? KLINK_LAST_SENT : KLINK_LAST_FAILED;
		dm->serial++;
	}
	UNLOCK();
}

#endif
