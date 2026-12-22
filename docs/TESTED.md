# What's been tested, and what hasn't

Short version: **the current code (4.0.0) has not been on a real board yet.** The
real-board column is from 3.0.0 and older, before the big rewrite. Everything since
then ran in emulators and simulators only.

- **real board**: ran on hardware (3.0.0 on a Nucleo-F103RB, older builds on the RP boards)
- **emulator**: the actual binary ran in QEMU or simavr
- **simulated**: the code ran on a PC, against a fake board or a model of the chip
- **builds**: it compiles and fits, that's all

✅ yes, ❌ no, ➖ doesn't apply

## Boards

| | real board | emulator | simulated | builds |
|---|:-:|:-:|:-:|:-:|
| STM32F103 (Nucleo-F103RB) | ✅ 3.0.0 | ❌ | ✅ flash driver | ✅ |
| STM32F405, STM32F100 | ❌ | ✅ no flash writes | ✅ flash driver | ✅ |
| Other STM32 (F0 F2 F3 F4 F7 G0 G4 L4) | ❌ | ❌ | ✅ flash driver | ✅ |
| nRF51 (micro:bit) | ❌ | ✅ with flash writes | ➖ | ✅ |
| nRF52 (all) | ❌ | ❌ | ❌ | ✅ |
| SAM D21, D51 | ❌ | ❌ | ✅ flash driver | ✅ |
| RP2040 (Pico) | ✅ old build | ❌ | ❌ | ✅ |
| RP2350 (Waveshare LCD) | ✅ old build | ❌ | ❌ | ✅ |
| RP2350 (Pico 2, Arm and RISC-V) | ❌ | ❌ | ❌ | ✅ |
| ATmega328P (Uno, Nano) | ❌ | ✅ simavr + avrdude | ➖ | ✅ |
| Other AVRs | ❌ | ❌ | ➖ | ✅ |
| RISC-V (QEMU virt) | ➖ | ✅ with flash writes | ➖ | ✅ |

## Features

| | real board | emulator | simulated |
|---|:-:|:-:|:-:|
| Boot menu and command line | ✅ | ✅ | ✅ |
| Upload with mbtool | ✅ | ✅ | ✅ |
| A/B updates, trial boots, rollback | ✅ | ✅ | ✅ |
| Power cut at every flash write | ❌ | ❌ | ✅ |
| ... torn at every byte, bits landing at random, ECC errors | ❌ | ❌ | ✅ |
| Crash guard, rollback floor | ✅ | ❌ crash guard, ✅ floor | ✅ |
| Requests from the app (mbctl, client library) | ✅ | ✅ | ✅ |
| Signatures: Ed25519, P-256, LMS | ✅ | ✅ | ✅ |
| Encrypted images, key revocation | ❌ | ✅ | ✅ |
| Two-stage bootloader | ❌ | ✅ | ✅ |
| Zephyr / MCUboot images | ❌ | ✅ | ✅ |
| mcumgr (SMP) uploads | ❌ | ✅ Python client, not the mcumgr CLI | ✅ |
| Run slot (images copied to one place) | ❌ | ✅ | ✅ |
| Slots on an external SPI flash | ❌ | ❌ | ✅ |
| Updates from an SD card | ❌ | ❌ | ✅ |
| Boot config file, GRUB syntax | ❌ | ❌ | ✅ |
| Watchdog: STM32 | ✅ | ❌ | ➖ |
| Watchdog: nRF, SAM D | ❌ | ❌ | ❌ |
| Console over USB (SAM D) | ❌ | ❌ | ❌ |
| Bootloader write lock, debug lock (nRF) | ❌ | ❌ never seen to hold | ❌ |
| `mu flash` (programming a board) | ❌ | ❌ | ✅ dry run |

The simulated column means the logic is right, not that the pins, clocks and timing
are. If you try one of the ❌ on a real board, keep a debug probe on it.

The long version, with what was checked on each: [HARDWARE-STATUS.md](HARDWARE-STATUS.md).
