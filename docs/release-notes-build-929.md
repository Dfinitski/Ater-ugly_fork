# Ater-ugly_fork build 929

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2, the Red Pitaya and -- new, experimental -- the
Micron-TRX (N7DDC) over USB. Windows, Linux and macOS (Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build929-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build929-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-929-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-929-macOS-arm64.dmg` | not notarized: right click → **Open** the first time |

Windows, upgrading from build 897: copying `AetherSDR.exe` is enough. From an older build:
unpack the whole archive.

## New since build 897

### Micron-TRX (N7DDC) over USB -- experimental

- The radio appears in the radio list as **"Micron-TRX (USB)"** when the FTDI D2XX driver is
  installed (`ftd2xx.dll` on Windows, `libftd2xx` on Linux / macOS; it is loaded when the program
  runs, nothing else is needed). A device open in another program is shown as in use.
- **Receive:** one receiver, always 48 kHz, its sound through the sound card as on the ANAN (the
  same receive chain, NR, EQ, AGC ...). The RF Gain slider is the radio's attenuator (0 ... 31 dB).
- **Panorama from the radio's band scope:** the radio makes the FFT itself, so the panorama is
  independent of the receiver -- a smooth zoom from 1.5 kHz to 1.536 MHz (the band scope width
  follows the view, about one bin per pixel), dragging and zooming never interrupt the sound,
  the whole width is shown (no edge crop), FFT AVG works as on the ANAN, the waterfall gets
  every frame.
- The receiver is tuned to the slice itself (RIT included).
- The USB handling is MicronSDR's: its own high-priority reader thread, the same transfer sizes
  and buffers.
- Not yet: transmit, the second receiver, the radio's CW keyer and codec, PureSignal, the
  level calibration of the band scope, the ADC CLIP indicator.

### TCI

- **CW as in Thetis:** `cw_macros` / `cw_msg` (the callsign can still be corrected while the
  prefix is sent, `callsign_send` when it is out), `cw_terminal`, `cw_macros_empty`, `keyer`
  with its duration, `cw_macros_stop`, one client owning the CW at a time. Macros go the same
  way as the CWX panel's F-keys; the macro speed is separate from the keyer speed, as in Thetis.
- **Macros key the transmitter as CW only:** no voice PTT around them any more -- the
  microphone does not go out with the macro and the first element comes after the RF Delay
  only (it waited about a second before).
- **trx:1,true** with two receivers transmits on receiver 2; **split_enable** works (VFO B,
  answers and notifications; `split_enable:1,true` moves TX to slice B, one split as in Thetis).
- VFO A / VFO B channels, `if` / `vfo` / `dds` / `tx_frequency` in Thetis' form, `dds` = the
  DDC frequency; sensors with their interval and only when asked; `rx_smeter` only on request.
- `iq_samplerate` and `if_limits` follow the receiver's rate at connect and on every change.
- Every TCI 2.1 command checked against the specification and Thetis.

### CW on the Red Pitaya and the Hermes-Lite 2

- **Red Pitaya:** the program's CW (CWX / TCI macros, the PC key) is the host's carrier -- the
  Red Pitaya takes no key lines from the PC (macros keyed the transmitter without elements before).
- **Exact timing:** the text is keyed on the radio's sample clock, element by element, no lag.
- Macro speed and the CW applet's hang time are kept.
- **Sidetone in the radio:** where the radio has an audio codec (HL2 with a codec board, a Red
  Pitaya with a codec) the sidetone goes into its own audio, in the same packets as the keyed
  carrier -- exactly in step with the RF. The CW applet's level and frequency.
- **The microphone is cut while a macro is sent** -- at the last point before the radio's DAC,
  not by turning the microphone down.

### Other

- **Graphic EQ:** with every slider at 0 the equalizer is out of the path (it made the receive
  audio louder).
- **Hide duplicate gauges** also with the S-meter: plain meter -- RF Pwr and SWR hidden in the
  TX applet, Icom vintage meter -- RF Pwr only.
- **Odyssey-3 FW Updater** (View → Appearance → Extra Applets): writes the Odyssey-3 firmware
  over the network with BootLoader 3.3 (slots 1 ... 3, the bootloader slot after a warning),
  verify, change IP, reset.

## Not tested on a radio

Reported working: Micron-TRX receive with sound and the band scope panorama. Not confirmed
yet: the Micron panorama's full width and averaging (the last two changes), the TCI macros
without voice PTT, the CW sidetone in the radio (Red Pitaya / HL2), the microphone cut during macros on
the Red Pitaya, TCI split / trx with a logger, the Odyssey-3 FW Updater, the graphic EQ change.

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2 (or USB for the Micron-TRX), which model is selected in Setup -> Radio, and which system
(Windows / Linux / macOS).

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-929`. License: GPL v3.
Micron-TRX support: the USB transport follows MicronSDR's MicronTrx (N7DDC), GPL v3.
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
