#!/usr/bin/env python3
"""Build and run the flash-driver model tests on the host (no hardware, no emulator):
drivers/flash/samd-nvmctrl.c against tests/sim_samd.c (SAM D21, D51) and
drivers/flash/stm32-flash.c against tests/sim_stm32.c (the three controllers, each
erase geometry, caches on as an app or the reset state leaves them), and
drivers/flash/spi-nor.c over drivers/spi/gpio-spi.c against tests/sim_spinor.c (a
chip on the pins of each vendor's GPIO block), and drivers/block/sd-spi.c the same
way against tests/sim_sdcard.c.
Needs a host C compiler (gcc / clang; HOST_CC overrides)."""
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SAMD = ["tests/sim_samd.c", "drivers/flash/samd-nvmctrl.c", "-DSLY_FLASH_BASE=0u", "-DSLY_FLASH_SIZE=0x10000u"]


def stm32(driver, regs, size, sectors, *more, acr=0):
    start, groups = 0, []
    for count, unit in sectors:
        groups.append(f"{{{start}u, {unit * 1024}u, {count}u}}")
        start += count * unit * 1024
    assert start == size * 1024
    return ["tests/sim_stm32.c", "drivers/flash/stm32-flash.c", "-DSLY_FLASH_BASE=0x08000000u", f"-DSLY_FLASH_SIZE={size * 1024}u",
            f"-DSLY_STM32_FLASH_{driver}=1", f"-DSLY_STM32_FLASH_REGS={regs}u", f"-DSLY_SECTOR_GROUPS={{{', '.join(groups)}}}",
            f"-DSIM_ACR={acr}u", *more]


def spi(vendor, *more):
    """the SPI NOR driver on this vendor's GPIO: SCK on port 1 pin 3, MOSI 1.5, MISO 0.4, CS 0.15; 0.6 and 1.7 held high"""
    pins = {"SCK": (1, 3), "MOSI": (1, 5), "MISO": (0, 4), "CS": (0, 15)}
    return ["tests/sim_spinor.c", "drivers/flash/spi-nor.c", "drivers/spi/gpio-spi.c", f"-DSLY_VENDOR_{vendor}=1", *more,
            *[f"-DSLY_EXT_{n}_{k}={v[i]}" for n, v in pins.items() for i, k in enumerate(("PORT", "PIN"))],
            "-DSLY_EXT_HIGH={{0,6},{1,7}}", "-DSLY_SPI_NOR_POLLS=2000u", "-DCONFIG_EXT_FLASH=1", "-DCONFIG_RUN_SLOT=1"]


def sd(vendor, *more):
    """the SD card driver on this vendor's GPIO"""
    pins = {"SCK": (1, 3), "MOSI": (1, 5), "MISO": (0, 4), "CS": (0, 15)}
    return ["tests/sim_sdcard.c", "drivers/block/sd-spi.c", "drivers/spi/gpio-spi.c", f"-DSLY_VENDOR_{vendor}=1", *more,
            *[f"-DSLY_CARD_{n}_{k}={v[i]}" for n, v in pins.items() for i, k in enumerate(("PORT", "PIN"))],
            "-DCONFIG_CARD_UPDATE=1", "-DSLY_CLOCK_HZ=8000000u"]


def shared(vendor, *more):
    """an SPI flash and an SD card on the same wires: chip selects 0.15 and 0.9"""
    pins = {"SCK": (1, 3), "MOSI": (1, 5), "MISO": (0, 4)}
    return ["tests/sim_shared.c", "drivers/flash/spi-nor.c", "drivers/block/sd-spi.c", "drivers/spi/gpio-spi.c", f"-DSLY_VENDOR_{vendor}=1", *more,
            *[f"-DSLY_{d}_{n}_{k}={v[i]}" for d, cs in (("EXT", (0, 15)), ("CARD", (0, 9))) for n, v in {**pins, "CS": cs}.items()
              for i, k in enumerate(("PORT", "PIN"))],
            "-DCONFIG_CARD_UPDATE=1", "-DCONFIG_EXT_FLASH=1", "-DCONFIG_RUN_SLOT=1", "-DSLY_CLOCK_HZ=8000000u", "-DSLY_SPI_NOR_POLLS=2000u"]


def stm32_gpio(kind, base, stride, rcc_off, bit0):
    return [f"-DSLY_GPIO_KIND={kind}", f"-DSLY_GPIO_BASE={base}u", f"-DSLY_GPIO_STRIDE={stride}u", "-DSLY_RCC_BASE=0x40021000u",
            f"-DSLY_GPIO_RCC_OFF={rcc_off}", f"-DSLY_GPIO_RCC_BIT0={bit0}"]


def bank(pages=0, bit=0, first=0, mask="0xFF"):
    return [f"-DSLY_STM32_BANK_PAGES={pages}", f"-DSLY_STM32_BKER_BIT={bit}", f"-DSIM_BANK2_PAGE={first}",
            f"-DSIM_PNB_MASK={mask}", *([f"-DSLY_STM32_BANK2_PAGE={first}"] if first else [])]


L4 = "0x40022000"
CASES = {
    "samd21": [*SAMD, "-DSLY_SAMD_SERIES=21", "-DSLY_SAMD_ERASE=256u"],
    "samd51": [*SAMD, "-DSLY_SAMD_SERIES=51", "-DSLY_SAMD_ERASE=8192u"],
    "stm32f103": stm32("F0F1", L4, 128, [(128, 1)]),
    "stm32f303": stm32("F0F1", L4, 512, [(256, 2)]),
    "stm32f405": stm32("F2F4", "0x40023C00", 1024, [(4, 16), (1, 64), (7, 128)], "-DSIM_DCACHE", acr="0x705"),
    "stm32f746": stm32("F2F4", "0x40023C00", 1024, [(4, 32), (1, 128), (3, 256)], "-DSIM_L1", acr="0x307"),
    "stm32l432": stm32("L4G0G4", L4, 256, [(128, 2)], *bank(), "-DSIM_DCACHE", acr="0x600"),
    "stm32l476": stm32("L4G0G4", L4, 1024, [(512, 2)], *bank(256, 11), "-DSIM_DCACHE", acr="0x704"),
    "stm32g474": stm32("L4G0G4", L4, 512, [(256, 2)], *bank(128, 11, mask="0x7F"), "-DSIM_DCACHE", acr="0x40600"),
    "stm32g071": stm32("L4G0G4", L4, 128, [(64, 2)], *bank(mask="0x3FF"), acr="0x200"),
    "spi-nor-nrf": spi("NRF"),
    "spi-nor-samd21": spi("SAMD", "-DSLY_SAMD_SERIES=21"),
    "spi-nor-samd51": spi("SAMD", "-DSLY_SAMD_SERIES=51"),
    "spi-nor-stm32f1": spi("STM32", *stm32_gpio(0, "0x40010800", "0x400", "0x18", 2)),
    "spi-nor-stm32f4": spi("STM32", *stm32_gpio(1, "0x40020000", "0x400", "0x30", 0)),
    "sd-card-nrf": sd("NRF"),
    "sd-card-samd51": sd("SAMD", "-DSLY_SAMD_SERIES=51"),
    "sd-card-stm32f1": sd("STM32", *stm32_gpio(0, "0x40010800", "0x400", "0x18", 2)),
    "sd-card-stm32f4": sd("STM32", *stm32_gpio(1, "0x40020000", "0x400", "0x30", 0)),
    "shared-nrf": shared("NRF"),
    "shared-samd21": shared("SAMD", "-DSLY_SAMD_SERIES=21"),
    "shared-stm32f1": shared("STM32", *stm32_gpio(0, "0x40010800", "0x400", "0x18", 2)),
    "shared-stm32f4": shared("STM32", *stm32_gpio(1, "0x40020000", "0x400", "0x30", 0)),
    "stm32g0b1": stm32("L4G0G4", L4, 512, [(256, 2)], *bank(128, 13, 256, "0x3FF"), acr="0x200"),
}


def main():
    cc = os.environ.get("HOST_CC") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        raise SystemExit("no host C compiler (set HOST_CC)")
    only = sys.argv[1:]                         # part of a name: just the cases that have it

    def case(td, name, defs):
        exe = Path(td) / (name + (".exe" if os.name == "nt" else ""))
        cmd = [cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-DSLY_HOST_SIM",
               f'-DSIM_NAME="{name}"', *defs, "-I.", "-Iinclude", "-o", str(exe)]
        r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            return False, f"[{name}] build failed:\n{r.stdout}{r.stderr}"
        r = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
        return r.returncode == 0, r.stdout.strip() + ("\n" + r.stderr.strip() if r.stderr.strip() else "")

    bad = 0
    with tempfile.TemporaryDirectory() as td, ThreadPoolExecutor(max(1, min(4, (os.cpu_count() or 2) // 3))) as pool:
        jobs = [pool.submit(case, td, n, d) for n, d in CASES.items() if not only or any(o in n for o in only)]
        for j in jobs:
            ok, said = j.result()
            print(said, flush=True)
            bad += not ok
    print("flash models:", "PASS" if not bad else "FAIL")
    return bad


if __name__ == "__main__":
    sys.exit(main())
