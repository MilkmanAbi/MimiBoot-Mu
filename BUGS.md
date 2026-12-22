# Bugs found, and what became of them

1 to 9 were found in a code study of 3.0.0 (commit 621e364) before the rewrite. They were
kept as they were until the new code reached parity with it (every step of the
port was checked against byte-identical binaries), then fixed, each with a
regression test. Bugs found since follow below.

"Reproduced" means a host-simulator test showed it; "from reading" means it was
found by reading the code only.

## Reproduced

1. **FIXED: MCUboot security counter taken from the unprotected TLV area** (high)
   `kernel/formats.c` `walk()` read `TLV_SEC_CNT` from both TLV areas, and the
   unprotected one won. The image hash and signature cover only the header,
   the image and the protected TLVs. A validly signed old image with an extra
   unprotected SEC_CNT booted below the rollback floor (also with signatures
   required). Once confirmed, it raised the protected floor store to the forged
   value, which can't be lowered. Same class as MCUboot's CVE-2024-32883.
   Now only the protected area's counter counts; `tests/test_profile.c`
   checks all three placements in every profile with MCUboot images.

2. **FIXED: Golden version floor not re-checked once the log knows the image**
   `golden_too_old()` (`kernel/policy.c`) runs only in `reconcile()` for images
   the log hasn't seen; `admit()` never checks golden against the protected
   golden floor. A log record (app-writable) that marked an older golden image
   NEW booted it. `admit()` now refuses a golden image below the protected
   floor on every boot (test: a forged log record in `tests/test_mimiboot.c`).

3. **FIXED: An SMP upload could erase the active, confirmed image**
   `proto/smp.c` `image_erase()` refused the active GOOD slot, but
   `image_upload()` with `"image": N` naming that slot erased it on the first
   chunk. Uploads now refuse it too, unless the board has a single slot (that
   layout replaces the image in place). Test: `smp_upload_to_a`.

4. **FIXED: Out-of-bounds read in SMP erase**
   `proto/smp.c` indexed `log->cur.slot[slot]` before `slot_ok_for_writes()`
   range-checked `slot` (UBSan: index 255 out of bounds with `"slot": 255` on a
   fresh log). The range check comes first now. Test: `smp_erase_255` on a fresh
   board; `tests/run.py` runs the host tests under ASan + UBSan on Linux.

5. **FIXED: CFG_SIGNED cost 4 Ed25519 verifications per config load**
   `state/config.c` `sly_config_load()` calls `newest()` twice, and each call
   verifies both copies' signatures. At the F103's measured 13.2 s per
   Ed25519 check, that is close to a minute per boot. Now the copies' CRCs
   are checked first and only the newer copy's signature (the older one's only
   if that fails), in one pass: one check per load (`tests/test_auth.c`).

## From reading

6. **FIXED: MCUboot RAM-load images could never boot** `kernel/policy.c` `stage_ram()`
   hashes the copied payload and compares it with the MCUboot digest, which
   covers header + image + protected TLVs. They never matched, and the image was
   marked "bad hash" (failed closed). Now the copy is hashed with the header and
   TLVs from flash around it, as the digest defines (`tests/test_profile.c`).

7. **FIXED: Console unlock challenge could repeat on chips without a hardware RNG**
   (`console/console.c` `make_nonce`, every chip but nRF) The nonce is built
   from the boot count, a session counter and milliseconds since reset. The
   boot count doesn't change while the board sits at the console, so a
   recorded unlock can be replayed after a reset at the same millisecond.
   docs/SECURITY.md says an attacker would first need to reset the boot log.
   Now, without a hardware RNG, a challenge first writes a log record and mixes
   in its sequence number, which only grows: no challenge comes back after a
   reset. If the record can't be written there is no challenge (`tests/test_auth.c`).

8. **FIXED (not run on hardware): nRF watchdog not fed during signature and hash checks**
   The nRF WDT survives a soft reset. The bootloader feeds it at start, in the
   break-in loop, in getc and during erases, but not during long checks. With
   a short app watchdog, `sly_client_reboot()` could turn into a watchdog reset
   that the crash-loop guard counts. The watchdog class has a `feed` now; the
   kernel calls it per 256 bytes hashed and before each signature check, on
   every Cortex-M part (STM32 and SAM D watchdogs can't be stopped either) and
   in stage 0. Host-tested (the simulator counts feeds); not run on an nRF.

9. **FIXED: An AVR build too big for its boot section failed at link time, not with the
   configurator's message** (`tools/mu/avr.py`). With SPM_API the measuring link
   already places `.mu_api` at FLASHEND-7, so a build that can't fit (the
   ATmega168's staged-update build: 2052 B for a 2048 B maximum) stops with
   "section .mu_api overlaps section .text" instead of "doesn't fit the largest
   boot section". The measuring link no longer pins the table; the build now says
   "2052 bytes don't fit the largest boot section (2048)". AVR images unchanged.

## A second study (21 December 2026)

Every kernel file, the client and the vendor code read again, after the port
reached parity. All fixed. Unless it says otherwise, each has a test that failed
before the fix (`tests/test_mimiboot.c`, from `test_reinstall()` on). None of
them ran on a board yet.

10. **FIXED: An image with an unaligned `handoff_addr` could brick a Cortex-M0**
    (high) The kernel checked the address's range, not its alignment. After a
    boot of such an image the mailbox check reads a word there before the
    menu, and an M0 faults on that: on every boot, so only a debugger helped.
    An address that isn't 8-byte aligned now counts as "none". And as a net for
    faults like it: one outside a slot check is reported (`SLY_FAULT_ELSEWHERE`),
    skips the mailbox and opens the menu.

11. **FIXED: An image once marked BAD never booted again, even reinstalled**
    The log knows images by their hash, so a fresh copy of an image that was
    damaged in flash (or whose trial failed on a bad day) stayed bad. An
    install by hand (console, mcumgr) now clears the mark. One by the app only
    clears a mark for damage: an update that never confirmed stays out, or an
    app that keeps fetching it would try it forever.

12. **FIXED: MCUboot's `image_ok` counted before the image was checked** (high)
    A trailer with `image_ok` made the image active and raised the rollback
    floor to the security counter it claims, and only then came the hash and
    signature. Junk in a slot could lock out every real image. The floor now
    waits until the checks have passed (`tests/test_profile.c`).

13. **FIXED: Confirming didn't check, and testing un-confirmed**
    `confirm` on the console and over SMP marked any image GOOD and raised the
    floor unseen. The console verifies hash and signature first now; SMP the
    hash, and leaves the floor to the next boot's checks (a signature check can
    take longer than mcumgr waits). SMP `image test`
    on the running, confirmed image put it back on trial, so a reset too many
    rolled it back; it changes nothing now, as in MCUboot.

14. **FIXED: "bad hash" for an image whose hash was fine**
    A vector table that makes no sense was recorded as a bad hash. It is
    "launch failed" now.

15. **FIXED: One failed flash read marked an image BAD for good**
    or wiped its record. A read error now only passes the slot over for this
    boot. (On-chip flash rarely fails to read; an external chip can.)

16. **FIXED: A NEW record with no tries left ran 255 trials**

17. **FIXED: An endless loop when the flash can't be written and the image won't start**
    Marking it bad didn't stick, so it was tried again forever. After more
    failures than there are slots, the menu opens.

18. **FIXED: An MCUboot image with both an ECDSA and an Ed25519 signature was refused**
    The parser kept the Ed25519 signature and the ECDSA flag. (From reading; no
    test: imgtool doesn't make such images.)

19. **FIXED: Updates could overwrite the only good image**
    When the active image went bad and the board fell back to the other slot,
    "active" stayed on the bad one, and updates go to the slot that isn't
    active. The slot that boots good now becomes the active one.

20. **FIXED: "golden recovery image" in the menu of boards without one**

21. **FIXED: `info` and `ramboot` printed past a name without a terminator**

22. **FIXED: An upload whose payload can't land right erased the slot first**
    and failed at the end. Its header is refused at the start now.

23. **FIXED (from reading): A hardware watchdog (STM32 option bytes) wasn't fed**
    The bootloader fed the IWDG only when it had started it itself.

24. **FIXED: STM32 flash caches** On F4, L4 and G4 the data cache has to be off
    while the flash is written (ST's errata), and an erase leaves old data in
    it. The driver did neither. L4 and G4 come out of reset with it on; on
    F2/F4/F7 it mattered to apps that update themselves. The driver has its
    first test: `tests/sim_stm32.c`, a model of the three controllers.

25. **FIXED: STM32G0B1, the upper half of the flash: wrong page erased** (high)
    Its second bank's pages are numbered from 256, not 0. (Found by comparing
    with Zephyr's driver.)

26. **FIXED: STM32: an old error flag failed the next write**
    `wait_idle()` cleared a flag left by an earlier user of the controller and
    still returned the error. An L4 can come out of reset with one set.

27. **FIXED (built, not run): RP2040/RP2350 flash writes were never read back**
    The ROM routines report nothing, and the driver said OK regardless. It
    looks now, as every other flash driver does.

28. **FIXED: A boot log that couldn't be read counted as an empty one** (high)
    One failed read, and the confirmed image was new again: back on trial, or
    the board went back to the older slot. Reads are now tried three times, and
    a log that still can't be read is an error: nothing is written over it, and
    only an image that needs no trial boots (golden), or the console opens.
    Found by `test_one_failure()`, which fails every single flash read, erase and
    program of a boot in turn; `test_one_failure_app()` does it to the client.

29. **FIXED: An older recovery image, though refused, cost the board the one it had** (high)
    `recv g force` promises that golden is only replaced by a newer version. That
    was checked at the next boot, after the good image had been erased and the
    older one written: refused then, and no recovery image left. It is refused
    before the erase now, there and for updates from a card, which had it too
    for a few hours (`test_golden_downgrade()`, `tests/test_card.py`).

30. **FIXED (model only): STM32 L4/G0/G4: a torn write in the boot log reset the board forever** (high)
    Those parts keep an ECC code per double-word. One that a power cut caught
    half written fails it, and reading it raises an NMI. The fault handler reset
    the chip; the next boot read the log again, before the menu, and faulted
    again. Now the bootloader reads the flash through the driver, which claims
    that NMI (clears ECCD) and returns the unit as zeros: never blank, so never
    written again, and never a valid record, like a torn unit on flash without
    ECC. NMIs at any other time still reset. Raised in a comment on the
    flash-failure write-up. `tests/sim_stm32.c` now models ECC errors (an NMI the
    driver doesn't claim fails the test); the core's own handling runs under the
    simulator's ECC mode (below). Not run on a chip.

    The same comment asked for power cuts that tear at every byte, not halfway,
    and for bits that land at random. The simulator does both now
    (`test_torn_*` in `tests/run.py`, `--torn` runs only those): every op of
    config saves, log commits and sector swaps, floor raises and compactions is
    cut at every byte (or every few), cleanly, with the unit in flight landing
    bit by bit (only 1 to 0), with those bits reading back differently on every
    read, and with ECC. Nothing else broke: the CRCs and the "torn record is
    skipped, its space stays used" rule held. Treating a torn record as free
    space, the obvious slip, only fails in the ECC mode (checked).

## Documentation (all fixed)

- docs/ZEPHYR-FREERTOS.md and the IMG_MCUBOOT help said SMP uploads aren't
  supported; they are (`proto/smp.c`, CONFIG_SMP).
- `include/sly/kernel.h` mentioned watch/graphics files that don't exist.
- tests/build.sh was stale; its kernel list now comes from the Kbuild files.
