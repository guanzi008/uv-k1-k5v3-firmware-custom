# K10 Pro download-mode contract (mandatory for every port)

This contract is intentionally kept in the repository, not just in conversation history.

Sources: [resident BL 8.01.10](https://github.com/guanzi008/uv-k10pro-firmware/blob/ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f/docs/v7-research/bootloader-8.01.10.md), [PB7 reset](https://github.com/guanzi008/uv-k10pro-firmware/blob/ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f/docs/boot-power-switch.md), [SWD backup tool](https://github.com/guanzi008/uv-k10pro-firmware/tree/ebbd2104f4e347df5bd752d9cb5d182ba4d87d2f/tools/py32f071-reader). Research commits c85d0e3 and ebbd2104. These facts come from a readback of a Chinese-version radio, not a universal bootloader contract for all units.

1. Preserve resident BL 0x08000000–0x08001FFF and its unit-specific 104 bytes at 0x08001F00. This internal data is not the external NOR data at 0x1FF000. Never copy another device's identity page, fabricate it, or use a legacy multiboot allocator.
2. Application vectors start at 0x08002000. Verify the 16 KiB SRAM range, reset Thumb bit, VTOR, initial MSP, 48 vector entries and reserved IRQs. The resident F4HWN linker reserves the final 256 B of application flash (end exclusive 0x0801FF00, maximum 122624 B). P1 uses its earlier conservative limit. The stock BL erases the physical application region through 0x0801FFFF on block zero. Round the programmed extent up to 256 B when checking it against the linker limit.
3. PB7 is the power switch sense (high ON), configured input with pulldown independent of keypad/USB/display. Sample on SysTick: see ON first, seven consecutive low samples latch OFF, short pulses clear, ON returning after latch does not cancel. At the foreground boundary after current storage operation, stop active PA first if transmitting, stop owned audio capture if active, then request SYSRESETREQ. Never reset directly from IRQ, never replace with a jump to the application, and never wait for physical loss of supply. BL owns wake and PTT/matrix conditions: PB12–15 and PA8 high, PC13 sampled low twice for upgrade. A blank application does not automatically force upgrade.
4. The supplied Chinese BL 8.01.10 checks the first four version characters in its normal connection command. The resident F4HWN test package uses `8.01.F4HWN`, with the compatible device family and a distinct project identifier. CPS 0.56 file parsing and the supplied BL's complete upgrade, readback and application handoff are checked separately. Follow `ports/k10pro/package_cps.py` for this sample. English BL needs its own evidence. Native diagnostic packaging requires `EXPERIMENTAL_CONTAINER=1`. CI performs offline verification only.
5. No writes to the resident BL, identity, options, calibration or arbitrary NOR from new audio features. Keep same-device complete 128 KiB main Flash and external NOR backups separately; readback and physical cold boot/re-entry to download mode must be confirmed on the actual board before release.
6. Require linked power-off replay in normal and transmitting states, and active audio capture exit/cleanup on power-off. No new blocking overlay loop may bypass foreground power service. CI uploads verification JSON and explicitly labeled application-only development raw/ELF artifacts, not validated firmware release containers.

Use the resident ELF and raw application from the same build to run the BL and boundary checks during development. This command saves the report and keeps the simulated CPS container in memory.

```sh
python -B ports/k10pro/package_cps.py "$k10_build/f4hwn.k10pro.elf" \
  "$k10_build/f4hwn.k10pro.bin" --verify-only --boundary --report "$k10_build/bl-replay.json"
```

The boundary replay uses 479 pages on both transports and rejects an image one byte over the resident limit before sending it. The report distinguishes execution in the model from physical device programming.
