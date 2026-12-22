<!-- SPDX-License-Identifier: MIT -->

# The Home Screen

Home answers four questions at a glance: where you are, what **PTT** will do, what is happening, and whether the radio
is OK.

<img src="../ux/screens/160x120i5/home_dmr.png" width="200" alt="Home on a DMR channel">
<img src="../ux/screens/160x120i5/home_fm.png" width="200" alt="Home on an FM channel">

## Regions, top to bottom

| Region | Shows |
|---|---|
| Status line | Left: the state (IDLE, RX, TX, or NO TX when a transmission is refused; RX whenever the squelch is open, monitor included), the mode (DMR or FM), SCAN or MON when scan or monitor is on, and IP while USB is a network adapter or the programming cable carries PPP, with an up and a down arrow after it once the computer has connected to it. Right: "L" when the keys are locked, "M" and a number for unread messages, a satellite dish on a radio with GPS (hollow while GPS is off, solid while it searches, with its feed arm and waves once it has a fix), the signal bars, the battery icon and the battery percentage. On a color screen the line is filled with the highlight color, its text black (Settings > Display > Filled status bar) |
| Place | The zone name and the channel's position in the zone ("3/16"). In the VFO: "VFO" |
| Channel | The channel number and name, as large as they fit. In the VFO: the frequency |
| Talk target | DMR: an arrow and where **PTT** goes, a talkgroup or person, as "TG 91 World"; a name too long to fit is cut ("TG 201 Main O…") before the name is dropped. FM channel: the frequency the channel listens on, then a repeater's offset when the row has room ("147.060 MHz +600k"), with no arrow. On FM, while you hold **PTT**, and in the VFO (where the large frequency is the receive frequency), an arrow and the transmit frequency. Trunked P25 channel: what the radio is doing ([P25 trunked channels](07-channels-zones-vfo.md#p25-trunked-channels)), and "RX only", in the warning color, while it waits on a system it can't transmit on. During the reply window: a return arrow in a filled box, and a countdown. To read the talkgroup's name first ("World TG 91"), turn on **Settings > Display > Talkgroup name first**, or give a side key **TG name / number** (Settings > Keys) |
| Chips | DMR: timeslot, color code, "Rpt" on a repeater channel, power (the signal bars show when the repeater is heard). FM: tone, bandwidth, power, squelch level |
| Activity | Idle: the last station heard and how long ago, or "No calls heard yet". A setting the radio needs before it can transmit comes first, in the warning color ("Set: Board revision", or "Restart to apply"), with the hint row saying where to set it. Receiving or transmitting: see below |
| Hint row | What the nearest keys do now |

A field changed for now (a temporary change) is drawn in a highlight color on Home, and the hint row says
"Back undo  Hold OK save".

<img src="../ux/screens/160x120i5/home_temporary.png" width="200" alt="Home with a temporary power change">

The battery percentage turns to the warning color at the low battery warning level (15 % by default) and below.

## Hint row messages

The hint row changes with the situation. What the **Back** key does is always at the right end of the row, above the
key. The most common hints:

| Hint | Meaning |
|---|---|
| OK Menu  \* Quick  # Joe | The normal hint. The name after # is the last caller. **#** opens actions for them |
| Back undo  Hold OK save | The channel has temporary changes |
| # caller  Back end reply | The reply window is running. **PTT** answers the last call |
| Back: channel's talkgroup | A talk target chosen for now is in use ("Back default target" where the row is narrow) |
| Digital monitor  Back off | Digital monitor is on |
| # skip  Back stop scan | Scan is running |
| No codec: voice off | DMR channel without the codec merged |
| 0-9 freq  \* Quick  Up/Dn | In the VFO |
| Keys locked: hold \* to unlock | The keys are locked ("Locked: hold \* to unlock" where the row is narrow) |

## Receiving

During a DMR call, Home shows the caller:

- the name, from your contacts or else from the DMR ID database in the codeplug;
- the DMR ID and the timeslot;
- the talker alias as it arrives, unless **Settings > Talk & listen > Show talker alias** is off;
- the talkgroup, or "Private to you";
- the signal strength (in DMR, the peak of the last 120 ms, so the empty timeslot doesn't show as a drop).

<img src="../ux/screens/160x120i5/rx_group.png" width="200" alt="Receiving a group call">
<img src="../ux/screens/160x120i5/rx_private.png" width="200" alt="Receiving a private call">

A call that the radio hears but doesn't play shows why. The reasons are "Other TG: not played" (a talkgroup you don't
listen to), "Encrypted: not played" and "No codec: voice off". Hold **Monitor** to hear a call on another talkgroup.

On FM, the activity region shows "Receiving" while the squelch is open, or "Squelch open" (monitor).

## Transmitting

While you hold **PTT**, the screen shows TALKING, the target, the timeslot and color code (DMR), the time on air and
the transmit timeout. DMR shows the time as "0:07 of 3:00", FM as "2:53 left of 3:00".

On DMR the top line says what kind of call it is: "TG 3100" for a group call, "Private 9991234" for a private call.
A private call shows the contact's name, and its ID when there is room. A name too long for the line keeps the name
and drops the ID.

<img src="../ux/screens/160x120i5/tx.png" width="200" alt="Transmitting a group call">
<img src="../ux/screens/160x120i5/tx_private.png" width="200" alt="Transmitting a private call">

On DMR the screen may first show WAITING (the radio waits for a free slot) or WAKING RPT (it wakes up the repeater).
While it wakes the repeater, the red LED blinks once for each wake-up signal it sends, and lights steady once you are
on the air.

The radio also transmits without PTT on DMR: registration (ARS), text messages, positions, call alerts and their
answers, and packet data from a computer on USB or serial. While it does, the status line shows TX, the red LED
lights and Home says SENDING. Data the radio receives shows RX on the status line.

When the radio refuses to transmit, the status line shows NO TX and the LEDs flash red, green, red, green, red, green
once with the deny tone. On a busy channel there is no tone, and the call you are hearing keeps playing. The screen says why, and the hint row says what to do:

| Message | Cause | What to do |
|---|---|---|
| This channel is RX only | The channel is set receive only | Pick another channel |
| Outside ... | The frequency is outside the radio's transmit bands | Pick another channel, or tune into a band in the VFO |
| TX time-out reached | You talked longer than the transmit timeout | Release **PTT** and press it again |
| No TX frequency set | The channel has no transmit frequency | Fix the channel in the codeplug |
| No codec: voice off | DMR voice without the codec | "Add codec with rfoundry" ([Installing](02-installing.md#no-codec-no-codec-voice-off)) |
| Channel busy | Someone else is talking on the slot | Wait for the call to end |
| No repeater answered | The repeater didn't wake up | "Check CC and range" |
| Hotspot mode: PTT off | The radio is a hotspot | Press **OK** to leave hotspot mode |
| No DMR ID in codeplug | The codeplug has no DMR ID | Set your ID in the codeplug |
| DMR modem not running | The DMR chip didn't start | Restart the radio. See [Troubleshooting](20-troubleshooting.md) |
| Set: Board revision (or another hardware option) | The radio can't detect it and won't transmit until it knows | Settings > Advanced > Hardware ([Radios](23-radios.md) says what to pick) |
| Restart to apply | A hardware option was changed and applies from the next start | Switch the radio off and on |
| Radio refused to send | The radio's transmitter refused this transmission | "Release PTT, try again". If it repeats, restart the radio |
| Modem refused to send | The DMR chip refused the call, or took it and sent nothing for 1.5 s | "Release PTT, try again". If it repeats, restart the radio |

The low and critical battery levels also limit transmitting. See [Battery and power](16-battery-and-power.md).

## Time, position and daylight

Firmware built with the outdoor rows (`CONFIG_HOME_INFO`) shows four more rows at the bottom of Home, above the hint
row, while the GPS is on. They need a screen with the room for them (240 x 320).

<img src="../ux/screens/240x320i10x5/home_info.png" width="220" alt="Home with the time, the grid position, the elevation and the daylight left">

| Row | Shows |
|---|---|
| Time | The clock, from the GPS. It uses the **Time zone** of the navigation settings ([Navigation](24-navigation.md#trip-computer)); firmware built for New Zealand keeps New Zealand time, summer time included, until you set another. With no time zone the time is UTC and says so |
| Grid | Your position on the NZTM2000 grid of New Zealand's topographic maps, easting then northing in meters (`E1819337 N5657955`), in firmware built for New Zealand while you are there. Otherwise your latitude and longitude |
| Elevation | Your height from the GPS |
| Daylight left | The time till sunset. After sunset the row is **Sunrise**, with the time the sun next rises |

| What you see | Means |
|---|---|
| No rows | The radio has no GPS, or **Settings > Location > GPS** is off |
| No GPS fix yet, and **Sats** with a number seen | No fix since you switched the radio on. Under open sky the first one takes up to a few minutes; the number of satellites seen should grow |
| The position and elevation in the warning color, with an age (`3m ago`) | The fix is lost, under trees or in a gully. They are where the radio last had one, that long ago. The clock keeps running |

<img src="../ux/screens/240x320i10x5/home_info_lost.png" width="220" alt="Home with the fix lost: the last position and its age">
<img src="../ux/screens/240x320i10x5/home_info_no_fix.png" width="220" alt="Home with no GPS fix yet">

### Weather

Firmware built with the weather input shows the weather above those rows, with the GPS on or off: a weather meter's
reading while the meter sends one on the programming cable (the Kestrel bridge, for example), else the nearest APRS
weather station within 30 km the radio has heard in the last 30 minutes. The **Weather** page (Tools, or the main
menu's 4) shows the whole reading, and its last two rows set which ones the radio takes: **Cable weather** and **APRS
weather** ([APRS: Weather](13-aprs.md#weather)):

<img src="../ux/screens/240x320i10x5/home_info_weather.png" width="220" alt="Home with the temperature, humidity and pressure over the GPS rows">

| Row | Shows |
|---|---|
| Temperature | The air temperature |
| Humidity | The relative humidity |
| Baro | The pressure at sea level, as weather forecasts give it: the meter's worked out from the radio's height (GPS or fixed position), or what the APRS station sent. Without either the row is the pressure where you are, **Pressure** |

An APRS station's reading has the station's callsign where "Temperature" goes, so you know whose air it is.

If the meter stops sending, the rows turn to the warning color after a minute, with how long ago the reading came
(`2m ago`), and go after 10 minutes (an APRS station's after 20 and 30 minutes); the next source's take their place.

Large text, dual watch and Night2's Home keep their own layouts, without these rows.

## Large text

**Settings > Display > Large text** shows only the status line, the channel name and the talk target, each as large as
it fits. The radio keeps this setting across power off. It keeps **Settings > Display > Hint row** too.

<img src="../ux/screens/160x120i5/home_large_text.png" width="200" alt="Home in large text">

## Night2's Home

In the **Night2 (green)** theme (**Settings > Display > Theme**), a radio with a 240 x 320 screen shows Home as an
instrument panel. The other themes, and Large text, keep the Home above. Images built without the theme don't have
it ([Radio reference](23-radios.md)).

| Part | What it shows |
|---|---|
| Top line | The channel's number and name. In the VFO: **VFO**, and its tuning step at the right |
| Lamps | **RX** lights green while a signal comes in, **TX** red while you transmit, **MON** amber while the monitor holds the squelch open |
| Bar | Beside the lamps. Receiving, or with the monitor open: the signal strength. Transmitting: the power level you transmit at, the radio's top level filling the bar. The radio doesn't measure its output, so this is the level, not a measurement |
| Frequency | Large, as on an LCD. While you transmit it shows the frequency you send on. While you type a frequency, the digits so far, in amber |
| Offset | At the right end of the frequency, under "MHz": a repeater channel's offset, such as **+600k** or **-5M**. A simplex channel has none |
| Two lines | What PTT talks to and the channel's settings. While a call comes in: the caller and where the call goes. While you transmit: TALKING, the time, and where the call goes or the time left |
| Channel list | The zone's channels, each with its frequency on the left and its name on the right, under the zone's name and the channel's place in it ("Hills 3/16"). The channel you're on has its name highlighted. **Up**, **Down** and the knob move through the zone as on any Home, and the list scrolls with them |

In dual watch each channel has its own panel, A over B, with its own lamps, frequency and bar, and the selected
channel's zone is listed under them.
