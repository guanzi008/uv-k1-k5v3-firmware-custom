# K10 Pro native V7 integration / P5

This is the native K10 target in the F4HWN fork. It is the default root CMake target and includes native adaptations of F4HWN ChannelBook, AF Scope and AF Spectro. It does not modify the original research repository. V7 is the hardware and native UI baseline, not a claim that every F4HWN overlay now works. The isolated P1 diagnostic remains available separately.

Source is pinned to [uv-k10pro-firmware@ebbd2104](https://github.com/guanzi008/uv-k10pro-firmware/tree/ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f/v7). The v7 snapshot itself names developer source 05cd999b65af972f357130a9170ffa663969ec67 and uses Chinese stock 8.01.49 (decoded SHA-256 5f548e8be22ae5547e542a571dc3acfb164f77772abc9222db34072bcdec42d3). The earlier P1 English 8.02.16 evidence remains separate. Source staging uses git archive of the exact commit, verifies each edit anchor, copies only the integration files, and never modifies the source checkout. V7 licenses are preserved in the staged tree. AF Scope's adapted period/trigger logic derives from Armel F4HWN's App/apps/afscope/afscope_app.c, Apache-2.0. No vendor firmware, ZK or Si47xx patch is bundled by this integration.

## Board corrections from V7

| Interface | V7 evidence and integration |
|---|---|
| BK4829 | PF5/PF6/PF9, ID 0x4829, REG38/39 frequency in 10 Hz units. Native probe and RX path replace P1's read-only diagnostic, use V7's frequency validation and receiver gate. |
| Speaker | PA6 and REG33 routing are mapped by V7; no legacy GPIO initializer. |
| Broadcast | BK1080 and Si4732 are separate build frontends on PB8/PB9; BK1080 ID 0x1080, not the K1 I2C wiring. |
| Si4732 SSB | V7 reads existing NOR patch at 0xA0000, checks integrity and supports AM/LSB/USB. No patch embedded. |
| ADC | PB1 ADC_IN9, TIM15/DMA1 channel 1, 96 samples/half. V7 intentionally chooses nominal 8 kHz, not the conditional English-stock 9.6 kHz estimate. No PA4/DAC setup. |
| GNSS | V7 USART1 PA10 RX, PA9 AF1 when sending module configuration; REG33 bit 0 module control. |
| Storage and font | 999 x 64 B, VFO 0x10000, ASCII 0x56300, GB2312 0x56C00. V7's 16-byte name decoder and font handling retained. |
| USB/BLE | Use V7 native implementation and K8 layout, not K1/K5 programming commands. |
| App window | V7 uses 0x08002000 and a 122,624 B linker ceiling with the final physical page reserved; RAM 16 KiB. This does not establish what the resident BL erases or accepts. |

## PB7 power switch

The pinned V7 startup and foreground loop include PB7 handling in every profile. SysTick latches a stable OFF transition. The foreground finishes storage activity, drops the PA if transmitting, and requests system reset. The resident BL handles wake and PTT sampling. CI replays the linked path for both frontends and both receiver profiles. [Implementation and integration requirements](https://github.com/guanzi008/uv-k10pro-firmware/blob/ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f/docs/boot-power-switch.md)

## Native AF Scope / AF Spectro

Open MENU then # (short press). The new page receives the active channel with its current AM/FM/USB/CW audio selection and FM bandwidth. It uses V7's existing BK4829 RX configuration, ADC and display services rather than the old overlay ABI. The speaker is muted for capture. Up/down change the timebase, star freezes the displayed result, 4 toggles rising/falling trigger, 0 clears and retries, EXIT stops. Raw PTT exits through V7's existing tool-exit interlock; it is not a remote PTT feature.

Each snapshot captures five consecutive 96-sample PCM blocks at a nominal 8000 Hz (60 ms). The peak/min and interpolated crossing algorithm is adapted from AF Scope. The trace uses 1/2/3 samples per column, 4/8/12 ms per 32-pixel division. The steady tone estimate is restricted to 100–3000 Hz and sufficient signal; PP is in processed PCM counts, not volts or calibrated ADC counts. DMA is stopped before analyzing and rendering; a 250 ms gap permits the synchronous LCD service. In case of timeout/overrun the page displays an error and requires 0 to retry. This is an audio waveform diagnostic, not an RF spectrum, no 19.2/38.4 kHz or unverified FSK/RAW/persistence/tuner functions. Actual analog connection, sampling clock, clipping, display interference and sensitivity need physical measurements.

### AF Spectro and Sonogram (P3)

MENU cycles Scope → Spectro → Sonogram → Scope. Spectro shows current digital spectrum and peak hold, plus a short scrolling history. Sonogram shows 40 rows, newest on top. UP/DOWN changes the 40/60/80 dB digital display range; * freezes and 0 clears; EXIT restores the original channel. 8 kHz PCM, 128-point fixed-point FFT with Hann window, three windows per snapshot, 64 positive-frequency bins (62.5 Hz spacing, no DC bin); first and second separated peaks are bin-center estimates. Neither dBm nor calibrated dBFS, and no protocol identification. This is a reduced native implementation of the F4HWN concept, not full 9.6/19.2/38.4 kHz or Bell 202 twist support. 40-row history uses a four-bit attenuation per bin and monochrome dithering. Capture ownership is shared with Scope; the UI prevents LCD transfer while audio DMA is running. PB7 pending stops owned audio DMA at the foreground reset boundary.

## Download-mode contract

[Mandatory BL and power-switch rules](../BOOT-CONTRACT.md). The identifier K10F4P5 is intentionally not an official version. No accepted BL version is assumed. The staged default CPS target refuses to package without explicit experimental opt-in, and CI emits reports and explicitly labeled application-only development artifacts, not CPS release containers. The read-only boot contract verifier checks actual raw/ELF layout, stack, project tag and linked PB7 services. No BL, identity-page, option-byte or external NOR modifications are performed by the new feature.

## Build

The root CMake entry now builds the K10 native application by default. It requires an existing checkout of the V7 baseline; it does not download sources or modify that checkout.

```sh
git clone https://github.com/guanzi008/uv-k10pro-firmware.git v7-source
git -C v7-source checkout --detach ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f
cmake -S . -B build/k10 \
  -DK10PRO_V7_SOURCE="$PWD/v7-source" \
  -DK10PRO_FRONTEND=si4732 -DK10PRO_PROFILE=ft8-aprs
cmake --build build/k10 --target k10pro_firmware
```

`K10PRO_FRONTEND` selects `si4732` or `bk1080`. `K10PRO_PROFILE` selects `scope`, `ft8`, or `ft8-aprs`; all include ChannelBook, AF Scope/Spectro, RF spectrum, CW and WX, with DOPPLER disabled. The default profile is `ft8`. GNU Arm Embedded with newlib-nano and the baseline's `v7/requirements.txt` are required for firmware verification. `K10PRO_CROSS_COMPILE`, `K10PRO_HOST_CC` and `K10PRO_JOBS` select the toolchain prefix, host compiler and parallel jobs.

`k10pro_stage` and `k10pro_host_tests` can run without an ARM compiler. Changed integration sources create a fresh, content-addressed stage under the CMake build directory; completed prior stages remain intact. After all checks pass, development RAW/ELF, JSON and checksums are in `build/k10/ports/k10pro/native/artifacts/<frontend>-<profile>/`. The root legacy K1/K5 V3 build requires an explicit `K10PRO_ALLOW_LEGACY_BUILD=ON`.

The lower-level staging entry remains available:

Use a fresh staging directory; no writes are made to the original V7 checkout. The checkout can be fetched from the public research repo, then pinned explicitly.

    git clone -b k10pro https://github.com/guanzi008/uv-k1-k5v3-firmware-custom.git
    cd uv-k1-k5v3-firmware-custom
    git clone https://github.com/guanzi008/uv-k10pro-firmware.git v7-source
    git -C v7-source checkout --detach ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f
    python3 ports/k10pro/native/prepare_v7.py --source v7-source --dest build/native-stage
    cd build/native-stage/v7
    make arm test AF_SCOPE=1 BK1080=0 FT8=0 DOPPLER=0 APRS=0 BUILD=/tmp/k10-scope
    make arm test AF_SCOPE=1 BK1080=0 FT8=1 DOPPLER=0 APRS=0 BUILD=/tmp/k10-scope-ft8

BK1080=1 selects the BK1080 board. SI4732 is the other configuration. AF_SCOPE=0 removes the scope logic and CHANNEL_BOOK=0 removes ChannelBook; existing V7 feature switches remain available. Full combinations may exceed the unchanged V7 Flash/RAM limits. Do not enlarge those bounds just to make a build fit. CI exercises the selected profiles through the root CMake entry; verification JSON and application-only raw/ELF debug artifacts are uploaded after checks. No CPS upgrade image is published. A V7 package being parsed by a PC tool is not a successful BL or cold boot.

## Verification

[First dual-board native run](https://github.com/guanzi008/uv-k1-k5v3-firmware-custom/actions/runs/46559828488) passed: 24 synthetic steady tone frequencies, all 3 timebases and both edges, DC and framebuffer bounds, native Thumb receiver/DMA replay including capture stop, hold, overrun retry and exit. This run compiled with FT8=DOPPLER=APRS=0. Size output: 87600 text + 24 data bytes (Si4732), 83080 text + 24 data bytes (BK1080). The extended workflow separately tests the FT8-enabled profile and the MENU/#/PTT path; see actual workflow results. No RF hardware test, live audio measurement, actual bootloader acceptance, or external Flash update was performed.

More native app ports should share V7 acquisition ownership and its storage format. Do not install the K1/K5 V3 .app overlay, multiboot allocator or settings writer at unverified K10 NOR locations. Keep the 4 MiB physical density, observed host limit, and allocated resource regions distinct.

## P4 Chinese resource compatibility and development build

V6 full font is the owner-selected default resource, factory ZK is a recovery reference. Both use the original 0x50000..0xA4FFF interval (348160 bytes). They are external NOR resources, not MCU program data. Runtime detection uses the installed font's original identification slot; V6 uses 12 columns, factory 13 columns, and unknown fonts 16. P4 guards invalid/truncated GB2312 pairs, rejects a two-page draw at page 7, and uses a temporary ASCII buffer so failed NOR reads cannot leak partial data into the LCD. Both actual owner-supplied resources were tested locally using the same C renderer and a mocked NOR: 7445 GB2312 and 94 ASCII per profile, every rendered glyph preserved all original ink pixels. Linked Thumb CI separately tests synthetic glyphs, name scrolling and read-failure behavior.

[Resource manifest and local verification](resources/README.md). The source repository records exact hashes and mapping, not the binary ZK payload. They must remain separate from the firmware build and device-specific backups. Do not automatically write either ZK when updating the MCU application.

The additional ft8-aprs matrix profile requests APRS=1, FT8=1, DOPPLER=0, AF_SCOPE=1. The existing scope and ft8 profiles remain available for both frontends. The V7 linker and boot contract are not expanded to fit features. Actual successful build artifacts are under Actions, labeled development, with SHA256SUMS and boot-contract.json. These are not accepted-version CPS packages; no physical acceptance is claimed.

## P5 native ChannelBook / 信道目录

MENU then `*` opens the native adaptation of `App/apps/channelbook/channelbook_app.c`. It uses K10's 999 records, 16-byte GB2312 names and 32 real scan-list records rather than the legacy 1024-channel/24-list overlay ABI. V6 remains the preferred external font, with factory resources retained as a recovery reference.

- Scan directories include ALL, named or populated lists, and UNGROUPED computed from the union of real list members. Members come from `0x16000 + 128*n + 0x18`, not from each channel's scan-list-selection field. Duplicates, reserved priority fields and invalid records do not create extra entries.
- `#` cycles scan lists, ten memory-number ranges (ending at CH999), and name groups including Chinese/other and unnamed channels. UP/DOWN navigates; MENU opens or confirms; `*` erases a digit. EXIT erases input, returns to the directory, then closes.
- Enter CH001–999 and press MENU to locate it in ALL; press MENU again to select it. Four-digit values such as 1000 are rejected. Selection re-reads the record and uses the existing panel `activate()` transaction and deferred bookmark save.
- Two entries occupy the screen, each with a frequency/number row and a full two-page Chinese name. Eight V6 Chinese glyphs retain their full width. Indexing reads at most eight channel records or one scan list per foreground poll; there is no blocking overlay loop or directory persistence write.
- Browsing keeps the active RF channel and squelch. It borrows the receiver union after stopping any background APRS capture, starts no ADC acquisition, and uses the existing tool/PTT interlock. A raw PTT press exits without transmitting on that same held press; PB7 continues through the existing foreground reset service.

Host fixtures cover sparse/full/empty 999-channel data, list 32, membership deduplication, disabled bands, partial read failures, directory navigation, full GB2312 names and framebuffer bounds. `replay_channelbook.py` checks the linked main-loop entry, CH999 selection, unchanged tuning while browsing, PTT cancellation and PB7 during indexing. Check the actual CI run before claiming a linked build passed; neither test suite establishes physical LCD or radio behavior.
