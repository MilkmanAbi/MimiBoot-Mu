# MimiBoot-Mu

> This project was made using code I was donated from scrapped projects and friends - not a one off entirely vibecoded project either, I actively use this for my own projects and school assignments. I just have a really specific and weird set of requirements that prompted making this. I am gonna be maintaining this project since like yk... I use it? Ye. Idk.

A bootloader for microcontrollers that you configure like the Linux kernel. Pick a
board, switch features on or off, build. What you don't pick isn't in the binary.

<p align="center">
  <img src="docs/assets/mu-home.png" alt="mu menuconfig: the home screen for a Nucleo-F411RE" width="860">
</p>

It runs on STM32, Nordic nRF51 and nRF52, SAM D21 and D51, RP2040 and RP2350, classic
AVRs like the Uno, and RISC-V in QEMU. It can do A/B updates with rollback, signed and
encrypted images, a boot menu, uploads over serial, updates from an SD card, and keep
its images on an external flash chip. The smallest builds are 1 to 2 KB.

It's a research project, not a product, and most of it **hasn't run on real hardware
yet**. [What's been tested, and what hasn't](docs/TESTED.md).

<details>
<summary><b>More screenshots</b></summary>
<br>

<p align="center">
  <img src="docs/assets/mu-boards.png" alt="Picking a board" width="860"><br>
  <sub>Picking a board.</sub>
</p>

<p align="center">
  <img src="docs/assets/mu-slots.png" alt="The slots and updates menu" width="860"><br>
  <sub>Options say what they do, what they need and roughly what they cost in flash.</sub>
</p>

<p align="center">
  <img src="docs/assets/mu-classic.png" alt="The classic Kconfig menu" width="860"><br>
  <sub>It's real Kconfig underneath: <code>mu menuconfig --classic</code> is the menu you know from the kernel.</sub>
</p>

<p align="center">
  <img src="docs/assets/mu-bootloader.png" alt="The bootloader's menu and command line" width="860"><br>
  <sub>The bootloader itself: its menu and command line, on an nRF51 in QEMU.</sub>
</p>

</details>

## Getting started

Linux or WSL, with Python 3 and a compiler for your chip.

```
./mu menuconfig                 # pick a board, change what you like, save
./mu build
./mu flash                      # or flash the .hex / .uf2 yourself
```

Or without the menu:

```
./mu defconfig nucleo-f411re hobby
./mu set CARD_UPDATE=y "CARD_PINS=PB3 PB5 PB4 PB6"
./mu build
```

`make` and CMake work too. All of it is in [docs/mu.md](docs/mu.md).

The boards' sizes were worked out with Arm GNU Toolchain 15.2 and avr-gcc 7.3
(Arduino's). Other versions work, but a few of the tighter boards may not fit. RISC-V
needs riscv64-unknown-elf-gcc with picolibc, the RP boards the Pico SDK 2.2.0.

## Docs

Also as a website: https://milkmanabi.github.io/MimiBoot-Mu/

| | |
|---|---|
| [TESTED.md](docs/TESTED.md) | what's been tested and what hasn't |
| [mu.md](docs/mu.md) | the build tool |
| [OPTIONS.md](docs/OPTIONS.md) | every option |
| [SD-CARD.md](docs/SD-CARD.md) | updates from an SD card |
| [EXTERNAL-FLASH.md](docs/EXTERNAL-FLASH.md) | images on an external flash chip |
| [OS-INTEGRATION.md](docs/OS-INTEGRATION.md) | what an app or OS can ask the bootloader for |
| [ZEPHYR-FREERTOS.md](docs/ZEPHYR-FREERTOS.md) | Zephyr and FreeRTOS |
| [SECURITY.md](docs/SECURITY.md) | signatures, rollback, locking, and the limits |
| [BUGS.md](BUGS.md) | bugs found so far and how they were fixed |

## The tree

```
kernel/         the boot decision: policy, image checks, formats, stage 0, mailbox, control
kernel/micro/   the micro kernel (megaAVR today): decide, check, start
state/          what persists: boot log, config file, GRUB syntax, protected store
console/        boot menu and shell
fs/             FAT, read-only: files on a card
proto/          wire protocols: uploads, SMP (mcumgr), STK500v1
crypto/         SHA-2, Ed25519, ECDSA P-256, LMS, AES/X25519
arch/           arm/cortex-m, avr, riscv: entry, starting images, faults, memory model
drivers/        flash/  block/  spi/  serial/  timer/  gpio/  usb/ - one file per hardware block
soc/            chip families that need more than drivers (STM32, nRF, SAM D, RP2040/RP2350)
boards/         board modules: data (board.toml), or code too (qemu/riscv-virt)
include/sly/        the kernel's own interfaces (platform.h: the device classes)
include/slyvixen/   formats shared with apps and host tools (image, log, handoff, record)
client/         the library apps link to talk to the bootloader
tools/          mbtool (pack, sign, upload), MuConfigurator (build)
tests/          host simulator, fuzzers, QEMU (STM32, nRF51, RISC-V), simavr
```

## How the pieces meet

The kernel never touches hardware. It talks to a **platform**, a set of
device classes defined in [include/sly/platform.h](include/sly/platform.h):

| class | what it is | examples |
|---|---|---|
| `trust` | keys and the signature policy (build-time constants) | |
| `flash` | an erasable, programmable store; operations take the device, so one driver serves several chips, and a map joins several into one | STM32 flash, nRF NVMC, SAM D NVMCTRL, CFI parallel NOR, SPI NOR |
| `card` | a block device with updates on it (optional) | SD card over SPI |
| `console` | a byte stream for the menu, shell and uploads | STM32 USART, 16550, SAM D USB CDC |
| `wdt` | the watchdog | IWDG, nRF WDT |
| `sys` | time, resets, power, randomness, the menu key | |
| `boot` | the architecture's side: can this start, launch it, RAM images | arch/arm, arch/riscv |

Drivers export these; a board composes them. A board without a console or a
watchdog points at `sly_console_none` / `sly_watchdog_none`.
[boards/qemu/riscv-virt/board.c](boards/qemu/riscv-virt/board.c) is the
shortest complete example: a CFI flash driver for the slots, a 16550 console,
the CLINT clock, and RISC-V's launch code.

The micro kernel uses the same layout with smaller contracts
([include/sly/micro.h](include/sly/micro.h)): `arch/avr/head.S` and
`arch/avr/boot.c`, a flash, a UART, a timer and an LED driver, `proto/stk500.c`
and `kernel/micro/micro.c`, built together with link-time optimisation so the
split costs no bytes.

## Tests

```
python3 tests/all.py --quick     # about a minute, no cross compilers needed
python3 tests/all.py             # everything: every board built, QEMU, simavr, CMake
python3 tests/all.py --fuzz 60   # fuzz the parsers too, 60 s each
```

## 4.0

4.0 is a complete re-engineering: the 32-bit core and the tiny AVR core now share one
tree, built like a kernel and configured with real Kconfig. Images, logs and tools from
3.x still work. It was developed under the name Slyvixen, so you'll see `sly_` all over
the code. The README of 3.0.0 is [here](docs/MimiBoot-Mu.md).

## License

MIT. Third-party code in `third_party/` keeps its own licence
(micro-ecc BSD-2-Clause, TinyUSB MIT, CMSIS and Microchip headers Apache-2.0);
the AES in `crypto/enc.c` is adapted from BearSSL (MIT).
