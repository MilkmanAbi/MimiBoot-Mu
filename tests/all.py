#!/usr/bin/env python3
"""Every test suite, with one summary.

    python3 tests/all.py                    everything whose tools are installed
    python3 tests/all.py host mu qemu       only these
    python3 tests/all.py --quick            the ones that take seconds, no cross compilers
    python3 tests/all.py --fuzz 60          the fuzzers too, 60 s per target
    python3 tests/all.py -j 1               one suite at a time
    python3 tests/all.py --strict           a suite whose tools are missing fails the run
    python3 tests/all.py --list

Up to six suites run side by side (-j; more need more memory than a laptop has
to spare). Each one's whole output goes to build/test-logs/<suite>.log; a failure
prints the end of it. Linux or WSL.
"""
from __future__ import annotations

import argparse
import os
import shutil
import subprocess
import sys
import time
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PY = sys.executable
HOST_CC = ("clang", "gcc")
ARM, AVR, RV = "arm-none-eabi-gcc", "avr-gcc", "riscv64-unknown-elf-gcc"

# name: (what it checks, command, tools it needs (a tuple: any of them), quick?)
SUITES = {
    "host": ("the kernel on a simulated board: flash, power cuts, crypto; again under ASan + UBSan",
             ["tests/run.py"], [HOST_CC], True),
    "profiles": ("the kernel with features switched off", ["tests/test_profiles.py"], [HOST_CC], True),
    "simflash": ("the flash drivers against models of their hardware", ["tests/test_sim_flash.py"], [HOST_CC], True),
    "tools": ("mbtool: packing, signing, encryption, UF2", ["tests/test_tools.py"], [], True),
    "config": ("the configuration model and the TUI's logic", ["tests/test_muconfigurator.py"], [], True),
    "tui": ("the menu in a real terminal", ["tests/tui_smoke.py"], [], True),
    "mu": ("the Kconfig and Kbuild trees, every mu command", ["tests/test_mu.py"], [ARM, AVR], False),
    "boards": ("every board builds and fits", ["tests/test_muconfigurator.py", "--build-all"], [ARM, AVR, RV], False),
    "variants": ("the boards with two stages, SMP, LMS (half of them)",
                 ["tests/test_muconfigurator.py", "--build-variants", "--part", "1/2"], [ARM], False),
    "variant2": ("... and the other half", ["tests/test_muconfigurator.py", "--build-variants", "--part", "2/2"], [ARM], False),
    "card": ("updates from an SD card, on real FAT file systems", ["tests/test_card.py"], [HOST_CC], True),
    "ext": ("every chip family with an SPI flash, with an SD card, with both", ["tests/test_muconfigurator.py", "--build-ext"], [ARM], False),
    "pico": ("every Raspberry Pi board, with the Pico SDK", ["tests/test_pico.py"], [ARM, "cmake", "ninja"], False),
    "riscv": ("the RISC-V board in QEMU", ["tests/qemu/test_riscv.py"], [RV, "qemu-system-riscv32"], False),
    "stack": ("how deep the stack gets, against its budget", ["tests/qemu/test_stack.py"], [ARM, "qemu-system-arm"], False),
    "avr": ("the micro kernel in simavr, uploads with avrdude", ["tests/avr/test_avr.py"], [AVR, "avrdude"], False),
    "cmake": ("the CMake module, its result booted in QEMU", ["tests/test_cmake.py"],
              [ARM, "cmake", "ninja", "make", "qemu-system-arm"], False),
    "qemu-stm": ("STM32 boards in QEMU", ["tests/qemu/test_qemu.py", "netduinoplus2", "stm32vldiscovery"],
                 [ARM, "qemu-system-arm"], False),
    "qemu-nrf": ("the nRF51 in QEMU: images, console, floors, unlock", ["tests/qemu/test_qemu.py", "nrf-basics", "run-slot"],
                 [ARM, "qemu-system-arm"], False),
    "qemu-2st": ("... two stages", ["tests/qemu/test_qemu.py", "two-stage"], [ARM, "qemu-system-arm"], False),
    "qemu-key": ("... revoked keys, encryption", ["tests/qemu/test_qemu.py", "revoke", "enc"], [ARM, "qemu-system-arm"], False),
    "qemu-smp": ("... mcumgr, LMS, the boot record", ["tests/qemu/test_qemu.py", "smp", "lms", "record"],
                 [ARM, "qemu-system-arm"], False),
}


def missing(tools) -> list[str]:
    out = []
    for t in tools:
        names = t if isinstance(t, tuple) else (t,)
        if not any(shutil.which(n) for n in names):
            out.append(" or ".join(names))
    return out


def main() -> int:
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("suites", nargs="*", metavar="SUITE")
    p.add_argument("--quick", action="store_true")
    p.add_argument("--fuzz", type=int, metavar="SECONDS", help="also fuzz, this long per target (needs clang)")
    p.add_argument("-j", type=int, default=max(1, min(6, (os.cpu_count() or 2) // 2)), metavar="N",
                   help="suites at a time (default: half the CPUs, at most 6)")
    p.add_argument("--strict", action="store_true", help="missing tools are a failure, not a skip")
    p.add_argument("--list", action="store_true")
    a = p.parse_args()
    if a.list:
        for name, (what, _, tools, quick) in SUITES.items():
            miss = missing(tools)
            print(f"  {name:9} {what}" + ("  [quick]" if quick else "") + (f"  (missing: {', '.join(miss)})" if miss else ""))
        return 0
    unknown = [s for s in a.suites if s not in SUITES]
    if unknown:
        p.error(f"no suite {', '.join(unknown)} (there are: {', '.join(SUITES)})")
    # the long ones first, so nobody waits for one that started last
    slow = ["qemu-2st", "variants", "variant2", "qemu-stm", "qemu-key", "pico", "qemu-smp", "qemu-nrf", "boards", "host"]
    names = a.suites or [n for n, s in SUITES.items() if s[3] or not a.quick]
    names = sorted(names, key=lambda n: slow.index(n) if n in slow else len(slow))
    todo = [(n, SUITES[n][1], SUITES[n][2]) for n in names]
    if a.fuzz:
        todo.append(("fuzz", ["tests/fuzz/run_fuzz.py", str(a.fuzz)], [(os.environ.get("FUZZ_CC", "clang"),)]))

    logs = ROOT / "build/test-logs"
    logs.mkdir(parents=True, exist_ok=True)
    env = {**os.environ}
    env.setdefault("SIM_ROOT", "/")             # test_avr.py: simavr comes from the system here
    def run(job):
        """-> (result, seconds, one line about it, the log's lines)"""
        name, cmd, tools = job
        miss = missing(tools)
        if miss:
            return "FAIL" if a.strict else "skip", 0, "needs " + ", ".join(miss), []
        t0 = time.time()
        log = logs / f"{name}.log"
        with log.open("w", encoding="utf-8", errors="replace") as f:
            rc = subprocess.call([PY, *cmd], cwd=ROOT, stdout=f, stderr=subprocess.STDOUT, env=env)
        text = log.read_text(encoding="utf-8", errors="replace").rstrip().splitlines()
        if rc == 77 and not a.strict:               # the suite itself found something missing (an SDK)
            return "skip", time.time() - t0, text[-1] if text else "", text
        # the suite's own last word: its count, where it prints one
        said = next((ln.strip() for ln in reversed(text) if any(w in ln for w in ("checks", "passed", "PASS", "clean", "failed"))), "")
        return "ok" if rc == 0 else "FAIL", time.time() - t0, said, text

    rows, failed = [], []
    with ThreadPoolExecutor(max(1, a.j)) as pool:
        futures = {pool.submit(run, job): job[0] for job in todo}
        for fut in as_completed(futures):
            name = futures[fut]
            result, secs, said, text = fut.result()
            rows.append((name, result))
            print(f"{name:9} {result:4} {secs:5.0f} s  {said[:90]}", flush=True)
            if result == "FAIL":
                failed.append(name)
                fails = [ln for ln in text if "FAIL" in ln][:15]
                print("\n".join("    " + ln for ln in [*fails, "    ...", *text[-15:]]))
                print(f"    (all of it: build/test-logs/{name}.log)", flush=True)
    ran = sum(1 for r in rows if r[1] != "skip")
    skipped = [r[0] for r in rows if r[1] == "skip"]
    print(f"\n{ran - len(failed)} of {ran} suites passed" + (f", failed: {', '.join(failed)}" if failed else "") +
          (f"; skipped (tools missing): {', '.join(skipped)}" if skipped else ""))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
