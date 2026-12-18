# Ater-ugly_fork build 1103

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1103-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1103-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1103-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1103-macOS-arm64.dmg` | open the disk image and double-click **Install AetherSDR**; read **READ ME FIRST** if macOS blocks the first start |

Windows, upgrading from build 1076: copying `AetherSDR.exe` is enough. From an older build:
unpack the whole archive.

## New since build 1076

### PureSignal

- **The correction is no longer dropped by failed calculations.** When the fine curve cannot be
  fitted (too few samples at small amplitudes, typical with a two-tone), the fit is tried again
  with fewer points (12, then 8): a simpler curve over the data that is there. A failed
  calculation keeps the correction in force and collects again; only a long run of failures
  (about 10 s) starts over.
- **Fast settling after a drive change.** After a change of 1.5 dB or more, the next 8
  calibrations (2 ... 3 s) are averaged with heavier weights, so the correction reaches the new
  power in seconds; then the usual smoothing resumes.
- **No spike in the correction at small amplitudes.** Below the amplitude where the data starts,
  the applied curve is held flat, and every update is limited to the allowed range.
- **Larger correction allowed:** samples needing up to 3.0x are used and the applied magnitude
  correction may reach 3.0 (were 1.8 and 2.0).
- **The feedback attenuator follows the drive** by a slope learnt from the settled levels (dB of
  attenuation per dB of drive, typically 0.35 ... 0.6), kept per band. It no longer overshoots
  on a drive change (drive 8 → 70 used to put it at 23 dB where 13 dB was right).
- **Switching PureSignal off really removes the correction**, also when a calculation was still
  running.
- The log names the fit check that rejected a calibration; the heat drift of the amp delay is
  gone (the band's measured delay is used as it is).

### Transmit

- **TUNE with Two Tone** transmits with the computer's microphone selected too (the radio got
  zero I/Q before).
- **Digital modes through TCI:** the drive no longer depends on the microphone sliders.
- **SSB power at start:** no longer low until COMP was pressed once.
- **Microphone bias** is sent to the radio at every connect (models with a bias option).

### Connecting

- **One radio per copy:** a copy claims the radio before connecting and keeps it while the link
  is lost; another copy does not take it over.
- **Radios of the same board** are told apart by their IP address.
- **A radio by IP address:** the "+" in the title bar can look for a radio at a typed address
  (for a radio in another subnet).
- **Radio Setup → Network:** the current connection (radio, IP, ID, firmware, local interface),
  the radios found with Start / Stop, Search Again, and the addresses looked for directly.

### Windows and settings

- **HW Diag:** ADC data line LEDs for the Odyssey-3 (firmware 2.2 ANP or later); the window's
  height follows its content; the numbers no longer make the text jump; the log appears only
  when there is something in it.
- **Radio Setup:** settings left over from Flex radios and the GPS page are gone; the model page
  is named after the connected model at once; the Voice TX filter defaults to position 1.
- **A keyboard shortcut** for the detached applet panel (show / hide; set it in the shortcuts).
- **Title bar:** the "+" is no longer cut in half; a click on the logo asks whether to open the
  program's GitHub page.
- **macOS:** a disk image with an installer and first-start instructions.

## Not tested on a radio

Confirmed by the operator:
- PureSignal: no dropped corrections, fast settling after a drive change, -50 dBc IMD3 at full
  power;
- TUNE with Two Tone;
- HW Diag window;
- Radio Setup pages.

Not confirmed yet:
- PureSignal over Protocol 1 and on other models;
- radio lock and radios told apart by IP with several radios;
- the Radio Setup → Network page with several radios;
- microphone bias at connect;
- the macOS installer.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).
For a drawing problem (a window that stays on the screen, a menu that does not open), add a
screenshot.

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1103`. License: GPL v3.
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
