#!/usr/bin/env python3
"""Build every board that goes through the Pico SDK (RP2040, RP2350), as `mu build` does.

Needs PICO_SDK_PATH (SDK 2.x, with its submodules) and arm-none-eabi-gcc; the
RP2350 boards also RISCV_TOOLCHAIN and PICOTOOL. Raspberry Pi's prebuilt ones:
github.com/raspberrypi/pico-sdk-tools. Boards whose tools are missing are
skipped; without the SDK there is nothing to do and the exit code is 77.
"""
from __future__ import annotations

import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from mu import build  # noqa: E402
from mu.model import Config, Db  # noqa: E402


def main() -> int:
    if not build.pico_sdk():
        print("pico: no Pico SDK (set PICO_SDK_PATH)")
        return 77
    db = Db()
    built = skipped = failed = 0
    for name in sorted(db.boards):
        cfg = Config(db, name)
        if cfg.t.build != "pico":
            continue
        if cfg.t.get("platform") != "rp2040" and not (build.riscv_toolchain() and build.picotool()):
            print(f"  {name:20} skipped: needs RISCV_TOOLCHAIN and PICOTOOL")
            skipped += 1
            continue
        with tempfile.TemporaryDirectory(prefix="sly-pico-") as td:
            try:
                info = build.build(cfg, Path(td), log=lambda *a: None)
                uf2 = [f for f in info["files"] if f.endswith(".uf2")]
                if not uf2:
                    raise build.BuildError("no UF2 came out")
                print(f"  {name:20} {info.get('flash_used', '-')} bytes, {', '.join(uf2)}")
                built += 1
            except build.BuildError as e:
                print(f"  {name:20} FAILED: {e}")
                failed += 1
    print(f"pico: {built} built, {skipped} skipped, {failed} failed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
