#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/browser-imports-check.py
# PURPOSE: static check that the overlay defines every name the browser framework binds hard, and that
#   every class of the bundle with an imported superclass reaches NSObject or NSProxy through the overlay
# INTENT: dyld stops at the first missing name, so a browser run reports one name per launch and
#   costs a guest start each time; the bind table against the export tries gives the full list.
#   A stand-in class satisfies dyld by name alone: without a superclass its +alloc answers nil, so
#   no subclass of it can be instantiated and the process dies far from the cause.
# DEPENDENCIES: llvm-objdump, llvm-otool
# PUBLIC_API: browser-imports-check.py <overlay> <browser .app>; a BROWSER-IMPORTS and a
#   BROWSER-SUPERCLASSES line, exit 1 on a gap in either
# END_AI_HEADER
"""Usage: browser-imports-check.py <overlay> <browser .app>

Weak imports and names bound to weakly linked libraries may be absent and are not counted as missing
names. An absent superclass is counted even when weak: the runtime drops the subclass without a word.
An empty bundle argument prints a SKIP line; a bundle path without a framework is a failure.
"""
import glob
import mmap
import os
import struct
import subprocess
import sys


# START_KNOWN_SUPERCLASSES
# Contract: (class, imported superclass) -> why the chain stays broken. Every entry is printed on every
# run; an entry whose chain has become whole fails the check until it is removed.
KNOWN = {
    ("GlassFrameBackgroundView", "NSGlassEffectView"):
        "a macOS 26 class with no implementation in the tree; the guest reports an older system",
    ("HDRCopierLayer", "CAMetalLayer"):
        "the implementation in the tree needs the real CALayer and Metal, both are stand-ins here",
}
# END_KNOWN_SUPERCLASSES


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


# START_MACHO
# Contract: slot(address) says what the pointer stored there refers to: None for a null pointer,
# ("local", address) inside the image, ("import", install name or None for a flat lookup, symbol, weak).
# Both fixup formats are read: chained fixups are decoded here (the large browser image has millions of
# them), opcode binds come from llvm-objdump.
MAGIC64 = b"\xcf\xfa\xed\xfe"


class MachO:
    def __init__(self, path):
        self.path = path
        with open(path, "rb") as f:
            self.data = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
        if self.data[:4] != MAGIC64:
            sys.exit(f"BROWSER-SUPERCLASSES FAIL not a thin 64-bit image: {path}")
        self.segments, self.sections, self.base, self.chained = [], {}, 0, None
        self.deps, self.fixups = None, None
        off = 32
        for _ in range(struct.unpack_from("<I", self.data, 16)[0]):
            cmd, size = struct.unpack_from("<II", self.data, off)
            if cmd == 0x19:  # LC_SEGMENT_64
                seg = self.data[off + 8:off + 24].rstrip(b"\0")
                vmaddr, _, fileoff, filesize = struct.unpack_from("<QQQQ", self.data, off + 24)
                self.segments.append((vmaddr, filesize, fileoff))
                if seg == b"__TEXT":
                    self.base = vmaddr
                for i in range(struct.unpack_from("<I", self.data, off + 64)[0]):
                    s = off + 72 + 80 * i
                    name = self.data[s:s + 16].rstrip(b"\0").decode()
                    self.sections[name] = struct.unpack_from("<QQ", self.data, s + 32)
            elif cmd == 0x80000034:  # LC_DYLD_CHAINED_FIXUPS
                self.chained = struct.unpack_from("<I", self.data, off + 8)[0]
            off += size

    def dependencies(self):
        if self.deps is None:
            self.deps = [(c, n) for c, n in dylibs(self.path) if c != "LC_ID_DYLIB"]
        return self.deps

    def offset(self, addr):
        for vmaddr, filesize, fileoff in self.segments:
            if vmaddr <= addr < vmaddr + filesize:
                return fileoff + addr - vmaddr
        sys.exit(f"BROWSER-SUPERCLASSES FAIL address {addr:#x} is outside {self.path}")

    def u32(self, addr):
        return struct.unpack_from("<I", self.data, self.offset(addr))[0]

    def u64(self, addr):
        return struct.unpack_from("<Q", self.data, self.offset(addr))[0]

    def string(self, addr):
        start = self.offset(addr)
        return self.data[start:self.data.find(b"\0", start)].decode(errors="replace")

    def load_chained(self):
        head = self.chained
        starts, imports, symbols, count, form, compressed = struct.unpack_from("<6I", self.data, head + 4)
        starts += head
        pointer = set()
        for i in range(struct.unpack_from("<I", self.data, starts)[0]):
            seg = struct.unpack_from("<I", self.data, starts + 4 + 4 * i)[0]
            if seg:
                pointer.add(struct.unpack_from("<H", self.data, starts + seg + 6)[0])
        if not pointer <= {2, 6} or len(pointer) > 1 or form not in (1, 2, 3) or compressed:
            sys.exit(f"BROWSER-SUPERCLASSES FAIL unsupported chained fixups in {self.path}: "
                     f"pointer formats {sorted(pointer)}, import format {form}")
        table = []
        for i in range(count):
            if form == 3:
                v = struct.unpack_from("<Q", self.data, head + imports + 16 * i)[0]
                ordinal, weak, name = v & 0xffff, v >> 16 & 1, v >> 32
                ordinal -= 0x10000 if ordinal > 0xfff0 else 0
            else:
                v = struct.unpack_from("<I", self.data, head + imports + (4 if form == 1 else 8) * i)[0]
                ordinal, weak, name = v & 0xff, v >> 8 & 1, v >> 9
                ordinal -= 0x100 if ordinal > 0xf0 else 0
            start = head + symbols + name
            table.append((ordinal, bool(weak), self.data[start:self.data.find(b"\0", start)].decode()))
        self.fixups = (table, 6 in pointer)

    def load_opcodes(self):
        short = {os.path.basename(n).split(".")[0]: n for _, n in self.dependencies()}
        self.fixups = {}
        for line in tool("llvm-objdump", "--macho", "--bind", self.path):
            f = line.split()
            if len(f) >= 7 and f[2].startswith("0x"):
                self.fixups[int(f[2], 16)] = ("import", short.get(f[5]), f[6], "(weak import)" in line)

    def slot(self, addr):
        if self.fixups is None:
            self.load_chained() if self.chained else self.load_opcodes()
        if not self.chained:
            if addr in self.fixups:
                return self.fixups[addr]
            raw = self.u64(addr)
            return ("local", raw) if raw else None
        raw = self.u64(addr)
        if not raw:
            return None
        table, relative = self.fixups
        if raw >> 63:
            ordinal, weak, symbol = table[raw & 0xffffff]
            deps = self.dependencies()
            return ("import", deps[ordinal - 1][1] if ordinal > 0 else None, symbol, weak)
        target = raw & 0xfffffffff
        return ("local", target + self.base if relative else target)
# END_MACHO


# START_CLASS_METADATA
def class_ro(image, cls):
    """address of the read-only record of the class at cls (the low bits of the data pointer are flags)"""
    data = image.slot(cls + 32)
    return data[1] & ~7 if data and data[0] == "local" else None


def class_name(image, cls):
    ro = class_ro(image, cls)
    name = image.slot(ro + 24) if ro else None
    return image.string(name[1]) if name and name[0] == "local" else f"<unnamed at {cls:#x}>"


def root_shape(image, cls):
    """how a root class that is neither NSObject nor NSProxy looks: a stand-in is named as such"""
    ro = class_ro(image, cls)
    if not ro or not image.u32(ro) & 2 or image.u32(ro + 8):  # RO_ROOT, instanceSize
        return ""
    meta = image.slot(cls)
    meta_ro = class_ro(image, meta[1]) if meta and meta[0] == "local" else None
    methods = image.slot(meta_ro + 32) if meta_ro else None
    own = []
    if methods and methods[0] == "local" and not image.u32(methods[1]) & 0x80000000:
        for i in range(image.u32(methods[1] + 4)):
            name = image.slot(methods[1] + 8 + 24 * i)
            own.append(image.string(name[1]) if name and name[0] == "local" else "")
    return " (stand-in: RO_ROOT, instanceSize 0%s)" % (", own +alloc" if "alloc" in own else "")
# END_CLASS_METADATA


# START_DEFINITION
def definition(overlay, install, symbol, cache, seen=None):
    """(install name, image, address) that dyld reaches for symbol through install, or None"""
    seen = set() if seen is None else seen
    path = overlay + install
    if install in seen or not os.path.exists(path):
        return None
    seen.add(install)
    if install not in cache:
        own, renamed = {}, set()
        for line in tool("llvm-objdump", "--macho", "--exports-trie", path):
            f = line.split()
            if len(f) > 1 and f[0].startswith("0x"):
                own[f[1]] = int(f[0], 16)
            elif len(f) > 1 and f[0] == "[re-export]":
                renamed.add(f[1])
        cache[install] = (MachO(path), own, renamed)
    image, own, renamed = cache[install]
    if symbol in own:
        return install, image, image.base + own[symbol]
    for cmd, dep in image.dependencies():
        if cmd == "LC_REEXPORT_DYLIB" or symbol in renamed:
            found = definition(overlay, dep, symbol, cache, seen)
            if found:
                return found
    return None


def flat_definition(overlay, image, symbol, cache):
    """a flat lookup: the first of the image and its dependencies, breadth first, that reaches symbol"""
    todo, seen = [n for _, n in dylibs(image.path)], set()  # its own install name included
    while todo:
        install = todo.pop(0)
        if install in seen:
            continue
        seen.add(install)
        found = definition(overlay, install, symbol, cache)
        if found:
            return found
        if install in cache:
            todo += [n for _, n in cache[install][0].dependencies()]
    return None
# END_DEFINITION


# START_SUPERCLASS_CHAIN
ROOTS = ("NSObject", "NSProxy")
PREFIX = "_OBJC_CLASS_$_"


def broken_chain(overlay, image, ref, cache):
    """None when the superclass reference ref of a class in image leads to NSObject or NSProxy, else why"""
    where, seen = image.path, set()
    while True:
        if ref[0] == "import":
            _, install, symbol, weak = ref
            if symbol in (PREFIX + r for r in ROOTS):
                return None
            found = (definition(overlay, install, symbol, cache) if install
                     else flat_definition(overlay, image, symbol, cache))
            if not found:
                return "no image of the overlay defines %s as imported from %s%s" % (
                    symbol, install or "a flat lookup", " (weak import: the class is dropped at load)" if weak else "")
            where, image, cls = found
        else:
            cls = ref[1]
        if (where, cls) in seen:
            return f"the chain loops in {where}"
        seen.add((where, cls))
        ref = image.slot(cls + 8)
        if ref is None:
            name = class_name(image, cls)
            return None if name in ROOTS else f"root class {name} in {where}{root_shape(image, cls)}"
# END_SUPERCLASS_CHAIN


# START_BUNDLE_CLASSES
def bundle_images(app):
    """the 64-bit images of the bundle that define ObjC classes"""
    for directory, subdirs, files in os.walk(app):
        subdirs.sort()
        for name in sorted(files):
            path = os.path.join(directory, name)
            if os.path.islink(path) or not os.path.isfile(path):
                continue
            with open(path, "rb") as f:
                if f.read(4) != MAGIC64:
                    continue
            image = MachO(path)
            if "__objc_classlist" in image.sections:
                yield image


def superclasses(overlay, app):
    """verdict of the class chains: 0 when every chain is whole or listed in KNOWN"""
    cache, results, images, imported = {}, {}, 0, 0
    for image in bundle_images(app):
        images += 1
        start, size = image.sections["__objc_classlist"]
        for entry in range(start, start + size, 8):
            cls = image.slot(entry)[1]
            ref = image.slot(cls + 8)
            # a superclass from a library of the bundle itself is checked in that library
            if not ref or ref[0] != "import" or (ref[1] or "").startswith("@"):
                continue
            imported += 1
            key = (class_name(image, cls), ref[2][len(PREFIX):] if ref[2].startswith(PREFIX) else ref[2])
            if key not in results:
                results[key] = (broken_chain(overlay, image, ref, cache), os.path.basename(image.path))
    broken = known = 0
    for (cls, sup), (why, app_image) in sorted(results.items()):
        reason = KNOWN.get((cls, sup))
        if why and reason:
            known += 1
            print(f"  superclass known {cls} : {sup} [{app_image}]: {why}; kept because {reason}")
        elif why:
            broken += 1
            print(f"  superclass broken {cls} : {sup} [{app_image}]: {why}")
        elif reason:
            broken += 1
            print(f"  superclass stale exception {cls} : {sup}: the chain is whole, remove it from KNOWN")
    if imported == 0:
        print("BROWSER-SUPERCLASSES FAIL no class with an imported superclass: nothing was checked")
        return 1
    print(f"BROWSER-SUPERCLASSES {'FAIL' if broken else 'ok'} images={images} imported={imported} "
          f"broken={broken} known={known}")
    return 1 if broken else 0
# END_BUNDLE_CLASSES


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
    return 1 if superclasses(overlay, app) or missing else 0


if __name__ == "__main__":
    sys.exit(main())
