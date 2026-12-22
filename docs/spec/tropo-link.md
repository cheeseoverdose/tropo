<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tramper Nav Basic Authors -->
<!-- Copyright (c) 2026 The Tropo Authors -->
# APRS on the Tropo link

The Tropo link is the air protocol of Tropo Deck and Tropo Beam, firmware for LilyGO's T-Deck and T-Beam radios (an
ESP32-S3 with an SX1262 chip), and the one Kerchunk Deck speaks: a 70 cm channel shared by radios of several speeds, where a short speed header opens every transmission and
the receiver picks the speed of the next one. Its slowest level, the **shared level**, is made for radios that send
and hear FSK through their FM audio path, and it is the calling level, so every radio on the channel hears every
header. With `CONFIG_TROPO_LINK` an FM radio with an APRS receive path speaks APRS on it: the same positions,
messages, acks and weather as on 144.575, between it and Tropo Decks. A computer on its cable can also use it as a
modem on the link, for messages and files: the link's data mode, which has its own page ([link-data.md](link-data.md)).

The protocol's full description is Tropo Deck's `docs/air-link.md` (github.com/cheeseoverdose/tropo-deck). The
files `core/klink/tl_frame.*`, `tl_rs.*` and `tl_smodem.*` are the same as its `components/tlink` (only the
copyright lines differ): change them in both. This page is what this firmware does with them.

| Section | Topic |
|---|---|
| 1 | The shared level |
| 2 | Transmit |
| 3 | Receive |
| 4 | The setting and the UI |
| 5 | Memory, size, the debug link |
| 6 | Tests and what the bench must still check |

## 1. The shared level

- 2000 chips a second, 2-level FSK at +-4.0 kHz (3.5 to 4.7 kHz works), Manchester coded: a data bit 1 is chips
  `1 0`, a 0 is `0 1`, most significant bit first. Nothing under about 500 Hz, so an FM audio path passes it.
- A packet is a preamble of alternating chips, a 32-chip sync (a header's: Manchester of `0x2DD4`; a block's: of
  `0x7E19`), then the payload. A header is 24 bytes: 16 of information, 8 of Reed-Solomon parity (GF(256), field
  polynomial 0x11D, first root alpha^0). A block is at most 127 bytes: `[idx | burst<<4] [msg] [type | flags<<4]
  [offset, 3 bytes] [total, 3 bytes]`, the data, a CRC-16 (CCITT, init 0xFFFF) and 16 bytes of parity, so 100 bytes of
  data in a full block.
- A burst: the header, then its blocks back to back, each with 32 chips of preamble and its sync. The header gives
  the kind (DATA 1, UI 2, ACK 3), source and destination callsigns (six 6-bit characters and the SSID, in 5 bytes),
  the blocks' level and the sender's top level, the block count and length, and the burst's number.

## 2. Transmit

`aprs_rf_take` (`aprs_ax25.c`) gives the radio core a job for the queue's first frame. With the link on, the job is
one **UI burst** (`klink_tx_begin`): the AX.25 frame without its FCS (the block's CRC and parity cover it), in as many
blocks as it needs at the block length that holds it (a 47-byte beacon: one block of 74 bytes; the longest APRS frame,
330 bytes: four of 127), from the frame's own source callsign (a weather report's SSID too) to everyone (`QST`), on
the shared level, with the shared level as our top level, so no radio ever sends us faster. Each burst has the next
burst number and each frame the next message number; both start from the clock at the first transmission, so a
restart doesn't reuse the numbers a receiver just saw. One frame goes in each transmission; packet mode's frames
(CONFIG_PACKET) stay AFSK on their own channel.

The job carries a PCM fill instead of tones (`aprs_rf_job_t.pcm`), and the radio core starts it with the board's
`tx_pcm_start` on the path the tones use (`hal_afsk.h`); a board without one can't send on the link (APRS's reason
"no AFSK"). The fill (`klink_tx_fill`, which may run in the path's interrupt) gives 8 kHz PCM, 4 samples a chip:
first the lead-in, alternating chips for APRS's TX delay (300 ms by default) while the transmitter settles, then the
header and the blocks, each chip a square at the board's amplitude, smoothed `[1 2 1]/4`, and 5 ms of silence. The
level is 5/4 of APRS's (`klink_level`): APRS's nominal 50 is about 3.2 kHz peak, the link wants 4 kHz. The frequency
is the link's channel, at 25 kHz bandwidth whatever APRS's narrow setting says. Carrier sense, the random slots, the
power, the retries after a failure and the return to the channel are APRS's ([aprs.md](aprs.md) 6). The longest
burst lasts 5.4 s with a 1 s TX delay, inside the radio core's 6 s limit for an APRS transmission. Frames built while
the link is on carry no digipeater path: the link has no digipeaters.

## 3. Receive

On the link's channel, with APRS receive on, the receive path ([aprs.md](aprs.md) 5.3) runs the link's modem instead
of the AFSK decoder: the board's FM receive audio, which must be 8 kHz (else the path doesn't start, counted as a
refused start). Packet mode (CONFIG_PACKET), when the computer has it on, keeps the AFSK decoder. Changing the setting
while the path runs stops it, and the next service starts it with the other modem.

The modem (`tl_smodem`) runs three demodulators side by side, as the AFSK decoder does: the audio as received, two
first-order high passes at 600 Hz, and a 4th-order high pass at 600 Hz against strong hum. Each tracks the chip timing
from zero crossings and hunts either sync in either polarity; a chip pair `0 0` or `1 1` marks its byte an erasure
for the Reed-Solomon. A header that decodes is a **UI burst on the shared level**: then its blocks are listened for,
each decoded, and a block of type 1 (an AX.25 frame) goes to `aprs_rx_frame` as a frame off the air, whole or once
its blocks have all come (they are put together by message number and offset). Everything else on the channel is
for others: acknowledgements, DATA bursts between Tropo Decks, and bursts on the other levels (LoRa, FSK from 4.8
kbit/s up, the weak-signal and wide levels: `tl_frame.h` has them all, numbered 1 to 12), which an FM receiver
can't read. Nor does it hear a Tropo Deck whose calling level isn't the shared one: on LoRa or a weak-signal
calling level its headers are LoRa too. A Tropo Deck sends APRS as UI bursts on the shared level, the calling
level, to everyone. With the link's data mode on for a computer on the cable, the headers and the DATA bursts to our
callsign are that computer's too ([link-data.md](link-data.md) 3), and the modem listens on the link's channel
whatever the switch below says.

## 4. The setting and the UI

Tools > APRS > **Tropo link** (On / Off, after Send weather; dimmed without the board's PCM path): with it on, APRS
works on the link's channel instead of APRS's frequency, and the Frequency row shows the link's channel; OK on it
opens the frequency entry ([aprs.md](aprs.md) 10) for the channel, 432.650 MHz until set (a Tropo Deck's first
channel, and the frequency New Zealand's band plan keeps for packet and data). With the entry open and nothing typed,
the row shows the channel as `<432.650>` and it tunes like a VFO: the knob, Up and Down step it 12.5 kHz at a time,
within the board's bands, set as they go. The hint line says "Default. Knob tunes, 0-9" on the default and "Hold OK:
default 432.650" off it, where a long OK sets the default again and closes the entry. A digit types as before. Off, APRS is back on its own frequency with AFSK, its region and custom frequency as they were; the
codeplug's APRS record keeps APRS's own frequency whatever the link does ([aprs.md](aprs.md) 11). To receive, the
radio sits on a channel at the link's frequency, FM, 25 kHz, as for APRS on its frequency.

Settings: `aprs_cfg_t.link` and `link_hz`, stored as `settings_t.aprs_link` (offset 413, was reserved) and
`aprs_link_hz` (appended at 416; 0 = the default) ([settings-store.md](settings-store.md) 3). A build without the link
reads the stored switch as off.

## 5. Memory, size, the debug link

The modem's state comes from the RTOS heap only while it works (`pvPortMalloc`): about 1.8 KB while a burst goes out
(its chips, the header and up to 4 blocks; `TL_SMOD_TX_BLOCKS` in `core/klink/tl_config.h`) and about 2.3 KB while
the receive path listens on the link's channel; data mode adds about 1.8 KB while a computer keeps it on. A burst that
finds no memory waits a second; a listen that finds none
is tried again with the receive path's usual retry. The code is about 10 KB with data mode, and its static RAM about 0.6 KB (the
Reed-Solomon tables).

The debug link's APRS view (`aprs`, [debuglink.md](debuglink.md)) adds `aprs.link_rx` (the receive path runs the
link's modem) and the counters `aprs.link_headers link_blocks link_bad link_frames link_sent`; the settings view
`set.aprs_link aprs_link_hz`, which APRS SET fields 28 and 29 set.

## 6. Tests and what the bench must still check

`tests/host/klinkTest.c`: the Reed-Solomon code within and past its capacity, the header and blocks with errors and
erasures, APRS frames from a radio with an FSK chip (Gaussian FSK, a frequency offset) through an FM receiver's audio
(band limits, hum up to 1 dB under the signal, de-emphasis, noise down to 15 dB SNR) into the receive, and from the
transmit through an FM transmitter's audio (pre-emphasis, limiter, splatter filter) into an FSK chip's receiver,
long frames in several blocks, what isn't for APRS left alone, and the refusals. `aprsRadioTestKlink`: the setting
stored and read back, a beacon going out through the radio core as a burst on the link's channel at 25 kHz with the
link's level, a message and a position heard from a Tropo Deck, our ack going back on the link, the receive path's
modem changing with the setting, and the heap given back.

On the radio, before it is relied on: the deviation the link's level gives (4 kHz wanted), the polarity (a chip of 1
is the upper frequency; `tl_smod_tx_cfg_t.invert` flips it), whether a transmitter's pre-emphasis wants the
transmit de-emphasis (`deemph`), the receive audio's hum and level, and the carrier against a reference: the
radio's hardware page notes what is known.
