#!/usr/bin/env python3
"""abstract-methods-check.py - which abstract methods of cocotron no class of the guest defines.

A method whose body is O2InvalidAbstractInvocation() or NSInvalidAbstractInvocation() raises an exception. That is
right in a base class and a defect in an object the guest creates: the drawing or the call that reaches it is lost.

The abstract methods come from the sources. Who inherits them comes from the built images, so that #if, categories,
and files no build script takes need no guessing. A class is open for a method when it has no subclass in the images
and the implementation it finds first, going up from itself, is an abstract one.

build-freebsd/abstract-methods.txt holds the decided cases, one a line: <class> <methods> <reason>, where the methods are
+|-selector,... or * for all of them, which is for a class no object of the guest has. A decision about a class covers
its subclasses. A method that needs no decision is an error.

Usage: abstract-methods-check.py [--overlay DIR] [--src DIR]    prints ABSTRACT-METHODS pass|FAIL classes= open= decided=
       abstract-methods-check.py --selftest                     no images, no tools
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from stub_data_rules import run_gate  # noqa: E402
IMAGES = (
    "System/Library/PrivateFrameworks/Onyx2D.framework/Versions/A/Onyx2D",
    "System/Library/Frameworks/CoreGraphics.framework/Versions/A/CoreGraphics",
    "System/Library/Frameworks/CoreText.framework/Versions/A/CoreText",
    "System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore",
    "System/Library/Frameworks/CoreData.framework/Versions/A/CoreData",
    "System/Library/Frameworks/AppKit.framework/Versions/C/AppKit",
    "System/Library/Frameworks/AppKit.framework/Versions/C/Resources/Backends/Wayland.backend/Contents/MacOS/Wayland",
)
MARK = re.compile(r"\b(?:O2|NS)InvalidAbstractInvocation\s*\(\s*\)")


# START_SOURCES
def blank(text):
    """The text with comments and strings blanked, every offset and line end kept."""
    def spaces(match):
        return re.sub(r"[^\n]", " ", match.group(0))
    return re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', spaces, text, flags=re.S)


def selector(head):
    """The selector of a method head such as "- (void) copyBitsInRect: (O2Rect) rect toPoint: (O2Point) point"."""
    flat = head[1:]
    while True:
        less = re.sub(r"\([^()]*\)", " ", flat)
        if less == flat:
            break
        flat = less
    keywords = re.findall(r"([A-Za-z_]\w*)?\s*:", flat)
    if keywords:
        return head[0] + "".join(word + ":" for word in keywords)
    names = re.findall(r"[A-Za-z_]\w*", flat)
    return head[0] + names[0] if names else None


def abstract_methods(text):
    """[(class, selector, line)] of the abstract methods in one source, and [(line, class)] of what did not parse."""
    text = blank(text)
    found, odd = [], []
    for impl in re.finditer(r"@implementation\s+(\w+)(.*?)(?=^@end\b)", text, re.S | re.M):
        body, start = impl.group(2), impl.start(2)
        at = 0
        while True:
            head = re.compile(r"^[-+][^{;]*\{", re.M).search(body, at)
            if not head:
                break
            depth, end = 1, head.end()
            while depth and end < len(body):
                depth += {"{": 1, "}": -1}.get(body[end], 0)
                end += 1
            line = text.count("\n", 0, start + head.start()) + 1
            name = selector(head.group(0)[:-1].strip())
            if depth or name is None:
                odd.append((line, impl.group(1)))
            elif MARK.search(body, head.end(), end):
                found.append((impl.group(1), name, line))
            at = end
    return found, odd
# END_SOURCES


# START_IMAGES
def objc_classes(dump, supers, methods):
    """Add the classes and categories of one "llvm-objdump --macho --objc-meta-data" listing to supers and methods."""
    owner, sign, wants_name, in_methods = None, "-", False, False
    category = False
    for line in dump.splitlines():
        head = re.match(r"^[0-9a-f]+ 0x[0-9a-f]+ (?:_OBJC_CLASS_\$_(\w+))?", line)
        if head:
            owner, sign, in_methods = head.group(1), "-", False
            category = owner is None
            if owner:
                methods.setdefault(owner, set())
            continue
        word = line.split()
        if not word:
            continue
        if line.startswith("Contents of"):
            owner, in_methods, category = None, False, "__objc_catlist" in line
        elif line.startswith("Meta Class"):
            sign, in_methods = "+", False
        elif word[0] == "superclass" and sign == "-" and owner:
            parent = re.search(r"_OBJC_CLASS_\$_(\w+)", line)
            supers[owner] = parent.group(1) if parent else None
        elif word[0] == "cls" and category:
            named = re.search(r"_OBJC_CLASS_\$_(\w+)", line)
            owner = named.group(1) if named else None
        elif word[0] in ("baseMethods", "instanceMethods", "classMethods"):
            in_methods = True
            if word[0] != "baseMethods":
                sign = "-" if word[0] == "instanceMethods" else "+"
        elif word[0] in ("baseProtocols", "ivars", "protocols", "baseProperties", "instanceProperties"):
            in_methods = False
        elif in_methods and word[0] == "name" and owner:
            methods.setdefault(owner, set()).add(sign + word[-1])
# END_IMAGES


# START_RULE
def open_methods(abstract, supers, methods):
    """{(class, selector): class that holds the abstract method}, for the classes nothing in the images derives from."""
    parents = {parent for parent in supers.values() if parent}
    result = {}
    for leaf in supers:
        if leaf in parents:
            continue
        chain, at = [], leaf
        while at and at not in chain:
            chain.append(at)
            at = supers.get(at)
        for depth, holder in enumerate(chain):
            for name in abstract.get(holder, ()):
                if not any(name in methods.get(below, ()) for below in chain[:depth]):
                    result[(leaf, name)] = holder
    return result


def covered(leaf, name, supers, decided):
    """The decided line for this method of the class or of a class above it."""
    at, seen = leaf, set()
    while at and at not in seen:
        for line in ((at, name), (at, "*")):
            if line in decided:
                return line
        seen.add(at)
        at = supers.get(at)
    return None


def read_decided(text):
    decided = {}
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip() or line.startswith("#"):
            continue
        part = line.split(None, 2)
        for name in part[1].split(",") if len(part) == 3 else [""]:
            if not re.match(r"[+-]\w|\*$", name) or (part[0], name) in decided:
                raise SystemExit("ABSTRACT-METHODS FAIL list line %d: <class> <+|-selector,...|*> <reason>, once: %s" % (number, line))
            decided[(part[0], name)] = part[2]
    return decided
# END_RULE


def check(sources, dumps, decided):
    abstract, where, supers, methods, unread, bad = {}, {}, {}, {}, [], 0
    for dump in dumps:
        objc_classes(dump, supers, methods)
    for path, text in sources:
        found, odd = abstract_methods(text)
        unread += ["%s:%d" % (path, line) for line, holder in odd if holder in supers]
        for holder, name, line in found:
            abstract.setdefault(holder, set()).add(name)
            where[(holder, name)] = "%s:%d" % (path, line)
    for line in unread:
        print("ABSTRACT-METHODS-UNREAD %s" % line)
        bad += 1
    # a source that no build takes has its classes in no image
    abstract = {holder: names for holder, names in abstract.items() if holder in supers}
    result, used, left = open_methods(abstract, supers, methods), set(), 0
    for (leaf, name), holder in sorted(result.items()):
        line = covered(leaf, name, supers, decided)
        if line:
            used.add(line)
            continue
        left += 1
        print("ABSTRACT-METHODS-OPEN %s %s from %s %s" % (leaf, name, holder, where[(holder, name)]))
    for holder, name in sorted(set(decided) - used):
        print("ABSTRACT-METHODS-DECIDES-NOTHING %s %s" % (holder, name))
        bad += 1
    if not supers or not abstract:
        print("ABSTRACT-METHODS-EMPTY classes=%d abstract=%d" % (len(supers), len(abstract)))
        bad += 1
    print("ABSTRACT-METHODS %s classes=%d open=%d decided=%d" % (
        "FAIL" if bad or left else "pass", len(supers), left, len(result) - left))
    return 1 if bad or left else 0


def main(args):
    if args == ["--selftest"]:
        return selftest()
    src = os.path.join(HERE, "..", "src", "external", "cocotron")
    overlay = os.environ.get("DARLING_OVERLAY", "")
    while args:
        if args[0] == "--overlay" and len(args) > 1:
            overlay = args[1]
        elif args[0] == "--src" and len(args) > 1:
            src = args[1]
        else:
            sys.exit(__doc__)
        args = args[2:]
    sources = []
    for base, _, names in os.walk(src):
        for name in sorted(names):
            if name.endswith((".m", ".mm")):
                path = os.path.join(base, name)
                with open(path, errors="replace") as source:
                    sources.append((os.path.relpath(path, src), source.read()))
    # START_OBJC_META_GATE
    # Contract: an unreadable image ends the check with the image, exit code and first stderr line,
    # not with an empty metadata dump.
    dumps = []
    for image in IMAGES:
        path = os.path.join(overlay, image)
        dumps.append(run_gate(["llvm-objdump", "--macho", "--objc-meta-data", path]))
    # END_OBJC_META_GATE
    with open(os.path.join(HERE, "abstract-methods.txt")) as listed:
        return check(sources, dumps, read_decided(listed.read()))


# START_SELFTEST
SELFTEST_SOURCE = """
@implementation Base
- (void) lost: (int (*)(int)) f with: (id) x { NSInvalidAbstractInvocation(); }
- (id) kept
{
    if (1) { return nil; }
    O2InvalidAbstractInvocation();
}
+ (id) made { NSInvalidAbstractInvocation(); }
- (void) fine { /* NSInvalidAbstractInvocation(); */ log("NSInvalidAbstractInvocation() {"); }
@end
@implementation Elsewhere
- (void) lost { NSInvalidAbstractInvocation(); }
@end
"""


def listing(classes, categories=()):
    """What llvm-objdump prints for {class: (superclass, instance methods, class methods)}, as far as the check reads it."""
    out = ["Contents of (__DATA,__objc_classlist) section"]
    for name, (parent, instance, cls) in classes.items():
        out += ["000000000009bef8 0x8ed38 _OBJC_CLASS_$_" + name, "    superclass 0x0" + (" _OBJC_CLASS_$_" + parent if parent else "")]
        for sign, group in (("", instance), ("Meta Class", cls)):
            out += [sign] if sign else []
            out += ["    superclass 0x0 _OBJC_METACLASS_$_x"] if sign else []
            out += ["              baseMethods 0x1 (struct method_list_t *)"]
            out += ["\t\t      name 0x1 " + method for method in group] + ["            baseProtocols 0x0", "\t\t name 0x1 _ivar"]
    out.append("Contents of (__DATA,__objc_catlist) section")
    for name, instance in categories:
        out += ["000000000009bef8 0x8ed38", "              name 0x1 Extra", "               cls 0x1 _OBJC_CLASS_$_" + name]
        out += ["   instanceMethods 0x1", *("\t\t      name 0x1 " + method for method in instance), "      classMethods 0x0"]
    return "\n".join(out)


def selftest():
    import contextlib
    import io
    base = {"Base": (None, ["lost:with:", "kept", "fine"], ["made"])}
    whole = (["lost:with:", "kept"], ["made"])
    cases = (  # name, classes, categories, decided lines, status, a line of the output
        ("all defined", {**base, "Leaf": ("Base", *whole)}, (), "", 0, "ABSTRACT-METHODS pass classes=2 open=0 decided=0"),
        ("one left", {**base, "Leaf": ("Base", ["kept"], ["made"])}, (), "", 1, "ABSTRACT-METHODS-OPEN Leaf -lost:with: from Base a.m:3"),
        ("a class method left", {**base, "Leaf": ("Base", whole[0] + ["made"], [])}, (), "", 1, "ABSTRACT-METHODS-OPEN Leaf +made from Base a.m:9"),
        ("defined halfway", {**base, "Mid": ("Base", *whole), "Leaf": ("Mid", [], [])}, (), "", 0, "ABSTRACT-METHODS pass classes=3 open=0 decided=0"),
        ("defined in a category", {**base, "Leaf": ("Base", ["kept"], ["made"])}, (("Leaf", ["lost:with:"]),), "", 0, "ABSTRACT-METHODS pass classes=2 open=0 decided=0"),
        ("the category of another class", {**base, "Leaf": ("Base", ["kept"], ["made"]), "Other": (None, [], [])}, (("Other", ["lost:with:"]),), "", 1, "ABSTRACT-METHODS FAIL classes=3 open=1 decided=0"),
        ("a base nothing derives from", base, (), "", 1, "ABSTRACT-METHODS FAIL classes=1 open=3 decided=0"),
        ("decided", {**base, "Leaf": ("Base", ["kept"], ["made"])}, (), "Leaf -lost:with: why", 0, "ABSTRACT-METHODS pass classes=2 open=0 decided=1"),
        ("decided for the base", {**base, "Leaf": ("Base", ["kept"], ["made"])}, (), "Base -lost:with: why", 0, "ABSTRACT-METHODS pass classes=2 open=0 decided=1"),
        ("two in one line", base, (), "Base -lost:with:,-kept,+made why", 0, "ABSTRACT-METHODS pass classes=1 open=0 decided=3"),
        ("the whole class", base, (), "Base * why", 0, "ABSTRACT-METHODS pass classes=1 open=0 decided=3"),
        ("the whole class for nothing", {**base, "Leaf": ("Base", *whole)}, (), "Leaf * why", 1, "ABSTRACT-METHODS-DECIDES-NOTHING Leaf *"),
        ("a decision too many", {**base, "Leaf": ("Base", *whole)}, (), "Leaf -kept why", 1, "ABSTRACT-METHODS-DECIDES-NOTHING Leaf -kept"),
        ("no images", {}, (), "", 1, "ABSTRACT-METHODS-EMPTY classes=0 abstract=0"),
    )
    failed = 0
    for name, classes, categories, lines, status, line in cases:
        said = io.StringIO()
        with contextlib.redirect_stdout(said):
            got = check([("a.m", SELFTEST_SOURCE)], [listing(classes, categories)], read_decided(lines))
        if got != status or line not in said.getvalue().splitlines():
            failed += 1
            print("ABSTRACT-METHODS-SELFTEST fail %s: status %d\n%s" % (name, got, said.getvalue()))
    print("ABSTRACT-METHODS-SELFTEST %s cases=%d" % ("fail" if failed else "pass", len(cases)))
    return 1 if failed else 0
# END_SELFTEST


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
