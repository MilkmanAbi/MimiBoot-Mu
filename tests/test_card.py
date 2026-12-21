#!/usr/bin/env python3
"""Updates from an SD card on the simulated board, from real FAT file systems.

mkfs.fat and mtools make the cards: FAT16 and FAT32, with and without a
partition table, a fragmented file, a root directory over many clusters, and the
ones that must not work. tests/test_card.c boots a board with each, cuts the
power at every write and pulls the card at every read. Under ASan and UBSan.
Without mkfs.fat / mtools there is nothing to test with: exit code 77.
"""
from __future__ import annotations

import os
import shutil
import struct
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "tools"), str(ROOT / "tests")]
os.environ["PATH"] += ":/usr/sbin:/sbin"
import mbtool  # noqa: E402
import sly_enc  # noqa: E402
from mu import kbuild  # noqa: E402

CC = os.environ.get("HOST_CC") or shutil.which("clang") or "gcc"
# the simulator trusts the first (RFC 8032 test 1), not the second: tests/gen_signed.py
RFC1_SECRET = bytes.fromhex("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60")
OTHER_SECRET = bytes(range(1, 33))
PART = 2048                     # where the partition starts, in sectors


def sh(*cmd):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, env={**os.environ, "MTOOLS_SKIP_CHECK": "1"})
    if r.returncode:
        raise SystemExit(f"{cmd[0]} failed: {r.stdout}{r.stderr}")
    return r.stdout


def payload(seed: int, n: int) -> bytes:
    out, x = bytearray(), seed * 2654435761 & 0xFFFFFFFF | 1
    while len(out) < n:
        x ^= x << 13 & 0xFFFFFFFF
        x ^= x >> 17
        x ^= x << 5 & 0xFFFFFFFF
        out += struct.pack("<I", x)
    return bytes(out[:n])


def image(version: str, size=40000, seed=1, target="sim", secret=None, golden=False) -> bytes:
    p = payload(seed, size)
    h = mbtool.build_header(p, "card", mbtool.parse_version(version), 1, target=target, arch=mbtool.ARCH_ARM, secret=secret,
                            build_time=0, golden=golden)
    return h.ljust(4096, b"\xff") + p


def card(path: Path, fat: int, mb: int, files: dict, part=False, per=None, before=(), delete=(), dirs=()) -> Path:
    """a card image: FAT12/16/32, `files` {name: bytes}, after the files in `before` (of which `delete` are removed again)"""
    path.write_bytes(b"")
    with path.open("r+b") as f:
        f.truncate(mb << 20)
        if part:
            f.seek(446)
            f.write(struct.pack("<B3sB3sII", 0, b"\0\0\0", 0x0C if fat == 32 else 0x06, b"\0\0\0", PART, (mb << 11) - PART))
            f.seek(510)
            f.write(b"\x55\xaa")
    kb = (mb << 10) - (PART // 2 if part else 0)
    sh("mkfs.fat", "-F", fat, *(["-s", per] if per else []), *(["--offset", PART] if part else []), path, kb)
    at = f"{path}@@{PART * 512}" if part else str(path)
    tmp = path.with_suffix(".d")
    tmp.mkdir()
    if before:
        for name, data in before:
            (tmp / name).write_bytes(data)
        sh("mcopy", "-i", at, *(tmp / name for name, _ in before), "::/")
    if delete:
        sh("mdel", "-i", at, *(f"::/{n}" for n in delete))
    for d in dirs:
        sh("mmd", "-i", at, f"::/{d}")
    for name, data in files.items():
        (tmp / name).write_bytes(data)
        sh("mcopy", "-i", at, tmp / name, f"::/{name}")
    shutil.rmtree(tmp)
    return path


def main() -> int:
    missing = [t for t in ("mkfs.fat", "mcopy", "mdel", "mmd") if not shutil.which(t)]
    if missing:
        print(f"card: needs {', '.join(missing)} (dosfstools, mtools)")
        return 77
    work = Path(tempfile.mkdtemp(prefix="sly-card-"))
    src = [*kbuild.sources("boot", {"KERNEL_FULL"}), "kernel/card.c", "fs/fat.c", "client/sly_client.c", "tests/sim_port.c", "tests/test_card.c"]

    def build(name, *defs):
        exe = work / name
        r = subprocess.run([CC, "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror", "-Wno-misleading-indentation", "-fsanitize=address,undefined",
                            "-fno-sanitize-recover=all", "-DCONFIG_CARD_UPDATE=1", "-DCONFIG_ECDSA=1", *defs, "-I.", "-Iinclude", *src, "-o", str(exe)],
                           cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            raise SystemExit(f"{name}: build failed\n{r.stdout}{r.stderr}")
        return exe

    v1, v2 = image("1.0.0"), image("1.1.0", 50001, seed=2)
    bad = bytearray(v2)
    bad[30000] ^= 1

    small = [(f"log{i:03}.txt", payload(i, 700)) for i in range(120)]
    many = [(f"a file with a long name {i:03}.txt", b"x") for i in range(400)]
    U = "update.mimg"
    try:
        with ThreadPoolExecutor(4) as pool:
            exes = {n: pool.submit(build, n, *d) for n, d in (
                ("test", ["-DCONFIG_ENCRYPTED_IMAGES=1"]), ("short", ['-DSLY_CARD_FILE="FIRMWARE.BIN"']),
                ("mcuboot", ["-DCONFIG_IMG_MCUBOOT=1", "-DCONFIG_IMG_RAW=1"]),
                ("run", ["-DCONFIG_RUN_SLOT=1", "drivers/flash/flash-map.c"]))}
            mk = {
                # --- file systems
                "fat16": lambda p: card(p, 16, 20, {U: v1}),
                "fat16, partitioned": lambda p: card(p, 16, 20, {U: v1}, part=True),
                "fat32, partitioned": lambda p: card(p, 32, 40, {U: v2}, part=True, per=1),
                "fat32, no partitions": lambda p: card(p, 32, 40, {U: v1}, per=1),
                "fat32, 8 KB clusters": lambda p: card(p, 32, 600, {U: v1}, per=16),
                "capitals": lambda p: card(p, 16, 20, {"UPDATE.MIMG": v1}),
                "fragmented": lambda p: card(p, 32, 40, {U: v1}, per=1, before=[*small, ("fill.bin", bytes((40 << 20) - 1500000))],
                                             delete=[n for n, _ in small[::2]]),
                "crowded root": lambda p: card(p, 32, 40, {U: v1}, per=1, before=many),
                "crowded root, fat16": lambda p: card(p, 16, 20, {U: v1}, before=many[:120]),
                # --- nothing there
                "many images": lambda p: card(p, 32, 40, {U: v2, "notes.txt": b"hello", "another.mimg": image("0.9.0", seed=7),
                                                         "other board\u00e9.mimg": image("3.0.0", target="other")}, per=1, dirs=["old"]),
                "recovery images": lambda p: card(p, 16, 20, {f"golden{n}.mimg": image(v, seed=s, golden=True) for n, v, s in (
                    ("0", "0.9.0", 1), ("1", "1.0.0", 2), ("1b", "1.0.0", 3), ("2", "2.0.0", 4))}),
                "empty card": lambda p: card(p, 16, 20, {}),
                "another name": lambda p: card(p, 16, 20, {"update.mimg.bak": v1, "my update.mimg": v1, "update.mim": v1}),
                "a folder of that name": lambda p: card(p, 16, 20, {}, dirs=[U]),
                "deleted": lambda p: card(p, 16, 20, {}, before=[(U, v1)], delete=[U]),
                "fat12": lambda p: card(p, 12, 2, {U: v1}),
                "not formatted": lambda p: p.write_bytes(payload(9, 1 << 20)),
                "zeros": lambda p: p.write_bytes(bytes(1 << 20)),
                # --- files to refuse
                "damaged": lambda p: card(p, 16, 20, {U: bytes(bad)}),
                "cut short": lambda p: card(p, 16, 20, {U: v2[:20000]}),
                "another board's": lambda p: card(p, 16, 20, {U: image("1.0.0", target="other")}),
                "not an image": lambda p: card(p, 16, 20, {U: b"hello, this is not firmware\n" * 400}),
                "raw firmware": lambda p: card(p, 16, 20, {U: struct.pack("<II", 0x20001000, 0x101) + bytes(5000)}),
                "empty file": lambda p: card(p, 16, 20, {U: b""}),
                "a recovery image": lambda p: card(p, 16, 20, {U: image("1.0.0", golden=True)}),
                "too big": lambda p: card(p, 16, 20, {U: image("1.0.0", 0x60000)}),
                # --- keys
                "signed": lambda p: card(p, 16, 20, {U: image("1.0.0", secret=RFC1_SECRET)}),
                "signed by a stranger": lambda p: card(p, 16, 20, {U: image("1.0.0", secret=OTHER_SECRET)}),
                "short": lambda p: card(p, 16, 20, {"FIRMWARE.BIN": v1}),
                "encrypted": lambda p: card(p, 16, 20, {U: encrypted(work)}),
                "zephyr": lambda p: card(p, 16, 20, {U: mcuboot(work)}) if shutil.which("imgtool") else None,
            }
            made = dict(zip(mk, pool.map(lambda kv: (kv[1](work / (kv[0].replace(" ", "-").replace("'", "") + ".img")),
                                                    work / (kv[0].replace(" ", "-").replace("'", "") + ".img"))[1], mk.items())))
            fs = ["fat16", "fat16, partitioned", "fat32, partitioned", "fat32, no partitions", "fat32, 8 KB clusters", "capitals", "fragmented",
                  "crowded root", "crowded root, fat16"]
            none = ["empty card", "another name", "a folder of that name", "deleted", "fat12", "not formatted", "zeros"]
            no = ["damaged", "cut short", "another board's", "not an image", "empty file", "a recovery image", "too big"]
            jobs = [("test", n, "installs", None) for n in fs] + [("test", n, "nothing", None) for n in none] + \
                   [("test", n, "refused", None) for n in no] + \
                   [("test", "signed", "signed", None), ("test", "fat16", "unsigned", None), ("test", "signed by a stranger", "unsigned", None),
                    ("test", "encrypted", "encrypted", None), ("short", "short", "installs", None), ("mcuboot", "raw firmware", "refused", None),
                    ("test", "fat32, partitioned", "updates", "fat16"), ("test", "many images", "console", "fat16"), ("test", "recovery images", "golden", None),
                    ("run", "fat32, partitioned", "run-installs", None), ("run", "fat32, partitioned", "run-updates", "fat16"),
                    ("run", "fat32, partitioned", "run-cuts", "fat16"), ("run", "fat32, partitioned", "run-reads", "fat16"),
                    ("test", "fat32, partitioned", "cuts", "fat16"),
                    ("test", "fat32, partitioned", "reads", "fat16, partitioned")]
            if made["zephyr"].exists():
                jobs.append(("mcuboot", "zephyr", "zephyr", None))

            def one(job):
                exe, name, what, other = job
                r = subprocess.run([str(exes[exe].result()), str(made[name]), what, *([str(made[other])] if other else [])],
                                   capture_output=True, text=True, errors="replace", timeout=300)
                return job, r

            failed = checks = 0
            for (exe, name, what, _), r in pool.map(one, jobs):
                last = (r.stdout.strip().splitlines() or ["no output"])[-1]
                says = next((ln.split("says: ", 1)[1] for ln in r.stdout.splitlines() if "says: " in ln), "")
                print(f"  [{'PASS' if not r.returncode else 'FAIL'}] {name}: {what}: {last}" + (f"  ({says.strip()})" if says else ""))
                if r.returncode:
                    failed += 1
                    print(r.stdout[-2500:] + r.stderr[-2500:])
                elif last.split()[0].isdigit():
                    checks += int(last.split()[0])
    finally:
        shutil.rmtree(work, ignore_errors=True)
    print(f"card: {len(jobs) - failed}/{len(jobs)} passed, {checks} checks")
    return 1 if failed else 0


def encrypted(work: Path) -> bytes:
    """an image encrypted for the simulator's test key, by mbtool"""
    import hashlib
    priv = hashlib.sha256(b"MimiBoot test encryption key").digest()
    d = work / "enc"
    d.mkdir()
    (d / "board.pub").write_text(sly_enc.public_key(priv).hex() + "\n")
    (d / "app.bin").write_bytes(struct.pack("<II", 0x20008000, 0x08000101) + payload(5, 30011))
    sh(sys.executable, ROOT / "tools/mbtool.py", "pack", d / "app.bin", "-o", d / "app.mimg", "--name", "card", "--target", "sim",
       "--version", "1.0.0", "--secver", "1", "--arch", "arm", "--load-addr", "0x08000000", "--encrypt", d / "board.pub")
    return (d / "app.mimg").read_bytes()


def mcuboot(work: Path) -> bytes:
    d = work / "zephyr"
    d.mkdir()
    (d / "z.bin").write_bytes(struct.pack("<II", 0x20001000, 0x101) + payload(6, 20000))
    sh("imgtool", "sign", "--header-size", "0x200", "--pad-header", "--align", "4", "--version", "1.2.3", "--slot-size", "0x60000", d / "z.bin", d / "z.signed")
    return (d / "z.signed").read_bytes()


if __name__ == "__main__":
    sys.exit(main())
