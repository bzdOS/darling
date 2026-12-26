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

For other targets one exception, kept and printed as `kept`: a class whose
implementation the wrapper takes by #include from the target's behaviour
directory (stub-frameworks/behaviors/<framework>/), so both images compile one
source and cannot drift apart. A class the wrapper's own behaviour implements
is not exempt: it is a second source of truth for the same class. src-root
defaults to $DARLING_SRC_DIR; without it no class is exempt.
"""
import concurrent.futures
import importlib.util
import os
import re
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from stub_data_rules import run_gate  # noqa: E402


def run(cmd):
    return run_gate(cmd)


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


def behavior_class_syms(src, wrapper_fn, target):
    """_OBJC_(META)CLASS_$_ symbols the wrapper includes from the target's behaviour directory"""
    if not src:
        return set()
    base = os.path.normpath(os.path.join(src, "build-freebsd", "stub-frameworks", "behaviors"))
    d = os.path.join(base, wrapper_fn)
    if not os.path.isdir(d):
        return set()
    fw = re.search(r"/([^/]+)\.framework/", target)
    shared = os.path.normpath(os.path.join(base, fw.group(1))) if fw else ""
    res, seen = set(), set()
    queue = [os.path.join(d, fn) for fn in sorted(os.listdir(d)) if fn.endswith((".c", ".m"))]
    while queue:
        p = os.path.normpath(queue.pop(0))
        if p in seen or not os.path.isfile(p):
            continue
        seen.add(p)
        try:
            body = open(p).read()
        except OSError:
            continue
        if shared and (p == shared or p.startswith(shared + os.sep)):
            for c in re.findall(r"@implementation\s+(\w+)", body):
                res |= {"_OBJC_CLASS_$_" + c, "_OBJC_METACLASS_$_" + c}
        for inc in re.findall(r'#\s*include\s+"([^"]+)"', body):
            q = os.path.normpath(os.path.join(os.path.dirname(p), inc))
            if q.startswith(base + os.sep) and q != d and not q.startswith(d + os.sep):
                queue.append(q)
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
        for target in targets[wrapper]:
            real = ov + target
            if not os.path.exists(real):
                continue
            r = exported[real]
            mine, what = (w, "names") if target in built else (wds, "B/D/S")
            fw = re.search(r"/([^/]+)\.framework/", target)
            exempt = set() if target in built else behavior_class_syms(src, fn, target)
            dups = [(s, mine[s], r[s]) for s in sorted(mine) if s in r]
            kept = [d for d in dups if d[0] in exempt]
            dups = [d for d in dups if d[0] not in exempt]
            print("%s -> %s: wrapper %s=%d dup=%d kept=%d" % (fn, target, what, len(mine), len(dups), len(kept)))
            for s, wt, rt in kept:
                print("    kept: %s %s (wrapper) / %s (target): included from behaviors/%s/ (one source)"
                      % (wt, s, rt, fw.group(1) if fw else "?"))
            for s, wt, rt in dups:
                print("    dup: %s %s (wrapper) / %s (target)" % (wt, s, rt))
            total += len(dups)
    print("TOTAL duplicates=%d" % total)
    return 0 if total == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
