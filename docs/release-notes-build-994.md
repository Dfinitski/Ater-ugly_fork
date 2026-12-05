# Ater-ugly_fork build 994

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build994-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build994-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-994-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-994-macOS-arm64.dmg` | not notarized: right click → **Open** the first time |

Windows, upgrading from build 992: copying `AetherSDR.exe` is enough. From an older build:
unpack the whole archive.

## New since build 992

### Transmit

- **TUNE: the tone is heard in MON with the computer's microphone too.** The MON copy of the
  TUNE tone followed the transmit DSP, which runs only while it is fed with audio; with the
  computer's microphone it was not fed in every TUNE, and then MON stayed silent (in about every
  other TUNE). The MON tone now runs on the radio's own clock, in every TUNE; voice and the
  two-tone are monitored as before.

### Sound

Two new settings in **Settings -> Radio Setup -> Audio**, under **Audio Buffer**, for short
breaks in the receive audio right after going back to receive (seen with some cards and virtual
mixers, such as Voicemeeter):

- **RX Pre-roll** (Off / 20 ... 80 ms, default Off -- as before): after a transmission the
  receive audio is held until this much is queued, then played without breaks; the queued audio
  stays as a cushion, so receive is delayed by that much. It stays below Audio Buffer minus
  20 ms.
- **Card Buffer** (Windows; 20 / 30 / 50 / 80 / 100 ms, default 30 -- as before): the sound card
  buffer of the normal (shared) output. Larger: fewer dropouts, more delay. Changing it reopens
  the output; not used in exclusive mode.

If receive starts with breaks: try RX Pre-roll 30-40 ms first, then Card Buffer 50 ms.

## Not tested on a radio

RX Pre-roll and Card Buffer are not confirmed on a radio yet. The TUNE tone in MON with the
computer's microphone was confirmed in a user's log (every TUNE heard).

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-994`. License: GPL v3.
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
