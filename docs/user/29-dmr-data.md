<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tramper Nav Basic Authors -->
<!-- Copyright (c) 2026 The Tropo Authors -->

# DMR data

With a Raspberry Pi on the programming cable (the Tropo Pi kit), the radio carries data for it on the DMR channel it
is on: messages, photos and small files between two such stations, used from your phone. The radio is the Pi's DMR
data modem, as it is its packet modem on FM ([Packet radio](27-packet.md)). It sends each piece as confirmed data: the
other radio acknowledges it, what that radio missed goes again, and the Pi hears how each piece ended. The full
description is in [the spec](../spec/host-dgram.md). Which radios have it is in the
[feature matrix](../feature-matrix.md) (`HOST_DGRAM`).

Not checked on two radios yet: the times below are calculated from DMR's timings.

How fast it goes depends on the radio's DMR chip. Confirmed data goes at rate 3/4, 16 bytes a block. A radio whose
chip can't send rate 3/4 blocks that a receiver decodes sends at rate 1/2, 10 bytes a block, and takes half as long
again for the same data. The phone shows the times for the radio on the cable, and the Pi's sizes are set for the
slower rate.

## On the radio

1. Set your callsign in **Tools > APRS** (the same one APRS and packet use). Every piece of data begins with it, and
   the radio sends none without it.
2. The radio needs its DMR ID, from the codeplug ([DMR](09-dmr.md)). The other station's Pi sends to that ID.
3. Pick a DMR channel, the same one on both radios: simplex (no repeater, the same frequency to receive and transmit),
   in an amateur band, one the radio may transmit on, with privacy off. Data is never sent encrypted, so on a channel
   with privacy on the radio sends none.
4. Plug in the Pi and turn **DMR data** on from your phone. The status strip shows **DATA** while it is on, and the
   state pill reads TX while the radio sends.

The radio sends only when the channel is clear. It takes nothing from the Pi that doesn't begin with your callsign,
and it keeps an account of its own time on the air: 150 seconds at once, a quarter of the time in the long run. Data
mode ends by itself 30 seconds after the Pi stops asking (unplugged, or turned off), and at every power-up; the Pi
asks again by itself while DMR data is on there.

Leave the radio on that channel while you use it: data mode follows the channel the radio is on, and a piece the Pi
hands over on a channel that can't send data is refused, with the reason on the phone.

## On your phone

Open the Pi's panel (join its Wi-Fi), then **More > DMR data**.

| Part | What it does |
|---|---|
| DMR data | **Turn on** / **Turn off**. The line under it shows the frequency, your callsign and DMR ID, and when the channel can't send data, why. It is off each time the Pi starts, unless **Keep it on after a restart** is ticked: for a station left on its own, which then comes back by itself after a power cut |
| Your other station | Its radio's DMR ID, and a name for it. **Test the link** sends one short piece and says how long the other radio took to acknowledge it and whether its Pi answered. **Speed test** sends 5.5 KB of plain text and says how many bytes a second got through |
| Messages and files | A message of up to 500 bytes; a photo, shrunk first to **Small**, **Medium** or **Large** (4, 8 or 16 KB); any other file of up to 16 KB. Under each: how many pieces the other radio has acknowledged, then ✓ when it has them all, then ✓✓ when the other Pi answered that the whole thing came and, for a file, that its check is right. One that didn't get there says why, with **Send again** |

How long one try of a piece is on the air (the longest piece is 568 bytes):

| Piece | Rate 3/4 | Rate 1/2 |
|---|---|---|
| 64 bytes | 0.5 s | 0.7 s |
| 256 bytes | 1.3 s | 1.9 s |
| 568 bytes | 2.5 s | 3.8 s |

With the other radio's acknowledgment between the pieces, that is about 180 bytes a second at rate 3/4 and 130 at
rate 1/2 when nothing is lost. At rate 1/2 the largest file is about 2 minutes on the air.

The Pi's email check-ins can go this way too, instead of by packet on FM: **More > Mail**, **Check-ins go by**, on
both stations. Their frames go once each, unacknowledged by the radios, and the check-in's own reports have what was
lost sent again.

Nothing is on the air more than 2.5 minutes, resends included. The radio tries a piece up to 4 times (the tries of
confirmed data, a setting), and the Pi hands it a piece only while every one of those tries would still fit. When the
next piece doesn't fit, the file stops and says how many pieces were acknowledged.

## When something doesn't work

| What you see | What to do |
|---|---|
| No DATA on the radio | Is the Pi's panel showing the radio connected, and DMR data turned on? |
| "The radio isn't on a DMR channel", "goes through a repeater", "isn't in an amateur band" | Pick a DMR simplex channel in an amateur band, the same on both radios |
| "This channel has a privacy key" | Turn privacy off on the channel: data is never sent encrypted |
| "The radio has no callsign" | Set it in **Tools > APRS** |
| "Not delivered: the other radio didn't acknowledge it" | The other radio is out of range, off, on another channel or color code, or has another DMR ID than the one set on the phone |
| "Stopped: the rest wouldn't fit in 2.5 minutes on the air" | Too many pieces had to go again. Try a smaller photo or file, or a better path between the radios |
| ✓ and "Its Pi didn't answer" | The other radio has it, and its Pi didn't answer: its Pi is off or its DMR data is, or that station has another callsign (a Pi answers only its own callsign's stations) |
