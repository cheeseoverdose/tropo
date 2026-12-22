// SPDX-License-Identifier: MIT
// Copyright (c) 2026 The RadioFoundry Authors
// Copyright (c) 2026 The Tramper Nav Basic Authors
// Copyright (c) 2026 The Tropo Authors
// The debug link's commands and their operations (docs/spec/debuglink.md 3). The framing, the reply status and the
// commands the stub entry shares (PING, VERSION, STUB) are in dl_frame.h.
#ifndef DEBUGLINK_PROTO_H
#define DEBUGLINK_PROTO_H

#include "debuglink/dl_frame.h"

// Commands
enum {
	// 0x01 PING, 0x02 VERSION: dl_frame.h (the stub entry answers them without the debug link)
	DL_CMD_GET_DIAG		= 0x03,
	DL_CMD_RESET_COUNTERS	= 0x04,
	DL_CMD_SCREENSHOT	= 0x05,
	DL_CMD_KEY		= 0x06,
	DL_CMD_PTT		= 0x07,
	DL_CMD_GET_LOG		= 0x08,
	DL_CMD_GET_VIEW		= 0x09,
	DL_CMD_RADIO		= 0x0A,
	DL_CMD_INFO_CHIP	= 0x0B,
	DL_CMD_READ_MEM		= 0x0C,
	DL_CMD_REBOOT		= 0x0D,
	DL_CMD_DMR_DATA		= 0x0E,	// DMR data service requests (debuglink_dmr_data.c)
	DL_CMD_STORAGE		= 0x0F,	// the settings / journal region: info, SPI flash read, claim (docs/spec/debuglink.md 3.13)
	DL_CMD_AUDIO_PROBE	= 0x10,	// audio chip registers and PCM levels, CONFIG_AUDIO_PROBE (docs/spec/debuglink.md 3.14)
	DL_CMD_SPLIT		= 0x15,	// split duplex (CONFIG_HOTSPOT_SPLIT only; docs/spec/debuglink.md 3.15)
	DL_CMD_APRS		= 0x11,	// APRS: send now, status, message, test call, settings, NMEA (debuglink_aprs.c, 3.16)
	DL_CMD_SNMP		= 0x19,	// the SNMP agent: settings, communities, notification port, test (debuglink_snmp.c, 3.17)
	// 0x1A STUB: dl_frame.h (core/stubentry, CONFIG_STUB_ENTRY, 3.18)
	DL_CMD_CRASH		= 0x1B,	// the crash log: clear, crash on purpose (CONFIG_CRASH_LOG; debuglink_crash.c, 3.19)
	// 0x1C CODEPLUG: dl_frame.h (core/cps/cps_fast.c, CONFIG_CPS_FAST, 3.20)
	DL_CMD_WATCHDOG		= 0x1D,	// the hardware watchdog's bench tests (CONFIG_WATCHDOG; debuglink_watchdog.c, 3.21)
	DL_CMD_RX2		= 0x1E,	// the second receiver's SoC: state, the update bridge, restart (debuglink_rx2.c, 3.22)
	DL_CMD_IDDB		= 0x1F,	// the DMR ID database: its format, records and an ID looked up (debuglink_iddb.c, 3.23)
	DL_CMD_CHIP_REG		= 0x20,	// an RF chip or SoC register read or written (debuglink_chipreg.c, 3.24)
	DL_CMD_HWOPT		= 0x21,	// the board's hardware options: list, set (debuglink_hwopt.c, 3.25)
	DL_CMD_T3		= 0x22,	// a Tier III trunked system: stage, select, leave (debuglink_t3.c, 3.26)
	DL_CMD_CPKV		= 0x23,	// a key of the codeplug settings area: read, write, remove (debuglink_cpkv.c, 3.27)
	DL_CMD_AIR		= 0x24,	// the air interface on the bench: tap, session, RX, TX (CONFIG_AIR_RAW; debuglink_air.c, 3.28)
	DL_CMD_SUPPORT		= 0x25,	// the support info: source, hardware, image hash (CONFIG_SUPPORT_INFO; debuglink_support.c, 3.29)
	DL_CMD_SATELLITE	= 0x26,	// selected satellite TLE records (debuglink_satellite.c; CONFIG_SATELLITE_TLE, 3.30)
	DL_CMD_DETOUR		= 0x27,	// temporary settings a deadline reverts (CONFIG_DEBUGLINK_DMRIP; dl_dmrip.h, 7.4)
	DL_CMD_DMRIP		= 0x28,	// the debug link over the air: status, key (CONFIG_DEBUGLINK_DMRIP; 7.5)
	DL_CMD_NAV		= 0x29,	// what the navigation keeps, read: state, track, waypoints, courses (debuglink_nav.c, 3.31)
	DL_CMD_SSTV		= 0x2A,	// SSTV with Tools > SSTV open: status, a computer's picture sent (debuglink_sstv.c, 3.32)
	DL_CMD_PKT		= 0x2B,	// packet radio for a computer on the cable, the APRS messages (debuglink_pkt.c, 3.33)
	DL_CMD_VOICE		= 0x2C,	// a computer's recording sent on the FM channel (debuglink_voice.c, 3.34)
	DL_CMD_DGRAM		= 0x2D,	// data mode: datagrams for a computer on the cable over DMR data (debuglink_dgram.c, 3.35)
	// 0x2E: not used here (the firmware this one grew from has a command there; this one answers it as unknown)
	DL_CMD_LINK		= 0x2F,	// the 70 cm link's data mode for a computer on the cable (debuglink_link.c, 3.36)
};

// DL_CMD_LINK operations (first payload byte; docs/spec/debuglink.md 3.36, docs/spec/link-data.md). Little endian
enum {
	DL_LINK_OP_POLL = 0,	// ask u8 (0: end it, 1: keep it on, 2: status only) -> version, flags, the channel, counts, call
	DL_LINK_OP_READ = 1,	// -> count u8, then the records heard: 'H' headers and 'B' blocks (klink.h)
	DL_LINK_OP_PUT = 2,	// offset u16 + bytes -> none: the burst's blocks put together in the staging area
	DL_LINK_OP_SEND = 3,	// kind u8, burst u8, flags u8, blocks u8, block length u8, the destination -> result u8
	DL_LINK_OP_CANCEL = 4,	// -> none: the burst waiting for the air dropped
};
#define DL_LINK_VERSION		1u
// POLL's flags
#define DL_LINK_ON		0x01u		// data mode on
#define DL_LINK_RX		0x02u		// the link's modem listens on the channel
#define DL_LINK_ON_CHANNEL	0x04u		// the radio sits on the link's channel, FM: it hears and may send
#define DL_LINK_QUEUED		0x08u		// the computer's burst waits for the air or is on it
#define DL_LINK_ACK_DUE		0x10u		// an acknowledgement of ours waits for the air

// DL_CMD_DGRAM operations (first payload byte; docs/spec/debuglink.md 3.35). Little endian
enum {
	DL_DGRAM_OP_POLL = 0,	// ask u8 (0: end it, 1: keep it on, 2: status only) -> version, flags, the channel, counts, call
	DL_DGRAM_OP_READ = 1,	// -> results u8, datagrams u8, then how ours ended and the datagrams heard
	DL_DGRAM_OP_PUT = 2,	// offset u16 + bytes -> none: a datagram's payload put together
	DL_DGRAM_OP_SEND = 3,	// to u32, ports u16 x 2, flags u8, tag u16, length u16 -> result u8 (hostDgramSend_t), why u8
};
#define DL_DGRAM_VERSION	1u
// POLL's flags
#define DL_DGRAM_ON		0x01u		// data mode on
#define DL_DGRAM_CAN_SEND	0x02u		// the channel takes our datagrams (DMR simplex, amateur, may transmit, no privacy)
#define DL_DGRAM_AIR_LEFT	0x04u		// air time is left for one more

// DL_CMD_PKT operations (first payload byte; docs/spec/debuglink.md 3.33). Little endian
enum {
	DL_PKT_OP_POLL = 0,	// ask u8 (0: end it, 1: keep it on, 2: status only) -> version, flags, the channel, counts, call
	DL_PKT_OP_READ = 1,	// -> count u8, then the frames heard, each length u16 + bytes
	DL_PKT_OP_PUT = 2,	// offset u16 + bytes -> none: a frame (or a message's "CALL text") put together
	DL_PKT_OP_SEND = 3,	// length u16 of the frame put -> result u8 (aprs_pkt_result_t)
	DL_PKT_OP_MSGS = 4,	// -> count u8, then the APRS messages, newest first
	DL_PKT_OP_MSG_SEND = 5,	// options u8, length u16 of the "CALL text" put -> none (REFUSED: no callsign, frequency)
	DL_PKT_OP_MSG_READ = 6,	// entry u8 + its time u32 -> none: marked read
	DL_PKT_OP_MSG_DEL = 7,	// entry u8 + its time u32 -> none: deleted
};
#define DL_PKT_VERSION		1u
// POLL's flags
#define DL_PKT_ON		0x01u		// packet mode on
#define DL_PKT_KISS		0x02u		// the KISS setting holds the port: packet mode can't start
#define DL_PKT_RX		0x04u		// the receive path runs on the channel
#define DL_PKT_NARROW		0x08u		// the channel is 12.5 kHz
#define DL_PKT_SENDING		0x10u		// our frames are on the air now
#define DL_PKT_MSG_PENDING	0x20u		// our APRS message waits for its ack or its next try
#define DL_PKT_CAN_SEND		0x40u		// the channel takes our frames (FM simplex, amateur, may transmit)

// DL_CMD_VOICE operations (first payload byte; docs/spec/debuglink.md 3.34). Little endian
enum {
	DL_VOICE_OP_STATUS = 0,	// -> version, flags, the last recording's state, the stream, the channel, the ID's callsign
	DL_VOICE_OP_BEGIN = 1,	// stream bytes u32 -> the ring's size u16, the rate u16, the recording's ms u32, on air ms u32
	DL_VOICE_OP_DATA = 2,	// offset u32 + bytes -> written u32, read u32
	DL_VOICE_OP_GO = 3,	// -> none: sent once the ring is full
	DL_VOICE_OP_CANCEL = 4,	// -> none: stops a recording, begun or on the air
};
#define DL_VOICE_VERSION	1u
// STATUS' flags
#define DL_VOICE_BEGUN		0x01u		// BEGIN taken, not yet ended
#define DL_VOICE_ON_AIR		0x02u		// the recording or its ID going out now
#define DL_VOICE_NARROW		0x04u		// the channel is 12.5 kHz

// DL_CMD_SSTV operations (first payload byte; docs/spec/debuglink.md 3.32). Little endian
enum {
	DL_SSTV_OP_STATUS = 0,	// -> version, flags, receiving, sending, the computer's stream
	DL_SSTV_OP_BEGIN = 1,	// mode u8, callsign length u8 + callsign -> stream bytes u32, ring u16, the mode's scans
	DL_SSTV_OP_DATA = 2,	// offset u32 + bytes -> written u32, read u32
	DL_SSTV_OP_GO = 3,	// -> none: send once the ring is full
	DL_SSTV_OP_CANCEL = 4,	// -> none: stop sending, the computer's or the radio's own
	DL_SSTV_OP_TRACK = 5,	// -> blocks u8, lost u16, blocks of the screen's frequency track (sstv_rx.h)
};
#define DL_SSTV_VERSION		1u
// STATUS' flags
#define DL_SSTV_OPEN		0x01u		// Tools > SSTV is open
#define DL_SSTV_HOST		0x02u		// a computer's picture: BEGIN taken, not yet sent or stopped

// DL_CMD_NAV operations (first payload byte; docs/spec/debuglink.md 3.31). Little endian
enum {
	DL_NAV_OP_INFO = 0,	// -> the state, the fix, the trip, the track's ends
	DL_NAV_OP_TRACK = 1,	// after seq u32 + idx u16 (DL_NAV_NONE: from the oldest), max u8 -> flags, count, last place, points
	DL_NAV_OP_WPTS = 2,	// from slot u16 -> next slot u16, count u8, waypoints
	DL_NAV_OP_COURSES = 3,	// from slot u16 -> next slot u16, count u8, courses
	DL_NAV_OP_FORGET = 4,	// from u32, to u32 (both 0: only how the deletes stand) -> waiting u8, done u16
};
#define DL_NAV_VERSION		1u
#define DL_NAV_NONE		0xFFFFFFFFu	// no place (TRACK from the oldest, INFO's ends of an empty track), no fix age
#define DL_NAV_SLOT_END		0xFFFFu		// WPTS, COURSES: none left
#define DL_NAV_PT_SIZE		15u		// a track point in a TRACK reply
// INFO's flags
#define DL_NAV_READY		0x01u		// the navigation area is there
#define DL_NAV_FIX		0x02u		// a fix under 5 s old
#define DL_NAV_RECORDING	0x04u		// Record tracks on
#define DL_NAV_LOCK		0x08u		// the GPS lock the track log waits for
#define DL_NAV_MOVING		0x10u
// TRACK's flags
#define DL_NAV_FROM_OLDEST	0x01u		// the place asked for isn't held: the points start at the oldest
#define DL_NAV_MORE		0x02u		// newer points follow these

// DL_CMD_DMRIP operations (first payload byte; docs/spec/debuglink.md 7.5)
#define DL_DMRIP_OP_STATUS	0u	// -> port u16, key source u8 (0 none, 1 chip UID, 2 set), counters ( 7.5)
#define DL_DMRIP_OP_KEY		1u	// key[16] (all zero: back to the chip UID's) -> none. Over the cable only

// DL_CMD_T3 operations (first payload byte; docs/spec/debuglink.md 3.26). Little endian
enum {
	DL_T3_RESET = 1,	// the staged system back to empty
	DL_T3_SYSTEM = 2,	// own ID u32, model u8, net u16, category u8, opts u16, cc u8, talk ID u32, talk private u8
	DL_T3_CTRL = 3,		// a control channel: lcn u16, rx Hz u32, tx Hz u32, cc u8 (0xFF: the TSCC's)
	DL_T3_CHAN = 4,		// a channel of the plan, as DL_T3_CTRL
	DL_T3_TG = 5,		// a talkgroup: id u32, flags u8 (1 listen, 2 talk)
	DL_T3_SITE = 6,		// a SITE allowed: u16
	DL_T3_PLAN = 7,		// the fixed plan: base Hz u32, first u16, separation code u8, MS TX low u8, split Hz u32
	DL_T3_START = 8,	// select the staged system
	DL_T3_STOP = 9,		// leave it
	DL_T3_DEREG = 10,	// de-register
	DL_T3_END = 11,		// end the call being followed
	DL_T3_STATUS = 12,	// send a status: to u32, group u8, status u8 (0-126; 127 polls an MS)
	DL_T3_SDATA = 13,	// send short data: to u32, group u8, UDT_Format u8, then 1-46 octets
	DL_T3_AUTH = 14,	// the authentication key K: 16 octets, then the PSN u32 (optional, 0: none); none: no key
	DL_T3_PS = 15,		// power save: PowerSave_RQ u8 (0 off, 1-7), T_Awake ms u16 (0: default)
	DL_T3_DIVERT = 16,	// call diversion: mode u8 (0 clear, 1 set, 2 clear incoming), services u8 (T3_DIV_*), to u32, group u8
	DL_T3_ALS = 17,		// Ambient Listening: to u32 (0: only the timers), emergency u8, T_ALS s u16, T_ALS_E s u16 (0: default)
	DL_T3_INTERRUPT = 18,	// stop the talker in the call followed: end ALS u8 (0: status 125, 1: status 123)
	DL_T3_SDPOLL = 19,	// poll an MS for its short data: to u32, UDT_Format u8, blocks u8 (1-4)
	DL_T3_POLL_REPLY = 20,	// the answer to a poll: UDT_Format u8, then 0-46 octets (none: refused)
	DL_T3_LOAD = 21,	// stage system n u8 of the codeplug (dmr-trunking-codeplug.md), not started
	DL_T3_SUPL = 22,	// supplementary user data offered with each call: UDT_Format u8, then 0-46 octets (none: off)
	DL_T3_DIAL = 23,	// the digits a call through a dialing gateway sends: 0-44 of "0-9*#" (none: off)
};

// DL_CMD_CPKV operations (first payload byte, then the key u16; docs/spec/debuglink.md 3.27)
enum {
	DL_CPKV_GET = 1,	// offset u16 -> length u16, the value from offset
	DL_CPKV_SET = 2,	// offset u16, bytes: offset 0 sets the value, else patches it from offset
	DL_CPKV_REMOVE = 3,
};

// DL_CMD_AIR operations (first payload byte; docs/spec/debuglink.md 3.28). Little endian
enum {
	DL_AIR_OP_STATUS	= 0,	// none -> key=value text
	DL_AIR_OP_TAP_START	= 1,	// bits u8 (8, 16), shift u8 -> rate u32, lo u16, hi u16, counts_per_khz u16, channels u8
	DL_AIR_OP_TAP_READ	= 2,	// none -> seq u32, t_us u32, gaps u32, n u16, samples
	DL_AIR_OP_TAP_STOP	= 3,	// none -> none
	DL_AIR_OP_OPEN		= 4,	// flags u8, profile -> fit u32, tx_chunk_syms u16, tx_queue_depth u8
	DL_AIR_OP_CLOSE		= 5,	// none -> none
	DL_AIR_OP_RX_READ	= 6,	// none -> dropped u32, count u8, records
	DL_AIR_OP_RX_RESTART	= 7,	// none -> none
	DL_AIR_OP_TX_DATA	= 8,	// flags u8, nsyms u8, packed symbols -> space u8 (busy: queue full)
	DL_AIR_OP_TX_KEY	= 9,	// max_ms u16 -> none
	DL_AIR_OP_TX_END	= 10,	// none -> none
	DL_AIR_OP_TX_ABORT	= 11,	// none -> none
};

// DL_CMD_SATELLITE operations (first payload byte; docs/spec/satellite.md 6)
enum {
	DL_SAT_OP_INFO = 0,	// -> version u8, capacity u16, installed count u16
	DL_SAT_OP_LIST,		// start u16 -> count u8, then (catalog ID u32, epoch Unix seconds u32) entries
	DL_SAT_OP_BEGIN,	// count u16, bytes u16, CRC-32 u32 -> transaction ID u16
	DL_SAT_OP_DATA,		// transaction ID u16, offset u16, up to 59 data bytes -> next offset u16
	DL_SAT_OP_COMMIT,	// transaction ID u16, CRC-32 u32 -> none
	DL_SAT_OP_ABORT,	// transaction ID u16 -> none
	DL_SAT_OP_SYNC_CHANNELS,	// none -> ensure installed satellites have channels in the Satellites zone
	DL_SAT_OP_PROFILE_GET,	// -> count u8, then selected frequency-profile catalog IDs u32
	DL_SAT_OP_PROFILE_SET,	// count u8, then up to 10 selected frequency-profile catalog IDs u32
	DL_SAT_OP_REPLACE_BEGIN,	// count u16, bytes u16, CRC-32 u32 -> transaction ID u16; replace full TLE inventory
	DL_SAT_OP_PROFILE_STAGE,	// transaction ID u16, count u8, then (ID, RX Hz, TX Hz u32, tone tenths u16); replacement only
	DL_SAT_OP_PROFILE_VALUES_GET,	// -> count u8, then (ID, RX Hz, TX Hz u32, tone tenths u16) records
	DL_SAT_OP_PROFILE_STAGE_CHUNK,	// transaction ID u16, total u8, offset u8, count u8, then profile records
	DL_SAT_OP_SYNC_CHANNELS_STATUS,	// -> satellite_channels_sync_status_t
	// Tropo's, clear of RadioFoundry's run above: enable u8, catalog ID u32 -> none. Tracking started (the installed
	// satellite with that ID, which has a frequency profile) or stopped, as on Tools > Satellite (satellite.md 6.1).
	// With CONFIG_SATELLITE_HOST_TRACK; a build without it answers BAD_ARG, as to any operation it doesn't have
	DL_SAT_OP_TRACK = 0x40
};

// DL_CMD_HWOPT operations (first payload byte; docs/spec/debuglink.md 3.25)
enum {
	DL_HWOPT_OP_LIST	= 0,	// none -> key=value text: hwopt.count, hwopt.<i>.name / value / restart / choices
	DL_HWOPT_OP_SET		= 1,	// option u8, choice u8 -> none (refused: the board didn't store it, or on air)
};

// DL_CMD_SUPPORT operations (the only payload byte; docs/spec/debuglink.md 3.29)
enum {
	DL_SUPPORT_OP_INFO	= 0,	// -> key=value text: source, repo, hw.<part>, image.addr / size
	DL_SUPPORT_OP_HASH	= 1,	// -> image.state pending (image.done) or done (image.sha256), or none
};

// DL_CMD_CHIP_REG's chip number for the SoC's own registers (board.system->reg): an address u32 follows, not a page and
// register. The board's RF chips are numbered below it
#define DL_CHIP_SOC		0xFFu

// DL_CMD_AUDIO_PROBE's first operations (the rest in debuglink_audio_probe.c): the ones the air may ask (7.3)
#define DL_PROBE_OP_STATUS	0u
#define DL_PROBE_OP_REG_READ	1u
#define DL_PROBE_OP_REG_WRITE	2u

// DL_CMD_RX2 operations (first payload byte; docs/spec/debuglink.md 3.22). The token is u32 little endian
enum {
	DL_RX2_OP_INFO = 0,	// -> status, flags u8 (DL_RX2_F_*)
	DL_RX2_OP_BRIDGE = 1,	// token u32 -> status; after the reply the radio bridges the cable to the second SoC
	DL_RX2_OP_RESTART = 2,	// token u32 -> status: restart the second SoC
};
#define DL_RX2_F_PRESENT	0x01u	// the board has a second receiver
#define DL_RX2_F_UP		0x02u	// it answers
#define DL_RX2_F_BRIDGE		0x04u	// the update bridge is there
#define DL_RX2_F_RESTART	0x08u	// so is the restart
#define DL_RX2_TOKEN		0x47445242u	// 'BRDG

// DL_CMD_WATCHDOG operations (first payload byte; docs/spec/debuglink.md 3.21). u32 little endian. Every test ends in
// a watchdog reset, and the reset is what it checks
enum {
	DL_WDT_OP_CLEAR_GAP = 0,	// -> status: restart the longest idle gap measurement (watchdog.max_gap_ms)
	DL_WDT_OP_TEST = 1,		// kind u8 (DL_WDT_TEST_*), token u32 -> status; the test starts after the reply
	DL_WDT_OP_LOAD = 2,		// arg u32 x3, token u32 -> status: re-arm with a raw load (platform units,
					// hal_watchdog_test_load), then starve; unavailable where the platform has no such test
};
enum {
	DL_WDT_TEST_STARVE = 1,		// the idle task stops feeding; everything else runs on (the link answers until the reset)
	DL_WDT_TEST_SPIN = 2,		// the host link's task spins with interrupts on: the idle task never runs again
	DL_WDT_TEST_IRQ_OFF = 3,	// the host link's task spins with the kernel's interrupts masked
};
// The tests' guard, little endian in the payload: bytes 'W' 'D' 'O' 'G', so a stray frame can't reset the radio
#define DL_WDT_TOKEN		0x474F4457u

// DL_CMD_CRASH operations (first payload byte; docs/spec/debuglink.md 3.19)
enum {
	DL_CRASH_OP_CLEAR = 0,	// -> status: forget the kept record
	DL_CRASH_OP_TEST = 1,	// kind u8 (DL_CRASH_TEST_*), token u32 -> status; the crash comes after the reply
};
// HANG: the host link's task spins with interrupts on and the watchdog fed as usual, so the hang check (crash-log.md
// 1.1) keeps the record; unavailable without CONFIG_WATCHDOG
enum { DL_CRASH_TEST_TRAP = 1, DL_CRASH_TEST_ASSERT = 2, DL_CRASH_TEST_HANG = 3, DL_CRASH_TEST_STALL = 4 };
// The test's guard, little endian in the payload: bytes 'C' 'R' 'S' 'H' (as CRASH_MAGIC), so a stray frame can't crash
// the radio
#define DL_CRASH_TOKEN		0x48535243u

// DL_CMD_DMR_DATA operations (first payload byte; docs/spec/debuglink.md 3.12). IDs are u32 little endian
enum {
	DL_DATA_OP_SMS = 1,		// dst u32, flags u8 (bit 0 group, 1 ACK requested, 2 ETSI, 3 the radio's format), text
	DL_DATA_OP_CALL_ALERT,		// dst u32
	DL_DATA_OP_RADIO_CHECK,		// dst u32
	DL_DATA_OP_SETTINGS,		// ARS server u32 (0 off), flags u8 (bit 0 radio check reply, 1 call alert ack, 2 LRRP,
					// 3 SMS in ETSI form, 4 radio check in ETSI form)
	DL_DATA_OP_INBOX,		// index u8 (0 newest) -> src u32, dst u32, group u8, flags u8 (bit 0 unread, 1 ETSI), text
	DL_DATA_OP_MARK_READ,		// index u8
	DL_DATA_OP_EMERGENCY,		// u8: 0 cancel, 1 start (the emergency key), 2 dismiss the alert
	DL_DATA_OP_EMERGENCY_SETTINGS,	// mode u8, dst u32 (0 the channel's), flags u8 (bit 0 dst is a radio, 1 ETSI FID,
					// 2 no alert tone), alarm tries u8, hot mic s u8
	DL_DATA_OP_IP_SETTINGS,		// compression u8 (0 off, 1 auto, 2 all), confirmed u8 (0 off, 1 rules, 2 all), tries u8
					// (0 the default, 1-8), rule u32 x 2 (0 unused, a radio ID, or 0x80000000 | a UDP port),
					// optional off-net gateway ID u32 (0 none; left as it is when absent)
	DL_DATA_OP_IP_SEND,		// dst u32, flags u8 (bit 0 group, bit 1 an IPv4 destination follows), source port u16,
					// destination port u16, with bit 1 the IPv4 destination u32, payload: a UDP datagram
					// into the IP gateway's air path as if from the host (CONFIG_DMR_IP_GATEWAY)
	DL_DATA_OP_TX_SPACING,		// guard ms u16, chain u8 (0 off, 1 on): the data service's spacing of our transmissions,
					// RAM only, for the SDR bench's comparison (docs/spec/dmr-data.md 12.6)
	DL_DATA_OP_IP_CONFIRMED_RATE,	// u8: the rate of confirmed IP packets, 0 rate 3/4 (the default), 1 rate 1/2, 2 rate 1;
					// RAM only, to tell a rate's coding from the rest of the packet on the SDR bench
};

// DL_CMD_STORAGE operations (first payload byte; docs/spec/debuglink.md 3.13)
enum {
	DL_STORAGE_OP_INFO = 0,		// -> region u8 (0 none, 1 ours, 2 foreign), claim pending u8, then u32 pairs (address,
					// size): settings ring, journal, calibration copy
	DL_STORAGE_OP_READ,		// address u32, length u16 (<= DL_MEM_READ_MAX) -> address u32, the bytes. SPI flash, only
					// inside the three ranges
	DL_STORAGE_OP_CLAIM,		// token u32 (the chip UID's low word) -> reason u8 (as REBOOT's); the erase follows in
					// the housekeeping task: poll the view's storage.region
};

// DL_CMD_APRS operations (first payload byte; docs/spec/debuglink.md 3.16)
enum {
	DL_APRS_OP_SEND_NOW = 1,	// a position beacon now (-> REFUSED: no callsign, frequency or position)
	DL_APRS_OP_STATUS,		// text: a status packet
	DL_APRS_OP_MESSAGE,		// "CALL text": a message with acks (-> BUSY: one still waiting)
	DL_APRS_OP_TEST_CALL,		// callsign (0-9 characters, empty = back to the settings): RAM only
	DL_APRS_OP_SET,			// field u8 (DL_APRS_F_*), value u32 (signed as two's complement): saved
	DL_APRS_OP_NMEA,		// an NMEA sentence, as from the host ("$GPRMC,...*hh")
};

// DL_APRS_OP_SET fields
enum {
	DL_APRS_F_TX = 0,		// automatic beacons 0/1
	DL_APRS_F_REGION,		// aprs_region_t
	DL_APRS_F_FREQ_HZ,		// the custom region's frequency
	DL_APRS_F_SSID,			// 0-15
	DL_APRS_F_LAT,			// fixed position, 1e-7 degree
	DL_APRS_F_LON,
	DL_APRS_F_POS_SRC,		// position_pref_t
	DL_APRS_F_INTERVAL_S,		// 0 = none (the engine keeps its minimum)
	DL_APRS_F_SMART,		// SmartBeaconing 0/1
	DL_APRS_F_VIA,			// aprs_via_t
	DL_APRS_F_DMR_DST,		// digital destination ID
	DL_APRS_F_LEVEL,		// AFSK level 0-100
	DL_APRS_F_PATH,			// aprs_path_t
	DL_APRS_F_KISS,			// KISS TNC on the host port 0/1
	DL_APRS_F_DMR_UDT,		// ETSI UDT instead of LRRP 0/1
	DL_APRS_F_AFTER_PTT,		// beacon after an over 0/1
	DL_APRS_F_DISTANCE_M,		// distance trigger, 0 = off
	DL_APRS_F_RX,			// receive on the APRS frequency 0/1
	DL_APRS_F_IGATE,		// RF -> APRS-IS 0/1
	DL_APRS_F_IGATE_TX,		// APRS-IS -> RF 0/1
	DL_APRS_F_DIGI,			// aprs_digi_mode_t
	DL_APRS_F_TXDELAY,		// 10 ms units, 5-100
	DL_APRS_F_DMR_GPS,		// our position in DMR voice calls (ETSI GPS Info) 0/1
	DL_APRS_F_TO_IS,		// our own packets to APRS-IS (the host helper, or the radio's own client) 0/1
	DL_APRS_F_POWER,		// RF power: 0 = the radio's current level, n = the board's level n - 1
	DL_APRS_F_AMBIGUITY,		// position ambiguity 0-4 (APRS101 ch. 8), for APRS packets and DMR reports
	DL_APRS_F_MUTE,			// the speaker silent on the APRS frequency 0/1
	DL_APRS_F_WX,			// the weather in our beacons: aprs_wx_t (CONFIG_WEATHER, else unavailable)
	DL_APRS_F_LINK,			// APRS on the Tropo link 0/1 (CONFIG_TROPO_LINK, else unavailable)
	DL_APRS_F_LINK_HZ,		// ... its channel, Hz (0: the default)
};

// DL_CMD_SNMP operations (first payload byte; docs/spec/debuglink.md 3.17)
enum {
	DL_SNMP_OP_SET = 0,		// field u8 (DL_SNMP_F_*), value u32: saved (the trap port: RAM only)
	DL_SNMP_OP_COMMUNITY,		// which u8 (0 read, 1 write), the text (0-32 bytes; empty: read "public", write none)
	DL_SNMP_OP_TEST_TRAP,		// queue a coldStart notification now
};
#define DL_SNMP_COMMUNITY_MAX	32

// DL_SNMP_OP_SET fields
enum {
	DL_SNMP_F_FLAGS = 0,		// SNMP_CFG_* bits (core/snmp/snmpMib.h)
	DL_SNMP_F_RF_MANAGER,		// DMR ID for RF notifications, 0 = none
	DL_SNMP_F_RF_GAP_S,		// seconds between RF notifications, 0 = 60, else 10-3600
	DL_SNMP_F_TRAP_PORT,		// the host's notification port, 0 = 162 (RAM only)
};

#endif
