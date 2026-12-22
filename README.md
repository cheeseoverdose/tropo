<!-- Tropo: this section is the fork's; RadioFoundry's README follows it unchanged -->
# Tropo

> **For the Baofeng DM-32UV only.** This firmware is built, tested and supported for no other radio. The other radios
> in the source tree and in RadioFoundry's README below are RadioFoundry's: this fork doesn't build them.

**Ham radio and maps firmware for the Baofeng DM-32UV, based on
[RadioFoundry](https://github.com/radiofoundry/radiofoundry) (MIT licensed).** It grew from Tramper Nav Basic
(github.com/cheeseoverdose/tramper-nav-basic), also MIT, and keeps its radio and map features and nothing else.
Everything RadioFoundry does stays as it is. On top of it:

| | |
|---|---|
| SSTV | Slow-scan pictures received on the FM channel (Tools > SSTV) and sent from it, test patterns too; a computer on the cable sends its own pictures through the radio ([guide](docs/user/26-sstv.md), [spec](docs/spec/sstv.md)) |
| APRS | Position beacons (plain, compressed, SmartBeaconing), messages with acks, the stations heard (Mic-E, objects and weather stations read too) in a list and on a map of their own, a digipeater, a KISS TNC and an iGate with a computer, on FM and over DMR ([guide](docs/user/13-aprs.md), [spec](docs/spec/aprs.md)). It doesn't make objects or decode telemetry |
| Weather over APRS | A weather meter's reading on the programming port (a Kestrel DROP through Tropo Pi's bridge): on Home and the Weather page, and if you choose in each beacon's comment or as an APRS weather station (your callsign with SSID 13) ([spec](docs/spec/weather.md)) |
| Data | With a Raspberry Pi on the cable ([Tropo Pi](https://github.com/cheeseoverdose/tropo-pi)), three ways to move messages and files from a phone, iPad or computer: the Tropo link ([guide](docs/user/30-link-data.md)), DMR data ([guide](docs/user/29-dmr-data.md)) and packet radio ([guide](docs/user/27-packet.md)). Email goes over packet or DMR data |
| The Tropo link | The 70 cm channel shared with Tropo Deck and Tropo Beam radios (LilyGO's T-Deck and T-Beam 1W). Every transmission opens with a header saying how fast the sender's radio can go, so each pair uses the fastest speed both have: this radio 1000 bits a second through its FM audio path, two LilyGO radios up to 15,000. APRS works on it too ([spec](docs/spec/link-data.md), [APRS on it](docs/spec/tropo-link.md)) |
| Maps | GPS navigation in the style of the old handheld receivers: a track log, waypoints, courses, a pointer and a trip computer, on a map of the North Island of New Zealand with contour lines ([guide](docs/user/24-navigation.md), [spec](docs/spec/navigate.md)) |
| Satellites | RadioFoundry's satellite tracking, in this image again: Tools > Satellite lists the next passes of up to ten satellites from the GPS position, then follows the one you pick on a sky plot, its downlink, uplink and tone set for you and both frequencies corrected for Doppler. Tropo Pi keeps the amateur satellites' frequencies, tones, working status and Keplerian elements, loads the ten you choose over the cable, and can start the radio tracking one from its page ([guide](docs/user/18-satellite.md), [spec](docs/spec/satellite.md)) |

<p>
<img src="docs/ux/screens/240x320i10x5/home_fm.png" width="200" alt="Home screen: an FM repeater channel, its frequency, offset and tone">
<img src="docs/ux/screens/240x320i10x5/nav_map.png" width="200" alt="Map page: the track, waypoints and the radio">
<img src="docs/ux/screens/240x320i10x5/nav_map_contours.png" width="200" alt="Map page with contour lines, a line every 20 m, below Whakapapa on Ruapehu">
<img src="docs/ux/screens/240x320i10x5/nav_pointer.png" width="200" alt="Pointer page: the way to a waypoint">
<img src="docs/ux/screens/240x320i10x5/nav_trip.png" width="200" alt="Trip computer">
</p>

| | |
|---|---|
| Build | GitHub Actions builds it for the DM-32UV on every push (**Actions > Build firmware**). Download the artifact `tropo-firmware` and unzip it: `rfoundry_dm32.bin` is the firmware, `topo-loader.html` the contour map loader. Locally: `make BOARD=dm32` ([building](docs/dev/building.md)) |
| Install | From a Raspberry Pi running Tropo Pi, over the USB programming cable: **More > Firmware** on its page (no keys to hold; the codeplug and the codec stay). Or the RadioFoundry [web installer](https://radiofoundry.org/flash/index.html): in its Build step open **Build it yourself** and pick `rfoundry_dm32.bin` under **Firmware file**. The radio's own update mode (hold PTT and SK1 while switching on) stays as a way back |
| Releases | A push to `main` that builds clean is also a [release](https://github.com/cheeseoverdose/tropo/releases) (`tropo-<date>-<commit>`, the newest 20 kept): the image without the codec, its manifest, the RadioFoundry tools and the Codeplug Editor for the Raspberry Pi kit ([tropo-pi](https://github.com/cheeseoverdose/tropo-pi)), which fetches the newest by itself |
| Storage | The 1 MB of data flash at 0xE00000, which RadioFoundry gave to the DMR ID database: the database has 1 MB less room |
| Contour lines | The map draws them from a height map of the North Island, a file of its own (6.5 MB) loaded once over the programming cable with the contour map loader, a page for Chrome or Edge (`topo-loader.html`; or `python3 tools/topo_write.py north-island.topo`), in about 20 minutes. `tools/gen_topo.py` makes the file from LINZ's elevation data (CC BY 4.0). It stays through firmware updates. It lies in the data flash from 0x7B0000, where the DMR ID database's second area and the voice prompts' data were ([spec](docs/spec/navigate.md#9-contour-lines)) |
| Status | Tested in the host tests (the radio core against stand-ins for the hardware), not yet on a radio. The Tropo link's deviation, polarity and timing are for the bench first ([what to check](docs/spec/link-data.md#9-tests-and-what-the-bench-must-still-check)) |
| Disclaimer | Provided as is, without warranty, and used entirely at your own risk: the authors take no responsibility for how it's used. Use it only where, and in the way, it is legal in your country or jurisdiction and under your license ([DISCLAIMER.md](DISCLAIMER.md)) |

### Limitations

| Area | Limit |
|---|---|
| Language | **English only.** Spanish was taken out to make room for the North Island map; RadioFoundry's Italian, French and Chinese are off on this radio's build already |
| Navigation | Not yet run on a radio. One GPS position a second, fixed: the radio can't send the GPS module commands. No compass, so the pointer needs you to be moving. The map is the North Island only: an overview (coast, lakes, rivers, roads, towns, peaks, DOC huts and tracks, the streams, tarns and wide rivers near the tracks) and, once the height map is loaded, contour lines to the 5 km scale, from a height every 32 m within 2 km of DOC's tracks and huts and every 160 m elsewhere. It is no topographic map: carry one |
| GPS | RadioFoundry has seen the module's data on a DM-32UV, but not yet a fix outdoors |
| Satellites | Not yet run on this radio. Ten satellites at a time, FM only, passes for the next 24 hours, from an orbit model simpler than SGP4: load fresh elements every week or two (the pass list warns at 14 days). The radio fetches nothing itself: Tropo Pi, RadioFoundry's Satellite TLE page or `tools/satellite_tle.py` load it. Tracking, the Tropo link's data mode and a computer's packet, picture or voice memo session each want the receiver: use one at a time |
| DMR voice | Needs the voice codec from Baofeng's own firmware file (`DM32.01.01.049.bin`), which the installer takes from it: the codec isn't part of this firmware |
| DMR, not yet checked on this radio | Emergency, basic privacy, talker alias, text and data messages, roaming, scan, and IP over DMR from a computer on the programming cable (PPP). They are built in and host tested only. A DMR receive fault after hours of uptime was seen once (cause unknown). As a split duplex repeater, the transmit half of a pair hasn't been tried |
| DMR ID database | 1 MB less room: navigation uses that flash (above). With the height map loaded it has 256 KB, about 17,000 callsigns: a larger database written from the Codeplug Editor takes the contour lines away until the height map is loaded again |
| FM | Transmit deviation at 12.5 kHz is still low. No VOX: reading the microphone level isn't written for this radio. Air band AM receive doesn't work on the newer RF section (diagnostics line ending `rf B`) |
| Connections | No USB on this radio: the programming cable's serial port carries the debug link (the Raspberry Pi's bridge uses it) and IPv4 over PPP into DMR data, one at a time. RadioFoundry's services on that link (the web page, rigctld, KISS, TFTP, SNMP) and its hotspot mode are left out for room, and Tools and Settings don't list them. No USB network mode, and no USRP network voice (the cable is too slow) |
| Cable and PTT | The cable's line into the radio is also its PTT line: a cable whose computer or Pi is switched off keys the radio until the time-out. Switch the radio off or unplug the cable first ([Radios](docs/user/23-radios.md#what-the-dm-32uv-lacks)) |

The full list of what RadioFoundry has checked on the DM-32UV is in
[Radios](docs/user/23-radios.md#baofeng-dm-32uv) and the [feature matrix](docs/feature-matrix.md).

RadioFoundry's README follows, unchanged. It describes RadioFoundry and all the radios it supports, not this fork.

---

# RadioFoundry

**English** · [简体中文](README.zh.md)

**Free, MIT-licensed multi-mode firmware for affordable digital radios: DMR, P25, NXDN and FM.** One shared core runs the digital voice stacks, the UI, the codeplug and
the host tools; each radio adds a thin board layer. It brings the features low-cost stock firmware leaves
out, with a UI designed from first principles. Anyone can use it for anything, commercial products included.

### 🌐 [radiofoundry.org](https://radiofoundry.org)

**The website is the recommended way to install RadioFoundry and to edit your radio's codeplug.** In a Chromium browser
(Chrome, Edge), plug in the radio and use the [web installer](https://radiofoundry.org/flash/index.html) to back up,
install, update and restore, and the [Codeplug Editor](https://radiofoundry.org/codeplug/index.html) for channels, zones,
contacts and the DMR ID database. Nothing to install, and your files never leave your computer. The command line tools
and the [manual steps](docs/user/02-installing.md) are for scripting and for browsers that can't talk to a radio.

**[Install](docs/user/02-installing.md)** · **[User manual](docs/user/README.md)** · **[Radios](#radios-and-status)** ·
**[Features](#features)** · **[Developer docs](docs/dev/README.md)**

<p>
<img src="docs/ux/screens/240x320i10x5/home_fm.png" width="200" alt="Home screen on an FM channel">
<img src="docs/ux/screens/240x320i10x5/home_dual_two_rx.png" width="200" alt="Dual watch with both channels receiving">
<img src="docs/ux/screens/240x320i10x5/tools.png" width="200" alt="Tools: scan, position, hotspot, USB network, repeater, roaming, APRS">
<img src="docs/ux/screens/240x320i10x5/zone_offer.png" width="200" alt="A zone shared by another radio, offered for import">
</p>
<p>
<img src="docs/ux/screens/160x120i5/rx_group.png" width="200" alt="A group call with the caller's name and location">
<img src="docs/ux/screens/160x120i5/message_view.png" width="200" alt="A text message with quick replies">
<img src="docs/ux/screens/160x120i5/zone_offer_preview.png" width="200" alt="Previewing a shared zone's channels">
<img src="docs/ux/screens/160x120i5/emergency.png" width="200" alt="An emergency call">
</p>
<p>
<img src="docs/ux/screens/128x64/home_fm.png" width="200" alt="Home screen on an FM channel">
<img src="docs/ux/screens/128x64/tx.png" width="200" alt="Transmitting">
<img src="docs/ux/screens/128x64/contacts.png" width="200" alt="Contacts">
<img src="docs/ux/screens/128x64/zones.png" width="200" alt="Zones">
</p>

<sub>Top to bottom: DM-32UV (240x320 color), DM-1701 (160x120 color) and DM-1801 Pro (128x64 mono) screens, rendered
by the UI simulator (`make -C tests/host ui-gallery`).</sub>

## Radios and status

<!-- generated: tools/boards.py docs radios; edit boards/*/board.toml [status] and docs/spec/radios.md -->
| Radio | Builds | Host tests | On the radio | Support |
|---|:---:|:---:|:---:|---|
| [Baofeng DM-32UV](docs/testing/dm32-bringup.md) | ● | ● | ● | FM and DMR voice both ways, CTCSS/DCS, APRS both ways, GPS data, the hotspot and each split duplex half work on air. Open: FM deviation at 12.5 kHz and an outdoor GPS fix. |
| [Baofeng DM-1701](docs/spec/hardware-dm1701.md), Retevis RT84 | ● | ● | ● | FM, DMR voice and data, text messages, alerts, emergency, scan, the hotspot, single frequency repeating, each split duplex half and the USB network services work on air. Open: standalone SFR and a two-radio split duplex pair. |
| [Baofeng DM-1801 Pro](docs/testing/dm1801pro-bringup.md), DM-1801 | ● | ● | ● | FM with CTCSS/DCS, DMR voice with the radio's own codec, DMR data and text, the hotspot, single frequency repeating, the PPP network services and each split duplex half work on air. Open: VHF transmit and VOX. |
| [Radioddity DB25-D PRO](docs/spec/hardware-db25d.md), Kydera CDR-300UV (mobile) | ● | ● | ● | FM and DMR voice both ways, the hotspot, the DMR VFO, the PPP network services, cable programming and settings storage work on the radio. The older FD6818 batches run the same image, untested on a radio. Open: the Retevis RT73. |
| [TYT MD-380](docs/testing/md380-bringup.md), MD-390, Retevis RT3 | ● | ● | ● | FM with CTCSS both ways, DMR voice and SMS in simplex and through a repeater or hotspot on either slot, and codeplug and ID database programming work on a UHF radio. Open: DCS, the tone deviation and the untested VHF image. |
| [TYT MD-UV380](docs/testing/mduv380-bringup.md), MD-UV390, Retevis RT3S, MD-UV390 Plus 10 W | ● | ● | ● | Built on the UV380 family code, with the MD-UV380's keys, display, power tables and GPS. Run on radios by community testers. |
| [TYT MD-9600](docs/spec/hardware-md9600.md), Retevis RT90 (mobile) | ● | ● | ● | One image serves every board revision. On a V1-V3 radio, FM and DMR on both bands, DMR voice and data, text messages, roaming, scan, dual watch, APRS, the hotspot, each split duplex half and the USB network services work on air, with every power level checked on a wattmeter on both bands. V4A/V5 boards are detected; on older boards the radio asks for the revision once. Open: V4 boards have not run on a radio, one V4A/V5 report has DMR transmit dropping out (#750), and SFR loses inbound voice frames. |
| [Retevis RT10](docs/spec/hardware-rt10.md) | ● | ● | ● | Boots from the boot ROM with the host link, stub entry, the watchdog and the crash log. FM receive with CTCSS/DCS decode, FM transmit, DMR transmit and receive with the radio's own codec, P25 (conventional, and trunked transmit) and NXDN at 4800 bit/s on stored channels, and APRS transmit work on the radio. |
| AnyTone AT-D878UV, AT-D878UV Plus, AT-D878UVII Plus, AT-D868UV v2b (96 KB RAM) | ◐ | ◐ | ◐ | In progress ([#391](https://github.com/radiofoundry/radiofoundry/pull/391)). FM, DMR, GPS, APRS, display, keys, settings, codeplug, USB programming and beeps work on the AT-D878UV; AT-D868UV v2b is untested. Open: Bluetooth. |
| Radioddity GD-77 / GD-77S, TYT MD-760, Baofeng DM-1801 v1 / DM-860, RD-5R | ◐ | ◐ | ◐ | In progress ([#111](https://github.com/radiofoundry/radiofoundry/pull/111)). 128x64 UI, keys, power, FM receive and DMR data work. Open: transmit, codec and update path on a radio (newer DM-1801 and DR-1801 are different hardware). |
| Radioddity GD-88 | ◐ | ◐ | ◐ | In progress ([#132](https://github.com/radiofoundry/radiofoundry/pull/132)). FM, DMR voice and data, P25 and NXDN voice, dual watch on the second receiver, transmit, settings and host link work on the radio. Open: power-level wattmeter check. |
| AnyTone AT-D578UV (mobile) | ◐ | ◐ | ◐ | In progress ([#291](https://github.com/radiofoundry/radiofoundry/pull/291)). FM, DMR voice, SMS, positions, dual watch, GPS, APRS RX, P25 and NXDN voice and the flash stub work on GD32F303; beta builds exist for all variants. Open: air band AM on KTMicro ([hardware-anytone.md](docs/spec/hardware-anytone.md)). |
| TYT MD-2017 / Retevis RT82 | ◐ | ◐ | ○ | In progress ([#297](https://github.com/radiofoundry/radiofoundry/pull/297)). Builds on the UV380 family with the MD-2017's pins, keys, navigation ring and second AT1846S; second receiver rests. Open: every function on air. |
| Baofeng DM-36 | ○ | ○ | ○ | In progress ([#607](https://github.com/radiofoundry/radiofoundry/pull/607)). FM, display, keys and programming work. Open: DMR voice on air and power levels. |
| AnyTone AT-D890UV, BTECH DA-7X2 / DA-7X2 PRO, BridgeCom Maverick / Maverick Pro | ○ | ○ | ○ | In progress ([#700](https://github.com/radiofoundry/radiofoundry/pull/700)). DA-7X2 (#639) and Maverick (#871) are the same radio. |
| AnyTone AT-D168UV / AT-D168UV PRO, Radioddity GD-168 / GD-168 PRO | ○ | ○ | ○ | In progress ([#439](https://github.com/radiofoundry/radiofoundry/pull/439)). GD-168 (#743) is the same radio. |
| Radioddity DB40-D, Kydera CDR-700UV (mobile) | ○ | ○ | ○ | Planned. Hardware needed. Dual HR_C7000-class SoCs (A and B); follows the GD-88 port. |
| AnyTone AT-D868UV (64 KB RAM) | ○ | ○ | ○ | Planned. Follows the AT-D878UV port; needs a build that fits 64 KB RAM. |
| BTECH DMR-6X2 / DMR-6X2 PRO, Alinco DJ-MD5, Radioddity GD-AT10G | ○ | ○ | ○ | Planned. Follows the AT-D878UV port. |
<!-- end generated -->

● done&nbsp;&nbsp; ◐ partly, or only in the linked pull request so far&nbsp;&nbsp; ○ not yet

- **Releases** carry firmware for the supported radios (without the codec), `rfoundry` for Windows, macOS and Linux,
  and the user manual as a PDF. Nothing to build: install with the [web installer](https://radiofoundry.org/flash/index.html), or see [Installing](docs/user/02-installing.md).
- **What has been checked on the air**, per feature and per radio: [on-air coverage](docs/testing/on-air-coverage.md)
  and the [feature matrix](docs/feature-matrix.md#checked-on-each-radio). "Host-tested" means it works against
  simulated chips, not yet on air.
- **Check TX frequency** against an external reference (counter, service monitor or MMDVMCal) before relying on it:
  accuracy comes from each radio's factory calibration, and one MD-380 measured 1.9 kHz high
  ([#108](https://github.com/radiofoundry/radiofoundry/issues/108)).
- The chips in each radio and the planned port order: [docs/spec/radios.md](docs/spec/radios.md).

## Features

| Feature | What it does |
|---|---|
| **DMR voice** | Group and private calls, talker alias, basic privacy ([dmr-voice](docs/spec/dmr-voice.md)) |
| **DMR data** | Text messages, wireless zone & channel sharing, ARS, LRRP, call alert, radio check ([dmr-data](docs/spec/dmr-data.md), [zone-share](docs/spec/zone-share.md)) |
| **Emergency** | Alarm, emergency call with hot mic, alerts ([dmr-emergency](docs/spec/dmr-emergency.md)) |
| **FM** | CTCSS/DCS, roger beep, 1750 Hz burst ([radio-features](docs/spec/radio-features.md)) |
| **Dual watch, scan, VFO** | Two channels at once; zone, VFO and dual watch scan that stops for DMR calls in progress; any frequency by hand in FM or DMR ([radio-features](docs/spec/radio-features.md)) |
| **Roaming** | Moves to the strongest repeater of a zone, surveying sites during idle beacons ([dmr-roaming](docs/spec/dmr-roaming.md)) |
| **APRS** | Position, status and messages on FM, positions over DMR to an APRS gateway, KISS TNC ([aprs](docs/spec/aprs.md)) |
| **Hotspot** | The radio is an MMDVM modem over USB, including MMDVM single frequency repeating ([mmdvm-protocol](docs/spec/mmdvm-protocol.md), [sfr](docs/spec/sfr.md)) |
| **USB network** | The radio is a USB network adapter that routes IP over DMR, with a status page, rigctld, KISS over TCP, APRS-IS, mDNS, TFTP and SNMP on the link ([usb-network](docs/spec/usb-network.md), [tcp-services](docs/spec/tcp-services.md)) |
| **Split duplex repeater** | Experimental: two radios on one MMDVM host as a full duplex repeater ([split-duplex](docs/spec/split-duplex.md)) |
| **Programming** | The Codeplug Editor on the web site, or qdmr ([cps-protocol](docs/spec/cps-protocol.md)) |
| **UI** | Designed from first principles, the same on a 128x64 mono LCD or a 240x320 color panel, keypad or knob, with press budgets checked by the host tests ([principles](docs/ux/principles.md), [screens](docs/ux/screens/)) |

What each radio supports is in the [feature matrix](docs/feature-matrix.md). Every feature that costs flash has a
build switch ([build-config](docs/build-config.md)).

## Interoperability

**Across hardware.** One core runs on every radio, and never checks which radio it's on. A board file picks the chips
and describes the bands, power levels, screen and keys. Today that's two MCUs (STM32F405, C-SKY CK803S), three DMR
modems (HR_C5000, HR_C6000, HR_C7000) and four RF chips (AT1846S, BK4819, FD6818, SKY72310) under the same code.

**With the radios and software people already have.** We support the formats other radios use:

| Area | Supported now | Planned |
|---|---|---|
| Air interface | ETSI DMR Tier II: simplex, repeater, MMDVM SFR (single frequency repeater), repeater roaming | Standalone SFR (repeater and user roles on a channel); ETSI Tier III trunking |
| Text messages | ETSI IP text (the default; individual texts confirmed); Motorola TMS; ETSI short data in 7-bit, ISO 8859, UTF-8 and UTF-16; ETSI UDT text | Hytera text format |
| Location | Motorola LRRP location answers and ARS registration; ETSI GPS Info in voice calls (the caller's position shown with distance and bearing, ours sent from the APRS position); APRS position, status and messages on FM (Bell 202 AFSK) and positions over DMR to an APRS gateway ID; KISS TNC on USB | NMEA from the radio's GPS receiver, ETSI UDT location reports, APRS receive and iGate on radios that can sample received audio |
| Signaling | call alert, radio check and emergency, each in the Motorola and ETSI forms; talker alias in all four ETSI formats | DTMF and 5-tone on FM |
| Privacy and encryption | Motorola Basic Privacy, Anytone 16-bit Basic Privacy | ARC4 and AES-256 per the DMR Association interoperability profiles |
| Programming | The Codeplug Editor on the web site: every RadioFoundry radio over USB or the programming cable, CSV and qdmr YAML import and export, DMR ID database and contacts from RadioID.net. qdmr, over its open-firmware codeplug protocol | an open, published native codeplug format with its own qdmr driver |
| Hotspot and network | MMDVM modem protocol (MMDVMHost, Pi-Star, WPSD and the networks behind them); IP over DMR with the radio as a USB network adapter (confirmed data, SAP 3 compressed UDP headers, control station mode for dispatch software); HTTP status, Hamlib rigctld, KISS over TCP, APRS-IS, mDNS, TFTP and SNMPv2c on the USB link; two radios as one full duplex repeater (experimental, build switch; each half passes on air, one pair checked on the bench) | the split duplex host side (`tools/split_duplex_host.py` is a test host) |
| Audio to a computer | | USRP over UDP (AllStarLink, DVSwitch), USB sound card with serial-line PTT ([usb-audio](docs/spec/usb-audio.md)) |

"Supported now" means built and passing its tests; [Radios and status](#radios-and-status) says what is checked on air.
Every format is specified in [docs/spec](docs/spec), so other projects can implement the same thing.

## The AMBE codec

DMR voice needs DVSI's proprietary AMBE+2 vocoder. RadioFoundry never ships it, in this repository or in any binary.

Each radio runs the codec from its own stock firmware. [rfoundry](tools/rfoundry/README.md) takes it from the stock
firmware file you downloaded, on your machine, checks that file by SHA-256 and writes the codec with RadioFoundry. If the radio
already holds the right codec, it writes only RadioFoundry's own sectors. Without a codec the firmware runs FM only. Details
and supported stock files: [the codec](docs/dev/codec.md).

## Building

You need make, Python 3.11 or later, and `arm-none-eabi-gcc` (STM32F405 radios) or a `csky-elf` GCC (HR_C7000
radios).

```
tools/boards.py list        # the board ids
make BOARD=dm1701           # one board's image; there is no default board
make -C tests/host          # host tests
tools/ci.sh                 # everything a pull request must pass
```

Toolchains, make targets and each radio's flashing route: [building](docs/dev/building.md).

## Documentation

| | |
|---|---|
| [User manual](docs/user/README.md) | Installing, keys and screens, FM, DMR, messages, hotspot, settings, troubleshooting (also a PDF in each release) |
| [Developer docs](docs/dev/README.md) | Architecture, building, adding a radio, testing, the debug link, CPS, the codec, contributing, releases |
| [Specs](docs/spec/README.md), [UX](docs/ux/), [Testing](docs/testing/README.md) | Behavior, hardware and protocols; UI design; test procedures. Everything: [docs/README.md](docs/README.md) |

## How it's tested

| Level | What it does |
|---|---|
| Unit | Single pieces (error correction, encoders, the settings format) against answers from the standards or real radios |
| Software in the loop | The real firmware code, built for the host, runs whole features (calls, messages, codeplug writes) against simulated chips |
| UI simulator | Draws the real screens at every display size, walks the menus with scripted keys, and renders every screenshot here |
| Hardware in the loop | The same kind of scripts against a radio on USB over the [debug link](docs/spec/debuglink.md), with an SDR bench as the other station ([tests/hil](tests/hil/README.md)) |

`tools/ci.sh` builds every radio with each feature switch on and off, checks that every image fits, and runs the
license and clean-room checks. CI runs the host tests (also under ASan and UBSan) and every default build on each
push, and the full matrix nightly ([CI](docs/dev/ci.md), [testing](docs/dev/testing.md)).

## FAQ

**Why allow commercial use?**

Why not? Commercial use is the reason we can buy $40 DMR radios. If everything DMR were ham-only, we would still be
paying $500 for a decent radio. Nobody "loses" here, because the project authors aren't trying to make any money off
of this. If someone can figure out a way to use it in their product and make money, great! We're not in the business
of selling DMR firmware, we just want everyone to have access to a decent one.

**Why reinvent the wheel?**

RadioFoundry covers most of these radios with one core under a license that lets anyone use it, so work on one radio
helps every other.

**Why another radio firmware?**

DMR has features that cheaper radios almost never implement: data, location, emergency, roaming, IP. They are
useful in commercial service and to hams alike.

**How can I help?**

Any way you can:

- **Test and report.** Run RadioFoundry on your radio and [report what breaks](https://github.com/radiofoundry/radiofoundry/issues/new?template=bug_report.yml). If the radio restarted,
  include the crash log from **Settings > Advanced > Crash log** ([settings](docs/user/17-settings.md#crash-log)).
- **Ask.** [Request a feature](https://github.com/radiofoundry/radiofoundry/issues/new?template=feature_request.yml) or [a radio](https://github.com/radiofoundry/radiofoundry/issues/new?template=radio_request.yml) you'd like supported.
- **Contribute.** Send pull requests for code or docs ([contributing](docs/dev/contributing.md)).
- **Donate or lend a radio.** This helps the most, especially older models that are hard to find now, because every
  port needs the hardware on the bench.

**Can I use RadioFoundry in my own project?**

Yes, including commercial and closed-source products. The license has one condition: keep our copyright and
license notices in the code you copy and with the firmware you ship. We also ask that you give your project its
own name. If you're adding a feature, we'd be glad to have it here, credited to you, on every radio whose
hardware can run it: start a [discussion](https://github.com/radiofoundry/radiofoundry/discussions) or send a pull
request. Details: [using RadioFoundry in your project](FORKING.md).

**Was this project AI-generated?**

No. This project is the result of thousands of hours of combined human effort from several contributors, spent on
radio teardowns, reverse engineering, software architecture, and testing. AI was used as a pair programmer to speed up
support for additional radios and to make the project's ambitious scope possible and sustainable.

## Clean room and licensing

RadioFoundry is MIT licensed ([LICENSE](LICENSE)) and a clean-room project: code is written from prose specs, datasheets and
public standards, independent of earlier radio firmwares. No GPL code, no non-commercial code, no vendor SDKs. The
rules and checks: [docs/CLEANROOM.md](docs/CLEANROOM.md). Third-party code in `third_party/` (FreeRTOS, TinyUSB, ST's
HAL and CMSIS) keeps its own permissive license ([LICENSES/](LICENSES/)). So do the few files in the tree ported from
permissively licensed code, each under its original notice: the full-rate voice decoder's dequantizer and tables come
from mbelib (ISC). To build on RadioFoundry in
another project: [using RadioFoundry in your project](FORKING.md).

## Acknowledgements

RadioFoundry builds on years of community work that opened these radios up. None of that code is in RadioFoundry (see above), but
the reverse engineering and documentation behind it made this project possible. Thanks to:

- Travis Goodspeed KK4VCZ and the md380tools contributors, for the first open work on the MD-380 family.
- Warren Merkel KD4Z, for md380tools-vm and for support of the open DMR software development community.
- Roger Clark VK3KYY, Kai Ludwig DG4KLU, Daniel Caujolle-Bert F1RMB and the OpenGD77 contributors, for open
  firmware on the GD-77, MD-UV380, DM-1701, MD-9600 and others.
- The OpenRTX team, for their hardware documentation.
- The OpenDM32 project, for its DM-32UV research.
- Jonathan Naylor G4KLX and the MMDVM and MMDVMHost contributors, for open hotspots and repeaters.
- Cort Buffington N0MJS and the HBlink contributors, for open DMR networking.
- Hannes Matuschek DM3MAT and the qdmr contributors, for qdmr, which RadioFoundry radios work with.

And to the author of mbelib, whose ISC-licensed decoder the full-rate voice decoder's dequantizer is ported from.

## Contributing

Issues and pull requests are welcome. Read [docs/CLEANROOM.md](docs/CLEANROOM.md) first, keep radio-specific code out
of `core/`, put anything that costs flash behind a `CONFIG_` switch, and make sure `tools/ci.sh` passes. Details:
[contributing](docs/dev/contributing.md). Building something on RadioFoundry in your own project? Read
[FORKING.md](FORKING.md): what the license asks, and why we'd rather have your feature here.

## Layout

| Path | What |
|---|---|
| `core/` | Radio-independent code: DMR stack (`core/dmr`), radio state machine (`core/radio`), UI (`core/ui`), hotspot, host link, codeplug, settings, CPS, debug link |
| `hal/` | Interfaces the core uses (modem, RF, audio, codec, flash, display, input), and the `board_t` descriptor |
| `drivers/` | Chip drivers shared across radios |
| `platform/` | Per-SoC startup, clocks, interrupts and RTOS glue (`stm32f4`, `hrc7000`) |
| `boards/` | One directory per radio: board descriptor, pins, feature defaults, linker script, codec hosting |
| `boot/` | First stages in front of the application, for radios whose loader starts it directly (`boot/db25d`) |
| `config/` | Build-time feature switches |
| `third_party/` | Permissively licensed upstream code, as submodules (FreeRTOS, ST HAL and CMSIS, TinyUSB) |
| `tools/` | Flashing (`rfoundry`), release packaging, codec merge, CPS client, debug link client (`rfoundry_debug.py`), CI, SDR bench tools |
| `tests/host/` | Unit and SIL tests, the UI simulator (`tests/host/sim`) |
| `tests/hil/` | HIL tests: pytest against a radio and the SDR bench |
| `docs/spec/` | Behavior, hardware facts and protocols; `gotchas.md` lists past bugs by subsystem |
| `docs/ux/` | UI principles, flows, the screenshot gallery |
| `docs/user/`, `docs/dev/`, `docs/testing/` | User manual (built to PDF on release tags), developer documentation, test procedures |
