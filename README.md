# Slyvixen

A bootloader built like a kernel: one source tree, compiled down for each
board, with the architecture code, the drivers and the boards kept apart so
a new chip is mostly a new driver or board file.

Slyvixen grows out of MimiBoot-Mu. Its 32-bit core (Komorebi) and its 1–2 KB
AVR core (Lite) now live in one tree: the 32-bit kernel, and a micro kernel
for boot regions of a few KB, sharing the drivers, the build and the formats.
Everything MimiBoot-Mu does still works the same way, with the same image,
log and handoff formats, so its tools and images keep working. That is why a
few strings in the code still say MimiBoot: they are part of what gets signed
or sent. What it does is described in
[docs/MimiBoot-Mu.md](docs/MimiBoot-Mu.md), MimiBoot-Mu's own README.

This is a research project, not a product.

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

## Status

| target | state |
|---|---|
| STM32, nRF51/52, SAM D21/D51 (Cortex-M) | from MimiBoot-Mu: every board builds; STM32F405, STM32F100 and nRF51 run in QEMU (86 checks); one Nucleo-F103RB ran MimiBoot-Mu 3.0.0 on hardware |
| RP2040, RP2350 | build with Pico SDK 2.2.0 (2.3 moved the SDK linker scripts the build edits) |
| megaAVR (micro kernel) | every board builds at the same size as MimiBoot-Mu Lite (Uno 1604 B); runs in simavr with real avrdude uploads |
| RISC-V (QEMU virt) | boots in place from flash bank 0 with its slots on bank 1, boot log and uploads through the CFI driver, trial rollback, all in QEMU; built by `mu` from the board's own recipe |

Slots can live on an external SPI flash, so a small chip gets A/B updates and a
recovery image: [docs/EXTERNAL-FLASH.md](docs/EXTERNAL-FLASH.md). Updates can come
from a file on an SD card: [docs/SD-CARD.md](docs/SD-CARD.md).

[BUGS.md](BUGS.md) lists every bug found so far, in MimiBoot-Mu's code and since,
with what it did and the test that keeps it fixed.

## Configuring and building

The configuration is Kconfig: options sit in Kconfig files next to the code
they switch, boards are directories under `boards/`, chips are described
under `soc/`. `mu` (MuConfigurator) edits a `.config` and builds it, from a
menu, the command line, `make`, or CMake. See [docs/mu.md](docs/mu.md).

```
./mu defconfig nucleo-f411re hobby     # or: make nucleo-f411re_defconfig
./mu menuconfig                         # or: make menuconfig
./mu build                              # or: make
./mu space                              # where the flash went
```

Linux or WSL. The images that MimiBoot-Mu sized its regions for come from Arm
GNU Toolchain 15.2.rel1 and avr-gcc 7.3 (Arduino's); newer distribution
compilers make some boards too big for their regions. The RISC-V board needs
riscv64-unknown-elf-gcc with picolibc.

```
python3 tests/all.py --quick     # a minute or two: the kernel on a simulated board (power cuts, crypto,
                                 # flash drivers, features switched off), the tools
python3 tests/all.py             # and everything else: every board built, QEMU, simavr, CMake, stack depth
python3 tests/all.py --list      # the suites; name some to run just those
python3 tests/all.py --fuzz 60   # fuzz the input parsers too, 60 s each
```

## License

MIT, as MimiBoot-Mu. Third-party code in `third_party/` keeps its own licence
(micro-ecc BSD-2-Clause, TinyUSB MIT, CMSIS and Microchip headers Apache-2.0);
the AES in `crypto/enc.c` is adapted from BearSSL (MIT).
