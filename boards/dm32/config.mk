# SPDX-License-Identifier: MIT
# Copyright (c) 2026 The RadioFoundry Authors
# Copyright (c) 2026 The Tramper Nav Basic Authors
# DM-32UV feature defaults (config/features.mk lists them all). 880 KB of code space before the codec slot, so RAM is
# the limit: 211,456 B below the codec's RAM window (boards/dm32/memory.ld, docs/spec/hardware-dm32.md 17.1), the
# RTOS heap's 33 KB among them (freertos_board.h). Every feature the radio has hardware and glue for is on but those
# Tramper Nav Basic turns off below; with all of them (P25, P25 trunking and NXDN among them) the image kept about 920 B
# of it free: a feature that needs more RAM cuts some first, or shrinks the heap if tasks.heap_min_free shows room
# (tests/hil/test_task_stacks.py). Tramper Nav Basic's set below leaves about 34 KB of it (tools/ci.sh reports what is
# left), so here the code space runs out first. The codec's encoder and decoder share one state block
# (platform/hrc7000/vocoder.c), which P25 borrows while it runs
# The host link runs on the programming cable's UART0; USB and TCP_CONNS follow the platform
# (platform/hrc7000/config.mk), PPP is on below
# The 240x320 panel at full resolution in 16 colors (display_dm32.c, board.mk). The 16x32 font is the large class's
# channel name; text is anti-aliased, and lists and labels are one size up (9x18)
CONFIG_FONT_XL ?= y
CONFIG_FONT_AA ?= y
# FONT_BIG needs FONT_AA: off with it
CONFIG_FONT_BIG ?= $(CONFIG_FONT_AA)
# Tramper Nav Basic: the night2 theme and its Home (the LCD readout and the zone's channels, docs/spec/ui.md 2.6) are
# set aside, in the tree and off here, about 6.5 KB of code space. CONFIG_NIGHT2=y brings back both; ci's maximal
# configuration keeps building them
CONFIG_NIGHT2 ?= n
CONFIG_HOME_PANEL ?= $(CONFIG_NIGHT2)
# The bezel hides the panel's edges, in panel pixels: text 6 px from the left or right edge was still clipped on the
# radio, so 10 px left and right (the 8 px measured on the right leaves no more 8 px columns), 5 px top and bottom
CONFIG_DISPLAY_INSET_LEFT ?= 10
CONFIG_DISPLAY_INSET_RIGHT ?= 10
CONFIG_DISPLAY_INSET_TOP ?= 5
CONFIG_DISPLAY_INSET_BOTTOM ?= 5
# The frame buffer holds only the safe area inside those insets, 4 bits a pixel with each row rounded up to whole bytes:
# 220 x 310, 34,100 B at the defaults instead of the whole panel's 38,400. Nothing is drawn in the insets; the panel's
# own memory keeps their background. It is worked out here rather than written in board.mk because board.mk is read
# before this file, so a fixed number there fitted only the default insets: larger ones wasted RAM and smaller ones
# failed display_dm32.c's build-time check. tools/boards.py reads the number from MCU_DEFS, so it must be a literal
DM32_FB_BYTES := $(shell echo $$(( (240 - $(CONFIG_DISPLAY_INSET_LEFT) - $(CONFIG_DISPLAY_INSET_RIGHT) + 1) / 2 * \
	(320 - $(CONFIG_DISPLAY_INSET_TOP) - $(CONFIG_DISPLAY_INSET_BOTTOM)) )))
MCU_DEFS += -DGFX_FB_BYTES=$(DM32_FB_BYTES)u
# USRP voice over UDP: received audio alone is 352 B every 20 ms (about 17.6 KB/s before PPP, IP and UDP headers),
# more than the programming cable's 115200 baud PPP link carries (about 11.5 KB/s each way)
CONFIG_NET_USRP ?= n
# VOX reads the microphone level through hal_power_t.mic_level, which this board doesn't have yet
CONFIG_VOX ?= n
# Tramper Nav Basic: the North Island's overview map on the navigation map page (docs/spec/navigate.md 7), with
# navigation
CONFIG_NAV_BASEMAP ?= $(CONFIG_NAVIGATE)
# Tramper Nav Basic: New Zealand's clock (its daylight saving too) until a time zone is set, positions on the NZTM2000
# grid of its topographic maps, and Home's rows for someone outdoors: the time, the grid position, the height and the
# daylight left (docs/spec/navigate.md 8, docs/spec/ui.md 2.7). With navigation
CONFIG_NAV_NZ ?= $(CONFIG_NAVIGATE)
CONFIG_HOME_INFO ?= $(CONFIG_NAVIGATE)
# Tramper Nav Basic: the map's contour lines, from the North Island height file tools/gen_topo.py makes and
# tools/topo_write.py loads into the data flash (docs/spec/navigate.md 9). The file takes the DMR ID database's room
# past its first 256 KB (about 17,000 callsigns still fit) and the voice prompts', which this firmware never plays
CONFIG_NAV_TOPO ?= $(CONFIG_NAV_NZ)
# Tramper Nav Basic: the hunter's calculator (Ballistics on the main menu). Its range simulator with the scope models,
# and its shotgun, are set aside for now: in the tree, off here and in ci's maximal configuration (with the basemap's
# streams they no longer fit beside the rest). The firmware workflow builds them on their own, with the basemap off
CONFIG_BALLISTICS ?= y
CONFIG_BALLISTICS_SIM ?= n
CONFIG_BALLISTICS_SHOTGUN ?= n
# Tramper Nav Basic: the air from a weather instrument on the programming cable's jack (docs/spec/weather.md): a
# Kestrel DROP through a bridge, for the calculator and the APRS beacons
CONFIG_WEATHER ?= y
# Tramper Nav Basic: APRS with Kerchunk Deck radios (LilyGO T-Decks) on their 70 cm channel, on the Kerchunk link's
# shared level (docs/spec/kerchunk-link.md): Tools > APRS > Kerchunk link. Its modem's 2 KB come from the RTOS heap only
# while it sends or listens, as SSTV's ring does
CONFIG_KERCHUNK_LINK ?= y
# Tramper Nav Basic: SSTV pictures on the FM channel (Tools > SSTV), in gray. Its decoder and queue take about 1 KB
# from the RTOS heap only while the screen is open, as APRS's receive ring does; the static RAM it adds is a few bytes
CONFIG_SSTV ?= y
# Tramper Nav Basic: packet radio for the Raspberry Pi on the cable (docs/spec/packet.md): the radio its 1200 baud
# modem on the FM channel it is on, while the Pi asks; the APRS messages list keeps the ones we send
CONFIG_PACKET ?= y
# Tramper Nav Basic: voice memos from the Raspberry Pi on the cable sent on the FM channel (docs/spec/host-voice.md),
# with a Morse ID of the callsign after each. Its 4 KB ring comes from the RTOS heap only while one is being sent
CONFIG_HOST_VOICE ?= y
# Tramper Nav Basic: data mode for the Raspberry Pi on the cable (docs/spec/host-dgram.md): the radio its DMR data
# modem on the channel it is on, while the Pi asks. Its ring and staging buffer are 1.9 KB of RAM
CONFIG_HOST_DGRAM ?= y
# Tramper Nav Basic: menus in English only. Spanish's 22 KB of text goes to the basemap's walks and closer tracks
CONFIG_LANG_ES ?= n
# Tramper Nav Basic: no Zones list on the main menu, and with it the zone editor and zone sharing; Weather has its row
# (4) there. Zones stay in the codeplug: Left and Right on Home step them, Find goes to one by name, Channels (5) goes
# to any channel in one, and the Codeplug Editor sets them up
CONFIG_ZONE_LIST ?= n
# Tramper Nav Basic: no DMR repeater roaming (Tools > Roaming goes with it). Single-frequency repeater (SFR) stays, for
# DMR where there are no repeaters
CONFIG_DMR_ROAMING ?= n
# Tramper Nav Basic: off for navigation's room and the ballistics calculator: DMR Tier III trunking, the hotspot
# with split duplex (its Tools row and its Settings row go with it), and the satellite predictor. CPS, the debug link,
# the iGate and SFR stay; P25 with its trunking and NXDN are back (the range simulator set aside made the room)
CONFIG_DMR_TRUNK ?= n
CONFIG_HOTSPOT ?= n
CONFIG_SATELLITE_TLE ?= n
# Tramper Nav Basic: IPv4 over PPP on the programming cable (docs/spec/ppp.md) into the IP gateway, so a computer on the
# cable reaches other radios over DMR data. The services that run on the link stay off for the code space: TCP (with
# HTTP and web control, rigctld, KISS and APRS-IS on it), mDNS, TFTP, SNMP and the control station
CONFIG_NET_PPP ?= y
CONFIG_NET_TCP ?= n
CONFIG_MDNS ?= n
CONFIG_TFTP ?= n
CONFIG_DMR_CONTROL_STATION ?= n
CONFIG_SNMP ?= n
# The platform's three TCP connections; a fourth costs about 1.4 KB of main RAM. ci's maximal configuration has
# every switch but USB and USB_NETWORK (platform/hrc7000/config.mk), and NAND_STORAGE (below), and keeps about
# 520 B free
BOARD_UNSUPPORTED += NAND_STORAGE	# the data flash is SPI NOR, GD25Q128 class (docs/spec/hardware-dm32.md 10)
# Tramper Nav Basic: navigation's courses, TracBack and pages and the North Island basemap leave no room in the code
# space for the languages, so ci's maximal configuration leaves them all, off here (English only), to the other C-SKY
# radios' maximal builds
MAXIMAL_SKIP := LANG_ZH LANG_DEFAULT_ZH LANG_IT LANG_DEFAULT_IT LANG_FR LANG_DEFAULT_FR LANG_ES LANG_DEFAULT_ES
# and the switches turned off above, with what follows them
MAXIMAL_SKIP += DMR_TRUNK DMR_TRUNK_TX DMR_TRUNK_SUPL DMR_TRUNK_GW HOTSPOT \
	HOTSPOT_SPLIT SATELLITE_TLE NET_TCP NET_KISS NET_HTTP NET_HTTP_GZIP NET_WEBCTL NET_RIGCTL \
	NET_APRSIS MDNS TFTP TFTP_IDDB DMR_CONTROL_STATION SNMP BALLISTICS_SIM BALLISTICS_SHOTGUN \
	ZONE_LIST ZONE_EDIT ZONE_SHARE DMR_ROAMING
# What the hardware can do but this radio's driver or glue doesn't yet (docs/build-config.md, "Unsupported, not
# written, unconfirmed"): off by default, and off in ci's maximal configuration too
BOARD_NOT_WRITTEN += VOX	# no hal_power_t.mic_level hook yet
BOARD_NOT_WRITTEN += AUDIO_PROBE	# no board.audio_tap yet
BOARD_NOT_WRITTEN += NET_USRP	# USRP's 8 kHz PCM both ways needs more than the host link's 115200 baud
