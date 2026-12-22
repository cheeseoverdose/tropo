<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tramper Nav Basic Authors -->
<!-- Copyright (c) 2026 The Tropo Authors -->

# Packet radio

With a Raspberry Pi on the programming cable (the Tropo Pi kit), the radio does 1200 baud packet radio on the FM
channel it is on. The Pi runs the packet side, and you use it from your phone: APRS messages with your phone's
keyboard, a terminal to connect to a BBS, a node or another station, a mailbox where others can leave you messages,
and a list of the stations heard. The radio is the Pi's modem: it passes on every packet it hears and sends the Pi's
with your callsign. The full description is in [the spec](../spec/packet.md).

## On the radio

1. Set your callsign in **Tools > APRS** (the same one APRS uses). Every packet the radio sends carries it.
2. Turn **KISS on USB** off in **Tools > APRS**. With it on, the cable is KISS's and packet mode can't start.
3. Pick an FM channel on the packet frequency: simplex (the same frequency to receive and transmit), in an amateur
   band. 12.5 or 25 kHz, as your packet network uses. On a repeater channel or a receive-only channel the radio still
   hears packets but doesn't send.
4. Plug in the Pi. While it has packet mode on, the status strip shows **PKT**, and **TX PKT** while the radio sends
   its packets.

The radio sends only when the channel is clear, with APRS's audio level and power (**Tools > APRS > Power**). It sends
nothing the Pi gives it unless it is from your callsign, and never more than a burst of 8 packets, then one every 2
seconds. Packet mode ends by itself 30 seconds after the Pi stops asking (unplugged, or turned off), and at every
power-up.

Leave the radio on the packet channel while you use it: packet mode follows the channel the radio is on, and packets
the Pi queued for a channel you left are dropped (the Pi sends them again).

## On your phone

Open the Pi's panel (join its Wi-Fi) and tap **Packet**.

| Part | What it does |
|---|---|
| Packet radio | **Turn on** / **Turn off** packet mode. The line under it shows the channel, whether the radio can send there, and why not |
| Messages | APRS messages, as conversations: yours and those for you, with how each went (**sending**, **delivered**, **not delivered** with **Send again**, **refused**). They go through the radio's own APRS message list, so they work with packet mode off too, and the radio shows them in **Messages**. Reading one on the phone marks it read on the radio; deleting a conversation deletes it there too |
| Terminal | **Connect** to a callsign (a BBS, a node, another station), optionally through digipeaters, then type: each line goes as you send it. Not connected, a line goes out to everyone on the channel (unproto, to CQ), and the channel's unproto lines show here |
| Mailbox | Messages other stations left in your mailbox. Your mailbox answers on your callsign with SSID 1 (`ZL1ABC-1`): H for help, L lists, R reads, S sends, K deletes, B says goodbye |
| Heard | The stations heard on the channel, when last, how often; **Monitor** shows every packet |
| Setup | The terminal's and the mailbox's SSIDs, the mailbox on or off, where unproto lines go and through which digipeaters, an ID beacon (off unless set), and **KISS over Wi-Fi**: the radio as a KISS TNC (TCP port 8001) for APRS and packet apps on the Pi's Wi-Fi, packet mode on while one is connected |

APRS messages are sent on the APRS frequency (**Tools > APRS > Frequency**) and received only while the radio is on
it: for messages, keep the radio on your APRS channel; for a BBS, on the BBS's channel. The radio sends one APRS
message at a time; the Pi holds the rest and sends each in turn.

## When something doesn't work

| What you see | What to do |
|---|---|
| No PKT on the radio | Is the Pi's panel showing the radio connected? Is **KISS on USB** off? |
| "Hearing only" | Pick a simplex FM channel in an amateur band you may transmit on |
| Connect times out | Check the callsign and frequency; try a digipeater (Connect "via") or another BBS port |
| Messages say "Not delivered" | The other station didn't acknowledge it: out of range, or not listening on APRS |
