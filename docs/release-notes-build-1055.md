# Ater-ugly_fork build 1055

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1055-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1055-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1055-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1055-macOS-arm64.dmg` | not notarized: right click → **Open** the first time |

Windows, upgrading from build 1039: copying `AetherSDR.exe` is enough. From an older build:
unpack the whole archive.

## New since build 1039

### Menu and windows (Windows)

- **The main menu (☰) works after AetherMap.** Opening the map could make the main menu stop
  opening until the program was restarted. The cause: when the map opened, the main window was
  re-created by Qt, and Windows destroyed the menu's window along with it. The program now
  rebuilds such windows. The log records each case.
- **AetherMap's flat map is drawn without OpenGL** on Windows, so it no longer makes the main
  window re-create itself. The weather radar animation may draw a little slower than before.
  The **Globe** view still uses OpenGL.
- **Dragging the flat map** works only while the left button is held. Before, a left click
  could leave the map following the pointer until the right button was pressed.
- **Applet side panel:**
  - the **×** of the detached panel closes it. The panel no longer comes back into the main
    window, and the panel buttons in the title bar go dark, as for a hidden panel;
  - in **both-sides** mode the **detach** button stays. It detaches the panel in the place
    and size it had last time.

### Panadapter

- **The automatic floor settles right after the noise rises**, for example when an antenna is
  connected. Before, it could stay too high for a minute, until the panadapter was tuned.
- **The 500 Hz noise line stays still after an over** until the noise is back. It no longer
  drops and comes back, and the Auto AGC and the AGC threshold do not follow such a drop. A
  real change of noise during the over (antenna, band) is taken after 1 s.
- **The spectrum is remembered for receive and for transmit.** The averaged spectrum (FFT AVG)
  starts each over from where the previous over left it, and receive starts from where it was
  before the over. The slow build-up is seen only the first time after start, tuning or a
  change of FFT AVG.
- **DUP:**
  - the receive scale comes back at the moment of key-up, not half a second later;
  - the noise line shows its own value during the over.
- **The level scale strip on the right no longer stretches** while the panadapter is resized.
- **The panadapter header:** the "□" button, which did nothing, is gone. The arrow and × sit
  over the dBm strip.

### VFO flag

- **LOCKED** (tuning locked) is drawn with all its letters. The seven-segment frequency font
  could not show K and E.

### Transmit

- **MOX is the main button:**
  - with MOX on, pressing and releasing **TUNE** no longer ends the transmission. The tune
    carrier stops, and the MOX over goes on until MOX is released;
  - releasing **MOX** also turns **TUNE** off.

  Before, the MOX button could stay lit with nothing on the air.

### FreeDV Reporter

- **The station's mode** (RADEV1, 1600, 700D, 700E) is sent when the program connects to the
  reporter and at once when the mode changes. Before, it was sent only with a transmission, so a
  station that had not transmitted showed no mode.

## Not tested on a radio

Confirmed by the operator:
- the panadapter scale coming back at once in DUP;
- the new flat AetherMap.

Not confirmed yet:
- the main menu after AetherMap on the users' computers;
- the noise line and the remembered spectrum around an over;
- MOX and TUNE together;
- the mode on FreeDV Reporter;
- the applet panel changes.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1055`. License: GPL v3.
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
