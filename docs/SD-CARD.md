# Updates from an SD card

Copy the new firmware to a card, plug it in, press reset. No cable, no tool on the
other side, and the file can be put there by anyone with a card reader.

```
./mu set CARD_UPDATE=y "CARD_PINS=PB13 PB15 PB14 PB12"
./mu build
mbtool pack app.elf -o update.mimg --target stm32f411re --name app --version 1.2.0
```

Put `update.mimg` in the card's top folder (`CARD_FILE` picks another name).

## The card

- **FAT32 or FAT16**, with or without a partition table: how cards up to 32 GB are
  sold. Bigger ones come as exFAT, which this can't read: format them as FAT32.
- SD, SDHC and SDXC cards, in SPI mode, on any four free GPIO pins: `CARD_PINS` is
  SCK (the card's CLK), MOSI (CMD, DI), MISO (DAT0, DO) and CS (DAT3), in that order.
  An external flash (`EXT_FLASH`) can share the first three.
- The Wio Terminal has a card slot, and `mu` knows its pins.
- Nothing is ever written to the card. It can stay in.

## What happens at power-up

The bootloader looks for a card. If there is one with the file on it:

1. **Is it for this board, and is it news?** It is installed if its version is higher
   than every installed A/B image's, or if there is none (a new board can get its first
   firmware this way). An image that is in a slot already is left alone, also when
   it was tried and rolled back: a bad update isn't tried again at every reset.
2. **Is it whole?** The entire file is hashed, and its signature checked, before
   anything is erased. A damaged file costs you nothing.
3. **Install and try it.** It goes to the slot that isn't in use, is checked again there,
   and boots like any other update, with trial boots and rollback if `AB_TRIAL` is on.
   **Turn that on**: it is off by default on these boards, and without it an image that
   starts but doesn't work stays.

A power cut in between leaves the old image as it was, and the next power-up starts
over. So does pulling out the card.

What it costs per boot (counted and from the card specification, not measured): some
10 ms without a card. With one, the card's own start-up, usually a few hundred ms and
up to a second, and finding the file. The top folder is read until the file turns up,
so an app that logs thousands of files there makes every boot seconds longer: log in a
folder. `CARD_AUTO=n` turns the check at power-up off; then it is only done when asked.

## By hand

- In the menu: `i`, install from card.
- On the command line: `card` lists the images in the top folder, and says what would
  happen with `update.mimg`. `card install` installs that one, `card install old.mimg`
  another, and `card install old.mimg a` in a slot of your choice. So one card can
  carry any number of versions, and firmware for several boards: each only takes its own.

Asked for by hand, the version doesn't matter: an older image or one that failed
before is installed, and gets its trial boots. The rollback floor (`ANTI_ROLLBACK`)
still holds. The recovery image needs `card install recovery.mimg g force`. A name with
spaces can't be typed there: use its short one, `MYFIRM~1.MIM`.

If nothing seems to happen at power-up, `card` tells you why ("not newer than what
is installed" is the usual reason: raise `--version`).

## Formats

What `mbtool pack` makes, signed, encrypted (`ENCRYPTED_IMAGES`) or neither, and
with `IMG_MCUBOOT` what `imgtool sign` makes. A raw `.bin` has no checksum, so it
is refused.

## Size

About 5 KB. On boards with 32 KB for the bootloader it needs `RECV=n` (no uploads over
the console). With `CONSOLE=n` a bootloader that takes updates from a card and
nothing else is about 19 KB.

## Security

Whoever reaches the card slot can install firmware. `REQUIRE_SIGNATURE` limits that
to images signed with your keys, and `ANTI_ROLLBACK` to ones that aren't too old.
`CONSOLE_AUTH` locks the menu and the command line, not the card at power-up.

## For the app

**A card stays in SPI mode until its power is cut.** An app that uses the card
through SPI doesn't notice. One that uses the 4-bit SD bus (SDIO / SDMMC) can't
talk to a card the bootloader has looked at, unless the board can switch the
card's power.

## What has been tested

The install logic and the FAT reader: on the simulated board, with cards made by
`mkfs.fat` and mtools (FAT16, FAT32, partitioned, fragmented, crowded, damaged),
the power cut at every write and the card failing at every read
(`tests/test_card.py`), and fuzzed with random cards. The card driver: against a
model of SD cards, down to the pins of each vendor's GPIO block
(`tests/sim_sdcard.c`), also with an SPI flash on the same wires
(`tests/sim_shared.c`), and installing with the slots on a second chip. It builds for every chip family. **It has not run on a
real board with a real card yet.**
