#!/usr/bin/env python3
"""Build and run the flash-driver model tests on the host (no hardware, no emulator):
drivers/flash/samd-nvmctrl.c against tests/sim_samd.c (SAM D21, D51) and
drivers/flash/stm32-flash.c against tests/sim_stm32.c (the three controllers, each
erase geometry, caches on as an app or the reset state leaves them).
Needs a host C compiler (gcc / clang; HOST_CC overrides)."""
import os
import shutil
import subprocess
import sys
import tempfile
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
    "stm32g0b1": stm32("L4G0G4", L4, 512, [(256, 2)], *bank(128, 13, 256, "0x3FF"), acr="0x200"),
}


def main():
    cc = os.environ.get("HOST_CC") or shutil.which("gcc") or shutil.which("clang")
    if not cc:
        raise SystemExit("no host C compiler (set HOST_CC)")
    bad = 0
    with tempfile.TemporaryDirectory() as td:
        for name, defs in CASES.items():
            exe = Path(td) / (name + (".exe" if os.name == "nt" else ""))
            cmd = [cc, "-std=c11", "-O1", "-Wall", "-Wextra", "-Werror", "-DSLY_HOST_SIM",
                   f'-DSIM_NAME="{name}"', *defs, "-I.", "-Iinclude", "-o", str(exe)]
            r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True)
            if r.returncode:
                print(f"[{name}] build failed:\n{r.stdout}{r.stderr}")
                bad += 1
                continue
            r = subprocess.run([str(exe)], capture_output=True, text=True)
            print(r.stdout.strip() + ("\n" + r.stderr.strip() if r.stderr.strip() else ""))
            bad += r.returncode != 0
    print("flash models:", "PASS" if not bad else "FAIL")
    return bad


if __name__ == "__main__":
    sys.exit(main())
