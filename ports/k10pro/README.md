# UV-K10 Pro / K8 — F4HWN port P0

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

Requires GNU Arm Embedded, newlib headers, Python 3 and host C compiler. Output ELF/raw image and structural report are for development, not an official update container. Default keypad disabled preserves PA14/SWCLK. RF_PROBE defaults off; opt-in diagnostic uses a debugger request 0x4b313052 in k10_port_diag.rf_request, reads only 0x67, no automatic RF initialization or write. Raw register response is not calibrated RSSI or device identification. All physical behavior remains unverified.

Next: replay stock RF initialization and receive-state routines against a strict peripheral model, recover BK1080 bus and analog routing, then port resident radio UI, CW/audio decoding and spectrum. Protect calibration/resources and implement K8 storage/transport before enabling any writes. App overlay ABI and multiboot require separate review.

Evidence: [pins](https://github.com/guanzi008/uv-k10pro-firmware/blob/e5eb633bf15a3963167e44d5440c5f0f648ec91b/docs/pinmap.md), [RF replay](https://github.com/guanzi008/uv-k10pro-firmware/blob/e5eb633bf15a3963167e44d5440c5f0f648ec91b/docs/evidence/rf-bus-emulation.json), [channels](https://github.com/guanzi008/uv-k10pro-firmware/blob/e5eb633bf15a3963167e44d5440c5f0f648ec91b/docs/channel-storage.md), [audio/BLE](https://github.com/guanzi008/uv-k10pro-firmware/blob/e5eb633bf15a3963167e44d5440c5f0f648ec91b/docs/bluetooth-audio-feasibility.md). This round reuses prior original-instruction evidence, not a new execution of the vendor binary.
