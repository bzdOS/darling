#!/usr/bin/env python3
"""nm-audit.py -- data/class duplicates between *Extras.dylib wrappers and their reexport targets.

usage: nm-audit.py <overlay-root> [src-root]

A wrapper (usr/lib/<X>Extras.dylib) reexports a framework; any data symbol
(B/D/S) the wrapper exports that the reexport target also defines is a
duplicate: two sources of truth for one object (the wrapper's copy shadows the
target's). Prints one header line per wrapper/target and one line per duplicate,
then TOTAL duplicates=N. Exit 0 when TOTAL=0, exit 1 otherwise (gate step).

One exception, kept and printed as `kept`: a class the wrapper's own behaviour
(defines stub-frameworks/behaviors/<wrapper>/*.{c,m}) implements on purpose. The
wrapper is the image a strong two-level bind names, and the reexport is not
followed for every such bind, so the wrapper must own the class even though the
target defines the same name. src-root defaults to $DARLING_SRC_DIR; without it
no class is exempt.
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


def behavior_class_syms(src, wrapper_fn):
    """_OBJC_(META)CLASS_$_ symbols the wrapper's hand written behaviours define"""
    res = set()
    d = os.path.join(src, "build-freebsd", "stub-frameworks", "behaviors", wrapper_fn)
    if not src or not os.path.isdir(d):
        return res
    for fn in sorted(os.listdir(d)):
        if not fn.endswith((".c", ".m")):
            continue
        try:
            body = open(os.path.join(d, fn)).read()
        except OSError:
            continue
        for c in re.findall(r"@implementation\s+(\w+)", body):
            res |= {"_OBJC_CLASS_$_" + c, "_OBJC_METACLASS_$_" + c}
    return res


def main():
    ov = sys.argv[1].rstrip("/")
    src = sys.argv[2].rstrip("/") if len(sys.argv) > 2 else os.environ.get("DARLING_SRC_DIR", "")
    lib = os.path.join(ov, "usr/lib")
    total = 0
    for fn in sorted(os.listdir(lib)):
        if not fn.endswith("Extras.dylib") or fn == "darling-extras.dylib":
            continue
        wrapper = os.path.join(lib, fn)
        w = syms(wrapper)
        wds = {s: t for s, t in w.items() if t in ("B", "D", "S")}
        keep = behavior_class_syms(src, fn)
        for target in reexport_targets(wrapper):
            real = ov + target
            if not os.path.exists(real):
                continue
            r = syms(real)
            dups = [(s, wds[s], r[s]) for s in sorted(wds) if s in r]
            kept = [d for d in dups if d[0] in keep]
            dups = [d for d in dups if d[0] not in keep]
            print("%s -> %s: wrapper B/D/S=%d dup=%d kept=%d" % (fn, target, len(wds), len(dups), len(kept)))
            for s, wt, rt in kept:
                print("    kept: %s %s (wrapper) / %s (target): two-level target, behaviour owns it" % (wt, s, rt))
            for s, wt, rt in dups:
                print("    dup: %s %s (wrapper) / %s (target)" % (wt, s, rt))
            total += len(dups)
    print("TOTAL duplicates=%d" % total)
    return 0 if total == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
