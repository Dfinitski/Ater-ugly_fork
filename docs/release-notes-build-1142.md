# Ater-ugly_fork build 1142

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1142-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1142-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1142-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1142-macOS-arm64.dmg` | open the disk image and double-click **Install AetherSDR**; read **READ ME FIRST** if macOS blocks the first start |

Windows, upgrading from build 1123 or 1120: copy **`AetherSDR.exe`, `libftx.dll` and
`ALLCALL7.TXT`** together (the new FT8 decoder library needs this program and does not work with an
older one). From build 1103: copy the `models` folder too. From an older build: unpack the whole
archive.

## New since build 1123

### FT8 / FT4 / WSPR (FTX window)

- **Multi-threaded FT8 decoder (MTD) of WSJT-X 3.0** on Windows: new `libftx` 1.30. "MTD FT8"
  next to "Early decode (FT8)" (on by default) and the number of threads ("auto" = all cores).
  The early decode at 11.8 s stays the standard one. Linux and macOS keep the previous library for
  now: the option is greyed out there and decoding works as before.
- **WSJT-X UDP protocol** for loggers and their companions (JTAlert, Log4OM, GridTracker,
  DXKeeper, ...): Settings, row "WSJT-X UDP" -- address (127.0.0.1), port (2237), "Accept UDP
  requests" (off by default, as in WSJT-X). Sent out: heartbeat, status, decodes, WSPR decodes,
  clear, logged QSO and its ADIF, close. With "Accept" on, the program follows Reply (call the
  station, like a double click), Halt Tx, Free Text, Location, Highlight Callsign, Replay, Clear,
  Configure and Close. Client id "AetherSDR". The JS8 window does not use it yet.
- **Station map below the mode's waterfall** (FT8 / FT4 / WSPR and JS8): the stations heard in
  the last N minutes (1 ... 180, default 15) fade with age, coloured like the Band activity rows
  (new country, new call, worked, calling me, ...). Paths, call labels, day/night line, dark map,
  farthest station, Home. Click a station for its card (call, grid, country, distance, bearing,
  dB, time, Hz, message); double-click calls it. Clear empties the map too.

### RTTY

- **A macro could be sent only once**, the next one needed a reconnect. Fixed: the keyboard now
  follows the radio's own transmit state and unkeys at the end of the text every time; text
  typed or a macro pressed during the last moments goes out in the same transmission.
- **The first transmission after start-up went out from the microphone** (the transmit chain was
  not yet set for RTTY). Fixed.
- **RTTY spots tune to RTTY** (cluster window, panadapter click / double-click), no longer DIGL; a
  mode only guessed from the band plan no longer moves a receiver that is already in a data mode.
- **The spot's callsign goes into the keyboard's Call field** (panadapter, its "Tune to" menu,
  double-click in the cluster window), so the `%c` macros use it at once.
- **Tuning scope:** "Scope" button in the keyboard's row -- a window with the audio spectrum and
  the decoder's mark (yellow) and space (blue) markers, and an XY display of the mark and space
  filters (a cross when tuned right).
- **DeepRTTY delay:** the decoder choice is now "Deep 0.5 s", "Deep 1 s" (default), "Deep 4 s" (the
  former behaviour) and "Classic". The neural decoder reads the same 6-second windows, only
  more often: the text comes about 1 ... 1.5 s after the signal instead of 2 ... 5 s in chunks. It
  costs more processor time; once a minute the log shows how long the model takes
  (`DeepRTTY N windows in the last minute ...`).

### Amplifier protection (SWR)

- **Decides on half-second windows**, not single readings, and ignores the first 0.5 s of RF of
  each transmission (the SWR jump while relays and tuners settle). It lowers the power in one step
  to the power threshold and never below it, so the SWR stays measurable and the protection can
  let go again.
- **Released on a change of band, transmit antenna or mode.**
- **"HIGH SWR" on the panadapter** while the protection holds the power, with the SWR and the
  power level it holds.

### Panadapter

- **The Show Max in Filter bubble shows the S-meter's scale**, like the marker (for a narrow
  signal it equals the S-meter; for a wide one the S-meter, which adds up the whole filter, reads
  higher).
- **The marker's level holds its peak** with the same Hold / Drop settings as the bubbles.

### Start-up

- **No more small windows flashing at start-up** (the RTTY macro buttons were shown before they
  were placed in their pane).

## Not tested on a radio

Not confirmed yet:
- MTD FT8 and the new `libftx`; the WSJT-X UDP protocol with a logger; the station map;
- RTTY: macros sent again and again, the first transmission after start-up, spots and the Call
  field, the scope, the DeepRTTY delays;
- the SWR protection, its release and the "HIGH SWR" label;
- the bubble's and the marker's levels, the start-up without flashing windows;
- from build 1123: the transmit fix after start-up, spot labels on the waterfall, the marker on
  the waterfall.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1142`. License: GPL v3.
Neural decoder models (in `models/`, each with its licence): DeepRTTY (e04/DeepRTTY), MIT;
DeepCW, AGPL-3.0; DeepFist, GPL-3.0-or-later (see `THIRD_PARTY_LICENSES`).
Vintage meter photo: "S-Meter (ICOM IC-732 HF Transceiver)" by Chaz360, Wikimedia Commons
(https://commons.wikimedia.org/wiki/File:ICOM_IC-732_S-Meter.jpg), licensed CC BY-SA 4.0
(https://creativecommons.org/licenses/by-sa/4.0/); modified: the needle retouched out (the
program draws it), the light version recoloured; the modified pictures are under the same
licence (`resources/meterfaces/README.md`). ICOM is a trademark of Icom Inc.; the program is not
affiliated with or endorsed by Icom Inc. or the photographer.
FDK-AAC: Fraunhofer FDK AAC Codec Library, its own licence (`licenses/fdk-aac/NOTICE`; in the
macOS app `Contents/Resources/libfdk-aac.NOTICE`).
FTX / JS8 / FreeDV modules, built by N7DDC: `libftx` -- WSJT-X's decoders and encoders
(K1JT and the WSJT-X team; WSPR: K1JT, K9AN), GPL v3; `libjs8` -- JS8Call's decoder (W6BAZ),
GPL v3; `libfdv` -- FreeDV (RADE, codec2: David Rowe and the FreeDV team), BSD / LGPL-2.1 for
codec2. `cty.dat` by AD1C. MIDI: RtMidi 6.1.0 (Gary P. Scavone), MIT-style licence
(`third_party/rtmidi/LICENSE`). Exclusive sound output (Windows): PortAudio, MIT-style licence.
PureSignal engine: WDSP 2.10 with this fork's patches (`third_party/wdsp/AETHERSDR-PATCHES.md`).
