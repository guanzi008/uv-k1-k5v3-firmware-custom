# UV-K10 Pro / K8 — F4HWN firmware port

The published Apps build is `K10ProAppsTx`. It supports normal PTT from the
main screen and opens FM directly with a short press of `0`. The resident
simulation suite covers the radio, panel and data paths below. RF, analog
audio, USB enumeration, BLE pairing and power-loss recovery still require
hardware measurements.

## Mainline

The product mainline is **F4HWN's resident application and UI adapted to the K10
Pro board**, built with the `K10Pro` CMake preset and selected by
`K10PRO_PORT`. Keep changes behind that switch and preserve the K1/K5 code path.

The independent [P1 diagnostic](#p1-rf-and-cw-diagnostic) and the
[V7/P4 native research integration](native/README.md) are **not firmware
alternatives**. They are evidence sources for pins, stock register sequences,
storage formats, boot behaviour and replay tests. They must not replace the
F4HWN application, menu, channel UI or overlay-app ABI. In particular, P4's
native UI experiment is not the K10 Pro product direction.

The only confirmed product baseline remains the stock firmware already verified
by the owner. This branch is a development port until build, package, recovery
and physical tests are recorded here.

## Hardware utilization

| Hardware / interface | F4HWN K10 Pro integration | Status |
|---|---|---|
| PY32F071, 128 KiB flash / 16 KiB RAM | Application entry `0x08002000`; board GPIO and clock baseline | Builds; not hardware-verified |
| LCD 128x64 on SPI1 | Existing F4HWN framebuffer; D/C moved to PF2 | Code present; panel not verified |
| RGB backlight | PB6/TIM1_CH3, PA15/TIM2_CH1, PB5/TIM3_CH2 | PWM code present; colour/current budget unverified |
| Matrix keypad and PTT | Rows PF8/PB4/PB3/PA14, columns PB15..PB12/PA8, PTT PC13 | Resident scan path present; core and dedicated keys mapped, hardware unverified |
| Power switch | PB7 held-on/off sense, OFF requests reset through the boot contract | Code present; cold-start test pending |
| External NOR 25Q32 | SPI2 PA0/PA1/PA2 with PA3 CS; JEDEC-gated channel and public settings transactions | Verified in the NOR model with full and interrupted mutations |
| Channel/VFO storage | 999 x 64 B records, VFO at `0x10000`, attributes at `0x11000`, bookmarks at `0x15000` | Startup side, VFO readback and channel save/rename/delete replayed |
| Scan lists | 32 groups at `0x16000`, 48 member slots and two priorities per group | F4HWN panel selection and scan order replayed |
| Main RF BK4829 | PF5 SCK, PF6 bidirectional SDA, PF9 CS; stock receive profiles, tones, tail mute and NOR calibration | RX, local DAC alerts and PA6 replayed. PTT and VOX replayed in the TX development preset |
| FM tuner BK1080 | PB8/PB9 software I2C, address `0x80`, ID `0x1080`; stock presets, BK4829 REG33 path and receiver AF mute | Stock instructions and F4HWN compared on three startup stations. Tune-complete/readback, quiet retuning and RF receive handoff replayed |
| Si4732 | Shared PB8/PB9 bus, address `0x11`. FM, LW/MW/SW AM, LSB/USB and BFO available from F4HWN menus | Tuning, preset recall/save and all 1,979 stock patch packets replayed. Antenna/audio measurements pending |
| Audio ADC / LM4898 | PB0/ADC_IN8 battery, PB1/ADC_IN9 sampled at 8 kHz on TIM15/DMA1, PA6 audio gate | DMA halves, overrun and PB0 restore replayed. Physical audio and decoders pending |
| GNSS ATGM336H-5N31 | GPS menu and background USART1 NMEA, with first-GSV command | UART ownership, fix, expiry and pin restore replayed |
| USB / PHY6235SC | Native CDC and USART3 PB10/PB11 AF4, 115200, DMA1 channel 6; K8 public channel and settings tables | Both transports replayed. Pairing and protected workflows pending |
| Chinese panel | The K10 Pro presets use Simplified Chinese menus, choices, prompts and feature status with the stock or v6 GB2312 atlas | Linked menu frames checked with both atlases, plus synthetic mixed names and erased glyphs |

**CS6150XC does not exist as a separate device.** It was a misread silkscreen
marking beside the BK4829. Do not add a CS6150XC driver, GPIO map or reverse
engineering work item.

## Safety boundaries

- `K10ProAppsTx`, `K10ProTx` and `K10ProAprs` enable the calibrated transmit
  path. `K10Pro` and `K10ProApps` are receive-only profiles.
- K10 channel and public settings writes use a bounded journal and explicit K8/panel operations.
  The legacy F4HWN initializer, generic writer and overlay allocator remain
  outside this path.
- `0xA000` is not a safe settings area on K10; it overlaps stock channel data.
- Package the resident ELF and BIN with `package_cps.py` for the supplied
  Chinese BL 8.01.10. The packer replays normal USB and USART1 upgrades.
- P1 replay registration values and synthetic bus activity are not proof of a
  working receiver, calibrated RSSI, audio, keypad or display.

## P1 diagnostic (research only)

The P1 diagnostic also configures PB7 and services a confirmed OFF transition at
its foreground loop boundary. The P2 research build inherits the same behaviour
from the pinned V7 source. [PB7 contract](https://github.com/guanzi008/uv-k10pro-firmware/blob/ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f/docs/boot-power-switch.md)

This target is intentionally separate from the upstream K1/K5 V3 build and from
the F4HWN product mainline. It reuses the upstream framebuffer and font, and
imports independent K10 drivers from [e5eb633](https://github.com/guanzi008/uv-k10pro-firmware/tree/e5eb633bf15a3963167e44d5440c5f0f648ec91b). The upstream base is
83bb4dc1c441c14070b93833dd036eac1937313e. Apache-2.0 upstream license and MIT
imported code notices are retained. No vendor image, font package or patch is
distributed.

## Board contract

| Interface | Upstream K1/K5 V3 | K10 Pro evidence |
|---|---|---|
| Application | 0x08002800 | 0x08002000; 128 KiB flash, 16 KiB RAM; resident end 0x0801FF00 |
| LCD | PA5/PA7/PB2, PA6 D/C | Same SPI1 pins, PF2 D/C; 128x64 page buffer, offset 4 |
| Backlight | PF8/TIM7 | PB6 TIM1_CH3, PA15 TIM2_CH1, PB5 TIM3_CH2 |
| Keypad | PB3..6 / PB12..15 | PF8/PB4/PB3/PA14 rows, PB15..12/PA8 columns; PC13 PTT |
| RF | PB8/PB9/PF9 | PF5/PF6/PF9; 8-bit command, 16-bit value MSB first |
| BK1080 | PF5/PF6 | PB8/PB9 software I2C in the resident adaptation; board route still unverified |
| Si4732 | not mapped | PB8/PB9 software I2C 0x11; driver retained, not started |
| NOR | 25Q16, 2 MiB | 25Q32, 4 MiB owner report; SPI2 PA0/1/2 + PA3 CS, exact JEDEC check |
| ADC | PA4 overlay audio | PB1/ADC_IN9 AFSK; PB0 battery; analog routing unresolved |
| UART | PA9/10 AF1 | USART1 same; USART3 PB10/11 AF4 115200 |
| USB | PID FFFF | CDC 36B7:0001, native K8 handshake, public reads and channel writes |

The upstream board initializes PC13 as flashlight output; K10 PC13 is PTT input. Upstream settings at 0xA000 overlap K10 ordinary channels. Upstream overlay slots 0x102000 onward are not proven free. Do not run the legacy initializer, flash allocator, updater or overlay loader on K10.

The resident keypad path scans dedicated inputs PB15/PB14/PB13 first, then
drives PF8, PB4, PB3 and PA14 low in that order while sampling PB15, PB14,
PB13, PB12 and PA8. All rows are returned high before the scan exits. Core
keys map to the existing F4HWN key ABI. PB15/PB14 use the two F4HWN side-key
codes; PB13 is reported as the distinct `KEY_SIDE3` but has no resident action
yet because F4HWN has only two configurable side-key slots. The stock A/B,
VFO/MR and BAND keys use appended internal codes and invoke the existing F4HWN
VFO switch, channel/VFO mode switch and next-band paths; they are not aliased
to digits. PA14 is also SWCLK; the `K10Pro` preset deliberately gives it to the
keypad and builds with SWD disabled. This is a board-level tradeoff, not a claim
that the keypad has been exercised on hardware.

K10 record ranges: 999 x 64 at 0; VFO 0x10000, shared band attributes 0x11000, scan lists 0x16000. Official ZK starts 0x50000; Si47xx patch read at 0xA0000. Read-only diagnostic accesses just records and attributes. Non-ASCII name bytes are replaced for this ASCII diagnostic; original bytes remain untouched. No tuning or TX is performed.

## Resident stock channel reader

F4HWN restores the current CH/VFO and mode bookmarks for both sides, reads
stock records in 10 Hz units, and uses the independent attribute table to
skip deleted slots. Invalid frequency records are skipped in memory mode.
An unreadable VFO gets a band default. The reader maps all 13 stock step sizes
and stock CTCSS/DCS values. The F4HWN panel uses the stock or v6 GB2312
atlas for menus and stored names. SSB and CW have separate labels, and CW
applies the stock receive pitch offset.

VFO edits and calibration fallbacks stay in RAM. Startup restores the
active side and observes forced-memory mode from the stock fields. The
stock VFO area overlaps legacy F4HWN calibration addresses, so K10 uses its
own receive calibration.

Memory validity and VFO selection also apply the stock receive-enable flags
when `0x19008` enables custom bands. The loader uses the selected group if
its header and all preceding headers are valid, otherwise it reads the inline
flags at `0x19010`. An all-zero mask retains the 400 MHz band. Custom
frequency limits and scan windows remain separate from these enable flags.

## Resident memory scanning

`ScList` selects the 32 stock groups, `ALL`, or the F4HWN `MIX` selection.
While scanning, enter `01`–`32` to select a group, `00` for `ALL`, or
`33` for `MIX`. The panel shows up to three characters of the stored group
name. A saved memory channel at boot supplies the initial group when its
record names one. A VFO bookmark or an unassigned channel starts with `ALL`.

Single-group scanning steps through the table in its stored order, including
repeated normal members, and skips invalid or temporarily excluded channels.
With `ScPri` on, the scheduler checks the two stored priorities before each
normal member. The `0x5A5A` priority refers to the channel on which the scan
started. An explicit priority index outside the selected group is ignored. `MIX`
walks the union of the selected groups by channel number. The long `5`
shortcut toggles a temporary exclusion for the current memory channel.
Group assignment and priority definitions come from the read-only stock
table. The dedicated A/B, VFO/MR and BAND keys finish an active scan on its
original side before changing side or mode.

The panel selection stays active throughout the scan. Stock 8.01.49 can
change its next selection when a member names a different list. F4HWN uses
its own scan timing and keeps its selected list. Reception and timing on
the physical radio still need measurement. [Stock instruction replay](https://github.com/guanzi008/uv-k10pro-firmware/blob/0ab1d08/v7/docs/普通信道与VFO扫描.md)

## Resident BK4829 reception

The driver samples SDIO with SCK high and releases the chip before switching
SDIO back to output. After ID `0x4829`, the stock output configuration starts
at REG33 `0x8000`. A single update selects the VHF or UHF front end at
280 MHz. REG33 bit 4 reports the carrier. The accessory bits for Bluetooth
and GNSS are independent. The K10 write path enforces the PA, bias and
transmit DSP limits.

VFO and stored channels program the 10 Hz frequency word in REG38/39 and
verify its readback. FM wide/narrow, AM and USB use the CHI 8.01.49
demodulator, filter and audio routing settings. Squelch uses the record's
`+0x17` level and the 12 leading bytes of the receive band row at
`0x20000 + 24 * band`. The F4HWN Sql setting edits the currently loaded
channel in RAM. A blank calibration row or a stuck interrupt leaves manual
monitor available after a successful tune.

The F4HWN receive state machine controls PA6 when the carrier and applicable
CTCSS or DCS are qualified. The same rule applies before scanner dwell
opens audio. Retuning closes PA6 and drains old events. An empty event
latch retries after 180 ms in the scheduler, and simplex tone loss keeps
the audio gate open for up to 100 ticks. Custom CTCSS and raw 23/24-bit DCS
are retained from the record. With tail mute enabled, a matching tail event
closes PA6 for 400 ms. Local keypad tones use the validated DAC pattern and
yield to a carrier or PTT. [Stock squelch](https://github.com/guanzi008/uv-k10pro-firmware/blob/0ab1d08/v7/docs/普通接收静噪.md) · [Stock RX tones](https://github.com/guanzi008/uv-k10pro-firmware/blob/0ab1d08/v7/docs/接收亚音.md)

## Resident transmit development preset

`cmake --preset K10ProTx` selects FM voice PTT, CW carrier PTT and FM VOX.
The panel requires a stable release before it accepts a five-tick PTT
press. Each press can start once. The radio checks its stock TX permission,
optional custom band limits, F4HWN frequency lock, busy-channel lock,
fresh PB0 battery readings and stock PA calibration. Connected USB CPS or
Bluetooth programming activity, scans, monitor and accessory screens
inhibit transmission.

The driver reads back the PLL frequency word before enabling the PA. It
programs the selected PA tier from the three calibration points, supports
wide and narrow FM, split/reversed channels, and stock CTCSS and DCS, and
mutes the microphone for CW. Raw PTT release ends voice immediately and
either removes PA bias or starts a configured, time-limited ending
sequence. Timeout, invalid register readback, low battery and loss of the
control interlock remove bias and restore the receiver. VOX uses the stock
BK4829 thresholds with 200 ms qualification and a one-second hold.
RF power, modulation and physical timing require bench measurements.
[Stock voice and VOX](https://github.com/guanzi008/uv-k10pro-firmware/blob/3c71c1b/v7/docs/普通语音PTT.md)

## DTMF and five-tone reception

`RxCode` selects Off, DTMF or five-tone on the current side. `ChSave`
stores its flags in an ordinary channel record. The decoder reads stock
local numbers, group characters, DTMF separators, five-tone repeat codes
and standard or custom frequency tables. The main screen shows recent
symbols and the matched caller number or GB2312 contact name.

Carrier indication follows the carrier. PA6 audio on a selective-call
channel also requires a matching destination and any configured CTCSS or
DCS. Normal memory scanning uses its usual tone and dwell rules. A
configured local ring follows the stock half-second interval and yields
to receive audio and the keypad. [Stock selective calling](https://github.com/guanzi008/uv-k10pro-firmware/blob/3c71c1b/v7/docs/接收选呼.md)

In `K10ProTx`, `PTT ID` selects beginning, ending or both IDs. The firmware
reads the appropriate DTMF or five-tone code and duration fields. Holding
keys while transmitting sends individual symbols. The configured call
tone, tone or FSK Roger and CTCSS/DCS tail run in the 10 ms scheduler. With
automatic reply configured, a matched direct call can send one reply
after a valid carrier-close event. Replies use the same TX interlocks,
and a PTT press or keypad input ends a reply. [Stock decode response](https://github.com/guanzi008/uv-k10pro-firmware/blob/3c71c1b/v7/docs/信令解码响应.md)

## Accessory and programming menus

- `GPS` selects the USART1 receiver. The menu shows coordinates, fix
  dimension, speed and course. The driver scans three baud rates until a
  valid NMEA sentence and expires old fixes after three seconds.
- `BT` controls the PHY6235SC interface and shows the module version and
  link state. USB and BLE retain independent K8 sessions. Their public
  reads cover channel and VFO records, bookmarks, scan lists and known
  settings tables. Their writes cover ordinary channels, logical deletion,
  VFOs, bookmarks, scan lists, public general settings, broadcast tables,
  contacts, APRS settings and preset messages. Each changed block preserves
  reserved bytes and commits through the NOR journal before its acknowledge.
  Android K8 also uses subfields inside the stock general and APRS tables.
  The handler returns bytes from the original addresses and checks reserved
  bytes and frequency words on writes. A matching band byte from Android
  keeps the upper half of the existing channel attribute. The differential
  replay uses the owner’s NOR snapshot and the public K8 table from
  QUANSHENG 1.1.0-68.
- `ChSave`, `ChName` and `ChDele` update the ordinary channel table
  through the same writer. A journal at `0x260000–0x263FFF` holds a complete
  replacement image for each affected sector. Backup recovery uses the
  firmware version supporting the corresponding write window. First use requires an
  identified writable 4 MiB NOR and empty journal sectors. Pending transactions
  from the old `0xC4000` journal are replayed once through the new journal.
- `BcMode`, `BcFreq` and `BcBFO` select the broadcast mode, frequency
  and sideband offset. Choose `FM BK` to use the BK1080 at its 100 kHz
  grid. The FM shortcut and both frontends restore the stock preset
  selection or VFO frequency. The BK1080 opens the speaker after
  tune-complete and channel readback. The shortcut mutes the BK4829 AF
  output during broadcast and restores it when ordinary reception takes
  priority. The tuner uses mono playback and its soft mute.
  [Beken BK1080 data sheet](https://xn--p8jqu4215bemxd.com/wp-content/uploads/2019/08/BK1080.pdf)
  `BcCh` recalls
  and `BcSave` stores the selected
  frequency and BFO. Slot 0 is the saved VFO. FM, LW and MW each have
  32 presets, and SW has 128 shared by AM, LSB and USB. The SSB loader
  checks the original NOR resource CRC
  before loading 1,979 chunks. Leaving the menu restores BK4829 reception.
- `RxADC` shows the PB1 PCM peak. The 96-sample DMA blocks are captured
  at 8 kHz. Capture releases the ADC and timer on exit or overrun.
- On the main screen press F, then 5 for spectrum on the presets that include it.
  The sweep wakes the BK4829, uses the selected channel's step and bandwidth,
  and restores the previous receiver on EXIT. Spectrum display options live
  in RAM on K10 Pro. The old K1/K5 setting address lies inside the stock K10
  channel table.
- `CWDec` decodes Morse at the current receive frequency using the stock
  CW pitch offset. Set the decoding speed with `CWWPM` from 8 to 35 WPM.
  The panel displays the recent text. Exit, PTT or an audio fault restores
  the previous receive mode, frequency and PB0 battery sampling.
- `AprsRx` displays the last valid AX.25 UI frame from the FM receiver.
  `PktRx` enables background reception for the current channel when
  carrier is present. APRS uses the stock frame-type filter and shares
  the PB1 capture path with the CW decoder. `K10Pro`, `K10ProTx`, `K10ProAprs` and `K10ProAppsTx`
  display the original NOR records under `ApHist`, `ApIn` and `ApOut`.
  Reports and messages addressed to the configured station are saved
  after the carrier closes. Blank slots publish their sequence after
  a verified page write. Overwriting a slot uses the NOR journal.
  In the transmit presets, side key 3 sends
  one position beacon using the stock identity, symbol, path, location
  source and optional transmit preset. The PA rules are shared with PTT.
  TIM16 produces the 1200-baud NRZI tone sequence. EXIT, PTT, programming
  access and an eight-second deadline end an interrupted beacon. A valid
  stock period and guard interval schedule beacons on the idle main screen.
- «发短信» on the transmit presets opens the APRS message editor. Enter the callsign
  and SSID, compose up to 67 ASCII characters, then review and press MENU
  to send. UP commits a multi-tap character and STAR deletes the last
  character. The existing packet transmit interlocks apply. A completed
  message is queued for the stock outbox.
- `K10ProAprs` adds addressed acknowledgements and optional `AA:` replies.
  A valid numbered message addressed to the configured callsign and SSID
  is acknowledged after the inbox commit and a quiet carrier interval. The
  reply stays tied to the receiving VFO. The regular transmit path applies
  the selected APRS transmit preset, RF policy and battery checks.
  Stock settings at `0x1E025`, `0x1E026` and `0x1E0C8` supply the auto-reply
  switch, delay in seconds and up to 48 ASCII bytes of reply text. Recent
  duplicates share a 30-second interval between completed ACK frames.
  A numbered manual message shows its matched ACK or REJ on the newest
  outbox row for this boot. Receipt matching times out after five minutes.
  A completed numbered message waiting for a receipt is retransmitted from
  its saved wire frame without rebuilding it or advancing the message
  sequence: after 30 seconds without ACK/REJ, with up to five total
  transmissions. ACK or REJ stops the retry loop immediately; a late ACK
  within five minutes still updates the outbox. Carrier, PTT, an active
  menu/editor or another transmit interlock defers a retry without consuming
  an attempt. Retries do not append a second outbox record. After the fifth
  transmission the newest row reports that no receipt was received.
  This preset uses the application space set aside for spectrum on the
  regular transmit build. [APRS protocol reference, chapter 14](https://www.aprs.org/doc/APRS101.PDF#page=81)
- `K10ProFt8` adds `FT8Rx` and `FT8Win`. Use USB on the current receive
  frequency and a 75 Hz adjustable audio window. The codec starts at a
  GNSS UTC 15-second boundary and displays up to two distinct CRC-checked
  messages. The function restores the previous receiver and GPS ownership
  on exit. The symbol-level replay disables spectrum to fit a non-LTO
  image and decodes the archived 1234 Hz sample from the v7 repository.
- `K10ProFt8Tx` combines FT8 decoding with the calibrated FM and CW
  transmit path. Pressing PTT on the FT8 page cancels decoding and
  returns to the main screen. Releasing and pressing again transmits
  using the ordinary active channel. An active decoder owns the receiver
  and the transmit service waits for its release. This preset uses the
  flash budget of the spectrum tool, which is available in the other FT8
  preset. An FT8 digital transmitter is an open feature.
- `K10ProSat` adds `SatRx`. It reads the `KDP1` profile at `0x266000`
  with a 10 Hz downlink frequency and two checked TLE lines. A blank profile
  there falls back to the read-only v6 location at `0x0BFF00`.
  GNSS location and UTC feed SGP4 propagation. The panel shows azimuth,
  elevation and calculated offset. The BK4829 tracks above the horizon
  at 10 Hz resolution with current elements and a fresh fix. Otherwise
  it uses the nominal downlink, and leaving the tool restores the VFO.
  For a radio with a blank profile, use the project’s
  `radio-features/tools/build_v6_doppler.py --profile-only` with a
  readback of that radio and a current TLE. The exported resource keeps
  all original bytes outside the 148-byte KDP1 slot.

The NMEA parser and Si4732 command implementation reuse project code from
`uv-k10pro-firmware` at `3c71c1b`. The imported source directories carry
their MIT notices.

## Unified verification and remaining work

The separate [`K10ProApps` build and Pages workbench](APP-LAYOUT.md) use the
TonTo K10 App ABI, the original data tables, and private storage in the upper
half of the 4 MiB NOR.

```sh
python -B ports/k10pro/verify_mainline.py --reference --report /tmp/k10pro-verification.json
```

The runner builds K10Pro, K10ProTx, K10ProAprs, K10ProFt8, K10ProFt8Tx and
K10ProSat with and without LTO. It also builds K1/K5 Fusion and runs the diagnostic host checks
and the linked ARM replays. It finds the
stock container and NOR snapshots in the project archive by default. The
optional `--apk` adds the official Android K8 table and native CRC replay.
The F+5 replay runs from the archived NOR with the receiver awake and asleep.
The
reference flag adds the independent stock/v7 suites for the Si4732 and
BK1080 builds. Each build is removed when the suite finishes.
The symbol-level TX, FT8 and satellite replays disable spectrum to meet
the flash limit with LTO disabled. The symbol-level FT8/PTT build also
omits the BK1080 shortcut and sleep timer to fit. The release build
includes both. Direct replays compare the stock Chinese 8.01.49
instructions with F4HWN on paired FM and CW transmissions, an invalid
band, low battery and busy lock.

The earlier archived run passed 40 resident, diagnostic and build steps. The
independent stock comparison passed for both broadcast frontends on the
recorded research revision. All four linked resident images fit their
122,624-byte window. Enabling both FT8 and Doppler on `K10ProTx` produced
143,852 bytes and the linker rejected it. The report records the inputs,
build settings and measured usage. [Pre-localization replay report](verification/mainline-2026-12-02-extended.json)

Open work includes protected CPS operations, F4HWN extension storage and hardware
validation of the USB, RF and analog paths. The test
record covers the implemented F4HWN entry points and the independent
reference builds. [Earlier receive baseline](verification/mainline-2026-12-02.json)

## F4HWN mainline build and tests

From the firmware repository root, put the GNU Arm Embedded compiler on
`PATH` and select the Python environment with Unicorn and pyelftools.

All K10 Pro presets compile the UTF-8 panel labels to GB2312 and render
them from the existing NOR atlas. The menu IDs and settings use their
existing storage. The archived factory font dump starts at `0x50000`.
The replay overlays the v6 font bank on a second copy and checks the
resulting LCD pixels, including adjacent titles, submenu choices, save
confirmation, the scan group editor and the low-battery prompt. The
mainline suite runs this for all six LTO images when both font inputs
are available. It also checks the release-keys prompt in the non-LTO
build.

```sh
k10_work=$(mktemp -d /tmp/f4hwn-k10.XXXXXXXX)
cmake --preset K10Pro -B "$k10_work/main"
cmake --build "$k10_work/main" -j
make -C ports/k10pro test verify BUILD="$k10_work/p1"
python -B ports/k10pro/replay_resident.py "$k10_work/main/f4hwn.k10pro.elf"
python -B ports/k10pro/replay_resident_scan.py "$k10_work/main/f4hwn.k10pro.elf"

cmake --preset K10Pro -DENABLE_LTO=OFF -B "$k10_work/adc"
cmake --build "$k10_work/adc" -j
python -B ports/k10pro/replay_resident.py "$k10_work/main/f4hwn.k10pro.elf" \
    --adc-elf "$k10_work/adc/f4hwn.k10pro.elf"
python -B ports/k10pro/replay_resident_rx.py "$k10_work/adc/f4hwn.k10pro.elf"
```

`make -C ports/k10pro test NOR=/path/to/archived-nor.bin` also compares every memory and
VFO slot against a supplied snapshot. The 2026-12-01 dual-read snapshot
has SHA-256 `ec64ba4d721d9cb14a0fbc5185ca587a15c833d4fe4d89fb00a49fa77fe90dfd`.
It contains 24 usable memory records and 14 usable VFO records. The linked
K10Pro ELF passed CH999 selection, erased-record rejection, scan wrap,
A/B startup bookmarks, RAM tuning and fallback after erased or failed
reads. ADC replay confirmed PB0 and PB1 analog modes, preserved PB2 LCD
chip select and selected channel 8 for battery conversion. On 2026-12-02,
Arm GNU 14.2.Rel1 passed the structural image check at `0x08002000`, and
the K1/K5 Fusion preset built with `-DK10PRO_ALLOW_LEGACY_BUILD=ON`.

Pass `--nor /path/to/snapshot.bin` to add the archived 4 MiB snapshot to
the synthetic scan cases. The 2026-12-01 snapshot has one populated group
with 16 members. The ARM replay compared membership for all 999 channels in
all 32 groups and drove the panel scan and stop entry points. It covered
groups 25 and 32, the last member slot, priorities, duplicates, empty-list
fallback, reverse, RAM exclusions after cache eviction, and disabled bands in
both priority and ordinary scan positions. The panel replay also covered
changing A/B and VFO/MR while scanning. The VFO replay covers a disabled
bookmark, and the host test covers inline and numbered band-table selection.
The separate stock/v7 replay reproduced the 28 archived scan cases.

The receive replay drives the F4HWN foreground and 10 ms service with a
three-wire BK4829 model. It observes real GPIO writes, checks PA6 opening
and closing, and asserts the RF write limits throughout. It covers
VHF/UHF, CTCSS and reverse DCS, a stale interrupt on retune, an empty
interrupt retry, an erased calibration, frequency readback failure and
sleep/wake. Use `--stock /path/to/K10PRO_CHI_v8.01.49_publish.bin` for the
original instruction comparison, with the research repository beside this
one or passed via `--research`. Adding `--nor /path/to/snapshot.bin` also
uses the archived calibration. This run matched 192 squelch cases and 9
receive profiles. The original/v7 squelch and receive-tone replays also
matched their archived outputs.

`compile-firmware.sh K10Pro` may be used on a host with Docker. To prepare a
hardware test candidate for the supplied Chinese BL 8.01.10, run the CPS
packer with the linked application and ELF. The packer writes the CPS
file after both simulated transports finish programming, the application
readback matches, the resident BL and identity are preserved, and the
application starts and can reenter upgrade mode.

```sh
python -B ports/k10pro/package_cps.py \
  "$k10_work/main/f4hwn.k10pro.elf" "$k10_work/main/f4hwn.k10pro.bin" \
  "$k10_work/K10PRO_F4HWN_BL8.01.10_CPS.bin" --report "$k10_work/cps-replay.json"
```

## P1 diagnostic build and tests

    make -C ports/k10pro test
    make -C ports/k10pro verify
    make -C ports/k10pro verify KEYPAD=1
    make -C ports/k10pro verify RF_PROBE=1

Requires GNU Arm Embedded, newlib headers, Python 3 and host C compiler. Output ELF/raw image and structural report are for development, not an official update container. Default keypad disabled preserves PA14/SWCLK. RF_PROBE defaults off. Opt-in diagnostic accepts only the verified RF metric reads; see below. No automatic RF initialization, tuning or write. Raw register response is not calibrated RSSI or device identification. All physical behavior remains unverified.

Next: replay stock RF initialization and receive-state routines against a strict peripheral model, recover BK1080 bus and analog routing, then port resident radio UI, CW/audio decoding and spectrum. Protect calibration/resources and implement K8 storage/transport before enabling any writes. App overlay ABI and multiboot require separate review.

Evidence: [pins](https://github.com/guanzi008/uv-k10pro-firmware/blob/e5eb633bf15a3963167e44d5440c5f0f648ec91b/docs/pinmap.md), [RF replay](https://github.com/guanzi008/uv-k10pro-firmware/blob/e5eb633bf15a3963167e44d5440c5f0f648ec91b/docs/evidence/rf-bus-emulation.json), [channels](https://github.com/guanzi008/uv-k10pro-firmware/blob/e5eb633bf15a3963167e44d5440c5f0f648ec91b/docs/channel-storage.md), [audio/BLE](https://github.com/guanzi008/uv-k10pro-firmware/blob/e5eb633bf15a3963167e44d5440c5f0f648ec91b/docs/bluetooth-audio-feasibility.md). The P0 board contract uses the prior evidence; P1 additionally fetched the exact public 8.02.16 sample and replayed isolated RF functions with explicit hooks.

## P1 RF and CW diagnostic

- Stock init: 0x08017FE8 returned after 50 synthetic RF writes; source rf_contract.c stores the observed plan as data only. Stock REG33 0x8000 versus upstream 0x9000 is board-specific; never apply the upstream initializer unmodified. No RF write transport is enabled.
- Stock 0x08017F8A masks REG67 to 9 bits. Stock 0x08017F98 accepts three distinct output pointers and reads 67/65/63, storing respectively 16-bit RSSI &0x1ff, 8-bit noise &0x7f, 8-bit glitch &0xff. Ten synthetic input vectors and sentinel buffers confirm widths; raw values are not calibrated dBm or signal presence.
- The upstream CW app uses carrier RSSI, not ADC audio. The independent timing core adapts that approach using raw counts, median filtering, 10ms debounce, adaptive mark timing and bounded text storage. It is not the full upstream overlay and never calls its RF writes, AFC/XTAL configuration or audio routing.
- Debugger ABI P1 (magic 0x4b313051): with RF_PROBE=1 and known clock, the one-shot request 0x4b313052 reads raw REG67, 0x4b31304D reads the three masked metrics. CW start 0x4b313043 uses cw_dot_ms 30..300 and cw_threshold 7..511 raw counts; stop 0x4b313058 or EXIT. CW status 0 idle, 1 monitoring, 2 invalid/unavailable, 3 stopped. Text, length and dropped sample count are in k10_port_diag. These are diagnostic commands for an already established debug setup, not a flashing procedure. RF reception/tuning state is not established: an all-zero/all-one read is not proof of a functioning receiver. Do not expect reception on an uninitialized chip.
- SDK Drivers/CMSIS/Device/PY32F071/Include/py32f071xB.h identifies 0x40014000 as TIM15. The previously recovered ADC path selects PB1/ADC_IN9 with timer PSC=1 ARR=2499, 192 halfwords, two 96-sample blocks. At a 48 MHz timer input this is 9600 samples/s and 10 ms/half. This is still a clock assumption, not a measured rate. Upstream PA4 DAC bias must not be copied. Actual ADC/DMA driver and audio routing remain pending.

New stock runs: [static](https://github.com/guanzi008/uv-k1-k5v3-firmware-custom/actions/runs/46547494899), [replay](https://github.com/guanzi008/uv-k1-k5v3-firmware-custom/actions/runs/46547798248), [exact contracts](https://github.com/guanzi008/uv-k1-k5v3-firmware-custom/actions/runs/46548009852). Only analysis facts are uploaded; the vendor binary is temporary and hash-checked.
