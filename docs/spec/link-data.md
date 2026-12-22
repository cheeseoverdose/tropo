<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tropo Authors -->
# Data on the Tropo link

The Tropo link ([tropo-link.md](tropo-link.md)) is a 70 cm channel shared by radios of several speeds: a short speed
header opens every transmission, and a radio is only ever sent what its own headers say it can hear. With
`CONFIG_TROPO_LINK` and the debug link, a computer on the cable uses the radio as its modem on that channel: messages
and files with the other stations there, each burst acknowledged. This is the **link's data mode**. The radio does
what has to be quick (it takes the bursts sent to its callsign and acknowledges each at once); the computer does the
rest (what a message is, which blocks go again). Code: `core/klink/klink.c` (data mode's state and records),
`core/aprs/aprs_ax25.c` (the receive path and the jobs), `core/radio/radio_sm.c` (the acknowledgement's start),
`core/debuglink/debuglink_link.c` (the computer's command, [debuglink.md](debuglink.md) 3.36). Which radios build it:
[feature-matrix.md](../feature-matrix.md) (`TROPO_LINK`).

| Section | Topic |
|---|---|
| 1 | Which speed: how radios of different speeds share the channel |
| 2 | Data mode: on, off, the channel |
| 3 | Receive: the records |
| 4 | The acknowledgement |
| 5 | Transmit: the computer's bursts |
| 6 | Messages: what the computer does |
| 7 | Time on the air |
| 8 | Memory, the screen |
| 9 | Tests and what the bench must still check |

## 1. Which speed

Nobody sets a speed. The link has seven **levels**: 0, the shared level, 2-level FSK through an FM audio path at 1000
bits a second; 1 to 3, LoRa at spreading factors 9, 7 and 5; 4 to 6, FSK at 4.8, 9.6 and 15 kbit/s. Every transmission
opens with a 24-byte header on the shared level, the calling level, so every radio on the channel hears every header
whatever follows it. The header carries the kind (DATA, UI, ACK), the sender's and the destination's callsigns, the
level and length of the blocks that follow, and the sender's **top level**: the fastest it has.

A radio that sends and hears through its FM audio path has the shared level alone. Its headers say so (top level 0),
its acknowledgements ask for the shared level next, and a sender never sends a station above that station's top
level. Two radios with an FSK and LoRa chip step up between themselves, a burst at a time, and back down when blocks
are lost; each acknowledgement names the level its sender wants next. So one channel carries a slow radio's traffic
and a fast pair's, and each hears the other's headers.

This firmware's radio is of the first kind: everything it sends is on the shared level with top level 0, and it takes
only bursts whose blocks are on the shared level. The air protocol in full (the header's and the blocks' formats, the
levels' modulations, the timings) is Tropo Deck's `docs/air-link.md`; the shared level's side of it is in
[tropo-link.md](tropo-link.md) 1.

## 2. Data mode

Off until a computer asks: LINK POLL with "on" ([debuglink.md](debuglink.md) 3.36) starts it and keeps it for 30 s
(`KLINK_DATA_KEEP_MS`). A computer that keeps it asks at least that often; once it stops asking (unplugged, its
program ended) data mode ends by itself and the radio is as it was, and what the computer had queued is dropped
unsent. POLL with "off" ends it at once. APRS's own Tropo link switch (Tools > APRS) plays no part: data mode works
with it on or off, and with it on APRS goes on as before beside it.

The radio's callsign is APRS's (the radio's name or the codeplug's callsign, [aprs.md](aprs.md)), with its SSID. With
none set, no burst is taken (none is addressed to us) and none of the computer's goes out.

**The channel.** The link's channel is APRS's setting (`aprs_cfg_t.link_hz`, 432.650 MHz until set, FM at 25 kHz). The
radio hears the link only while its channel is FM at that frequency: POLL's "on channel" flag says so, and it holds
through the radio's own transmissions there. Off that channel data mode stays on, nothing is heard, and a burst of
the computer's waits (5).

## 3. Receive: the records

With data mode on and the radio on the link's channel, the receive path runs the link's modem
([tropo-link.md](tropo-link.md) 3) whatever APRS's switches say; a frame of APRS's goes to APRS only where APRS itself
listens on the link. What the modem hears is kept for the computer as **records** in a ring of 1280 bytes
(`KLINK_DATA_RING`), read with LINK READ, oldest first. A record is a type byte, a length byte, then:

| Record | Bytes | When |
|---|---|---|
| `H`, a header | 30: kind, level, top level, block count, block length, burst number, flags, the acknowledgement's bitmap (2, little endian), RSSI, the source callsign (10, NUL padded), the destination (10) | every header that decodes, whoever it is for: who is on the channel, how fast each can go, and the acknowledgements of the computer's own bursts |
| `B`, a block | 12 + its data: index in the burst, the burst number's low 4 bits, message number, type, flags, offset (3, little endian), the message's total length (3), the data's length, the data | each block that decodes of a DATA burst to our callsign; and of a UI burst (to everyone) when its type isn't an APRS frame. It belongs to the `H` before it |

A burst on a level above the shared one gives its header alone: its blocks can't be read here. A record with no room
in the ring is dropped and counted (`lost` in POLL); a block dropped that way isn't acknowledged (4), so it comes again.

## 4. The acknowledgement

A DATA burst to our callsign is the radio's to acknowledge, at once: the sender waits well under a second for it. When
the burst ends (all its blocks decoded, or the time its header says its blocks take, plus 40 ms, has passed, or the
receive path stops) the radio queues an ACK header: from us to the sender, the burst's number, a bitmap of the blocks
the computer's ring took, the shared level as both the next level and our top level.

It goes out as a job of the radio core's own kind (`aprs_rf_job_t.at_once`), ahead of anything else waiting, and
unlike every other transmission of APRS's it doesn't wait for a clear channel: the squelch is still open on the
burst's carrier as it ends, and the sender is listening. It starts while FM is being received (`aprs_radio_t.can_ack`),
skips the settling, carrier sense and slots, and keeps the rest of the radio core's checks (the frequency may be
transmitted on, no PTT held, the time-out). Its lead-in is 200 ms of alternating chips (`KLINK_ACK_LEADIN_MS`) while
the transmitter comes up and the sender turns around, then the header alone: about 0.4 s on the air. A UI burst is
never acknowledged.

## 5. Transmit: the computer's bursts

The computer puts a burst together in the radio's staging area: 4 slots (`KLINK_DATA_BLOCKS`) of 112 bytes
(`KLINK_DATA_SLOT`), a slot being 10 bytes (index, message number, type | flags << 4, offset (3), total (3), the
data's length) and up to 100 of data (`KLINK_DATA_CAP`). LINK PUT writes bytes of the area, in pieces (a request holds
64 bytes); LINK SEND queues its first slots as a burst: DATA to a callsign, or UI to everyone (`QST`), with a burst
number and the block length on the air. The radio checks it (`KLINK_SEND_BAD` otherwise): the kind; a destination the
header can carry; 1 to 4 blocks; a block length of 28 to 127 bytes; and each slot a block of the link, its data
`min(the block's room, total - offset)` bytes with a type, no index in the burst used twice. One burst waits at a time (`KLINK_SEND_BUSY`), and PUT is
refused while it does.

The burst goes out as APRS's frames do ([tropo-link.md](tropo-link.md) 2): on the link's channel at 25 kHz, after a
clear channel and APRS's random slots, with APRS's TX delay as its lead-in, at the link's level, from our callsign with
top level 0. It goes only while the radio sits on the link's channel, and after APRS's own frames. POLL's serial moves
when it has ended, with how (`KLINK_LAST_SENT`, or `KLINK_LAST_FAILED`: the channel stayed busy, a key was pressed);
CANCEL drops one that hasn't started. The other station's acknowledgement comes back as an `H` record (3).

## 6. Messages: what the computer does

The link's blocks carry a message number, an offset and the message's total length, so a message is put together
from its blocks whatever burst each came in. The computer cuts a message into blocks of 100 bytes, sends up to 4 a
burst, and after each acknowledgement sends again the blocks its bitmap doesn't have; it gives a message up after a
few bursts with nothing new acknowledged. A message to everyone goes as UI bursts, each block once. The link's block
types say what a message is: 1 an APRS frame (APRS's own, [tropo-link.md](tropo-link.md)), 2 mail, 3 an object, 4 a
file, 5 text. Tropo Pi's `tlink.py` is this side for a Raspberry Pi; a text is UTF-8, and a file is a version byte
(1), the name's length and the name (UTF-8, 60 bytes at most), the content's CRC-32 (little endian), then the content.

## 7. Time on the air

A burst is 4 blocks at most: under 5 s with a 300 ms lead-in, inside the radio core's limit for an APRS transmission.
Then the radio listens: nothing of the computer's goes out until the computer hands it the next burst. How much a
message may send in all is the computer's rule (Tropo Pi: 2 minutes for one message, its repeats included). The
radio's transmit checks and time-out apply to every burst as to any transmission.

## 8. Memory, the screen

Data mode's state comes from the RTOS heap while it is on: about 1.8 KB (the ring, the staging area), beside the
modem's 2.3 KB while it listens and 1.8 KB while a burst goes out ([tropo-link.md](tropo-link.md) 5). Turning it on
with no memory left leaves it off (POLL says so), and the computer asks again. Ended, every byte goes back.

The status strip shows **DATA** while data mode is on, as it does for DMR data mode
([host-dgram.md](host-dgram.md)), and the state pill reads TX while the radio sends.

The host link task asks (the debug link's command) and the radio task works: every call into data mode takes the
radio core's copy lock (`klink_set_lock`, short copies only).

## 9. Tests and what the bench must still check

`tests/host/aprsRadioTest.c` (`aprsRadioTestKlink`, `test_klink_data`), through the radio core and the debug link's
command: data mode off until asked, on with APRS's own link switch off, ended by "off" and by itself after 30 s with
the heap whole; a DATA burst to us taken and acknowledged at once with the squelch still open, the acknowledgement's
lead-in and length; a block lost and the acknowledgement's bitmap without it when the burst's time is up; a burst to
another station handed over as its header alone; text to everyone handed over; the computer's burst put together,
checked and sent with its header and blocks as given, the refusals (bad, busy, no callsign, off), the other station's
acknowledgement read back as a record; off the link's channel a burst waiting and canceled. Tropo Pi's
`tests/test_tlink_firmware.py` holds that test's replies byte for byte and makes its requests, so the two sides agree
on every offset.

On the radio, before it is relied on: everything [tropo-link.md](tropo-link.md) 6 lists (the deviation, the polarity,
the receive audio), and for data mode: the time from the end of a burst to our acknowledgement on the air (the
transmitter's start, the 200 ms lead-in) against the sender's wait; the receive path coming back after the
acknowledgement in time for the next burst; and the heap's headroom with data mode on, a burst going out and SSTV or
packet in use.
