#!/usr/bin/env python3
"""nm-audit.py -- data/class duplicates between *Extras.dylib wrappers and their reexport targets.

usage: nm-audit.py <overlay-root> [src-root]

A wrapper (usr/lib/<X>Extras.dylib) reexports a framework; any data symbol
(B/D/S) the wrapper exports that the reexport target also defines is a
duplicate: two sources of truth for one object (the wrapper's copy shadows the
target's). Prints one header line per wrapper/target and one line per duplicate,
then TOTAL duplicates=N. Exit 0 when TOTAL=0, exit 1 otherwise (gate step).

A target that is built from its sources (REAL_FRAMEWORKS of rebuild-stub-data.py)
is stricter: any name of it that the wrapper defines is a duplicate, functions and
classes included, with no exception.

For other targets one exception, kept and printed as `kept`: a class the wrapper's
own behaviour (defines stub-frameworks/behaviors/<wrapper>/*.{c,m}) implements on
purpose, to answer instead of the target. src-root defaults to $DARLING_SRC_DIR;
without it no class is exempt.
"""
import concurrent.futures
import importlib.util
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stub_data_rules import run_tool  # noqa: E402


def run(cmd):
    return run_tool(cmd).stdout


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


def real_frameworks():
    """install names of the frameworks built from their sources; rebuild-stub-data.py holds the list"""
    here = os.path.dirname(os.path.abspath(__file__))
    sp = importlib.util.spec_from_file_location("rebuild_stub_data", os.path.join(here, "rebuild-stub-data.py"))
    mod = importlib.util.module_from_spec(sp)
    sp.loader.exec_module(mod)
    return mod.REAL_FRAMEWORKS


def main():
    ov = sys.argv[1].rstrip("/")
    src = sys.argv[2].rstrip("/") if len(sys.argv) > 2 else os.environ.get("DARLING_SRC_DIR", "")
    lib = os.path.join(ov, "usr/lib")
    total = 0
    built = real_frameworks()
    wrappers = [os.path.join(lib, fn) for fn in sorted(os.listdir(lib))
                if fn.endswith("Extras.dylib") and fn != "darling-extras.dylib"]
    # images are read side by side, one a CPU (JOBS may only lower that); a target of two wrappers is read once
    cpus, asked = os.cpu_count() or 1, os.environ.get("JOBS", "")
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, min(int(asked), cpus)) if asked.isdigit()
                                               else cpus) as pool:
        exported = dict(zip(wrappers, pool.map(syms, wrappers)))
        targets = dict(zip(wrappers, pool.map(reexport_targets, wrappers)))
        reals = list(dict.fromkeys(ov + t for w in wrappers for t in targets[w]
                                   if ov + t not in exported and os.path.exists(ov + t)))
        exported.update(zip(reals, pool.map(syms, reals)))
    for wrapper in wrappers:
        fn = os.path.basename(wrapper)
        w = exported[wrapper]
        wds = {s: t for s, t in w.items() if t in ("B", "D", "S")}
        keep = behavior_class_syms(src, fn)
        for target in targets[wrapper]:
            real = ov + target
            if not os.path.exists(real):
                continue
            r = exported[real]
            mine, what = (w, "names") if target in built else (wds, "B/D/S")
            exempt = set() if target in built else keep
            dups = [(s, mine[s], r[s]) for s in sorted(mine) if s in r]
            kept = [d for d in dups if d[0] in exempt]
            dups = [d for d in dups if d[0] not in exempt]
            print("%s -> %s: wrapper %s=%d dup=%d kept=%d" % (fn, target, what, len(mine), len(dups), len(kept)))
            for s, wt, rt in kept:
                print("    kept: %s %s (wrapper) / %s (target): two-level target, behaviour owns it" % (wt, s, rt))
            for s, wt, rt in dups:
                print("    dup: %s %s (wrapper) / %s (target)" % (wt, s, rt))
            total += len(dups)
    print("TOTAL duplicates=%d" % total)
    return 0 if total == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
