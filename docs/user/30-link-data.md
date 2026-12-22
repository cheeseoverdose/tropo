<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tropo Authors -->

# The Tropo link's data

With a Raspberry Pi on the programming cable (the Tropo Pi kit), the radio carries messages, photos and small files
for it on the Tropo link: the 70 cm channel it shares with Tropo Deck and Tropo Beam radios (LilyGO's T-Deck and
T-Beam) and with other stations like this one. You use it from your phone, on the Pi's page. The radio is the Pi's
modem on the link, as it is its packet modem on FM ([Packet radio](27-packet.md)) and its data modem on DMR
([DMR data](29-dmr-data.md)). The full description is in [the spec](../spec/link-data.md). Which radios have it is in
the [feature matrix](../feature-matrix.md) (`TROPO_LINK`).

Not checked on the air yet: the times here are calculated from the link's timings.

## Which speed

You don't set one. Every transmission on the link begins with a short header that every radio there can hear,
saying who sends, who it is for, and **the fastest speed the sender's radio has**. Nobody sends a station faster than
its own headers say it can hear, and each acknowledgement names the speed wanted next.

| Between | Speed |
|---|---|
| This radio and any station | 1000 bits a second, through the FM audio path: the one speed an FM radio has on the link |
| Two Tropo Decks or Tropo Beams | LoRa when signals are weak, up to 15,000 bits a second when they are strong: they step up and down by themselves |

A fast pair and a slow radio share the channel, and each hears the other's headers. The Pi's page lists the stations
heard with the fastest speed each has.

## On the radio

1. Set your callsign in **Tools > APRS** (the same one APRS, packet and DMR data use). Every header carries it, and
   the radio sends nothing on the link without it.
2. Pick a channel at the link's frequency: FM, 25 kHz wide, 432.650 MHz unless you changed it (**Tools > APRS > Tropo
   link**'s Frequency row shows and sets it, the same frequency a Tropo Deck's first channel has). The radio hears
   the link only while it sits on that channel.
3. Plug in the Pi and turn **70 cm link** on from your phone. The status strip shows **DATA** while it is on, and the
   state pill reads TX while the radio sends.

APRS's own **Tropo link** switch is a different thing: it moves your APRS beacons and messages onto the link
([APRS: With Tropo Decks](13-aprs.md#with-tropo-decks)). Messages and files from the Pi work with it on or off.

## What the radio does

- It takes what is sent to your callsign and **acknowledges each burst at once**, saying which of its blocks came.
  The sender repeats the ones that didn't.
- It hands the Pi every header it hears, so the Pi knows who is on the channel and how fast each can go.
- It sends the Pi's bursts, one at a time, after the channel is clear. A burst is 4 blocks of 100 bytes at most,
  under 5 seconds on the air; then it listens for the acknowledgement.

The Pi does the rest: it cuts a message into blocks, sends again what wasn't acknowledged, puts together what
comes, and keeps one message or file to 2 minutes on the air in all. Turn the link off on the Pi's page, or unplug the
Pi, and half a minute later the radio is as it was.

Nothing is encrypted, and the link's format is published ([the spec](../spec/link-data.md)): every header carries
both callsigns. What you send, and where, is yours to answer for under your license.
