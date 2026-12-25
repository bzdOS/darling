#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/framework-resources.py
# PURPOSE: a framework built here has its resources: those its own CMakeLists.txt lists, at the places it lists.
# INTENT: one list, the one upstream installs from (add_framework ... RESOURCES), read by the builders, by the
#         freshness guard and by the host check; no second copy of it.
# DEPENDENCIES: python3.
# PUBLIC_API: framework-resources.py --install --overlay DIR NAME... | --list NAME... | --check | --selftest
#             (--src: the tree; default DARLING_SRC_DIR, else the tree this file is in)
# END_AI_HEADER
import argparse
import os
import re
import shutil
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
# name: its directory, the variable of its CMakeLists.txt which names the sources, directories of further sources
FRAMEWORKS = {
    "AppKit": ("src/external/cocotron/AppKit", "AppKit_sources", ("Wayland.backend",)),
    "Foundation": ("src/external/foundation", "foundation_sources", ()),
}
KEYWORDS = {"FAT", "CURRENT_VERSION", "PRIVATE", "IOSSUPPORT", "CIRCULAR", "NO_INSTALL", "VERSION", "LINK_FLAGS",
            "PARENT", "PARENT_VERSION", "TARGET_NAME", "PARENT_COMPONENT", "PARENT_DIR", "SOURCES", "ARCHS",
            "DEPENDENCIES", "CIRCULAR_DEPENDENCIES", "RESOURCES", "UPWARD_DEPENDENCIES", "OBJECTS",
            "STRONG_DEPENDENCIES"}
# an Objective-C string literal, also one written as adjacent pieces
LITERAL = r'(@"[^"\n]*"(?:\s*@?"[^"\n]*")*)'

# START_EXEMPT
# Asked for by a constant name and not installed, each with why. An entry which nothing needs any more is an error.
EXEMPT = {
    "AppKit": {
        "NSPrintProgressPanel.nib": "the tree has only its .xib, and nothing here compiles one",
        "NSSpellingViewController.nib": "the tree has only its .xib, and nothing here compiles one",
        "UNIDATA/BidiMirroring.txt": "installing it turns on a bidi pass whose table is left uninitialised for every "
                                     "code point the file does not list",
        "UNIDATA/UnicodeData.txt": "the same pass",
        "index.html": "the index page of the application's own help book",
        "splash": "an image of the application itself",
    },
}
# END_EXEMPT


class Problem(Exception):
    pass


# START_CMAKE
# Contract: read just enough of a CMakeLists.txt: set() variables and the arguments of one call.
def cmake_words(path):
    with open(path) as f:
        text = f.read()
    return re.findall(r'[()]|"[^"]*"|[^\s()"#]+', re.sub(r"(?m)#.*$", "", text))


def variables(words):
    values = {}
    for i, word in enumerate(words):
        if word == "set" and words[i + 1:i + 2] == ["("]:
            values[words[i + 2]] = words[i + 3:words.index(")", i)]
    return values


def expand(words, values):
    out = []
    for word in words:
        name = re.fullmatch(r"\$\{(\w+)\}", word)
        if not name:
            out.append(word.strip('"'))
        elif name.group(1) in values:
            out += expand(values[name.group(1)], values)
        else:
            raise Problem("unknown CMake variable " + word)
    return out


def framework(src, name):
    """(version, [(path under Resources, source file)]) of a framework, as its CMakeLists.txt has them"""
    if name not in FRAMEWORKS:
        raise Problem("no framework %s here; known: %s" % (name, " ".join(sorted(FRAMEWORKS))))
    where = os.path.join(src, FRAMEWORKS[name][0])
    words = cmake_words(os.path.join(where, "CMakeLists.txt"))
    values = variables(words)
    for i, word in enumerate(words):
        if word in ("add_framework", "add_separated_framework") and words[i + 1:i + 3] == ["(", name]:
            break
    else:
        raise Problem("%s/CMakeLists.txt has no add_framework(%s)" % (where, name))
    parts, key = {}, None
    for word in words[i + 3:words.index(")", i)]:
        if word in KEYWORDS:
            key = word
            parts[key] = []
        elif key:
            parts[key].append(word)
    listed = expand(parts.get("RESOURCES", []), values)
    version = expand(parts.get("VERSION", []), values)
    if not listed or len(listed) % 2 or len(version) != 1:
        raise Problem("%s: RESOURCES is not a list of pairs, or there is no VERSION" % name)
    pairs = []
    for installed, source in zip(listed[::2], listed[1::2]):
        path = os.path.join(where, source)
        if not os.path.isfile(path):
            raise Problem("%s: no such resource file %s" % (name, source))
        if any(c.isspace() for c in installed):
            raise Problem("%s: white space in the resource name %r" % (name, installed))
        pairs.append((installed, path))
    return version[0], pairs
# END_CMAKE


def installed_path(name, version, resource):
    return "System/Library/Frameworks/%s.framework/Versions/%s/Resources/%s" % (name, version, resource)


# START_INSTALL
# Contract: every listed resource is a copy of its source, put in place by a rename, and the framework has the links
# of a versioned bundle to it. What is made is writable by its group under any umask. Nothing else is touched.
def put(source, target):
    with open(source, "rb") as f:
        data = f.read()
    try:
        with open(target, "rb") as f:
            if f.read() == data:
                return 0
    except FileNotFoundError:
        pass
    handle, temporary = tempfile.mkstemp(dir=os.path.dirname(target), prefix=".resource-")
    with os.fdopen(handle, "wb") as f:
        f.write(data)
    os.chmod(temporary, 0o664)
    os.replace(temporary, target)
    return 1


def link(path, target):
    if not os.path.lexists(path):
        os.symlink(target, path)
    elif not os.path.islink(path):
        raise Problem("%s is not a link to %s: the resources under it would not be found" % (path, target))


def install(src, overlay, name):
    version, pairs = framework(src, name)
    changed = 0
    for resource, source in pairs:
        target = os.path.join(overlay, installed_path(name, version, resource))
        umask = os.umask(0o002)
        try:
            os.makedirs(os.path.dirname(target), exist_ok=True)
        finally:
            os.umask(umask)
        changed += put(source, target)
    root = os.path.join(overlay, "System/Library/Frameworks", name + ".framework")
    link(os.path.join(root, "Versions/Current"), version)
    link(os.path.join(root, "Resources"), "Versions/Current/Resources")
    print("FRAMEWORK-RESOURCES installed %s resources=%d changed=%d" % (name, len(pairs), changed))
# END_INSTALL


# START_REQUESTS
# Contract: the resources a framework's compiled sources ask its own bundle for by a constant name: a literal, or a
# string constant of these sources. A name made at run time is not seen, and the main bundle is the application's.
def uncommented(text):
    return re.sub(r'("(?:\\.|[^"\\\n])*")|//[^\n]*|/\*.*?\*/',
                  lambda m: m.group(1) or "\n" * m.group(0).count("\n"), text, flags=re.S)


def value(literal):
    return "".join(re.findall(r'"([^"\n]*)"', literal))


def arguments(text, start):
    """the top level arguments of the call whose parenthesis is just before start"""
    out, depth, last = [], 0, start
    for m in re.compile(r'"(?:\\.|[^"\\])*"|[()\[\],]').finditer(text, start):
        word = m.group(0)
        if word in "([" and len(word) == 1:
            depth += 1
        elif word in ")]" and len(word) == 1:
            if not depth:
                return out + [text[last:m.start()].strip()]
            depth -= 1
        elif word == "," and not depth:
            out.append(text[last:m.start()].strip())
            last = m.end()
    return out


def source_files(src, name):
    directory, variable, further = FRAMEWORKS[name]
    where = os.path.join(src, directory)
    values = variables(cmake_words(os.path.join(where, "CMakeLists.txt")))
    files = {os.path.join(where, f) for f in expand(values.get(variable, []), values) if f.endswith(".m")}
    for extra in further:
        for top, _dirs, names in os.walk(os.path.join(where, extra)):
            files |= {os.path.join(top, f) for f in names if f.endswith(".m")}
    files = sorted(f for f in files if os.path.isfile(f))
    if not files:
        raise Problem("%s: no sources of %s to read" % (name, variable))
    return files


def requests(src, name):
    """[(kind, label, file, line)]"""
    texts = []
    for path in source_files(src, name):
        with open(path, errors="replace") as f:
            texts.append((path, uncommented(f.read())))
    constants = {}
    for _path, text in texts:
        for symbol, literal in re.findall(r'(?:\bconst\s+\w+\s*\*?\s*|\b\w+\s*\*?\s*const\s+)(\w+)\s*=\s*' + LITERAL, text):
            constants[symbol] = value(literal)
    out = []
    for path, text in texts:
        def add(kind, label, at):
            out.append((kind, label, os.path.relpath(path, src), text.count("\n", 0, at) + 1))
        for m in re.finditer(r'\bimageNamed:\s*(?:' + LITERAL + r'|(\w+)(?=\s*\]))', text):
            image = value(m.group(1)) if m.group(1) else constants.get(m.group(2))
            if image:
                add("image", image, m.start())
        for m in re.finditer(r'(\[\s*NSBundle\s+mainBundle\s*\]\s*)?\b(?:pathForResource|URLForResource):\s*' + LITERAL +
                             r'\s*(?:ofType|withExtension):\s*' + LITERAL +
                             r'(?:\s*(?:inDirectory|subdirectory):\s*' + LITERAL + r')?', text):
            if not m.group(1):
                kind = value(m.group(3))
                leaf = value(m.group(2)) + ("." + kind if kind else "")
                add("file", os.path.join(value(m.group(4) or ""), leaf), m.start())
        for m in re.finditer(r'\b(?:loadNibNamed|initWithWindowNibName|initWithNibName|initWithNibNamed):\s*' + LITERAL,
                             text):
            add("nib", value(m.group(1)) + ".nib", m.start())
        for m in re.finditer(r"\bNSLocalizedStringFromTableInBundle\s*\(", text):
            args = arguments(text, m.end())
            table = args[1] if len(args) > 1 else ""
            literal = re.fullmatch(r'@"([^"]+)"', table)
            if literal or table == "nil":
                add("strings", (literal.group(1) if literal else "Localizable") + ".strings", m.start())
    return out


def names_of(kind, resource, types):
    """the labels under which a request of this kind finds the resource; types: the extensions of readable images"""
    parent, leaf = os.path.split(resource)
    if kind == "image":
        stem, extension = os.path.splitext(leaf)
        if parent in ("", "en.lproj") and extension[1:] in types:
            return (stem, leaf)
        return ()
    return (resource, leaf) if parent == "en.lproj" else (resource,)
# END_REQUESTS


# START_IMAGE_TYPES
# Contract: AppKit reads an image file only of a kind one of its registered image representations names: the classes
# NSImageRep registers, each with what its +imageUnfilteredFileTypes returns.
def image_types(src):
    where = os.path.join(src, FRAMEWORKS["AppKit"][0])

    def source(leaf):
        path = os.path.join(where, leaf)
        if not os.path.isfile(path):
            raise Problem("%s: no such source, which the kinds of images AppKit reads are taken from" % path)
        with open(path, errors="replace") as f:
            return uncommented(f.read())

    classes = re.findall(r"\[_registeredClasses\s+addObject:\s*\[\s*(\w+)\s+class\s*\]\s*\]", source("NSImageRep.m"))
    types = set()
    for cls in classes:
        body = re.search(r"\+\s*\([^)]*\)\s*imageUnfilteredFileTypes\s*\{(.*?)\n\}", source(cls + ".m"), re.S)
        if not body:
            raise Problem("%s.m: no +imageUnfilteredFileTypes to read" % cls)
        types |= set(re.findall(r'@"(\w+)"', body.group(1)))
    if not types:
        raise Problem("NSImageRep.m registers no image representation with a file type")
    return types
# END_IMAGE_TYPES


# START_CHECK
# Contract: a request without a listed resource is red unless EXEMPT says why; a name which differs only in case (the
# guest file system tells them apart) and an image listed only in a kind AppKit does not read are said as such; an
# exemption nobody needs is red.
def check(src, names, exempt):
    bad, total, excused = [], 0, 0
    types = image_types(src)
    for name in names:
        _version, pairs = framework(src, name)
        used = set()
        for kind, label, path, line in requests(src, name):
            total += 1
            found = [r for r, _s in pairs if label in names_of(kind, r, types)]
            if found:
                continue
            if label in exempt.get(name, {}):
                used.add(label)
                excused += 1
                continue
            near = [r for r, _s in pairs if label.lower() in (n.lower() for n in names_of(kind, r, types))]
            unread = [r for r, _s in pairs
                      if kind == "image" and label in (os.path.splitext(os.path.basename(r))[0], os.path.basename(r))]
            why = "which RESOURCES does not list"
            if near:
                why = "listed as %s: the case differs" % near[0]
            elif unread:
                why = "listed as %s, a kind no registered image representation reads" % unread[0]
            bad.append("%s: %s:%d asks for %s %s, %s" % (name, path, line, kind, label, why))
        bad += ["%s: nothing needs the exemption of %s" % (name, label) for label in sorted(set(exempt.get(name, {})) - used)]
    for line in bad:
        print("FRAMEWORK-RESOURCES-CHECK BAD " + line)
    if bad:
        print("FRAMEWORK-RESOURCES-CHECK FAIL bad=%d requests=%d" % (len(bad), total))
        return 1
    print("FRAMEWORK-RESOURCES-CHECK pass frameworks=%d requests=%d exempt=%d" % (len(names), total, excused))
    return 0
# END_CHECK


# START_SELFTEST
# Contract: on a tree of its own the check is green when all is listed, red for each way of not being so, and the
# install makes the files and links, follows a changed source and says nothing changed the second time.
def selftest():
    top = tempfile.mkdtemp(prefix="framework-resources.")
    failed = []

    def put_text(path, text):
        full = os.path.join(top, "src/external/cocotron/AppKit", path)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "w") as f:
            f.write(text)

    def reps(body):
        put_text("NSImageRep.m", '[_registeredClasses addObject: [Bitmap class]];\n' + body)

    def cmake(listed):
        put_text("CMakeLists.txt", 'set(AppKit_sources\n\tA.m\n)\nset(FRAMEWORK_VERSION "C")\nset(AppKit_resources\n'
                 '%s\n)\nadd_framework(AppKit\n\tCURRENT_VERSION\n\tSOURCES ${AppKit_sources}\n'
                 '\tRESOURCES ${AppKit_resources}\n\tVERSION ${FRAMEWORK_VERSION})\n' % "\n".join(listed))

    def expect(what, ok):
        if not ok:
            failed.append(what)

    def verdict(exempt=None):
        out, sys.stdout = sys.stdout, open(os.path.join(top, "out"), "w")
        try:
            code = check(top, ["AppKit"], exempt or {})
        finally:
            sys.stdout.close()
            sys.stdout = out
        with open(os.path.join(top, "out")) as f:
            return code, f.read()

    try:
        put_text("A.m", 'NSString *const Item = @"Arrow";\n'
                 'x = [NSImage imageNamed: Item];\n'
                 'NSString *someName = @"ALocalString";\n'
                 'y = [NSImage imageNamed: someName];\n'
                 'z = [NSImage imageNamed: @"Ar"\n    @"row"];\n'
                 '// [NSImage imageNamed: @"InAComment"]\n'
                 'p = [bundle pathForResource: @"Keys" ofType: @"keyBindings"];\n'
                 'q = [[NSBundle mainBundle]\n    pathForResource: @"Theirs" ofType: @"plist"];\n'
                 '[NSBundle loadNibNamed: @"Panel" owner: self];\n'
                 's = NSLocalizedStringFromTableInBundle(@"a, b", nil, [NSBundle bundleForClass: [self class]], @"");\n')
        reps('/* [_registeredClasses addObject: [Vector class]]; */\n')
        for rep, kind in (("Bitmap", "tiff"), ("Vector", "pdf")):
            put_text(rep + ".m", '+ (NSArray *) imageUnfilteredFileTypes {\n    return @[ @"%s" ];\n}\n' % kind)
        for leaf in ("Arrow.tiff", "keys", "Panel.nib", "strings"):
            put_text("res/" + leaf, leaf)
        rows = ["Arrow.tiff res/Arrow.tiff", "Keys.keyBindings res/keys", "en.lproj/Panel.nib res/Panel.nib",
                "en.lproj/Localizable.strings res/strings # a comment"]
        cmake(rows)
        code, out = verdict()
        expect("all listed: " + out, code == 0 and "requests=5" in out)
        for n, what in enumerate(("image Arrow", "file Keys.keyBindings", "nib Panel.nib", "strings Localizable.strings")):
            cmake(rows[:n] + rows[n + 1:])
            code, out = verdict()
            expect("missing %s: %s" % (what, out), code == 1 and "asks for " + what in out)
        cmake(["Arrow.pdf res/Arrow.tiff"] + rows[1:])
        code, out = verdict()
        expect("unread kind: " + out, code == 1 and "no registered image representation reads" in out)
        reps('[_registeredClasses addObject: [Vector class]];\n')
        code, out = verdict()
        expect("registered kind: " + out, code == 0)
        reps('')
        cmake(rows[:1] + ["keys.keyBindings res/keys"] + rows[2:])
        code, out = verdict()
        expect("case: " + out, code == 1 and "the case differs" in out)
        expect("exempt", verdict({"AppKit": {"Keys.keyBindings": "why"}})[0] == 0)
        cmake(rows)
        code, out = verdict({"AppKit": {"Keys.keyBindings": "why"}})
        expect("stale exemption: " + out, code == 1 and "nothing needs the exemption" in out)
        try:
            cmake(rows + ["x.png res/gone.png"])
            framework(top, "AppKit")
            expect("a listed file which is not there", False)
        except Problem:
            pass
        cmake(rows)
        overlay = os.path.join(top, "overlay")
        base = os.path.join(overlay, "System/Library/Frameworks/AppKit.framework")
        out, sys.stdout = sys.stdout, open(os.path.join(top, "out"), "w")
        umask = os.umask(0o022)
        try:
            install(top, overlay, "AppKit")
            put_text("res/keys", "changed")
            install(top, overlay, "AppKit")
            install(top, overlay, "AppKit")
        finally:
            os.umask(umask)
            sys.stdout.close()
            sys.stdout = out
        with open(os.path.join(top, "out")) as f:
            counts = re.findall(r"resources=4 changed=(\d)", f.read())
        expect("install counts %s" % counts, counts == ["4", "1", "0"])
        with open(os.path.join(base, "Resources/Keys.keyBindings")) as f:
            expect("installed through the links", f.read() == "changed")
        for made in ("Resources", "Resources/en.lproj", "Resources/Keys.keyBindings"):
            expect("group may write " + made, os.stat(os.path.join(base, made)).st_mode & 0o020)
    finally:
        shutil.rmtree(top)
    for what in failed:
        print("FRAMEWORK-RESOURCES-SELFTEST BAD " + what)
    print("FRAMEWORK-RESOURCES-SELFTEST " + ("FAIL" if failed else "pass"))
    return 1 if failed else 0
# END_SELFTEST


def main():
    parser = argparse.ArgumentParser(description="the resources of the frameworks built here")
    mode = parser.add_mutually_exclusive_group(required=True)
    for flag in ("--install", "--list", "--check", "--selftest"):
        mode.add_argument(flag, action="store_true")
    parser.add_argument("--src", default=os.environ.get("DARLING_SRC_DIR") or os.path.dirname(HERE))
    parser.add_argument("--overlay")
    parser.add_argument("names", nargs="*")
    args = parser.parse_args()
    try:
        if args.selftest:
            return selftest()
        if args.check:
            return check(args.src, args.names or sorted(FRAMEWORKS), EXEMPT)
        if not args.names or (args.install and not args.overlay):
            parser.error("name the frameworks; --install needs --overlay")
        for name in args.names:
            if args.install:
                install(args.src, args.overlay, name)
            else:
                version, pairs = framework(args.src, name)
                for resource, _source in pairs:
                    print(installed_path(name, version, resource))
    except (Problem, OSError) as problem:
        print("FRAMEWORK-RESOURCES FAIL %s" % problem)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
