#!/usr/bin/env python3
"""nm-audit.py -- data/class duplicates between *Extras.dylib wrappers and their reexport targets.

usage: nm-audit.py <overlay-root>

A wrapper (usr/lib/<X>Extras.dylib) reexports a framework; any data symbol
(B/D/S) the wrapper exports that the reexport target also defines is a
duplicate: two sources of truth for one object (the wrapper's copy shadows the
target's). Prints one header line per wrapper/target and one line per duplicate,
then TOTAL duplicates=N. Exit 0 when TOTAL=0, exit 1 otherwise (gate step).
"""
import os
import re
import subprocess
import sys


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True).stdout


def syms(path):
    out = {}
    for line in run(["llvm-nm", "-gU", path]).splitlines():
        parts = line.split()
        if len(parts) >= 3:
            out[parts[2]] = parts[1]
    return out


def reexport_targets(path):
    res = []
    out = run(["llvm-otool", "-l", path])
    for b in re.split(r"\n(?=Load command )", out):
        if "LC_REEXPORT_DYLIB" in b:
            m = re.search(r"name (\S+) \(offset", b)
            if m and m.group(1) not in res:
                res.append(m.group(1))
    return res


def main():
    ov = sys.argv[1].rstrip("/")
    lib = os.path.join(ov, "usr/lib")
    total = 0
    for fn in sorted(os.listdir(lib)):
        if not fn.endswith("Extras.dylib") or fn == "darling-extras.dylib":
            continue
        wrapper = os.path.join(lib, fn)
        w = syms(wrapper)
        wds = {s: t for s, t in w.items() if t in ("B", "D", "S")}
        for target in reexport_targets(wrapper):
            real = ov + target
            if not os.path.exists(real):
                continue
            r = syms(real)
            dups = [(s, wds[s], r[s]) for s in sorted(wds) if s in r]
            print("%s -> %s: wrapper B/D/S=%d dup=%d" % (fn, target, len(wds), len(dups)))
            for s, wt, rt in dups:
                print("    dup: %s %s (wrapper) / %s (target)" % (wt, s, rt))
            total += len(dups)
    print("TOTAL duplicates=%d" % total)
    return 0 if total == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
