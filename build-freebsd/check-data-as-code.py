#!/usr/bin/env python3
"""check-data-as-code.py -- fail if a generated stub dylib exports DATA as a code stub.

A stub generator that does not know a symbol is data emits `xorl %eax,%eax; ret`
for it. A consumer that binds the name through a non-lazy pointer then reads
code bytes as an object (a class, a block isa, a constant). This happened with
_vm_page_size, with the OpenDirectory classes, and with the ObjC class stubs of
the stub frameworks. This check catches the class of bug at build time.

A symbol exported from `__TEXT,__text` of a stub image is an offender when it is
really data, by any of these rules:
  a  ObjC metadata: _OBJC_CLASS_$_*, _OBJC_METACLASS_$_*, _OBJC_IVAR_$_*,
     _OBJC_EHTYPE_$_*
  b  known data names: _NSConcrete* / __NSConcrete* (block isa objects), the
     constant prefixes the generators treat as data (_kCG _kCM _kCA _kCV _kCI
     _kMT _kOD _kSec _kCF ...), _vm_page_*, __DefaultRuneLocale, _environ, ...
  c  consumer evidence: every consuming image (a Mach-O that loads the stub)
     binds the symbol only through non-lazy pointers (__got, __data, __const,
     __objc_* ... : no __stubs entry and no lazy pointer calls it)
  e  the name is listed in stub-data-names.txt: measured to be data against some
     consumer earlier (a name that is data in one stub image is data in all of them)
  d  a provider dylib on disk (a library the stub re-exports or loads, plus
     the libSystem re-export closure) defines the same name in a __DATA section
Rules a and b are suppressed when a provider defines the name in __TEXT,__text
(then it is a real function with an unlucky name). Rule c is suppressed the same
way and by the allow list (--allow FILE, `symbol  reason` per line).

A consumer names its provider by load path (dyld ignores the install id), so a stub
is matched by its path under the overlay, or by the path after `=` in --stub FILE=PATH
(for a freshly built image that is not installed yet).

Stubs: the images the TREE declares in stub-data-images.txt (this script's directory),
resolved under <overlay>, plus every path given with --stub. The list is not a scan
of the overlay on purpose: what is installed on one host does not change what the
tree declares, so the list -- and what build-stub-data re-emits -- is the same on
every host.
An image whose installed copy is absent from this overlay is skipped; the tree list
alone decides which images are stubs. --write-stub-list refreshes the tree list from
the current overlay (declared list plus every image the old shape scan finds), so a
new stub is recorded in the tree deliberately. Backups (*.bak, *.pre-*,
*.baseline-*, ...) are skipped. Consumers: every --consumer path, plus every overlay
image that loads a stub.

Usage: check-data-as-code.py --overlay DIR [--consumer PATH ...] [--stub FILE[=LOADPATH] ...]
                             [--allow FILE] [--stub-list FILE] [--list-stubs]
                             [--write-stub-list FILE]
Exit 1 and the list of offenders on any violation.
"""
import argparse
import bisect
import concurrent.futures
import mmap
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import image_owners  # noqa: E402
from stub_data_rules import OBJC, BLOCKS, DATA_NAMES, LISTED, run_tool  # noqa: E402

MH_MAGIC_64 = 0xFEEDFACF
LC_SEGMENT_64 = 0x19
LC_ID_DYLIB = 0xD
LOAD_CMDS = {0xC: "load", 0x80000018: "weak", 0x8000001F: "reexport", 0x80000023: "upward"}
LC_DYLD_CHAINED_FIXUPS = 0x80000034

SKIP_NAME = re.compile(r"\.(bak|orig|old|save)$|\.bak|\.pre-|\.baseline-|\.objc\.|~$")
NONLAZY_GOT = ("__got", "__auth_got", "__la_symbol_ptr", "__nl_symbol_ptr", "__auth_ptr")
# the tree's stub set: install paths, one per line, committed in the repo. It, not the
# installed image's shape, decides what is a stub (see the module docstring).
STUB_LIST = os.path.join(os.path.dirname(os.path.abspath(__file__)), "stub-data-images.txt")
STUB_LIST_HEAD = """\
# stub-data-images.txt -- the stub images this tree ships, one overlay-relative install
# path per line. check-data-as-code.py --list-stubs prints these (resolved under the
# overlay), and build-stub-data.sh re-emits them, so the set does not depend on the
# shape of whatever image is installed right now. An image that a build script
# installs is not listed here (re-emitting it would overwrite it with no-ops):
# a stand-in of that kind goes to stub-owned-images.txt, which the data check
# also reads. image_owners.py --check enforces it.
# Refresh deliberately with check-data-as-code.py --write-stub-list; hand-add a tree
# stub the shape scan cannot see.
"""


def run(*a):
    r = run_tool(a)
    return r.stdout


def job_count():
    """images read at once: one a CPU, JOBS may only lower that"""
    cpus = os.cpu_count() or 1
    env = os.environ.get("JOBS", "")
    return max(1, min(int(env), cpus)) if env.isdigit() else cpus


def is_macho(path):
    try:
        with open(path, "rb") as f:
            return struct.unpack("<I", f.read(4))[0] == MH_MAGIC_64
    except (OSError, struct.error):
        return False


FAT_MAGIC = 0xCAFEBABE
FAT_MAGIC_64 = 0xCAFEBABF
CPU_TYPE_X86_64 = 0x01000007


def thin_slice(d):
    """Offset of the x86_64 slice inside a universal (fat) Mach-O buffer, else 0.

    A fat image starts with a big-endian fat header, not a mach header; reading
    ncmds at offset 16 of it walks garbage load commands and ends in a
    struct.error (the libSystem.B.dylib crash). Only the host slice is
    interesting here: the load commands of other architectures name their own
    libraries.
    """
    if len(d) < 8:
        return 0
    magic = struct.unpack_from(">I", d, 0)[0]
    if magic == FAT_MAGIC:
        nfat, entry, wide = struct.unpack_from(">I", d, 4)[0], 8, False
    elif magic == FAT_MAGIC_64:
        nfat, entry, wide = struct.unpack_from(">I", d, 4)[0], 8, True
    else:
        return 0
    for i in range(nfat):
        if wide:
            cpu, _sub, off = struct.unpack_from(">iiQ", d, entry + i * 32)[0:3]
        else:
            cpu, _sub, off = struct.unpack_from(">iiI", d, entry + i * 20)[0:3]
        if cpu == CPU_TYPE_X86_64:
            return off
    return 0


def header(path):
    """(install_id, [(kind, name)], [segments], [sections]) from the load commands."""
    with open(path, "rb") as f:
        d = f.read(1 << 20)
    # START_FAT_HEADER
    # contract: a universal image is parsed through its host (x86_64) slice;
    # a thin image is parsed from offset 0 as before.
    d = d[thin_slice(d):]
    # END_FAT_HEADER
    ncmds = struct.unpack_from("<I", d, 16)[0]
    ident, libs, segs, sects = None, [], [], []
    off = 32
    for _ in range(ncmds):
        cmd, cs = struct.unpack_from("<II", d, off)
        if cmd in LOAD_CMDS or cmd == LC_ID_DYLIB:
            so = struct.unpack_from("<I", d, off + 8)[0]
            nm = d[off + so:off + cs].split(b"\0")[0].decode(errors="replace")
            if cmd == LC_ID_DYLIB:
                ident = nm
            else:
                libs.append((LOAD_CMDS[cmd], nm))
        off += cs
    return ident, libs


def macho_layout(mm):
    """Segments and sections of a mapped Mach-O: (segments, sections)."""
    ncmds = struct.unpack_from("<I", mm, 16)[0]
    off = 32
    segs, sects, chained = [], [], None
    for _ in range(ncmds):
        cmd, cs = struct.unpack_from("<II", mm, off)
        if cmd == LC_SEGMENT_64:
            name = mm[off + 8:off + 24].split(b"\0")[0].decode()
            vmaddr, vmsize, fileoff, filesize, _mp, _ip, nsects, _fl = struct.unpack_from(
                "<QQQQiiII", mm, off + 24)
            segs.append((name, vmaddr, vmsize, fileoff, filesize))
            so = off + 72
            for _s in range(nsects):
                sn = mm[so:so + 16].split(b"\0")[0].decode()
                sg = mm[so + 16:so + 32].split(b"\0")[0].decode()
                addr, size = struct.unpack_from("<QQ", mm, so + 32)
                sects.append((addr, addr + size, sg, sn))
                so += 80
        elif cmd == LC_DYLD_CHAINED_FIXUPS:
            chained = struct.unpack_from("<II", mm, off + 8)
        off += cs
    sects.sort()
    return segs, sects, chained


class Section:
    def __init__(self, sects):
        self.sects = sects
        self.starts = [s[0] for s in sects]

    def at(self, addr):
        i = bisect.bisect_right(self.starts, addr) - 1
        if i >= 0 and addr < self.sects[i][1]:
            return self.sects[i][2], self.sects[i][3]
        return None, None


def nm_defined(path):
    """name -> (segment, section) of every exported defined symbol."""
    out = {}
    for l in run("llvm-nm", "-m", "--defined-only", "-U", path).splitlines():
        m = re.match(r"^[0-9a-f]+ \((\S+),(\S+)\) (external|non-external) (\S.*)$", l)
        if m and m.group(3) == "external":
            out[m.group(4).split(" ")[0]] = (m.group(1), m.group(2))
    return out


def reexports_of(path):
    return [n for k, n in header(path)[1] if k == "reexport"]


def text_size_per_symbol(path, syms):
    n = sum(1 for v in syms.values() if v == ("__TEXT", "__text"))
    if not n:
        return None
    for l in run("llvm-objdump", "--macho", "--section-headers", path).splitlines():
        m = re.match(r"\s*\d+\s+__text\s+([0-9a-f]+)", l)
        if m:
            return int(m.group(1), 16) / n
    return None


def discover_stubs(overlay):
    roots = [os.path.join(overlay, "usr/lib"),
             os.path.join(overlay, "System/Library/Frameworks"),
             os.path.join(overlay, "System/Library/PrivateFrameworks")]
    images, stubs = [], {}
    for root in roots:
        for dp, dn, fn in os.walk(root):
            for f in fn:
                p = os.path.join(dp, f)
                if os.path.islink(p) or not os.path.isfile(p) or SKIP_NAME.search(f):
                    continue
                if os.path.getsize(p) > (256 << 10) or not is_macho(p):
                    continue
                images.append(p)
    for p in sorted(images):
        syms = nm_defined(p)
        avg = text_size_per_symbol(p, syms)
        # the generated wrappers are stubs by construction even when they carry real
        # (root class) methods that raise the average above the stub-shaped threshold
        generated = re.search(r"(Extras|suppl|cg-supl)\.dylib$", p)
        if generated or (avg is not None and avg <= 48):
            stubs[p] = syms
    return stubs


def tree_stub_images(overlay, list_file=STUB_LIST):
    """The stub images the tree declares in list_file, resolved under the overlay.

    The shape of the installed image is not consulted: only presence (an image the
    overlay does not have cannot be rebuilt here) plus Mach-O and backup filters. That
    keeps the list identical on every host after a stub is replaced by a real image.
    """
    out = []
    try:
        with open(list_file) as f:
            lines = f.readlines()
    except OSError:
        return out
    for l in lines:
        rel = l.strip()
        if not rel or rel.startswith("#"):
            continue
        p = os.path.join(overlay, rel.lstrip("/"))
        if os.path.islink(p) or not os.path.isfile(p) or SKIP_NAME.search(os.path.basename(p)):
            continue
        if not is_macho(p):
            continue
        out.append(p)
    return sorted(out)


def write_stub_list(path, overlay, list_file=STUB_LIST):
    """Write the tree stub list: the declared list plus every image the shape scan finds."""
    paths = set(tree_stub_images(overlay, list_file)) | set(discover_stubs(overlay))
    # the shape scan also finds stand-ins that a script builds: those never go back to the generator
    paths -= {os.path.join(overlay, p.lstrip("/")) for p in image_owners.owners()}
    with open(path, "w") as f:
        f.write(STUB_LIST_HEAD)
        for p in sorted(paths):
            f.write("/" + os.path.relpath(p, overlay) + "\n")
    return 0


def all_macho(overlay):
    out = []
    for root in ("usr/lib", "System/Library/Frameworks", "System/Library/PrivateFrameworks"):
        for dp, dn, fn in os.walk(os.path.join(overlay, root)):
            for f in fn:
                p = os.path.join(dp, f)
                if os.path.islink(p) or not os.path.isfile(p) or SKIP_NAME.search(f):
                    continue
                if is_macho(p):
                    out.append(p)
    return out


# ---------------------------------------------------------------- consumer binds

def chained_binds(path):
    """yield (ordinal, symbol, kind) for every chained bind. kind: stub|got|data"""
    with open(path, "rb") as f:
        mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    segs, sects, chained = macho_layout(mm)
    sec = Section(sects)
    dylibs = [n for k, n in header(path)[1]]
    # slots reached by a __stubs entry: `jmp *rel32(%rip)` (ff 25)
    stub_slots = set()
    for a, b, sg, sn in sects:
        if sn == "__stubs":
            for tseg in segs:
                if tseg[1] <= a < tseg[1] + tseg[2]:
                    base = tseg[3] + (a - tseg[1])
                    for o in range(0, b - a, 6):
                        if mm[base + o] == 0xFF and mm[base + o + 1] == 0x25:
                            rel = struct.unpack_from("<i", mm, base + o + 2)[0]
                            stub_slots.add(a + o + 6 + rel)
    dataoff, _size = chained
    (_v, starts_off, imports_off, symbols_off, imports_count, imports_fmt,
     _sf) = struct.unpack_from("<IIIIIII", mm, dataoff)
    imports = []
    for i in range(imports_count):
        if imports_fmt == 1:
            v = struct.unpack_from("<I", mm, dataoff + imports_off + 4 * i)[0]
            ordn, noff = v & 0xFF, v >> 9
            if ordn >= 0xF0:
                ordn -= 256
        elif imports_fmt == 2:
            v = struct.unpack_from("<I", mm, dataoff + imports_off + 8 * i)[0]
            ordn, noff = v & 0xFF, v >> 9
            if ordn >= 0xF0:
                ordn -= 256
        else:
            v = struct.unpack_from("<Q", mm, dataoff + imports_off + 8 * i)[0]
            ordn, noff = v & 0xFFFF, v >> 32
            if ordn >= 0xFFF0:
                ordn -= 65536
        e = mm.find(b"\0", dataoff + symbols_off + noff)
        imports.append((ordn, bytes(mm[dataoff + symbols_off + noff:e]).decode(errors="replace")))
    seg_count = struct.unpack_from("<I", mm, dataoff + starts_off)[0]
    base_vm = segs[0][1]
    res = {}  # (ordinal-name, symbol) -> set(kinds)
    for si in range(seg_count):
        so = struct.unpack_from("<I", mm, dataoff + starts_off + 4 + 4 * si)[0]
        if not so:
            continue
        sb = dataoff + starts_off + so
        _sz, page_size, pfmt, seg_off, _mx, page_count = struct.unpack_from("<IHHQIH", mm, sb)
        if pfmt not in (2, 6):
            raise SystemExit(f"{path}: chained pointer format {pfmt} not handled")
        for pi in range(page_count):
            ps = struct.unpack_from("<H", mm, sb + 22 + 2 * pi)[0]
            if ps == 0xFFFF:
                continue
            addr = base_vm + seg_off + pi * page_size + ps
            # file offset: the segment containing addr
            for sname, vm, vsz, fo, fsz in segs:
                if vm <= addr < vm + vsz:
                    foff = fo + (addr - vm)
                    seg_delta = fo - vm
                    break
            else:
                continue
            while True:
                v = struct.unpack_from("<Q", mm, foff)[0]
                if v >> 63:
                    idx = v & 0xFFFFFF
                    ordn, sym = imports[idx]
                    sg, sn = sec.at(addr)
                    if sn in NONLAZY_GOT:
                        kind = "stub" if addr in stub_slots else "got"
                    else:
                        kind = "data"
                    lib = dylibs[ordn - 1] if 1 <= ordn <= len(dylibs) else None
                    res.setdefault((lib, sym), set()).add((kind, sn))
                nxt = (v >> 51) & 0xFFF
                if not nxt:
                    break
                foff += nxt * 4
                addr += nxt * 4
    mm.close()
    return res


def opcode_binds(path):
    res = {}
    for flag, lazy in (("--bind", False), ("--lazy-bind", True)):
        out = run("llvm-objdump", "--macho", flag, path)
        for l in out.splitlines():
            f = l.split()
            # segment section address type addend dylib symbol
            if len(f) >= 7 and f[2].startswith("0x"):
                sn, lib, sym = f[1], f[5], f[6]
                kind = "stub" if lazy else ("got" if sn in NONLAZY_GOT else "data")
                res.setdefault((lib, sym), set()).add((kind, sn))
    return res


def consumer_binds(path):
    with open(path, "rb") as f:
        mm = mmap.mmap(f.fileno(), 0, access=mmap.ACCESS_READ)
    chained = macho_layout(mm)[2]
    mm.close()
    return chained_binds(path) if chained else opcode_binds(path)


# ---------------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--overlay", default=os.environ.get("DARLING_OVERLAY"))
    ap.add_argument("--consumer", action="append", default=[])
    ap.add_argument("--stub", action="append", default=[])
    ap.add_argument("--allow")
    ap.add_argument("--stub-list", default=STUB_LIST,
                    help="the tree's stub set (default: stub-data-images.txt next to this script)")
    ap.add_argument("--list-stubs", action="store_true")
    ap.add_argument("--write-stub-list", metavar="FILE",
                    help="write the tree stub list (declared set plus the shape scan) to FILE and exit")
    ap.add_argument("--emit-data", help="write every offending symbol name to FILE (generators read it)")
    ap.add_argument("--no-discover", action="store_true")
    a = ap.parse_args()
    if not a.overlay:
        sys.exit("check-data-as-code: --overlay (or DARLING_OVERLAY) required")
    ov = a.overlay.rstrip("/")
    allow = {}
    here = os.path.dirname(os.path.abspath(__file__))
    if not a.allow and os.path.exists(os.path.join(here, "data-as-code-allow.txt")):
        a.allow = os.path.join(here, "data-as-code-allow.txt")
    app = os.environ.get("CHROME_APP")
    if app and not a.consumer:
        import glob
        a.consumer += glob.glob(os.path.join(
            app, "Contents/Frameworks/*.framework/Versions/Current/*Framework"))
        a.consumer += glob.glob(os.path.join(app, "Contents/MacOS/*"))
        src = os.environ.get("DARLING_SRC_DIR")
        if src and os.path.exists(os.path.join(src, "tests/chrome-macho")):
            a.consumer.append(os.path.join(src, "tests/chrome-macho"))
        a.consumer = [p for p in a.consumer if is_macho(p)]
    if a.allow:
        for l in open(a.allow):
            f = l.split(None, 1)
            if f and not f[0].startswith("#"):
                allow[f[0]] = f[1].strip() if len(f) > 1 else ""

    if a.write_stub_list:
        return write_stub_list(a.write_stub_list, ov, a.stub_list)

    # the list of stubs is the tree's (stub-data-images.txt), never a scan of the overlay:
    # an image replaced by a real one is still a stub here and is re-emitted again
    # START_STANDIN_COVERAGE
    # stand-ins with their own builder are checked like the generated ones (the generator skips them)
    declared = [] if a.no_discover else [
        p for f in (a.stub_list, image_owners.owned_list(a.stub_list)) for p in tree_stub_images(ov, f)]
    # END_STANDIN_COVERAGE
    loadpath = {}   # stub file -> the path consumers load it by (dyld uses the path, not the id)
    for spec in a.stub:
        p, _, lp = spec.partition("=")
        declared.append(p)
        if lp:
            loadpath[p] = lp
    declared = list(dict.fromkeys(declared))
    if a.list_stubs:   # the paths are the answer: no image is read for it
        for p in sorted(declared):
            print(p)
        return 0
    # images are read side by side; what is decided from them, and printed, stays in the order below
    pool = concurrent.futures.ThreadPoolExecutor(max_workers=job_count())
    stubs = dict(zip(declared, pool.map(nm_defined, declared)))

    # names by which a consumer's load command refers to each stub
    names = {}
    for p in stubs:
        rel = loadpath.get(p) or "/" + os.path.relpath(p, ov)
        names.setdefault(rel, set()).add(p)
        names.setdefault("@base:" + os.path.basename(rel).split(".")[0], set()).add(p)

    # consumers: explicit plus every overlay image that loads a stub
    consumers = list(a.consumer)
    for p in all_macho(ov):
        if p in stubs or p in consumers:
            continue
        if any(n in names for k, n in header(p)[1]):
            consumers.append(p)
    # provider cache
    prov_cache = {}

    def provider_syms(path):
        if path not in prov_cache:
            prov_cache[path] = nm_defined(path) if os.path.exists(path) else {}
        return prov_cache[path]

    libsys = os.path.join(ov, "usr/lib/libSystem.B.dylib")
    closure = [ov + n for n in reexports_of(libsys)] if os.path.exists(libsys) else []

    def providers_for(stub):
        out = list(closure)
        for k, n in header(stub)[1]:
            cand = ov + n
            if os.path.exists(cand) and cand not in stubs:
                out.append(cand)
        return out

    wanted = list(dict.fromkeys(p for stub in stubs for p in providers_for(stub) if os.path.exists(p)))
    prov_cache.update(zip(wanted, pool.map(nm_defined, wanted)))

    # consumer evidence: (stub, symbol) -> {consumer: kinds}
    evidence = {}
    for c, binds in zip(consumers, pool.map(consumer_binds, consumers)):
        for (lib, sym), kinds in binds.items():
            if lib is None:
                continue
            tgt = names.get(lib)
            if tgt is None:
                tgt = names.get("@base:" + os.path.basename(lib).split(".")[0]) if "/" not in lib else None
            for s in tgt or ():
                evidence.setdefault((s, sym), {})[c] = {k for k, _ in kinds}

    offenders = []
    for stub, syms in sorted(stubs.items()):
        provs = providers_for(stub)
        for sym, (sg, sn) in sorted(syms.items()):
            if (sg, sn) != ("__TEXT", "__text"):
                continue
            pdefs = [(p, provider_syms(p).get(sym)) for p in provs]
            pdefs = [(p, v) for p, v in pdefs if v]
            if any(v == ("__TEXT", "__text") for p, v in pdefs):
                continue  # a real function with that name
            why = []
            if OBJC.match(sym):
                why.append("a: ObjC class/ivar/ehtype symbol")
            if BLOCKS.match(sym) or DATA_NAMES.match(sym):
                if not OBJC.match(sym):
                    why.append("b: known data name")
            if sym in LISTED and sym not in allow and not why:
                why.append("e: listed in stub-data-names.txt (measured data elsewhere)")
            ev = evidence.get((stub, sym))
            if ev and sym not in allow:
                kinds = set().union(*ev.values())
                if "stub" not in kinds and kinds & {"got", "data"}:
                    why.append("c: bound only non-lazily (%s) by %s" % (
                        "/".join(sorted(kinds)), ", ".join(sorted(os.path.basename(x) for x in ev))))
            for p, v in pdefs:
                if v[0].startswith("__DATA") or v[1] in ("__data", "__const", "__common", "__bss"):
                    why.append("d: provider %s has it in %s,%s" % (os.path.basename(p), v[0], v[1]))
                    break
            if why:
                offenders.append((stub, sym, why))

    print("check-data-as-code: %d stub images, %d consumer images, overlay %s" % (
        len(stubs), len(consumers), "$DARLING_OVERLAY"))
    cur = None
    for stub, sym, why in offenders:
        if stub != cur:
            cur = stub
            print("  " + os.path.relpath(stub, ov))
        print("    OFFENDER %s  [%s]" % (sym, "; ".join(why)))
    if a.emit_data:
        with open(a.emit_data, "w") as f:
            f.write("".join(sym + "\n" for sym in sorted({s for _, s, _ in offenders})))
    nstub = len({s for s, _, _ in offenders})
    print("check-data-as-code: %s (%d offenders in %d stub images)" % (
        "FAIL" if offenders else "OK", len(offenders), nstub))
    return 1 if offenders else 0


if __name__ == "__main__":
    sys.exit(main())
