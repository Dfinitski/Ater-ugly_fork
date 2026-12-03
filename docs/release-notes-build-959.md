# Ater-ugly_fork build 959

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2, the Red Pitaya and -- experimental -- the
Micron-TRX (N7DDC) over USB. Windows, Linux and macOS (Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build959-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build959-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-959-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-959-macOS-arm64.dmg` | not notarized: right click → **Open** the first time |

Windows, upgrading from build 953: copying `AetherSDR.exe` is enough. From an older build:
unpack the whole archive.

## New since build 953

### Fixed

- **A crash at a high zoom with a wide filter at the screen's edge.** Tuned so that the edge of
  the filter away from the dial reached the window's edge, the program could crash. The jump
  of the panadapter at the edge (Jump From Edge) placed the dial at 25 % / 50 % of the screen,
  not the filter, so a filter wide against the view still stuck out, and two parts of the
  program moved the view and the receiver back and forth without end. Now the **filter** lands
  (its middle at 25 % / 50 %, at 0 % its outer edge at the trigger), the whole filter kept on
  the screen where it fits. The same cause made the filter and the slice flag run to the edge
  when tuning with a MIDI knob (LSB, zoom x10, Center Lock off).
- **PureSignal (Auto): a quieter voice no longer drops the correction.** The correction lamp
  went out and the signal stayed distorted until the operator spoke louder: the HW peak
  follow compared peaks of two half-second windows that are not the same, a voice below the
  ALC made the reading wander, and two such readings restarted the calibration. The HW peak is
  now measured only on a steady signal (a carrier, a two-tone, a voice held by the ALC), and a
  new value needs two readings that agree.
- **Tools → Log Settings window:** it opened too low and squeezed the check boxes. It now has a
  fixed size, exactly what it holds (4 equal columns, a fixed-height log view), and the
  **Enable All / Disable All** buttons, missing until now, are back.

### Meters

- **ALC Gain gauge (mic panel): -20 ... 0 dB.** The ALC on these radios only reduces the gain,
  so the +10 ... +40 half of the old face was never reached.
- **Multi meter: the ALC's gain on the ALC scale.** While the ALC reduces the gain, the ALC
  scale line itself turns green from 0 dB to the left by that much (read on the same -20 ... 0
  figures); the 0 mark stays red. The post-ALC peak keeps its bar and pointer.

## Not tested on a radio

None of these changes is confirmed on a radio yet: the crash at the screen's edge and the
MIDI tuning there, the PureSignal fix with a quiet voice, the Log Settings window, the ALC Gain
scale and the multi meter's green ALC line.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2 (or USB for the Micron-TRX), which model is selected in Setup -> Radio, and which system
(Windows / Linux / macOS).

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-959`. License: GPL v3.
Micron-TRX support: the USB transport follows MicronSDR's MicronTrx (N7DDC), GPL v3.
Broadcast band ranges and defaults: Thetis (`clsBandStackManager.cs`), GPL.
Vintage meter photo: "S-Meter (ICOM IC-732 HF Transceiver)" by Chaz360, Wikimedia Commons
(https://commons.wikimedia.org/wiki/File:ICOM_IC-732_S-Meter.jpg), licensed CC BY-SA 4.0
(https://creativecommons.org/licenses/by-sa/4.0/); modified: the needle retouched out (the
program draws it), the light version recoloured; the modified pictures are under the same
licence (`resources/meterfaces/README.md`). ICOM is a trademark of Icom Inc.; the program is not
affiliated with or endorsed by Icom Inc. or the photographer.
FDK-AAC: Fraunhofer FDK AAC Codec Library, its own licence (`licenses/fdk-aac/NOTICE`; in the
macOS app `Contents/Resources/libfdk-aac.NOTICE`).
FTX / JS8 / FreeDV modules, built by MicronSDR (N7DDC): `libftx` -- WSJT-X's decoders and encoders
(K1JT and the WSJT-X team; WSPR: K1JT, K9AN), GPL v3; `libjs8` -- JS8Call's decoder (W6BAZ),
GPL v3; `libfdv` -- FreeDV (RADE, codec2: David Rowe and the FreeDV team), BSD / LGPL-2.1 for
codec2. `cty.dat` by AD1C. MIDI: RtMidi 6.1.0 (Gary P. Scavone), MIT-style licence
(`third_party/rtmidi/LICENSE`). Exclusive sound output (Windows): PortAudio, MIT-style licence.
