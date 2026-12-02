# Ater-ugly_fork build 953

Unofficial fork of AetherSDR v26.10.4 for the Apache Labs ANAN transceivers over openHPSDR
Protocol 2 and Protocol 1, the Hermes-Lite 2, the Red Pitaya and -- experimental -- the
Micron-TRX (N7DDC) over USB. Windows, Linux and macOS (Apple silicon).

## Downloads

| System | File | Notes |
|---|---|---|
| Windows 10 / 11 x64 | `AetherSDR-ANAN-build953-win64-portable.zip` | unpack anywhere, run `AetherSDR.exe` |
| Windows 10 / 11 x64 | `AetherSDR-OpenHPSDR-N7DDC-build953-win64-setup.exe` | installer: Start menu, desktop shortcut, Apps entry; settings kept on reinstall |
| Linux x86_64 | `AetherSDR-ANAN-build-953-x86_64.AppImage` | `chmod +x`, run; glibc 2.35+ (Ubuntu 22.04+) |
| macOS 14.4+ on Apple silicon (M1 ... M5) | `AetherSDR-ANAN-build-953-macOS-arm64.dmg` | not notarized: right click → **Open** the first time |

Windows, upgrading from build 929: copying `AetherSDR.exe` is enough. From an older build:
unpack the whole archive.

## New since build 929

### Broadcast (SWL) bands

- **View → Appearance → Title Bar → Show SWL Button** (off by default): a yellow **SWL** button
  beside GEN in every panadapter's band panel and in the Band applet. A click shows the
  broadcast bands in place of the band buttons -- **LMF, 120, 90, 61, 49, 41, 31, 25, 22, 19,
  16, 14, 13, 11 m**, as Thetis has them (its ranges and default frequencies, SAM) -- and the
  button reads **HF**; HF brings the band buttons back. The transverter, WWV, 2200 / 630 and
  XVTR buttons hide on that page, GEN stays. The broadcast band the receiver is in is lit.
- **View → Appearance → Bottom Panel → Show SWL Bands** (off by default): the same 14
  broadcast bands as small buttons on the bottom bar, two rows of seven, drawn as the HAM bands.
- **Each broadcast band is a full band:** with either box ticked, every receiver keeps its own
  memory for each of them -- frequency, mode, filter, AGC, the panadapter's view, RX antenna,
  LNA, attenuator, the zoom-to-band view -- stored when it leaves the band and brought back by
  the band's button. Transmit settings are not kept for them (transmitting is not allowed
  there anyway). An amateur band wins where they overlap (7.25 MHz is 40 m, not 41 m). With
  both boxes off nothing changes: those frequencies belong to GEN as before.
- The band plan is unchanged. On a Flex radio a broadcast band button tunes the panadapter's
  receiver directly (no band memory).

### Windows

- **View → Appearance → Title Bar → Show Applets when minimized** (off by default): popped-out
  applets stay where they are while the main window is minimized (Windows hides them with it
  otherwise).
- **A popped-out panadapter's right-click menu** ends with **Minimize** while the main window is
  open, **Maximize** while it is minimized -- the main window folds and unfolds from there.
  With Show Applets when minimized on, the popped-out applets stay on screen with it too.

### TCI

- **The panorama no longer shifts the client's signals:** while the panadapter was dragged or
  zoomed, signals in the client's panorama moved and came back a few seconds later. The I/Q
  stream is centred on the receiver's DDC again (it was offset by the view), and `dds` follows
  every DDC move at once.

### Protocol 2

- **CW monitor level for the radio's codec:** the slider went louder up to 50 % and then
  quieter down to nothing; the level now covers the whole slider (it is sent as 0 ... 127).

### Micron-TRX (N7DDC) over USB -- experimental

- **Panorama:** composed for the view at every zoom and drag step, as MicronSDR's panorama,
  and drawn ahead over the whole band scope, so a drag shows no empty edges; the noise floor as
  in MicronSDR.
- **The zoom corner shows the width of the view** (in kHz); a click on it
  works as the zoom button. The zoom reading and the rate buttons are gone (the band scope has
  its own width).
- **WB window from the second receiver:** the radio's RX1 at 768 kHz with the program's own FFT,
  stepped across the range and stitched; the FFT size follows the zoom (1024 ... 16384), so a
  zoomed WB view is live and detailed. The operator's settings are fixed (settle 1024, 4 FFTs,
  10 % edge cut, USB 4 k, average 2). The **BPF bypass** button works. Closing the window turns
  RX1 off and frees everything it used. The panadapter is untouched.
- Still not there: transmit, the radio's CW keyer and codec, PureSignal, the level calibration
  of the band scope, the ADC CLIP indicator.

## Not tested on a radio

Reported working: the Micron WB window from RX1, the Protocol 2 CW monitor level, Show Applets
when minimized (the title-bar button), the Minimize / Maximize menu item. Not confirmed yet:
the TCI panorama fix with a client, the SWL button and the bottom SWL bands, the broadcast
band memory, Minimize from the popped-out panadapter with Show Applets when minimized (the
last change).

## Reporting a problem

**Tools -> Open Logs**, close the program, attach the newest `aethersdr-YYYYMMDD-HHMMSS.log` to an
issue (logs are in `%LOCALAPPDATA%\AetherSDR_ugly_fork\logs`). Say which radio, Protocol 1
or 2 (or USB for the Micron-TRX), which model is selected in Setup -> Radio, and which system
(Windows / Linux / macOS).

Source: https://github.com/Dfinitski/Ater-ugly_fork at tag `build-953`. License: GPL v3.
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
