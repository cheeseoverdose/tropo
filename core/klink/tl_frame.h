// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Kerchunk Deck Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
//
// Tropo link: the frames every radio on the channel shares (the air protocol: Tropo Deck's docs/air-link.md).
// This part is all a radio needs to talk on the shared level: the levels, the speed header, data blocks, Manchester
// coding, CRC and Reed-Solomon. A radio with the faster levels adds the link state machine (Tropo Deck's tl_link.h)
// on top. The same files are in Tropo Deck (components/tlink) and Tropo (core/klink): change both.
#ifndef TL_FRAME_H
#define TL_FRAME_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

// ---- Levels -----------------------------------------------------------------------------------------------------
// The shared level is the calling level by default and the only one a radio with FSK through its FM audio path has
// (it makes and hears the shared level with tl_smodem). The others are a ladder from the
// most robust (LoRa SF9) to the fastest (15 kbit/s FSK); a link steps along it one rung at a time.
enum {
	TL_L_SHARED = 0,	// 2-FSK, Manchester, 2000 chips/s (1000 bit/s), +-4 kHz
	TL_L_LORA9,		// LoRa SF9, 20.8 kHz, CR 4/5
	TL_L_LORA7,		// LoRa SF7, 20.8 kHz, CR 4/5 (also the long-range calling level)
	TL_L_LORA5,		// LoRa SF5, 20.8 kHz, CR 4/5
	TL_L_FSK4K8,		// GFSK 4800 bit/s, +-2.4 kHz, BT 0.5
	TL_L_FSK9K6,		// GFSK 9600 bit/s, +-2.4 kHz, BT 0.5
	TL_L_FSK15K,		// GFSK 15000 bit/s, +-3.75 kHz, BT 0.5
	// The weak-signal levels: slower than any of the above and heard deeper into the noise, in the same channel.
	// Numbered after the rest, so every level keeps the number it has always had on the air
	TL_L_LORA10,		// LoRa SF10, 20.8 kHz, CR 4/5
	TL_L_LORA11,		// LoRa SF11, 20.8 kHz, CR 4/5 (also the weak-signal calling level)
	TL_L_LORA12,		// LoRa SF12, 20.8 kHz, CR 4/5 (also a weak-signal calling level)
	TL_L_LORA12N,		// LoRa SF12, 10.4 kHz, CR 4/5: the narrow one, the deepest (also a calling level)
	// The wide levels: faster than 15 kbit/s, in more spectrum than a 25 kHz channel. A station uses them only when
	// its top level is set to one, and then only with another that has done the same
	TL_L_FSK38K,		// GFSK 38400 bit/s, +-9.6 kHz, BT 0.5: about 60 kHz wide
	TL_L_FSK100K,		// GFSK 100000 bit/s, +-25 kHz, BT 0.5: about 150 kHz wide (also the fast calling level)
	TL_L_FSK300K,		// GFSK 300000 bit/s, +-75 kHz, BT 0.5: the chip's fastest, about 450 kHz wide
	TL_L_COUNT
};
enum { TL_MOD_MANCH, TL_MOD_FSK, TL_MOD_LORA };

typedef struct {
	uint8_t mod;		// TL_MOD_*
	uint32_t rate;		// MANCH: chips/s; FSK: bit/s; LoRa: bandwidth, Hz
	uint32_t fdev;		// FSK and MANCH: deviation, Hz
	uint8_t sf;		// LoRa spreading factor
	uint16_t preamble;	// a block's preamble: chips/bits (MANCH, FSK) or symbols (LoRa)
	uint8_t max_blen;	// a block's most bytes on the air before Manchester (incl. Reed-Solomon)
	int16_t sens_dbm;	// the signal it needs (estimate, an SX1262), dBm
	uint32_t data_bps;	// what the user sees moved, roughly
	const char *name;	// short, for the screen
} tl_level_t;

extern const tl_level_t tl_levels[TL_L_COUNT];
#define TL_LADDER_LEN 13
extern const uint8_t tl_ladder[TL_LADDER_LEN];	// slowest first: LORA12N, LORA12 .. LORA9 .. FSK15K, FSK38K .. FSK300K
// The rungs a station's top level is one of: tl_ladder from here on (LORA9 .. FSK300K)
#define TL_LADDER_FAST 4
#define TL_LADDER_FAST_LEN (TL_LADDER_LEN - TL_LADDER_FAST)
// A level's rung on the ladder; the shared level counts as the 4.8k rung (about the signal it needs)
int tl_rung(uint8_t level);
// The levels a station may call on (every header goes out on it, and it is the one level a station listens on): the
// shared level, which FM radios hear too; LoRa SF7, farther; LoRa SF11, SF12 and the narrow SF12, the weak-signal
// ones, far slower; 100 kbit/s FSK, the fast one, for radios near each other: with the header and the ACK fast too,
// a burst's blocks at the wide levels aren't kept waiting. Only the shared level is heard by a radio with FSK
// through its FM audio path
bool tl_calling_ok(uint8_t level);
// A weak-signal level: slower than LoRa SF9, for LilyGO radios among themselves
bool tl_weak(uint8_t level);
// A wide level: more spectrum than a 25 kHz channel
bool tl_wide(uint8_t level);
// A level a station's top level may be: the shared one (a radio that has no other), or one of the fast rungs
bool tl_top_ok(uint8_t level);
// The slowest rung a burst's blocks go down to. Blocks slower than the header that announces them gain nothing, so
// it is the calling level's own rung when that is a weak-signal one or the fast one, and LoRa SF9's on the shared
// level and LoRa SF7 (as it always was)
int tl_floor_rung(uint8_t calling);

// ---- Physical constants ---------------------------------------------------------------------------------------------
#define TL_SYNC_HDR_WORD	0x2DD4u		// header sync, data word; on the shared level sent Manchester coded
#define TL_SYNC_BLK_WORD	0x7E19u		// block sync on the shared level, data word
#define TL_SYNC_FSK		0x930B51DEu	// block sync on the FSK levels (32 bits, sent as is)
#define TL_SYNC_FSK_HDR		0x6CF4AE21u	// header sync on an FSK calling level: the block sync's complement, so a
						// radio listening for headers isn't set off by other stations' blocks
#define TL_LORA_SYNC		0x12u		// LoRa sync word (private)
#define TL_HDR_PREAMBLE		96		// chips of preamble before a header from an SX1262 radio (shared level)
#define TL_MANCH_GAP_CHIPS	32		// preamble before each shared-level block
#define TL_FSK_PREAMBLE		48		// bits before each FSK block
// A header sent on the LoRa calling level uses 8 symbols of preamble

// ---- Manchester --------------------------------------------------------------------------------------------------
// Bit 1 is chips 1,0 and bit 0 is chips 0,1; most significant first both ways. A chip of 1 is the upper frequency.
void tl_man_encode(const uint8_t *in, size_t n, uint8_t *out);	// out: 2n bytes
// out: n bytes from 2n chip bytes; bad[i] set where a chip pair in byte i was 00 or 11 (an erasure). Returns how
// many bytes had one
size_t tl_man_decode(const uint8_t *chips, size_t n, uint8_t *out, uint8_t *bad);
uint32_t tl_man_word16(uint16_t w);	// a 16-bit word as 32 chips

// ---- CRC-16 (CCITT, init 0xFFFF, poly 0x1021, MSB first) ------------------------------------------------------------
uint16_t tl_crc16(const uint8_t *p, size_t n);

// ---- Callsigns ---------------------------------------------------------------------------------------------------
#define TL_CALL_LEN 10			// "ZL1ABC-15" and the terminator
// "ZL1ABC-7" into 5 bytes: six 6-bit characters (ASCII - 0x20) and the SSID in 4 bits. False for a bad callsign
bool tl_call_pack(const char *call, uint8_t out[5]);
void tl_call_unpack(const uint8_t in[5], char out[TL_CALL_LEN]);
bool tl_call_equal(const char *a, const char *b);	// ignores case, "-0" and spaces
#define TL_CALL_ALL "QST"		// a header to everyone

// ---- The speed header -----------------------------------------------------------------------------------------------
enum { TL_K_DATA = 1, TL_K_UI = 2, TL_K_ACK = 3 };
#define TL_HDR_INFO	16
#define TL_HDR_PAR	8
#define TL_HDR_LEN	(TL_HDR_INFO + TL_HDR_PAR)	// 24 bytes; 48 chip bytes on the shared level
#define TL_MAX_BLK	16

typedef struct {
	uint8_t kind;			// TL_K_*
	char src[TL_CALL_LEN], dst[TL_CALL_LEN];
	uint8_t level;			// DATA, UI: the blocks' level. ACK: the next level the receiver asks for
	uint8_t top;			// the sender's top level (TL_L_SHARED: it has only the shared level)
	uint8_t nblk;			// DATA, UI: blocks that follow, 0..16
	uint8_t blen;			// DATA, UI: each block's bytes on the air (before Manchester)
	uint8_t burst;			// DATA, UI: this burst's number. ACK: the burst it answers
	uint8_t flags;			// DATA, UI: 3 bits, TL_HF_*
	uint16_t bitmap;		// ACK: bit i set for each block i that arrived
	uint8_t rssi;			// ACK: the burst's signal, -dBm (0: not known)
} tl_hdr_t;
#define TL_HF_RETRY	0x01		// blocks sent before

void tl_hdr_encode(const tl_hdr_t *h, uint8_t out[TL_HDR_LEN]);
// Decodes in place (Reed-Solomon corrects buf). bad: erasure flags per byte or NULL. False when it can't be read
bool tl_hdr_decode(uint8_t buf[TL_HDR_LEN], const uint8_t *bad, tl_hdr_t *h);

// ---- Data blocks ---------------------------------------------------------------------------------------------------
// [idx | burst<<4] [msg] [ptype | flags<<4] [offset 3] [total 3] data... [CRC-16] [pad] [Reed-Solomon]
// Reed-Solomon parity is 16 bytes on the shared and FSK levels and 4 on LoRa (which has its own coding)
#define TL_BLK_HEAD	9
#define TL_BLK_PAR	16
#define TL_BLK_PAR_LORA	4
#define TL_BLK_MIN	(TL_BLK_HEAD + 2 + TL_BLK_PAR + 1)
static inline unsigned tl_blk_par(uint8_t level)
{
	bool lora = (level >= TL_L_LORA9 && level <= TL_L_LORA5) || (level >= TL_L_LORA10 && level <= TL_L_LORA12N);
	return lora ? TL_BLK_PAR_LORA : TL_BLK_PAR;
}
enum { TL_PT_AX25 = 1, TL_PT_MAIL = 2, TL_PT_OBJECT = 3, TL_PT_FILE = 4, TL_PT_TEXT = 5 };

typedef struct {
	uint8_t idx, burst4;		// slot in the burst (0..15), the burst's low 4 bits
	uint8_t msg;			// the sender's message number
	uint8_t ptype, mflags;		// TL_PT_*, 4 bits of flags
	uint32_t offset, total;		// where data goes in the message, the message's length
	const uint8_t *data;		// into the block
	uint16_t dlen;
} tl_blk_t;

// Data bytes a block of blen bytes carries at a level
static inline uint16_t tl_blk_cap(uint8_t level, uint8_t blen)
{
	unsigned over = TL_BLK_HEAD + 2 + tl_blk_par(level);
	return blen > over ? (uint16_t)(blen - over) : 0;
}
// Builds a block of blen bytes into out; the data is b->data[0..b->dlen) (dlen <= tl_blk_cap(level, blen))
void tl_blk_encode(const tl_blk_t *b, uint8_t level, uint8_t blen, uint8_t *out);
// Decodes in place; on success b->data points into buf
bool tl_blk_decode(uint8_t *buf, uint8_t level, uint8_t blen, const uint8_t *bad, tl_blk_t *b);

// ---- Air time ------------------------------------------------------------------------------------------------------
// One packet of n bytes (before Manchester) at a level, with pre chips/bits/symbols of preamble (0: the level's)
uint32_t tl_airtime_us(uint8_t level, unsigned n, unsigned pre);
uint32_t tl_hdr_airtime_us(uint8_t calling);
// A whole burst's blocks, back to back, including the gap after the header
uint32_t tl_blocks_airtime_us(uint8_t level, unsigned nblk, unsigned blen);
#define TL_GAP_US 4000u			// after the header, before the first block

#endif
