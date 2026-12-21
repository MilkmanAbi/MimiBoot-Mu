#!/usr/bin/env python3
"""How deep the bootloader's stack really gets, against the budget its build reserves.

QEMU's RAM starts as zeros and the bootloader clears its own, so after a run
the lowest byte of the stack area that isn't zero is as deep as the stack went.
The run: a break-in to the menu, then the commands that go deepest (listings,
hashing, signature checks), then a normal boot of an image. For the plain and
the signed build of the STM32F405, and the F100 with its 3 KB budget.

Fails above 90% of the budget: interrupts, and paths this run doesn't take,
need the rest. Needs arm-none-eabi-gcc and qemu-system-arm.
"""
from __future__ import annotations

import json
import random
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tests/qemu")]
import test_qemu as q  # noqa: E402  (its QEMU helpers)
from mu import build as mubuild  # noqa: E402
from mu.model import Config, Db  # noqa: E402

LIMIT = 0.90
CASES = [("netduinoplus2", {}), ("netduinoplus2", {"SIGNATURES": True}), ("stm32vldiscovery", {}),
         ("netduinoplus2", {"LTO": False})]


def run(work: Path, board: str, opts: dict, db: Db) -> tuple[int, int, int]:
    """(bytes used, bytes there are, the build's budget)"""
    cfg = Config(db, board)
    for k, v in opts.items():
        cfg.set(k, v)
    signed = opts.get("SIGNATURES")
    if signed:
        if not (work / "key.key").exists():
            q.mbtool("keygen", "--out", work / "key")
        cfg.set("KEYS", str(work / "key.pub"))
    out = work / (board + "".join(sorted(opts)))
    info = mubuild.build(cfg, out, log=lambda *a: None)
    lay = json.loads((out / "layout.json").read_text())
    syms = {p[2]: int(p[0], 16) for p in (ln.split() for ln in q.run([mubuild._tool(q.GCC, "nm"), out / "slyvixen.elf"])
                                          .splitlines()) if len(p) == 3}
    a = next(s for s in lay["slots"] if s["name"] == "a")
    elf = q.build_app(work, "app", a["link_native"], q.MACHINES[board][1], 8)
    img = work / "app.mimg"
    q.mbtool("pack", elf, "-o", img, "--target", lay["target"], *(["--key", work / "key.key"] if signed else []))
    flash = q.flash_image(work, out.name, lay["flash_size"], out / "slyvixen.bin", a["offset"], img.read_bytes())
    port = random.randint(20000, 40000)
    p = subprocess.Popen(["qemu-system-arm", "-M", board, "-display", "none", "-serial", "stdio", "-monitor",
                          f"tcp:127.0.0.1:{port},server,nowait", "-kernel", str(flash)],
                         stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        for _ in range(15):                                 # through the break-in window
            p.stdin.write(b"c")
            p.stdin.flush()
            time.sleep(0.03)
        time.sleep(0.5)
        p.stdin.write(b"\x15ls\rentries\rinfo a\rverify\rkeys\rlayout\rlog\rversion\rmd 0 64\rcapabilities\r")
        p.stdin.flush()
        time.sleep(4 if signed else 2)
        lo, top, dump = syms["_ebss"], syms["_estack"], work / "ram.bin"
        s = socket.create_connection(("127.0.0.1", port))
        s.sendall(f'pmemsave 0x{lo:x} {top - lo} "{dump}"\nquit\n'.encode())
        p.wait(timeout=20)
        s.close()
    finally:
        p.kill()
    data = dump.read_bytes()
    first = next((i for i, b in enumerate(data) if b), len(data))
    return len(data) - first, len(data), info["stack"]


def main() -> int:
    if not q.GCC or not shutil.which("qemu-system-arm"):
        raise SystemExit("needs arm-none-eabi-gcc and qemu-system-arm")
    db, failed = Db(), 0
    work = Path(tempfile.mkdtemp(prefix="sly-stack-"))
    try:
        for board, opts in CASES:
            used, have, budget = run(work, board, opts, db)
            ok = 256 < used <= budget * LIMIT              # (hardly any would mean it didn't run)
            failed += not ok
            what = board + "".join(f", {k}={'y' if v else 'n'}" for k, v in opts.items())
            print(f"  [{'PASS' if ok else 'FAIL'}] {what}: {used} bytes of stack used, budget {budget} ({have} there)")
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f"stack: {len(CASES) - failed}/{len(CASES)} passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
