# Smart Scanner for the RT-950 Pro (CEC Dock)

![Signal](screenshots/1-signal-scope.png) ![Zones](screenshots/3-zones.png) ![Watch and priority](screenshots/4-watch-priority.png)

A memory channel scanner for the Radtel RT-950 Pro running CEC Dock. By M7HNF.

It scans your memory zones, stops when a signal opens the squelch, and shows the channel name, signal strength and the last stations heard. It can also keep an eye on two channels of your choice while it scans.

**Receive only.** It never transmits and never changes your channels.

**Needs:** CEC Dock 1.9 or later.

## Install

- **From the App Store:** in the CEC RT-950 Manager, open Apps, then the catalogue, find Smart Scanner and choose Install on the radio.
- **From the file:** download the .cpk, then in the Manager use Apps → Add files….

Start it from the radio's menu: **Smart Scan**.

## The screen

- **Top row:**
  - SCAN, STOP or SIGNAL;
  - then your zones. **ALL** plus the name of the zone being scanned when every zone is in the scan. Otherwise the zones in the scan, with the zone being scanned at that moment shown by name.
- **Middle:**
  - the channel name, frequency, mode, channel number and signal meter;
  - a small bar shows how far through the list the scan is.
- **Under that:** the last two stations heard, or your two watched channels once you have set them.
- **Bottom:** eight setting tiles.

## Keys

| Key | What it does |
|---|---|
| V/M | Start or stop the scan |
| MENU | Hold on this channel, or carry on |
| # | Skip this channel for now. The SKIPPED tile clears all skips |
| 1-9, 0 | Add or remove zone 1-10. One zone always stays in |
| A/B | Scan the next zone on its own |
| Knob | While stopped or held: step through the channels by hand. This includes channels without the Scan tick, which the scan itself leaves out |
| * | Watch this channel (up to two). Press again to stop watching it. Hold * to clear both |
| LEFT / RIGHT | Pick a setting tile |
| UP / DOWN | Change that tile |
| Upper side key | The list of stations heard |
| Lower side key | Screen off (see below) |
| EXIT | Leave the app |

## Watched channels: W and P

Press * on any channel to watch it, and do the same on a second channel for two. Each watched channel has its own mode, chosen on the MONITORS tile:
- **UP** changes the top row;
- **DOWN** changes the second row;
- each press steps through W (watch), P (priority) and off.

- **W (watch):** the row lights up and shows ACTIVE when that channel is busy, but **the scan doesn't stop**. Use it for channels you only want to keep an eye on.
- **P (priority):** when that channel becomes busy, the scanner goes to it so you hear it. This happens only while the scan is running: not while it's stopped with V/M or held with MENU. To stop it jumping back and forth, it waits 3 seconds after the last jump before it can jump again.

If a watched channel is FM and on the other band from the channels being scanned (for example, PMR watched while scanning airband), it's heard **live on the second receiver**, and the row shows LIVE. Otherwise the scan checks it in turns, and the row shows TURNS.

## Setting tiles

| Tile | What it sets |
|---|---|
| SQUELCH | The radio's squelch level, 0-9 |
| RESUME | CARR: carry on once the signal ends. TIME: carry on after the delay. HOLD: stay on the channel |
| DELAY | How long to wait after a signal before carrying on (0.5-10 s) |
| ZONES | Each zone on its own, then ALL |
| MONITORS | W / P / off for each watched channel |
| TONE SQL | Check the channel's CTCSS/DCS tone (shows AIR WAIT instead when only airband is scanned) |
| ALERT | What happens on a signal: OFF, SCRN (wake the screen), BEEP or BOTH |
| SKIPPED | How many channels are skipped. UP clears them all |

## Stations heard

The upper side key opens the list of stations heard, newest first, with hits, peak signal and time since each was last heard.
- **UP / DOWN** move through the list, and **LEFT / RIGHT** page.
- **MENU** goes to the station you've picked.
- **Hold #** clears the list.
- **EXIT** or the side key goes back.

## Screen off

The lower side key blanks the screen while scanning and listening carry on, which saves battery on long listens. Signals don't light the screen while it's off. Any key turns it back on, and that key does nothing else.

The Dock has no "backlight off" call, so the backlight itself goes out at the radio's own backlight timer.

## Good to know

- The app scans only while it's open. Leaving it stops the scan.
- Channels without the Scan tick in the Manager are left out of the scan, but you can still reach them with the knob.
- Zone names come from your radio. Give zones short names in the Manager if you want more of them to fit across the top.
- This is a beta. Please report problems and ideas as an issue here, with a photo of the screen if you can.

## Building it

1. Put this folder in the CEC Dock SDK's `myapps` folder, for example `CECDockSDK/myapps/smartscan`. The Makefile uses `../../sdk`.
2. Run `make`. That gives `build/smartscan.cpk`.
3. `test.json` is the emulator test: run it with the SDK's docktest.

## Licence

- The app is GPL v3, because it's built with the CEC Dock SDK (GPL v3).
- The Barlow font comes with the SDK, under the SIL Open Font License.
