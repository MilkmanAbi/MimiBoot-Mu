# Images on an external flash chip

A small MCU has room for the bootloader and one image, not for an image, its
update and a recovery copy. With `EXT_FLASH` the slots go to an SPI NOR chip
next to it, and the MCU's own flash is left to the bootloader and the image that
runs.

```
own flash        bootloader | boot log | config | run
SPI flash        a | b | g ...
```

## How it works

The CPU can't run code from an SPI flash, so images are copied: the bootloader
picks a slot as it always does (trials, rollback, golden, menu, config entries),
and if the **run slot** doesn't already hold that image, copies it there. Then
it checks the copy and starts it.

- **Only when the image changes.** On every other boot the running copy is
  checked, as an image in a normal slot would be, and nothing but headers is
  read from the external chip.
- **Power cuts are harmless.** The copy's header is written last. A copy that
  was cut short has no header or the wrong hash, and is made again. The slot it
  comes from isn't touched, and no trial attempt is spent on copying.
- **The external chip can fail.** If it doesn't answer, the image in the run
  slot still boots, provided the boot log knows it as good (or still on trial).
- **What runs is what was checked.** The hash (and signature) is checked on the
  copy, after copying, with the header that was read before. Changing the chip's
  contents in between gets nowhere.

Every image is linked for the run slot, whatever slot it goes to, so one file
fits them all. `RUN_SLOT` without `EXT_FLASH` gives you that on the MCU's own
flash, for one more slot's worth of space.

## Setting it up

```
./mu set RUN_SLOT=y EXT_FLASH=y EXT_FLASH_SIZE=8M "EXT_FLASH_PINS=PB13 PB15 PB14 PB12"
./mu layout
```

- **Size** is in bytes: a W25Q64 is 64 Mbit, so `8M`. Up to 16 MB.
- **Pins** are SCK, MOSI (DI, IO0), MISO (DO, IO1) and CS, in that order. Any
  free GPIO will do. Further pins are held high while the chip is in use: WP# and
  HOLD#, where they go to the MCU. On a bare module, tie those two to 3.3 V.
- The XIAO nRF52840 and the nRF52840 DK have a chip on the board, and `mu` knows
  its size and pins: `./mu set RUN_SLOT=y EXT_FLASH=y` is all.

Any chip with the usual command set works (W25Q, MX25, GD25, P25Q ...): JEDEC id,
4 KB and 64 KB erases, 256-byte pages. The bootloader speaks plain one-bit SPI on
GPIO pins, without the MCU's SPI controller. That is slow, about 25 CPU cycles a
bit: some 40 KB/s on an MCU at 8 MHz, 300 KB/s at 64 MHz (counted from the
instructions, not measured). It matters when an image is installed or copied.
Installing reads everything back twice, so for a 100 KB image at 8 MHz expect
about 10 s on top of the upload, and copying it to the run slot 3 s or so.

An app that updates itself links the client library as usual (`client.txt` in the
build output lists the files). It brings the same driver along and drives the
same pins, so don't use the chip through another driver at the same moment.

## Limits

- Slyvixen images only (`mbtool pack`), not Zephyr / MCUboot or raw ones. Not
  together with `TWO_STAGE`.
- Anyone with a probe can read the external chip, and images are stored
  decrypted, so encrypted updates protect only the way to the board.
- Anyone with a probe can also write it. Turn on `REQUIRE_SIGNATURE` if that
  matters: a changed image is then refused.
- A debug probe can't write slots on the external chip. Install images through
  the bootloader (`mbtool install`), or from the app.

## What has been tested

The copying, with a power cut at every flash write and every single flash access
failing in turn: in the host simulator. Copying and starting images: in QEMU, on
an nRF51 with all slots in its own flash. The SPI flash driver: against a model
of such a chip, down to the pins of each vendor's GPIO block. It builds for every
chip family. **It has not run on a real board with a real flash chip yet.**

Open: whether mcumgr clients wait long enough on a slow MCU. The first packet of
an upload erases the slot and checks that it is blank, seconds for a big image at
8 MHz, and `image erase` does the whole slot, which can be minutes. `mbtool` waits
up to 3 minutes for that; for mcumgr, raise its timeout (`-t`).
