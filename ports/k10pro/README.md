# UV-K10 Pro / K8 — F4HWN port

**Current: [native V7/P6 integration](native/README.md).** The product target is one K10 Pro with coexisting BK1080 and Si4732, built as one CPS package. The root CMake target uses the pinned K10 receiver/board baseline, F4HWN-derived ChannelBook, AF Scope and AF Spectro, and the owner-selected V6 external font. Read the [K10 hardware contract](native/HARDWARE-CONTRACT.md), native build commands and [PB7/download contract](BOOT-CONTRACT.md). The historical P1 diagnostic below remains separate; its older unresolved mappings and build commands are not the current native target.

The P1 diagnostic also configures PB7 and services a confirmed OFF transition at its foreground loop boundary. The P2 build inherits the same behavior from the pinned V7 source. [PB7 contract](https://github.com/guanzi008/uv-k10pro-firmware/blob/ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f/docs/boot-power-switch.md)

**Developer diagnostic only. Do not flash.** This target is intentionally separate from the upstream K1/K5 V3 build. It reuses the upstream framebuffer and font, and imports independent K10 drivers from [e5eb633](https://github.com/guanzi008/uv-k10pro-firmware/tree/e5eb633bf15a3963167e44d5440c5f0f648ec91b). The upstream base is 83bb4dc1c441c14070b93833dd036eac1937313e. Apache-2.0 upstream license and MIT imported code notices are retained. No vendor image, font package or patch is distributed.

## Board contract

| Interface | Upstream K1/K5 V3 | K10 Pro evidence |
|---|---|---|
| Application | 0x08002800 | 0x08002000; 128 KiB flash, 16 KiB RAM; conservative upper bound 0x0801F000 |
| LCD | PA5/PA7/PB2, PA6 D/C | Same SPI1 pins, PF2 D/C; 128x64 page buffer, offset 4 |
| Backlight | PF8/TIM7 | PB6 TIM1_CH3, PA15 TIM2_CH1, PB5 TIM3_CH2 |
| Keypad | PB3..6 / PB12..15 | PF8/PB4/PB3/PA14 rows, PB15..12/PA8 columns; PC13 PTT |
| RF | PB8/PB9/PF9 | PF5/PF6/PF9; 8-bit command, 16-bit value MSB first |
| BK1080 | PF5/PF6 | K10 physical bus unresolved; conflicts with K10 RF |
| Si4732 | not mapped | PB8/PB9 software I2C 0x11; driver retained, not started |
| NOR | 25Q16, 2 MiB | 25Q32, 4 MiB owner report; SPI2 PA0/1/2 + PA3 CS, exact JEDEC check |
| ADC | PA4 overlay audio | PB1/ADC_IN9 AFSK; PB0 battery; analog routing unresolved |
| UART | PA9/10 AF1 | USART1 same; USART3 PB10/11 AF4 115200 |
| USB | PID FFFF | CDC 36B7:0001; protocol not yet implemented |

The upstream board initializes PC13 as flashlight output; K10 PC13 is PTT input. Upstream settings at 0xA000 overlap K10 ordinary channels. Upstream overlay slots 0x102000 onward are not proven free. Do not run the legacy initializer, flash allocator, updater or overlay loader on K10.

K10 record ranges: 999 x 64 at 0; VFO 0x10000, shared band attributes 0x11000, scan lists 0x16000. Official ZK starts 0x50000; Si47xx patch read at 0xA0000. Read-only diagnostic accesses just records and attributes. Non-ASCII name bytes are replaced for this ASCII diagnostic; original bytes remain untouched. No tuning or TX is performed.

## Build and tests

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
