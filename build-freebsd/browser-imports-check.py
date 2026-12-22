#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/browser-imports-check.py
# PURPOSE: static check that the overlay defines every name the browser framework binds hard
# INTENT: dyld stops at the first missing name, so a browser run reports one name per launch and
#   costs a guest start each time; the bind table against the export tries gives the full list.
# DEPENDENCIES: llvm-objdump, llvm-otool
# PUBLIC_API: browser-imports-check.py <overlay> <browser .app>; one BROWSER-IMPORTS line, exit 1 on a gap
# END_AI_HEADER
"""Usage: browser-imports-check.py <overlay> <browser .app>

Weak imports and names bound to weakly linked libraries may be absent and are not counted.
An empty bundle argument prints a SKIP line; a bundle path without a framework is a failure.
"""
import glob
import os
import subprocess
import sys


def tool(*argv):
    r = subprocess.run(argv, capture_output=True, text=True, errors="replace")
    if r.returncode != 0:
        sys.exit(f"BROWSER-IMPORTS FAIL cannot read {argv[-1]}: {r.stderr.strip()[:200]}")
    return r.stdout.splitlines()


# START_LOAD_COMMANDS
def dylibs(path):
    """[(load command, install name)] of an image, in load-command order."""
    out, cmd = [], None
    for line in tool("llvm-otool", "-l", path):
        f = line.split()
        if len(f) == 2 and f[0] == "cmd":
            cmd = f[1]
        elif len(f) > 1 and f[0] == "name" and cmd and cmd.endswith("_DYLIB"):
            out.append((cmd, f[1]))
    return out
# END_LOAD_COMMANDS


# START_EXPORTS
def exports(overlay, name, memo):
    """Names reachable through an install name, re-exported images included; None when it is absent."""
    if name in memo:
        return memo[name]
    memo[name] = None
    path = overlay + name
    if not os.path.exists(path):
        return None
    own = set()
    for line in tool("llvm-objdump", "--macho", "--exports-trie", path):
        f = line.split()
        if len(f) > 1 and (f[0].startswith("0x") or f[0] == "[re-export]"):
            own.add(f[1])
    memo[name] = own
    for cmd, dep in dylibs(path):
        if cmd == "LC_REEXPORT_DYLIB":
            own |= exports(overlay, dep, memo) or set()
    return own
# END_EXPORTS


# START_BINDS
def binds(framework):
    """{library short name: names bound hard}, from the chained fixups."""
    need = {}
    for line in tool("llvm-objdump", "--macho", "--dyld-info", framework):
        f = line.split()
        if "bind" not in f or line.rstrip().endswith("(weak import)"):
            continue
        lib, name = f[f.index("bind") + 2:][:2]
        need.setdefault(lib, set()).add(name)
    return need
# END_BINDS


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    overlay, app = sys.argv[1:]
    if not app:
        print("BROWSER-IMPORTS SKIP no browser bundle given")
        return 0
    found = glob.glob(glob.escape(app) + "/Contents/Frameworks/*.framework/Versions/[0-9]*/*Framework")
    if len(found) != 1:
        print(f"BROWSER-IMPORTS FAIL {len(found)} browser frameworks under {app}")
        return 1
    libs = {os.path.basename(name).split(".")[0]: (cmd, name) for cmd, name in dylibs(found[0])}
    memo, total, missing = {}, 0, []
    for lib, names in sorted(binds(found[0]).items()):
        if lib not in libs:
            print(f"BROWSER-IMPORTS FAIL binds name a library the framework does not load: {lib}")
            return 1
        cmd, install = libs[lib]
        if cmd == "LC_LOAD_WEAK_DYLIB":
            continue
        total += len(names)
        have = exports(overlay, install, memo)
        if have is None:
            missing.append(f"{install} (no such image, {len(names)} names)")
        else:
            missing += [f"{install} {n}" for n in sorted(names - have)]
    if total == 0:
        print("BROWSER-IMPORTS FAIL the bind table is empty: nothing was checked")
        return 1
    for m in missing:
        print("  missing " + m)
    print(f"BROWSER-IMPORTS {'FAIL' if missing else 'ok'} names={total} missing={len(missing)}")
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main())
