<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tramper Nav Basic Authors -->

# A computer's recording sent on FM

A computer on the cable has the radio send a recording on the FM channel it is on: the radio keys, plays it, then sends
our callsign in Morse. The computer starts each one; nothing on the radio has to be open. Switch: `CONFIG_HOST_VOICE`
(`core/hostvoice`), needing `CONFIG_APRS_AFSK` (the board's PCM path to the transmitter, our callsign) and
`CONFIG_DEBUGLINK`. Which radios have it: [feature-matrix.md](../feature-matrix.md).

## 1. What the radio sends

| Item | Rule |
|---|---|
| Channel | the one the radio is on: FM, its transmit frequency in an amateur band (`aprs_amateur_hz`), allowed by the core's transmit checks (receive only, inhibit, out of band, the battery), not scanning |
| Keying | the channel's frequency, bandwidth, the power in use and its transmit tone (a repeater that wants one passes it on); the carrier 150 ms before the audio |
| Audio | the recording, then 500 ms of silence, then our callsign (the one APRS and packet frames carry, without its SSID) in Morse: 800 Hz, 20 words a minute (a dot 60 ms), 5 ms rise and fall, at half the recording's peak level |
| Level | Tools > APRS's level (the deviation APRS tones use), the recording's full scale at it |
| Length | at most 140 s of recording (`HOST_VOICE_MAX_MS`), and at most 2 min 30 s on the air with the key-up, the gap and the ID (`HOST_VOICE_AIR_MAX_MS`); no longer than the channel's transmit time-out |
| When | once the computer says GO with the ring full, and the channel is clear: idle, no PTT, no monitor, no APRS transmission, no other PCM sending. Waited for up to 30 s, then stopped |
| Ends | the ID's last element (sent); PTT, the computer's CANCEL, the computer 2 s behind (`HOST_VOICE_STARVED_MS`), or the time limit: the expected time on the air and 5 s, never past 2 minutes (stopped) |

The screen says SENDING, not TALKING, while it goes (`radio_view_t.pcm_tx`), as for an SSTV picture.

Without a callsign there is no ID, so nothing is sent: BEGIN is refused. A computer that begins a recording and stops
writing before GO (10 s with no new bytes, `HOST_VOICE_IDLE_MS`) has gone, and the recording is dropped.

## 2. The stream

IMA ADPCM (the IMA's "Recommended Practices for Enhancing Digital Audio Compatibility in Multimedia Systems", 1992), 4
bits a sample at 6 kHz, two samples a byte, the first in the low nibble, starting from silence (predictor 0, step
index 0), with no headers: 3000 bytes a second. `core/hostvoice/ima_adpcm.c` decodes it; its encoder is the reference
for a computer's.

The radio keeps the stream in a ring (`HOST_VOICE_RING`, 2 KB, 0.68 s) from the RTOS heap, taken at BEGIN and given back
when the sending ends. The board's PCM path asks for 8 kHz: each output sample is three quarters of a stream sample on
from the one before, made from the four stream samples around it (Catmull-Rom, weights in Q12 for the four offsets).
When the computer is behind, the last sample is held (no step either way) and counted as silence; the stream goes on
from where it was when the bytes come.

At 115200 baud a DATA request carries 59 bytes and its answer comes in turn, about 80 a second, 4.7 KB/s at best: 3000
bytes a second fits with room for the computer's other requests.

## 3. The debug link

DL_CMD_VOICE ([debuglink.md](debuglink.md) 3.34): STATUS, BEGIN with the stream's length, DATA ahead of what goes out,
GO, CANCEL. STATUS also says what the channel would do with a recording now, so a computer can tell its user before
sending one. Never answered over the air ([debuglink.md](debuglink.md) 7.3).

## 4. The radio core

`radio_sm.c` sends PCM on the channel for two sources, an SSTV picture ([sstv.md](sstv.md) 6) and this, through one
path (`pcm_tx_poll`): one at a time, the first asking, with the same keying, waits, PTT and finish. A source gives
what to send and its own checks; the core gives the channel. PTT stops one on the air, and one waiting for the channel
to clear.

## 5. Tests

`tests/host/aprsRadioTest.c`, the `aprsRadioTestVoice` build (SSTV on too): DL_CMD_VOICE's arguments and refusals (no
callsign, receive only, out of the amateur bands, longer than the time-out), a computer gone before GO, CANCEL before
and on the air; a recording sent as the Pi sends it (keyed with the channel's tone and APRS's level, its tone at its
level and clean of images from the rate change, then the ID: 14 elements of the right lengths); PTT, a starved stream;
an SSTV pattern going out first and the recording after it.
