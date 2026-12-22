// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The Tropo Authors
// DL_CMD_LINK (docs/spec/debuglink.md 3.36, docs/spec/link-data.md): the 70 cm link's data mode for a computer on the
// cable. POLL keeps data mode on (the radio takes and acknowledges DATA bursts to its callsign on the link's channel)
// and says how it stands; READ hands over the records heard (every speed header, the blocks of bursts to us); PUT
// fills the staging area with the blocks of a burst of the computer's, in pieces (a request holds 64 bytes), and SEND
// queues it for the air; CANCEL drops one still waiting. The computer only asks; the radio never sends on the cable
// unasked. Never over the air (7.3). Without CONFIG_TROPO_LINK, unavailable.
#include <string.h>
#include "config.h"
#include "hal_time.h"
#include "debuglink/debuglink.h"
#include "debuglink/debuglink_proto.h"
#if CONFIG_TROPO_LINK
#include "aprs/aprs.h"
#include "klink/klink.h"
#include "klink/tl_frame.h"
#endif

static size_t status_only(uint8_t *out, uint8_t value)
{
	out[0] = value;
	return 1u;
}

#if CONFIG_TROPO_LINK
#define POLL_FIXED	45u	// POLL's reply up to the callsign's length, the status included

static void put16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

// POLL: status, version, flags, the channel u32, the ring's bytes u16, the last burst's result and serial, the blocks a
// burst holds and a block's data at most, then the counters (headers, blocks, bad, sent, taken, acks, lost: u32 each),
// the callsign's length and the callsign
static size_t poll(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
	if (len != 2u || req[1] > APRS_LINK_ASK_STATUS || cap < POLL_FIXED + AX25_CALL_LEN + 3u) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	aprs_link_status_t st;
	aprs_link_poll(req[1], &st, hal_millis());
	out[0] = DL_ST_OK;
	out[1] = DL_LINK_VERSION;
	out[2] = (uint8_t)((st.d.on ? DL_LINK_ON : 0u) | (st.rx ? DL_LINK_RX : 0u) |
			   (st.on_channel ? DL_LINK_ON_CHANNEL : 0u) | (st.d.queued ? DL_LINK_QUEUED : 0u) |
			   (st.d.ack_due ? DL_LINK_ACK_DUE : 0u));
	put32(&out[3], st.hz);
	put16(&out[7], st.d.ring);
	out[9] = st.d.last;
	out[10] = st.d.serial;
	out[11] = KLINK_DATA_BLOCKS;
	out[12] = KLINK_DATA_CAP;
	put32(&out[13], st.headers);
	put32(&out[17], st.blocks);
	put32(&out[21], st.bad);
	put32(&out[25], st.sent);
	put32(&out[29], st.d.taken);
	put32(&out[33], st.d.acks);
	put32(&out[37], st.d.lost);
	out[41] = TL_L_SHARED;	// this radio's top level: the shared level alone
	out[42] = 0;
	out[43] = 0;
	size_t k = strnlen(st.call, sizeof(st.call) - 1u);
	out[44] = (uint8_t)k;
	memcpy(&out[POLL_FIXED], st.call, k);
	return POLL_FIXED + k;
}

static size_t read_records(uint16_t len, uint8_t *out, size_t cap)
{
	if (len != 1u || cap < 2u) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	uint8_t count;
	size_t n = klink_data_read(&out[2], cap - 2u, &count);
	out[0] = DL_ST_OK;
	out[1] = count;
	return 2u + n;
}

// PUT: offset u16 into the staging area, then the bytes. Refused while a burst waits (its blocks are still wanted)
static size_t put(const uint8_t *req, uint16_t len, uint8_t *out)
{
	if (len < 4u) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	uint16_t at = (uint16_t)(req[1] | req[2] << 8);
	return status_only(out, klink_data_stage(at, &req[3], len - 3u) ? DL_ST_OK : DL_ST_REFUSED);
}

// SEND: kind (1 DATA, 2 UI), the burst's number, its flags, the blocks, a block's length on the air, then the
// destination's characters ("QST": everyone) -> how it went (klink_send_result_t)
static size_t send(const uint8_t *req, uint16_t len, uint8_t *out)
{
	char dst[TL_CALL_LEN];
	if (len < 7u || len > 6u + sizeof(dst) - 1u) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	size_t k = len - 6u;
	memcpy(dst, &req[6], k);
	dst[k] = '\0';
	out[0] = DL_ST_OK;
	out[1] = (uint8_t)klink_data_send(req[1], dst, req[2], req[3], req[4], req[5]);
	return 2u;
}
#endif

size_t debuglink_cmd_link(const uint8_t *req, uint16_t len, uint8_t *out, size_t cap)
{
#if CONFIG_TROPO_LINK
	if (len < 1u) {
		return status_only(out, DL_ST_BAD_ARG);
	}
	switch (req[0]) {
	case DL_LINK_OP_POLL:
		return poll(req, len, out, cap);
	case DL_LINK_OP_READ:
		return read_records(len, out, cap);
	case DL_LINK_OP_PUT:
		return put(req, len, out);
	case DL_LINK_OP_SEND:
		return send(req, len, out);
	case DL_LINK_OP_CANCEL:
		if (len != 1u) {
			return status_only(out, DL_ST_BAD_ARG);
		}
		klink_data_cancel();
		return status_only(out, DL_ST_OK);
	default:
		return status_only(out, DL_ST_BAD_ARG);
	}
#else
	(void)req;
	(void)len;
	(void)cap;
	return status_only(out, DL_ST_UNAVAILABLE);
#endif
}
