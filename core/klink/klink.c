// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tramper Nav Basic Authors
// APRS on the Kerchunk link (klink.h, docs/spec/kerchunk-link.md): a frame into a UI burst and its PCM, and the
// receive audio back into frames. The radio task calls it (APRS's transmit job and receive service); the PCM fill may
// run in the tones path's interrupt, which only reads the burst built before it started.
#include "config.h"
#if CONFIG_KERCHUNK_LINK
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
} rx_t;

static rx_t *rx;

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
	// A UI burst on the shared level is for everyone and carries APRS. The rest isn't for us: acknowledgements, a burst
	// of another level (LoRa or faster FSK, which an FM receiver can't read) and DATA between two Kerchunk Decks
	if (h.kind != TL_K_UI || h.level != TL_L_SHARED || h.nblk == 0 || h.blen < TL_BLK_MIN) {
		return 0;
	}
	r->h = h;
	r->in_burst = true;
	r->asm_on = false;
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
	if (k.ptype != TL_PT_AX25 || k.total == 0 || k.total > KLINK_FRAME_MAX || k.offset + k.dlen > k.total ||
	    k.idx >= 16u) {
		return 0;	// mail, files, objects: a Kerchunk Deck's, not APRS's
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
	}
}

void klink_rx_stop(void)
{
	if (rx != NULL) {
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

#endif
