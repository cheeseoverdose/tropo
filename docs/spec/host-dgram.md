<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The Tramper Nav Basic Authors -->
<!-- Copyright (c) 2026 The Tropo Authors -->

# Data mode

Datagrams for a computer on the programming cable, over DMR data: the radio is the computer's DMR data modem on the
DMR channel it is on, as it is its 1200 baud modem on FM in packet mode ([packet.md](packet.md)). The computer hands
the radio a datagram and the other station's DMR ID; the radio sends it as confirmed data, tries again what the other
radio didn't get, and says how it ended. The computer runs whatever protocol the datagrams carry. Code:
`core/dmr/hostDgram.c` (data mode), `core/debuglink/debuglink_dgram.c` (the computer's command,
[debuglink.md](debuglink.md) 3.35), `dgram_tick` in `core/radio/radio_sm.c` (the channel). Build switch:
`CONFIG_HOST_DGRAM` (needs `CONFIG_DMR`, `CONFIG_APRS_AFSK` for the callsign and `CONFIG_DEBUGLINK`). Which radios
have it: [feature-matrix.md](../feature-matrix.md).

Nothing new goes on the air. The datagrams are the IP bearer's UDP/IPv4 packets ([dmr-data.md](dmr-data.md) 11, 12),
the ones a host on the network link sends and gets ([ppp.md](ppp.md), [usb-network.md](usb-network.md)). Data mode
is the same traffic for a computer that keeps the port's debug link, where only the computer asks and the radio
answers ([gotchas.md](gotchas.md) 16.5).

## 1. Data mode

| Item | Behavior |
|---|---|
| On | the computer's DGRAM POLL with ask = 1 starts it and keeps it on for 30 s (`HOST_DGRAM_KEEP_MS`) |
| Off | POLL with ask = 0, or no keeping POLL for 30 s (unplugged, its program ended) |
| Shown | DATA in the status strip while it is on; the state pill reads TX while our data is on the air, as for any data of ours |
| Ended | the datagrams waiting for the computer and the ends of ours are dropped; ours still queued for the air are canceled unsent. One being sent finishes its tries |

Nothing is stored: data mode is off at every power-up until a computer asks again. Off, the radio is as without the
switch: a datagram for the computer is still acknowledged by the data service (the link layer is the radio's) and
kept by nobody.

## 2. On the air

| Item | Value |
|---|---|
| Packet | UDP over IPv4 over DMR packet data, individual, to the other radio's DMR ID |
| Addresses | from the computer behind our radio, 13.\<our ID\>, to the one behind the other, 13.\<its ID\>: each radio's peripheral network (TS 102 361-3 5.1.1). The radios' own services are at 12.\<ID\> and never answer these |
| Header | compressed (SAP 3: 5, 7 or 9 octets) or full (SAP 4: 28 octets), as the `udpCompress` setting and the ports give ([dmr-data.md](dmr-data.md) 11.2) |
| Confirmed (the default) | the data service's rate for confirmed IP packets ([dmr-data.md](dmr-data.md) 12.9): rate 3/4, 16 octets a block, or rate 1/2, 10 octets a block, on a modem that can't send rate 3/4 (`hal_dmr_modem_t.tx_rate34_bad`). Each block with its CRC-9, the packet's CRC-32, the Data Terminator LC; the other radio's ACK, selective ACK or NACK; 4 tries unless set otherwise (`ipConfirmedTries`), 3 s for each answer ([dmr-data.md](dmr-data.md) 12.2). POLL gives the tries and the octets a block |
| Unconfirmed (`HOST_DGRAM_UNCONFIRMED`) | rate 1/2, on air once, no answer; ones in a row to one radio share a transmission ([dmr-data.md](dmr-data.md) 12.6.2) |
| Preambles | 2 preamble CSBKs (`DMR_IPS_FEW_PREAMBLES`, [dmr-data.md](dmr-data.md) 12.6.4): the other radio is on the channel in DMR, where its receiver stays on. `HOST_DGRAM_LONG_PREAMBLE` asks for the usual 16 where they fit, for a radio that may be scanning: 0.84 s more a try |
| Payload | 1 to 568 octets (`HOST_DGRAM_MAX`): it fits one transmission with either header at either rate (the full header at rate 1/2 is 60 blocks, the 64 bursts one transmission holds), so neither the compression setting nor the modem refuses one |
| Privacy | none: a datagram goes in the clear or not at all (3), and one that came encrypted is not handed over |

Air time of one try of a confirmed datagram with the 9-octet compressed header (both ports outside the well-known
IDs), one burst a 60 ms frame: 2 preambles, the header, the blocks, the terminator. Blocks: the header, the payload
and the packet's 4-octet CRC-32, at the octets a block carries, rounded up. Calculated from the standard's timings;
`tests/host/radioCoreTest.c` checks the burst counts of the longest at both rates.

| Payload | Rate 3/4: blocks | Bursts | On air | Rate 1/2: blocks | Bursts | On air |
|---|---|---|---|---|---|---|
| 64 | 5 | 9 | 0.54 s | 8 | 12 | 0.72 s |
| 128 | 9 | 13 | 0.78 s | 15 | 19 | 1.14 s |
| 256 | 17 | 21 | 1.26 s | 27 | 31 | 1.86 s |
| 568 | 37 | 41 | 2.46 s | 59 | 63 | 3.78 s |

With the other radio's answer and the guard before the next ([dmr-data.md](dmr-data.md) 12.6.3), a 568-octet datagram
takes about 3.1 s at rate 3/4 and 4.4 s at rate 1/2 when nothing is lost: about 180 or 130 octets a second of the
computer's data. A lost block costs its own 60 ms and the transmission around it (5 bursts, 0.3 s), not the datagram
again. A datagram is on air at most the tries times one try with the full header. Not measured on the air yet.

## 3. The channel

A datagram is taken only for a channel that is all of these (`dgram_tick`). POLL says which one fails:

| Check | Refused as (`HOST_DGRAM_CH_*`) |
|---|---|
| a DMR channel, DMR running | 1 not DMR |
| simplex: direct mode (no repeater), not trunked, receive and transmit the same | 2 not simplex |
| in an amateur band (`aprs_amateur_hz`) | 3 not an amateur band |
| the radio's transmit checks for data (`tx_deny_t`: receive only, out of band, the battery, the time-out's penalty...) | 4 transmit denied, with the radio's reason |
| no privacy key on the channel: data would go encrypted | 5 privacy |

The radio sends on the channel it is on and never changes it: the computer shows the user which channel that is.

## 4. Send

| Check, in this order | Refused as (`hostDgramSend_t`) |
|---|---|
| data mode on | 1 off |
| 1 to 568 octets, a radio's ID (1 to 16776415) that isn't ours, known flags | 2 bad |
| a callsign set (APRS's) | 4 no callsign |
| the payload begins with our callsign, and the callsign ends there (`ZL1ABC-7`, `ZL1ABC>`, not `ZL1ABCD`): station identification in every datagram | 3 not ours |
| the channel (3) | 5 the channel, with why |
| air time left (5) | 7 no air time |
| room in the air queue | 6 full: again shortly |

A datagram taken joins the air queue ([dmr-data.md](dmr-data.md) 12.6.1) behind what is there, with the computer's
tag. The data service sends it as it sends the gateway's: listen before talk, one confirmed packet at a time, the
guard between transmissions. How it ends waits for the computer's READ, with the tag:

| End | When |
|---|---|
| 0 delivered | confirmed: the other radio acknowledged it. Unconfirmed: it went on air |
| 1 not delivered | no acknowledgment after the tries, or no clear channel in 10 s |
| 2 dropped | never sent: the data service refused it for 10 s (`HOST_DGRAM_WAIT_MS`), it waited 60 s in the queue (`HOST_DGRAM_AGE_MS`), or it was canceled. With the air queue's reason (`airqResult_t`) |

The radio keeps the last 8 ends (`HOST_DGRAM_RESULTS`); an older one unread is lost, and the counts in POLL still
hold. The data service drops a confirmed packet it has acknowledged before ([dmr-data.md](dmr-data.md) 12.3), so a
datagram whose ACK was lost is sent again by us and handed to the other computer once.

## 5. Air time

A computer gone wrong can't hold the channel. Every data burst of ours counts, 60 ms each
(`dmrDataServiceTxBursts`): the datagrams, their tries, our ACKs of the other station's, the radio's own data.

| Item | Value |
|---|---|
| At once | 150 s (`HOST_DGRAM_AIR_MS`) |
| Back | 1 ms for every 4 ms that pass (`HOST_DGRAM_AIR_REFILL`): a quarter of the time in the long run |
| Used up | SEND is refused (no air time) until some is back. What is queued still goes, so the count may go below 0, to -150 s at most |

This is a backstop, far above what a station needs. The computer keeps its own, tighter account for the rules of its
service; one transmission is 64 bursts at most (3.84 s), the stack's own limit.

## 6. Receive

A packet heard is the computer's when data mode is on and all of these hold (`hostDgramPacket`): individual, to our
DMR ID, confirmed or unconfirmed data, not encrypted, UDP, to 13.\<our ID\>. It waits in a ring of 1280 octets
(`HOST_DGRAM_RING`: two of the longest) for the computer's READ, whole and oldest first, with its sender's DMR ID,
both ports and whether it came confirmed. One that doesn't fit is lost and counted; its sender has our radio's ACK
all the same, so a computer reads often while datagrams come and answers at its own layer. The data service has
acknowledged a confirmed one already and dropped a repeat.

The same packet also goes to the IP gateway where one is built; with no network link up it goes nowhere there.

## 7. The computer

A computer that keeps data mode on asks POLL at least every 30 s and READ often (every 0.25 s or so while it waits
for an end or a datagram). It waits for each answer before the next request. One datagram at a time is the simple
way: SEND, then READ until its tag ends. Two in the queue keep the air busy between an end and the next SEND.
Longer messages are the computer's to cut into datagrams and put together again, each beginning with the callsign.
A computer that budgets air time counts a confirmed datagram at POLL's tries times one try with the full header
(2), and may send unconfirmed where its own exchange says what was lost: then a datagram is on air once, for a time
known beforehand. The Tropo Pi kit (a Raspberry Pi on the cable, with a panel for a phone) is one such computer:
its messages and files go confirmed, its mail check-ins' frames unconfirmed.

## 8. Tests

`tests/host/hostDgramTest.c`: data mode on the real air queue and a stand-in data service: the keep-alive and its
end, every refusal in order, the packet handed to the service (addresses, ports, delivery, the tag's way back), the
results ring, the datagrams heard and their filter, a full ring, the air time's account, and the DGRAM command's
bytes against literals. `hostDgramTest --vectors` prints those requests and replies in hex, for a computer's own
tests of its encoder and decoder.

`tests/host/radioCoreTest.c` built as `radioCoreTestDgram` (`CONFIG_HOST_DGRAM=1`): the computer speaking only
DGRAM, through the radio core, the air queue, the data service and the simulated modem, with the other station's
radio played by the data layer's own builders: the longest datagram's 41 bursts, the ACK, a lost block asked for
again and sent alone, the longest at rate 1/2 (63 bursts), the long preamble, no answer through 4 tries, unconfirmed
ones sharing a transmission; a datagram for our computer acknowledged and handed over once, a repeat acknowledged
and not handed over, a lost burst asked for again, one that came at rate 1/2, one that came unconfirmed (handed over,
nothing answered); every reason of the channel's; no callsign and a datagram that isn't ours; the computer gone.
`radioCoreTestDgramLean` runs that exchange alone with the switches a small build leaves out turned off (zone
editing and sharing, roaming, the control station, SNMP, satellite elements): data mode needs none of them.

`tests/host/uiFlowTest.c`: `DATA` in the status strip with data mode on, and `PKT` on an FM channel with both on.

On two radios: not yet. The numbers in 2 are calculated.
