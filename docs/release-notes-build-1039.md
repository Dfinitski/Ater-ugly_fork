# Ater-ugly_fork build 1039

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2 and the Red Pitaya. Windows, Linux and macOS
(Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build1039-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build1039-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-1039-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-1039-macOS-arm64.dmg` | not notarized: right click → **Open** the first time |

Windows, upgrading from build 994: copying `AetherSDR.exe` is enough. From an older build:
unpack the whole archive.

## New since build 994

### Sound: going to transmit and back to receive

- **No crackles after going back to receive**, on the computer's sound card and on the radio's
  speaker.
- **The radio's speaker is clocked by the radio**, no longer by the computer's sound card. It
  keeps a 30 ms cushion and fades smoothly in and out if its queue ever runs short. It also
  works with no sound card in the computer: the receive chain (AetherRX) then runs on a silent
  output and still feeds the speaker. After the radio is disconnected, the program no longer
  takes the sound card.
- **Less delay on the computer's sound.** The sound card's clock is matched to the receiver's
  by a very small rate change, so only as much audio is queued as the receive blocks need.
- **The sound device runs on through the over.** It gets silence instead of nothing, so it never
  runs dry, and nothing has to be dropped when receive comes back.
- **Nothing from before the over is played after it.** Earlier, a short piece of the old audio
  could be heard after the over, then a pause, then the receiver. Now:
  - the receive processing on the computer (noise reduction, gate, EQ, compressor, ...) stops
    when the receive audio stops and starts again with the first sound after the over;
  - its level automatics (gate, compressor and limiter envelopes, the noise reduction's noise
    estimate) stay as they were before the over. Neither the transmission nor its silence
    reaches them;
  - what the noise reduction still holds from before the over is replaced by silence, as long
    as its own delay.
- **Smooth edges.** The receive audio fades out over 5 ms at key-down and fades in over 10 ms
  after the over, on the computer and on the radio's speaker. It no longer stops dead or starts
  with a click.

### Panadapter and waterfall

- **View → Appearance → Panadapter:**
  - **Noise Scale (dBm / 500 Hz)**: the scale as before, true for noise;
  - **Carrier Scale (as S-Meter)**: a carrier reads on the scale what the S-meter shows for it;
  - **S-Meter ATT / LNA on Scale**: the attenuator / LNA compensation of the S-meter is applied
    to the scale too.

  The noise and AGC lines follow the scale.
- **View → Appearance → Meters → Show Markers Data:** beside the cursor cross on the panadapter,
  the frequency above and, below it, the level the S-meter would show for that signal (dBm and
  S units). The text stays clear of the cross, has no background, and "dBm" does not move as the
  value changes.
- **Scale figures** of the level scale and the waterfall time scale: larger (9 pt), smooth and
  as bright as the arrows above them. The fixed bottom figure, which the moving figures ran
  over, is gone.
- **Level scale:** drag with the right mouse button to change the range, as with the arrows.
  Right clicks on the level and time scales no longer reach the panadapter.
- **The grid stays 1 pixel wide** at any Windows display scale (150 % showed 1- and 2-pixel
  lines).
- **The arrow that hides the buttons on the left** reopens the Band or Memory window when the
  buttons come back. Both windows stay open when a band or a memory is chosen.

### VFO flag (SmartMTR)

- **New transmit meter: ALC**, as on the Multi Meter: the level after the ALC, −20 ... 0 dBFS,
  with the green ALC Gain bar when the ALC reduces the gain.
- **New look of the receive bar:** a darker groove; green up to S9, yellow at S9+10, red from
  S9+20. The "+20 / +40 / +60" figures are in the normal colour.

### Bottom bar

- **UTC clock:** the date in place of "UTC Time:": `yy-MM-dd`, or `MM/dd/yy` with the ARRL (US)
  band plan. The two lines are centred on each other and no longer make the group jump every
  second.

### AetherRX / AetherTX

- The windows remember their size, position and last tab.
- **Receive filter width is remembered per mode for each receiver.** A mode change sets the
  width last used in that mode. **AeR1 ... AeR4** also store all these widths: a preset sets
  them, and switching it off brings back the normal memory.

### CW

- **The receive CW offset follows the side tone frequency** (CW applet → Side tone →
  Frequency), at once.
- **The microphone is blocked in CW on all radios** (radio or computer microphone). With the Red
  Pitaya's keyer, voice could be heard between the elements. Text macros and the host CW
  carrier are not affected.

### Transmit

- **TUNE: the carrier is on the dial frequency again in every mode** (it was 700 Hz inside the
  SSB passband since build 992). The two-tone TUNE is unchanged.
- **PureSignal can be switched off and on while transmitting**, to compare:
  - the two-tone keeps running;
  - switched off, the predistortion is really removed, and an unsaved correction is first saved
    for the band;
  - switched on during transmission, the band's correction comes back at once.

## Not tested on a radio

Confirmed on a radio by the operator: going to transmit and back to receive on the computer's
sound (no crackles, nothing left over, the fades), and the panadapter scale and marker data.

Not confirmed yet:
- PureSignal switched during a transmission;
- the CW microphone block with the Red Pitaya;
- the radio's speaker with no sound card in the computer;
- noise reduction on the computer side across an over;
- the per-mode filter memory and AeR presets with filter widths.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2, which model is selected in Setup -> Radio, and which system (Windows / Linux / macOS).

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-1039`. License: GPL v3.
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
