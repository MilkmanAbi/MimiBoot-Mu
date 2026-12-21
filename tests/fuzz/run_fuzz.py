#!/usr/bin/env python3
"""Fuzz the parsers that take untrusted input, with libFuzzer + AddressSanitizer +
UndefinedBehaviorSanitizer (Linux / WSL, clang).

    python3 tests/fuzz/run_fuzz.py [seconds per target] [target ...]

Targets: smp (mcumgr frames, CBOR, uploads), recv (console uploads), config (the
boot config parser and the decision over it), flash (whatever is in the log,
config, slot headers, MCUboot TLVs and the protected store, then a boot decision),
run (the same with a run slot: what is copied there and started), card (an SD card's
sectors: partition table, FAT, directories, the image).
A crash leaves its input in tests/fuzz/crashes/ and the run fails.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from mu import kbuild  # noqa: E402
KERNEL = kbuild.sources("boot", {"KERNEL_FULL"})     # the kernel alone, for the host
TARGETS = ["smp", "recv", "config", "flash", "run", "card"]
FEATURES = ["-DCONFIG_SMP=1", "-DCONFIG_ENCRYPTED_IMAGES=1", "-DCONFIG_REVOKE=1", "-DCONFIG_ECDSA=1", "-DCONFIG_IMG_MCUBOOT=1", "-DCONFIG_IMG_RAW=1", "-DCONFIG_LMS=1"]


def c_arrays(path):
    """name -> bytes, from a generated header of `static const uint8_t name[n] = { ... };`"""
    out = {}
    for m in re.finditer(r"uint8_t (\w+)\[\d+\] = \{([^}]*)\}", path.read_text()):
        out[m.group(1)] = bytes(int(x, 16) for x in m.group(2).replace(",", " ").split())
    return out


def seeds(target, d):
    d.mkdir(parents=True, exist_ok=True)
    if target == "smp":
        for name, data in c_arrays(ROOT / "tests/gen_smp.h").items():
            if name.startswith("smp_") and data[:2] == b"\x06\x09":
                # raw mode: the frames as a client sends them (encrypted uploads: with the board's key)
                (d / name).write_bytes((b"\x09" if "_enc" in name else b"\x11" if "_lms" in name else b"\x01") + data)
    elif target == "config":
        (d / "basic").write_bytes(b"default os\ntimeout 3\nentry os\n title A/B\n slot ab\n args quiet=1\n"
                                  b"entry rescue\n slot g\n arch arm\n")
    elif target == "card":
        card_seeds(d)
    elif target in ("flash", "run"):
        hdr = c_arrays(ROOT / "tests/gen_signed.h")["signed_good_hdr"]
        if target == "run":
            (d / "image-in-a").write_bytes(b"\x41" + b"\xff" * 0x6000 + hdr)
            (d / "copy-in-run").write_bytes(b"\x41" + b"\xff" * 0x4000 + hdr + b"\xff" * (0x2000 - len(hdr)) + hdr)
        (d / "image-in-a").write_bytes(b"\x01" + b"\xff" * 0x4000 + hdr)
        # a RAM mailbox asking for the menu (bit 5), then a log and an image like the one above
        import struct
        mbox = bytearray(216)
        mbox[16] = 2                                    # end.reason: reboot
        struct.pack_into("<HHI", mbox, 80, 1, 128, 1)  # next: version 1, size 128, SLY_CONTROL_MENU
        (d / "mailbox-menu").write_bytes(b"\x21" + bytes(mbox) + b"\xff" * 0x4000 + hdr)
    else:
        (d / "empty").write_bytes(b"\x00" * 300)


def card_seeds(d):
    """small FAT16 and FAT32 volumes as the fuzz target reads them: 2 bytes of flags, then a table of 32 sector numbers
    and the 32 sectors (every other sector is zeros)"""
    import struct
    hdr = c_arrays(ROOT / "tests/gen_signed.h")["signed_good_hdr"]
    for name, fat32 in (("fat16", False), ("fat32", True)):
        clusters = 70000 if fat32 else 5000
        fat = clusters * (4 if fat32 else 2) // 512 + 2
        root = 0 if fat32 else 512
        bs = bytearray(512)
        struct.pack_into("<3s8sHBHBHHBHHHII", bs, 0, b"\xeb\x3c\x90", b"MSDOS5.0", 512, 1, 1, 1, root, 0, 0xF8, 0 if fat32 else fat, 1, 1, 0,
                         1 + fat + root // 16 + clusters)
        if fat32:
            struct.pack_into("<IHHI", bs, 36, fat, 0, 0, 2)
        bs[510:] = b"\x55\xaa"
        data = 1 + fat + root // 16
        first = 3
        entry = lambda c: struct.pack("<I", c) if fat32 else struct.pack("<H", c)   # noqa: E731
        end = 0x0FFFFFFF if fat32 else 0xFFFF
        table = (entry(0) * 2 + entry(end) + b"".join(entry(c + 1) for c in range(first, first + 23)) + entry(end)).ljust(512, b"\0")
        lfn, short = "update.mimg", b"UPDATE~1MIM"
        s = 0
        for b in short:
            s = ((s >> 1 | s << 7) + b) & 0xFF
        u = (lfn + "\0").encode("utf-16le").ljust(26, b"\xff")
        e = bytes([0x41]) + u[:10] + bytes([0x0F, 0, s]) + u[10:22] + b"\0\0" + u[22:26]
        e += short + bytes([0x20]) + bytes(8) + struct.pack("<HIHI", 0, 0, first, 24 * 512)
        dirsec = 1 + fat + (0 if not fat32 else 0)
        sectors = [(0, bytes(bs)), (1, table), (dirsec, e.ljust(512, b"\0"))]
        sectors += [(data + 1 + i, (hdr if i == 0 else b"").ljust(512, b"\xff")) for i in range(24)]
        sectors = (sectors + [(0xFFFFFFFF, bytes(512))] * 32)[:32]
        (d / name).write_bytes(b"\0\0" + b"".join(struct.pack("<I", n) for n, _ in sectors) + b"".join(x for _, x in sectors))


def main():
    secs = int(sys.argv[1]) if len(sys.argv) > 1 and sys.argv[1].isdigit() else 60
    targets = [t for t in sys.argv[1:] if t in TARGETS] or TARGETS
    cc = os.environ.get("FUZZ_CC") or shutil.which("clang") or "clang"
    work = Path(tempfile.mkdtemp(prefix="mu-fuzz-"))
    crashes = ROOT / "tests/fuzz/crashes"

    def fuzz(t):
        """-> (is it clean, what to print)"""
        exe = work / f"fuzz_{t}"
        src = list(KERNEL) + ["drivers/flash/flash-map.c", "tests/sim_port.c", f"tests/fuzz/fuzz_{'flash' if t == 'run' else t}.c"]
        if t == "card":
            src += ["kernel/card.c", "fs/fat.c"]
        features = [*FEATURES, "-DCONFIG_CARD_UPDATE=1"] if t == "card" else [*(f for f in FEATURES if "IMG_" not in f), "-DCONFIG_RUN_SLOT=1"] if t == "run" else FEATURES
        r = subprocess.run([cc, "-g", "-O1", "-std=c11", "-fsanitize=fuzzer,address,undefined",
                            "-fno-sanitize-recover=undefined", "-D_GNU_SOURCE", *features, "-I.", "-Iinclude",
                            *src, "-o", str(exe)], cwd=ROOT, capture_output=True, text=True)
        if r.returncode:
            return False, f"[{t}] build failed\n{r.stdout}{r.stderr}"
        corpus, seed = work / f"corpus_{t}", work / f"seed_{t}"
        corpus.mkdir()
        seeds(t, seed)
        art = work / f"art_{t}"
        art.mkdir()
        r = subprocess.run([str(exe), f"-max_total_time={secs}", "-timeout=10", "-rss_limit_mb=1024",
                            "-print_final_stats=1", f"-artifact_prefix={art}/", str(corpus), str(seed)],
                           cwd=ROOT, capture_output=True, text=True, errors="replace")
        found = list(art.iterdir())
        stats = [ln for ln in r.stderr.splitlines() if ln.startswith(("stat::number_of_executed_units", "#")) and
                 ("DONE" in ln or "number_of" in ln)]
        crashed = bool(found or r.returncode)
        said = f"[{t}] {'CRASH' if crashed else 'ok'}  " + "  ".join(s.strip() for s in stats[-2:])
        if crashed:
            crashes.mkdir(exist_ok=True)
            for f in found:
                shutil.copy(f, crashes / f"{t}-{f.name}")
            said += "\n" + "\n".join(r.stderr.splitlines()[-40:])
        return not crashed, said

    bad = []
    with ThreadPoolExecutor(min(len(targets), os.cpu_count() or 1)) as pool:      # (one CPU and up to 1 GB each)
        for t, (clean, said) in zip(targets, pool.map(fuzz, targets)):
            print(said, flush=True)
            if not clean:
                bad.append(t)
    print(f"fuzz: {len(targets) - len(bad)}/{len(targets)} clean ({secs} s each)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
