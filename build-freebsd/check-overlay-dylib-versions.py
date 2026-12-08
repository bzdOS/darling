#!/usr/bin/env python3
"""check-overlay-dylib-versions.py — verify that all Mach-O dylibs in an
overlay have compatibility/current versions above a minimum threshold.

This is a build-time gate: if any dylib carries version 0.0.0 (or below
the required minimum), it will fail Chrome's dlopen version-gate.

Usage:
    check-overlay-dylib-versions.py <overlay_root> [--min-major N --min-minor M]
    
Exit 0 if all pass, 1 otherwise. On failure, prints offending dylibs with their
versions; on success, prints summary count.

The --min-major/--min-minor default to 45/0 (Chrome CFT requirement).
"""
import struct
import pathlib
import sys


def get_versions(path):
    """Return (cur_major, cur_minor, compat_major, compat_minor) or None."""
    try:
        with open(path, "rb") as f:
            d = bytearray(f.read())
    except OSError:
        return None

    magic = struct.unpack_from("<I", d, 0)[0]
    if magic not in (0xcafebabe, 0xbebafeca, 0xfeedface, 0xfeedfacf):
        return None

    # fat or thin x86_64
    off_slice = None
    if magic == 0xcafebabe:
        nfat = struct.unpack_from(">I", d, 4)[0]
        for i in range(nfat):
            cputype = struct.unpack_from(">i", d, 8 + i * 20)[0]
            if cputype == 0x01000007:
                off_slice = struct.unpack_from(">I", d, 8 + i * 20 + 8)[0]
                break
        if off_slice is None:
            return False
        d = memoryview(d)[off_slice:]
    elif magic == 0xbebafeca:
        return None  # arm64-only, skip

    ncmds = struct.unpack_from("<I", d, 16)[0]
    pos = 32
    for _ in range(ncmds):
        if pos + 4 > len(d):
            break
        cmd, cs = struct.unpack_from("<II", d, pos)
        if cmd == 0x0D:  # LC_ID_DYLIB
            cur_vers = struct.unpack_from("<I", d, pos + 16)[0]
            compat_vers = struct.unpack_from("<I", d, pos + 20)[0]
            cmaj = cur_vers >> 16
            cmin = cur_vers & 0xFFFF
            maj = compat_vers >> 16
            mn = compat_vers & 0xFFFF
            return (cmaj, cmin, maj, mn)
        pos += cs
    return None


def main():
    args = sys.argv[1:]
    if not args:
        print("Usage: check-overlay-dylib-versions.py <overlay_root> [--min-major N --min-minor M]", file=sys.stderr)
        sys.exit(1)

    min_major = 45
    min_minor = 0
    filtered = []
    for i, a in enumerate(args):
        if a == "--min-major" and i + 1 < len(args):
            min_major = int(args[i + 1])
            continue
        if a == "--min-minor" and i + 1 < len(args):
            min_minor = int(args[i + 1])
            continue
        filtered.append(a)
    args = filtered

    overlay_root = pathlib.Path(args[0])
    if not overlay_root.is_dir():
        print(f"Not a directory: {overlay_root}", file=sys.stderr)
        sys.exit(1)

    fail_count = 0
    ok_count = 0
    total = 0

    for dylib in sorted(overlay_root.rglob("*.dylib")):
        v = get_versions(str(dylib))
        if v is None:
            continue
        total += 1
        cur_maj, cur_min, compat_maj, compat_min = v
        # Check both current AND compatibility against the minimum
        if (cur_maj < min_major or (cur_maj == min_major and cur_min < min_minor)):
            print(f"FAIL {dylib.relative_to(overlay_root)}: cur={cur_maj}.{cur_min} compat={compat_maj}.{compat_min} (required >= {min_major}.{min_minor})")
            fail_count += 1
            continue
        if (compat_maj < min_major or (compat_maj == min_major and compat_min < min_minor)):
            print(f"FAIL {dylib.relative_to(overlay_root)}: compat={compat_maj}.{compat_min} cur={cur_maj}.{cur_min} (required >= {min_major}.{min_minor})")
            fail_count += 1
            continue
        ok_count += 1

    if fail_count:
        print(f"\ncheck-overlay-dylib-versions: {fail_count} FAIL / {total} checked (ok={ok_count})", file=sys.stderr)
        sys.exit(1)
    else:
        print(f"OK: all {total} dylibs pass (>= {min_major}.{min_minor})", file=sys.stderr)
        sys.exit(0)


if __name__ == "__main__":
    main()
