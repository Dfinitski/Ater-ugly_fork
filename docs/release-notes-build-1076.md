# Ater-ugly_fork build 1076

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1076-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1076-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1076-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1076-macOS-arm64.dmg` | not notarized: right click → **Open** the first time |

Windows, upgrading from build 1055: copying `AetherSDR.exe` is enough. From an older build:
unpack the whole archive.

## New since build 1055

### PA Protection

- **A new group on the radio's model page** (Setup → Radio → *your model*, after Power Slider
  Law): **Enable**, **SWR threshold** 1:2.0 ... 1:3.0 and **Power threshold** 1 W ... Max Level
  (10 W by default). Off by default.
- When both the SWR and the forward power are over their thresholds, the power is brought down
  at once to the power threshold, as if the power slider were moved there. The slider point is
  found through the power slider law and the PA level calibration of the band, a transverter's
  Max Power and the CW trim.
- The power comes back after 3 s in a row of SWR below the threshold. A bad SWR or no SWR reading
  (0.0) starts the 3 s again.
- The protection does not act on **TUNE**, and not below the power threshold. Each trip and
  release is written to the log.

### VOX

- **VOX in the microphone applet** for voice modes (LSB, USB, DSB, AM, SAM, FM): **VOX** on/off,
  trigger level (-70 ... 0 dB), **Delay** (hang time, 50 ... 2000 ms) and **Anti** (anti-VOX:
  the microphone must be louder than the receive audio by a set margin, 0 ... 40 dB, so the
  speaker does not key the radio).
- The settings are shown with **Appearance → Mic Applet → Show VOX Settings**.
- VOX keys the radio like the radio's microphone PTT: the **MOX** button lights and everything
  that goes with a transmission follows. It does not key in CW or the digital modes, or while
  the test signal is selected as the microphone.

### Filters (Setup → Filters)

- **Receive filter length** for Voice (LSB/USB/DSB/AM/SAM/FM) and CW: 1024 / 2048 / 4096 / 8192
  taps from Low Latency to Sharp. With a notch on, at least 4096.
- **Voice TX:** a new row for the transmit voice filter, 2048 / 4096 / 8192 / 16384 taps.
- The **Default** buttons put the sliders back to the default positions.
- The digital modes (FTX, FreeDV, RADE) and DRM keep their fixed filters; the "low latency
  filters for digital modes" box is gone.

### Two copies of the program

- **`--profile NAME`** on the command line runs a copy with its own settings, memory channels,
  MIDI settings and PureSignal corrections (`%LOCALAPPDATA%\AetherSDR_ugly_fork_NAME`). The
  profile name is shown in the window title and the title bar. Make a second shortcut with, for
  example, `--profile TRX2` to work a second radio.
- **Two copies no longer compete for one radio.** A connected copy holds the radio; another copy
  does not connect to it automatically, does not offer it and does not take it over. It says so
  if you try to connect by hand.
- **At start the screen is laid out for the radio used last**, not for a Flex radio.

### Sound on the computer

- **No crackles on the computer's sound card.** The rate matching now holds the sound card's
  own buffer too; the output starts with a short silence after it is opened.
- **Exclusive mode (Windows):** the output buffer follows the **Device Buffer** setting (20 ms
  at least). Dropouts are written to the log.

### FTX

- **The FTX waterfall goes on after TUNE** and after a transmission. It could stop for good
  after an over.

### Panadapter

- **The cursor readout** (marker text) is no longer drawn on the panadapter when a window or a
  panel lies over it.

### Applets and windows

- **The detached applet panel:**
  - stays above the main window;
  - has only the close button in its title bar;
  - its width follows the panel (only the height can be changed).
- **Floating applets** no longer close, and the program no longer crashes, when the detached
  applet panel they came from is closed.
- **Aetherial Audio stages** popped out of the panel no longer come back after a restart as
  empty dark windows.

## Not tested on a radio

Confirmed by the operator:
- no crackles on the computer's sound;
- the cursor readout under windows.

Not confirmed yet:
- PA Protection on a real mismatch;
- VOX and anti-VOX;
- the receive and transmit filter lengths;
- two copies with two radios;
- the FTX waterfall after TUNE.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1076`. License: GPL v3.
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
