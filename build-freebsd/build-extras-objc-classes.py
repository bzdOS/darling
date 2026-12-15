#!/usr/bin/env python3
"""build-extras-objc-classes.py — Control #62.

Rebuild the /usr/lib/*Extras.dylib wrappers so that _OBJC_CLASS_$_X and
_OBJC_METACLASS_$_X are exported as REAL ObjC class data (compiled root classes
with a valid isa/metaclass), not as code no-op stubs (`void X(void){}`).

Why: the Extras wrappers were generated with every missing symbol as a void
function, including ObjC class names. libobjc's readClass then read a stub's
code bytes as a class object and faulted (see Control #61). The bind is strong
(removing the names makes Chrome fail with "Symbol not found"), so the names must
be exported — as data.

Idempotent: a wrapper whose ObjC names are already data classes is rebuilt
unchanged. Reads each wrapper's own export list and re-export target.

Environment:
  DARLING_OVERLAY    — overlay dir (required)
  DARLING_BUILD_DIR  — scratch dir (required)
"""
import os
import re
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import stub_data_rules as R  # noqa: E402

OD = os.environ["DARLING_OVERLAY"]
BUILD = os.environ["DARLING_BUILD_DIR"] + "/extras-objc-classes"
EXTRAS = os.path.join(OD, "usr/lib")
OBJC = re.compile(r"_OBJC_(CLASS|METACLASS)_\$_(.+)")
TYPES = ("T", "S", "D", "t", "s", "d")


def run(cmd):
    return subprocess.run(cmd, capture_output=True, text=True)


kinds = {}   # symbol -> nm type letter, filled by exports()


def exports(path):
    out = run(["llvm-nm", "-gU", path]).stdout
    syms = []
    for line in out.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[1] in TYPES:
            syms.append(parts[2])
            kinds[parts[2]] = parts[1]
    return syms


def reexport_target(path):
    out = run(["llvm-otool", "-l", path]).stdout
    m = re.search(r"LC_REEXPORT_DYLIB.*?name (\S+)", out, re.S)
    return m.group(1) if m else None


def reexport_targets(path):
    """every LC_REEXPORT_DYLIB of the wrapper, in order (Foundation wrapper: Foundation, CoreFoundation)"""
    out = run(["llvm-otool", "-l", path]).stdout
    res = []
    for b in re.split(r"\n(?=Load command )", out):
        if "LC_REEXPORT_DYLIB" in b:
            m = re.search(r"name (\S+) \(offset", b)
            if m and m.group(1) not in res:
                res.append(m.group(1))
    return res


def build_empty_cache():
    src = os.path.join(BUILD, "empty_cache.s")
    obj = os.path.join(BUILD, "empty_cache.o")
    with open(src, "w") as f:
        f.write("\t.section\t__DATA,__data\n\t.globl\t__objc_empty_cache\n"
                "\t.p2align\t3\n__objc_empty_cache:\n\t.quad\t0\n\t.quad\t0\n")
    r = run(["clang", "-target", "x86_64-apple-macos10.12", "-c", src, "-o", obj])
    if r.returncode:
        raise SystemExit("clang failed for empty_cache.s: " + r.stderr[:300])
    return obj


def main():
    os.makedirs(BUILD, exist_ok=True)
    empty_cache = build_empty_cache()
    for fn in sorted(os.listdir(EXTRAS)):
        if not fn.endswith("Extras.dylib") or fn == "darling-extras.dylib":
            continue
        wrapper = os.path.join(EXTRAS, fn)
        syms = exports(wrapper)
        objc = [s for s in syms if OBJC.search(s)]
        if not objc:
            continue
        keep = [s for s in syms if not OBJC.search(s) and s != "__objc_empty_cache"]
        classes = sorted({OBJC.search(s).group(2) for s in objc})
        targets = reexport_targets(wrapper)
        target = targets[0] if targets else reexport_target(wrapper)
        real = OD + target if target else None
        if not real or not os.path.exists(real):
            print("SKIP", fn, real)
            continue
        # A data symbol the reexport target also defines must not be
        # shadowed: drop it, the reexport provides the symbol (one source of truth).
        real_syms = set()
        out = run(["llvm-nm", "-gU", real]).stdout
        for line in out.splitlines():
            parts = line.split()
            if len(parts) >= 3 and parts[1] in ("B", "D", "S", "T"):
                real_syms.add(parts[2])
        kept = []
        dupes_dropped = []
        for s in keep:
            k = kinds.get(s, "T")
            if k in ("S", "D", "B") and s in real_syms:
                dupes_dropped.append(s)
            else:
                kept.append(s)
        if dupes_dropped:
            print(f"  {fn}: drop B-dupes (reexport from {os.path.basename(real)}): {' '.join(dupes_dropped)}")
        keep = kept
        cpath = os.path.join(BUILD, fn + ".c")
        spath = os.path.join(BUILD, fn + ".s")
        mpath = os.path.join(BUILD, fn + ".m")
        with open(cpath, "w") as f:
            # data stays data (zero filled objects, see stub_data_rules), only code
            # symbols become functions
            for s in keep:
                if kinds.get(s, "T") in ("T", "t") and not R.is_known_data(s):
                    f.write(f"void {s[1:]}(void) {{}}\n")
        with open(spath, "w") as f:
            f.write(".text\n")
            for s in keep:
                if kinds.get(s, "T") not in ("T", "t") or R.is_known_data(s):
                    f.write("\n".join(R.data_asm(s, strings=True)) + "\n")
        with open(mpath, "w") as f:
            # Root classes with their OWN real methods (not NSObject subclasses: a dylib
            # whose metaclass import is _OBJC_METACLASS_$_NSObject is refused at load).
            # Shared with the other stub generators: stub_data_rules.classes_m.
            f.write(R.classes_m(classes))
        # (the class source above used to carry a stray, unclosed paren line here)
        objs = []
        for src, out, extra in ((spath, fn + ".s.o", []),
                                (cpath, fn + ".c.o", []),
                                (mpath, fn + ".m.o", ["-fobjc-runtime=macosx-10.12"])):
            op = os.path.join(BUILD, out)
            r = run(["clang", "-target", "x86_64-apple-macos10.12"] + extra + ["-c", src, "-o", op])
            if r.returncode:
                print("CLANG FAIL", fn, r.stderr[:200])
                objs = None
                break
            objs.append(op)
        if objs is None:
            continue
        r = run(["ld64.lld", "-dylib", "-arch", "x86_64",
                 "-platform_version", "macos", "10.12", "10.12",
                 "-install_name", "/usr/lib/" + fn,
                 # the wrapper stands in for a system framework: consumers require its compatibility version
                 "-current_version", "65535.255.255", "-compatibility_version", "65535.255.255",
                 # CoreFoundation first: the isa of a CFString constant binds to the first input defining it
                 # (re-exported when the wrapper re-exported it before: the linker keeps the first input only)
                 "-reexport_library" if R.CF_INSTALL in targets else "-needed_library", OD + R.CF_INSTALL,
                 "-syslibroot", OD,
                 "-reexport_library", real,
                 ] + [x for t in targets[1:] if t != R.CF_INSTALL and os.path.exists(OD + t)
                      for x in ("-reexport_library", OD + t)] + [
                 "-undefined", "dynamic_lookup",
                 "-o", wrapper] + objs + [empty_cache])
        if r.returncode:
            print("LD FAIL", fn, r.stderr[:300])
            continue
        print(f"rebuilt {fn}: {len(classes)} ObjC classes + {len(keep)} stub functions")


if __name__ == "__main__":
    main()
