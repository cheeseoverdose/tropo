<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tramper Nav Basic Authors -->
<!-- Copyright (c) 2026 The Tropo Authors -->

# Packet radio

Packet radio for a computer on the programming cable: 1200 baud AX.25 on the FM channel the radio is on. The radio is
the computer's modem. It hands over every frame heard and sends the computer's frames with our callsign. The computer
runs the protocol: connected mode, a mailbox, a terminal, the messages. The APRS messages list keeps the messages we
send, with how each went. Code: `core/aprs/aprs_ax25.c` (packet mode), `core/debuglink/debuglink_pkt.c` (the
computer's command, [debuglink.md](debuglink.md) 3.33). Build switch: `CONFIG_PACKET` (needs `CONFIG_APRS_RX` and
`CONFIG_DEBUGLINK`). Which radios have it: [feature-matrix.md](../feature-matrix.md).

## 1. Packet mode

| Item | Behavior |
|---|---|
| On | the computer's PKT POLL with on = 1 starts it and keeps it on for 30 s (`APRS_PKT_KEEP_MS`) |
| Off | POLL with on = 0, no POLL for 30 s, or the KISS setting turned on: the host port is KISS's, packet mode can't start while it is on |
| Shown | PKT in the status strip while it is on; TX PKT while our frames are on the air |
| Ended | the frames waiting for the computer and ours waiting for the air are dropped |

Nothing is stored: packet mode is off at every power-up until a computer asks again.

## 2. Receive

While packet mode is on, the receive path (APRS's: the board's AFSK receive path or FM receive audio on the PCM
stream) runs on the FM channel the radio is on, whatever its frequency, and every frame heard goes to the computer.
A frame is taken when its address field is one (2 to 10 addresses) and a control byte follows: connected mode's I, S
and U frames too. The HDLC decoder takes frames from 17 bytes with packet mode built (two addresses, a control byte,
the FCS: an RR, a SABM, a UA has no PID); without it, from 18.

| Channel | Frames |
|---|---|
| the APRS frequency, APRS receive on | to the computer and through APRS as before (station list, messages, digipeater, iGate) |
| any other FM channel | to the computer alone: nothing digipeated, acked or listed |
| not FM, or the SSTV screen open | none: the path is off |

The frames wait in APRS's host ring (512 bytes) for the computer's READ, whole and oldest first. One that doesn't fit
is lost and counted. The path lets go at every tune and starts again on the channel tuned at the next poll; while it
runs, the receiver stays awake (no battery saving), as for APRS.

The radio never sends on the cable unasked: in packet mode the ring is the debug link's alone, and nothing goes out
as KISS. On a radio whose cable's line is also its PTT, both ends sending at once can latch it
([gotchas.md](gotchas.md) 16.5).

## 3. Send

| Check | Refused as |
|---|---|
| packet mode on | off |
| 2 to 10 addresses and a control byte, at most 328 bytes | not a frame |
| a callsign set (APRS's) | no callsign |
| the source is our callsign, any SSID: station identification in every frame | not ours |
| the channel: FM, simplex (receive and transmit the same), not receive only, transmit allowed (the PTT checks), in an amateur band the radio may send in | the channel |
| 8 frames at once, then one every 2 s (`APRS_PKT_BURST`, `APRS_PKT_REFILL_MS`); the queue's room | no room: the computer sends it again shortly |

A frame taken joins APRS's transmit queue (two frames at most, APRS's own included). The radio core sends it as it
sends APRS's: from idle only, p-persistent CSMA on the channel, APRS's level, power and TX delay, with no subtone; a
transmission carries one kind, so packet frames and APRS frames go in transmissions of their own, each on its own
frequency. The radio stays on the channel for ours.

Packet frames are the computer's to send again: one that didn't go out (the transmitter wouldn't key, the channel
stayed busy past CSMA's 10 s) is dropped, not tried again, and the next isn't held back. So is one that waited 15 s
(a channel busy that long: the computer's protocol has timed out and sent it again), and every one queued for a
channel the radio has left. Each is counted as dropped unsent.

## 4. The messages list

With packet mode built, the APRS messages list ([aprs.md](aprs.md) 4.1) keeps ours beside those heard for us, newest
first, 8 in all (4 without it); the oldest of either goes. One of ours shows the station it is to and its state:

| State | When |
|---|---|
| waiting for delivery | sent with an ack asked for, its tries going on |
| delivered | its ack came |
| sent, no delivery check | sent with no ack asked for |
| not delivered | no ack after its tries, or another of ours took its place (one is sent at a time) |
| refused by the station | a rej came |

Messages shows ours with an arrow, an ellipsis while it waits and "Failed" when it wasn't delivered; the message
itself says how it went. A message heard is checked for a duplicate against heard ones only (ours may carry the same
number). The computer reads the list, sends, marks read and deletes through PKT ([debuglink.md](debuglink.md) 3.33).

## 5. The computer

A computer that keeps packet mode on asks POLL at least every 30 s and READ often while frames come. It runs AX.25 2.2
itself: connected mode (SABM, UA, DISC, DM, I, RR, RNR, REJ; modulo 8; a window and frame length that fit the radio's
queue of two frames and its 328 bytes), unproto frames, a mailbox others can connect to, and APRS messages through
the radio's own list. The Tropo Pi kit (a Raspberry Pi on the cable, with a panel for a phone) is one.

## 6. Tests

`tests/host/aprsRadioTest.c` built as `aprsRadioTestPkt` (`CONFIG_PACKET=1`): packet mode's keep-alive, ending and
KISS; frames heard through the FM receive audio (I, S, U), the read's packing, a full ring; frames sent on the channel,
their checks, the rate, the queue, dropped on a failed key-up, gone stale or on a channel change; a beacon and ours in
transmissions of their own; the messages list's states; every PKT operation.
