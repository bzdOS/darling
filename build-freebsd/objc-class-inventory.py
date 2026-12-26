#!/usr/bin/env python3
"""objc-class-inventory.py -- ObjC classes the Chrome run binaries import that the
staged guest images do not provide.

nm -m over the run binaries (chrome-macho, the CFT framework binary) yields every
undefined _OBJC_CLASS_$_X / _OBJC_METACLASS_$_X together with the image the
two-level bind expects it in ("(from Image)"). An expected image satisfies a class
when it exports both symbols itself or reaches them through a transitive
LC_REEXPORT_DYLIB closure. A (class, image) pair that satisfies neither half is a
missing class: that is the bind failure the canon run dies on, one symbol at a
time.

  objc-class-inventory.py --bin BIN [--bin BIN ...] --root DIR --write FILE
  objc-class-inventory.py --bin BIN [--bin BIN ...] --root DIR --check FILE

--write stores the missing pairs (class<TAB>image) with a dated header; gen-stubs
consumes the same file. --check recomputes and compares against the file:
  * a missing pair absent from the file  -> NEW-MISSING (a class appeared),
  * a file pair still missing now        -> STILL-MISSING (its stub was lost),
  * neither                              -> INVENTORY-DRIFT pass.
Exit status is the verdict.
"""
import argparse
import datetime
import os
import re
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import image_owners  # noqa: E402
from stub_data_rules import is_macho, run_gate  # noqa: E402

TOOLS = "/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin"

UNDEF_RE = re.compile(
    r"^\s*\(undefined\)\s+(weak\s+)?external\s+(_OBJC_(?:META)?CLASS_\$_\w+)"
    r"(?:\s+\(from ([^)]+)\))?\s*$")
DEFINED_RE = re.compile(r"^\s*[0-9a-fA-F]+\s+\(\S+,\S+\)\s+external\s+(\S+)")
REEXPORT_RE = re.compile(r"name (\S+) \(offset")


# START_INVENTORY_GATE
# Contract: a failed llvm tool ends the inventory with the image, code and first stderr line.
def run(*a):
    argv = list(a)
    argv[0] = shutil.which(argv[0], path=TOOLS) or argv[0]
    return run_gate(argv, env=dict(os.environ, PATH=TOOLS))
# END_INVENTORY_GATE


def undefined_classes(binary):
    """symbol -> (expected image leaf name or None, weak bind)"""
    out = {}
    for l in run("llvm-nm", "-m", binary).splitlines():
        m = UNDEF_RE.match(l)
        if m:
            out[m.group(2)] = (m.group(3), m.group(1) is not None)
    return out


class RootIndex:
    """basename -> full path, over one guest root, walked once"""

    def __init__(self, root):
        self.root = root
        self.by_base = {}
        for dirpath, _dirs, files in os.walk(root):
            for fn in files:
                p = os.path.join(dirpath, fn)
                if os.path.islink(p):
                    continue
                self.by_base.setdefault(fn, p)
        self._exports = {}

    def image(self, leaf):
        """(from X) names a leaf install name; the file may carry a dylib suffix"""
        for cand in (leaf, leaf + ".dylib", "lib" + leaf + ".dylib",
                     "lib" + leaf + ".A.dylib", "lib" + leaf + ".B.dylib"):
            p = self.by_base.get(cand)
            # a file that is not a Mach-O image is not a provider, before any tool is spawned
            if p and is_macho(p):
                return p
        return None

    def exports(self, path, depth=0):
        """external defined symbols of an image plus its re-export closure"""
        if path in self._exports:
            return self._exports[path]
        names = set()
        self._exports[path] = names
        for l in run("llvm-nm", "-m", "--defined-only", "-U", path).splitlines():
            m = DEFINED_RE.match(l)
            if m:
                names.add(m.group(1))
        if depth < 8:
            txt = run("llvm-otool", "-l", path)
            for b in re.split(r"\n(?=Load command )", txt):
                if "LC_REEXPORT_DYLIB" in b:
                    m = REEXPORT_RE.search(b)
                    if m:
                        dep = self.image(os.path.basename(m.group(1)))
                        if dep:
                            names |= self.exports(dep, depth + 1)
        return names


def compute(bins, root):
    """(strong, weak): sorted [(class, image)] pairs missing a provider. A strong
    bind fails the load ("Symbol not found ... Expected in: Image"); a weak bind
    resolves to nil, so it is reported but never blocks."""
    idx = RootIndex(root)
    for b in bins:
        # the scanned binaries are providers too: the framework satisfies its own
        # and its siblings' binds ("from Google Chrome for Testing Framework")
        idx.by_base.setdefault(os.path.basename(b), b)
    need = {}          # (class, image) -> [required symbols, weak bind]
    for b in bins:
        for sym, (img, weak) in undefined_classes(b).items():
            cls = re.sub(r"^_OBJC_(META)?CLASS_\$_", "", sym)
            key = (cls, img if img else "*flat*")
            ent = need.setdefault(key, [set(), weak])
            ent[0].add(sym)
            ent[1] = ent[1] and weak
    strong, weak = [], []
    for (cls, img), (syms, wk) in sorted(need.items()):
        ok = True
        if img == "*flat*":
            ok = False
        else:
            path = idx.image(img)
            have = idx.exports(path) if path else set()
            ok = not any(s not in have for s in syms)
        if not ok:
            (weak if wk else strong).append((cls, img))
    return strong, weak


def read_file(path):
    pairs = []
    with open(path) as f:
        for l in f:
            l = l.strip()
            if l and not l.startswith("#"):
                c, _sep, i = l.partition("\t")
                pairs.append((c, i or "*flat*"))
    return pairs


def stub_image_bases(path):
    # both stand-in lists: the generated stubs and the stand-ins with their own builder
    return {os.path.basename(l) for f in (path, image_owners.owned_list(path)) for l in image_owners.declared(f)}


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--bin", action="append", required=True,
                    help="run binary to scan (repeatable)")
    ap.add_argument("--root", required=True, help="guest root the expected images resolve in")
    g = ap.add_mutually_exclusive_group(required=True)
    g.add_argument("--write", metavar="FILE")
    g.add_argument("--check", metavar="FILE")
    ap.add_argument("--stub-images", default=os.path.join(os.path.dirname(os.path.abspath(__file__)),
                    "stub-data-images.txt"),
                    help="in --check: pairs expected in these tree stub images must be "
                         "provided by their image; pairs of any other image are the real "
                         "framework residue and never fail the check")
    a = ap.parse_args()

    strong, weak = compute(a.bin, a.root)
    if a.write:
        with open(a.write, "w") as f:
            f.write("# missing ObjC classes (strong binds only): class<TAB>expected image\n")
            f.write("# measured %s (binaries: %s); weak-missing=%d informational\n" % (
                datetime.date.today().isoformat(),
                " ".join(os.path.basename(b) for b in a.bin), len(weak)))
            for c, i in strong:
                f.write("%s\t%s\n" % (c, i))
        print("INVENTORY-WRITE strong=%d weak=%d out=%s" % (len(strong), len(weak), a.write))
        return 0

    had = set(read_file(a.check))
    now = set(strong)
    stubs = stub_image_bases(a.stub_images) if os.path.exists(a.stub_images) else set()
    lost = sorted((c, i) for c, i in (now & had) if i in stubs)
    new = sorted(now - had)
    if new or lost:
        print("INVENTORY-DRIFT fail new-missing=%d stub-lost=%d weak-missing=%d" % (
            len(new), len(lost), len(weak)))
        for c, i in (new + lost)[:10]:
            print("NEW-MISSING %s (from %s)" % (c, i) if (c, i) in new
                  else "STUB-LOST %s (from %s)" % (c, i))
        return 1
    print("INVENTORY-DRIFT pass classes=%d stub-lost=0 weak-missing=%d" % (
        len(had), len(weak)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
