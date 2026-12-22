<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tramper Nav Basic Authors -->
<!-- Copyright (c) 2026 The Tropo Authors -->

# Voice memos on FM

With a Raspberry Pi on the programming cable (the Tropo Pi kit), the radio sends a recording from your phone on the
FM channel it is on, then your callsign in Morse. You record on the phone, pick the recording in the Pi's page, and the
radio keys by itself: no PTT to hold. The full description is in [the spec](../spec/host-voice.md).

## On the radio

1. Set your callsign in **Tools > APRS** (the same one APRS and packet use). Without one the radio sends no memo: the
   Morse ID needs it.
2. Pick the FM channel to send on: in an amateur band, one the radio may transmit on. Its power is the memo's power.
3. Send the memo from the Pi's page. The radio waits for the channel to be clear (up to 30 seconds), then the screen
   says **SENDING** while the memo and the ID go out.

**PTT** stops a memo on the air, or one waiting for the channel to clear, and you talk instead.

## Limits

- A memo with its ID is never longer than 2 min 30 s on the air, nor than the channel's transmit time-out.
- The level is **Tools > APRS**'s audio level, the one APRS tones use.
- If the Pi falls 2 seconds behind (its Wi-Fi or the cable busy), the radio stops the memo.
