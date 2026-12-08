#!/usr/bin/env python3
"""patch-overlay-dylibs.py — find all Mach-O dylibs with LC_ID_DYLIB
compatibility/version == 0.0.0 in an overlay tree and patch them to
0xFFFFFFFF via patch-dylib-compat.py.

Usage:
    python3 patch-overlay-dylibs.py <overlay_root> [--dry-run]
    python3 patch-overlay-dylibs.py --list <overlay_root>

The --list mode prints zero-version dylibs without modifying anything.
--dry-run also skips modification but prints what WOULD be patched.

Designed so chrome-wl-run.sh can call it as a pre-run step;
the existing patch-dylib-compat.py handles idempotency for
single-file calls.
"""
import pathlib
import struct
import subprocess
import sys


def has_zero_compat(path):
    """Return True if the x86_64 slice of *path* has compat==0 && cur==0."""
    try:
        with open(path, "rb") as f:
            d = bytearray(f.read())
    except OSError:
        return False

    magic = struct.unpack_from("<I", d, 0)[0]
    if magic not in (0xcafebabe, 0xbebafeca, 0xfeedface, 0xfeedfacf):
        return False

    # fat or thin x86_64
    off_slice = None
    if magic == 0xcafebabe:
        nfat = struct.unpack_from(">I", d, 4)[0]
        for i in range(nfat):
            cputype = struct.unpack_from(">i", d, 8 + i * 20)[0]
            if cputype == 0x01000007:
                slen = struct.unpack_from(">I", d, 8 + i * 20 + 12)[0]
                off_slice = struct.unpack_from(">I", d, 8 + i * 20 + 8)[0]
                break
        if off_slice is None:
            return False
        d = memoryview(d)[off_slice:]
    elif magic == 0xbebafeca:
        return False  # arm64-only, skip

    ncmds = struct.unpack_from("<I", d, 16)[0]
    pos = 32
    for _ in range(ncmds):
        if pos + 4 > len(d):
            break
        cmd, cs = struct.unpack_from("<II", d, pos)
        if cmd == 0x0D:  # LC_ID_DYLIB
            cur_vers = struct.unpack_from("<I", d, pos + 16)[0]
            compat_vers = struct.unpack_from("<I", d, pos + 20)[0]
            if (cur_vers >> 16) == 0 and (cur_vers & 0xFFFF) == 0 and \
               (compat_vers >> 16) == 0 and (compat_vers & 0xFFFF) == 0:
                return True
            break
        pos += cs
    return False


def main():
    dry_run = "--dry-run" in sys.argv
    args = [a for a in sys.argv[1:] if a not in ("--dry-run", "--list")]
    if not args:
        print("Usage: patch-overlay-dylibs.py <overlay_root> [--dry-run|--list]", file=sys.stderr)
        sys.exit(1)

    overlay_root = pathlib.Path(args[0])
    if not overlay_root.is_dir():
        print(f"Not a directory: {overlay_root}", file=sys.stderr)
        sys.exit(1)

    zero_version_dylibs = []
    for root in overlay_root.rglob("*.dylib"):
        if has_zero_compat(str(root)):
            zero_version_dylibs.append(root)

    if "--list" in sys.argv or len(sys.argv) >= 2 and "--list" not in sys.argv and "--list" != sys.argv[-1]:
        pass  # fall through below

    if len(sys.argv) >= 2 and sys.argv[sys.argv.index("--list")] == "--list" if "--list" in sys.argv else False:
        for p in sorted(zero_version_dylibs):
            print(p)
        sys.exit(0)

    if not zero_version_dylibs:
        print(f"No zero-version dylibs in {overlay_root}")
        sys.exit(0)

    # Use the existing patch-dylib-compat.py on each file
    script_dir = pathlib.Path(__file__).resolve().parent
    patcher = script_dir / "patch-dylib-compat.py"
    if not patcher.exists():
        print(f"ERROR: patch-dylib-compat.py not found at {patcher}", file=sys.stderr)
        sys.exit(1)

    patched_count = 0
    skipped_count = 0
    for dylib in sorted(zero_version_dylibs):
        rel = str(dylib.relative_to(overlay_root))
        if dry_run:
            print(f"[DRY-RUN] would patch {rel}")
            patched_count += 1
            continue
        # Call patch-dylib-compat.py on the single file
        result = subprocess.run(
            [sys.executable, str(patcher), str(dylib)],
            capture_output=True, text=True, timeout=30,
        )
        output = result.stdout.strip()
        stderr = result.stderr.strip()
        if result.returncode == 0:
            print(f"patched {rel}: {output}")
            patched_count += 1
        else:
            print(f"SKIP {rel}: rc={result.returncode} {stderr}", file=sys.stderr)
            skipped_count += 1

    summary = f"done: {patched_count} patched, {skipped_count} skipped ({len(zero_version_dylibs)} total zero-version)"
    if dry_run:
        summary = f"[DRY-RUN] done: {summary}"
    print(summary)


if __name__ == "__main__":
    main()
