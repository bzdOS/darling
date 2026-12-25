#!/usr/bin/env python3
"""Which build script installs which image into the overlay.

An image has one builder: a script of this directory, or else the stub generator
(stub-data-images.txt). The generator writes `return 0` over every function of an
image it re-emits, so an image that a script builds must never reach it. The answer
is read from the scripts themselves, so a new builder counts without being listed.

Usage: image_owners.py [dir]           prints "<image> <script> [<script>...]"
       image_owners.py --check [dir]   fails when an image has a second builder
"""
# START_IMAGE_OWNERS
import glob, itertools, os, re, shlex, sys

HERE = os.path.dirname(os.path.abspath(__file__))
OVERLAY_VARS = ("OVERLAY", "OV", "OD", "DARLING_OVERLAY")
# the binary of a framework carries the framework's name; anything else in a bundle is a resource
IMAGE = re.compile(r"^/(System/Library/(Private)?Frameworks/(.+/)?(?P<fw>[^/]+)\.framework/(Versions/[^/]+/)?(?P=fw)"
                   r"|usr/lib/[^ *$]+\.dylib)$")
REDIRECT = re.compile(r"(?:(?<=\s)\d)?>>?&?\s*[^\s;&|]+")
VAR = re.compile(r"\$\{(\w+)(%%:\*|#\*:)?(?::[-?][^}]*)?\}|\$(\w+)")
ASSIGN = re.compile(r"""(?:^|;)\s*([A-Za-z_]\w*)=("[^"]*"|'[^']*'|[^\s;"']*)""")
FOR = re.compile(r"(?:^|;)\s*for\s+(\w+)\s+in\s+([^;]+?)\s*(?:;|$)")
COPY = ("cp", "mv", "install", "install_image")
# what the shell lexer drops from a word
QUOTING = str.maketrans("", "", "\"'\\")
# two recipes of one implementation: a narrow rebuild of what the full build also does
TWINS = {
    "/System/Library/Frameworks/AppKit.framework/Versions/C/AppKit": {"build-appkit.sh", "build-gui.sh"},
    "/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation":
        {"build-foundation-only.sh", "build-real-macho-tests.sh"},
}


def logical_lines(text):
    return [l for l in text.replace("\\\n", " ").splitlines() if not l.lstrip().startswith("#")]


def expand(word, env, depth=0):
    """every value `word` can take; a variable the script does not set stands for one path component"""
    m = VAR.search(word)
    if not m:
        return {word}
    name, cut = m.group(1) or m.group(3), m.group(2)
    if name in OVERLAY_VARS:
        values = {"@overlay@"}
    elif name in env and depth < 8:
        values = set()
        for raw in env[name]:
            values |= expand(raw, env, depth + 1)
    else:
        values = {"*"}
    if cut == "%%:*":
        values = {v.split(":", 1)[0] for v in values}
    elif cut == "#*:":
        values = {v.split(":", 1)[-1] for v in values}
    out = set()
    for v in values:
        out |= expand(word[:m.start()] + v + word[m.end():], env, depth + 1)
    return out


def commands(line):
    lex = shlex.shlex(line, posix=True, punctuation_chars=";&|<>")
    lex.whitespace_split = True
    lex.commenters = ""
    try:
        words = list(lex)
    except ValueError:
        words = line.split()
    for sep, group in itertools.groupby(words, lambda w: w != "" and set(w) <= set(";&|<>")):
        if not sep:
            yield list(group)


def script_images(path):
    """images the script installs into the overlay: destinations of a copy or of -o"""
    with open(path, errors="replace") as f:
        lines = logical_lines(f.read())
    env = {}
    for line in lines:
        for name, value in ASSIGN.findall(line):
            if "$(" not in value and "`" not in value:
                value = value[1:-1] if value[:1] in ("'", '"') else value
                if not re.search(r"\$\{?%s\b" % name, value):
                    env.setdefault(name, set()).add(value)
        m = FOR.search(line)
        if m:
            env.setdefault(m.group(1), set()).update(w.strip("\"'") for w in m.group(2).split())
    found = set()
    for line in lines:
        # the lexer is most of the time of a run, and a destination needs one of these in its line
        bare = line.translate(QUOTING)
        if "-o" not in bare and not any(c in bare for c in COPY):
            continue
        for words in commands(REDIRECT.sub(" ", line)):
            dests = [words[i + 1] for i, w in enumerate(words[:-1]) if w == "-o"]
            # `sudo cp`, `do install_image`: the verb is not always the first word
            if len(words) > 2 and any(os.path.basename(w) in COPY for w in words[:-2]):
                dests.append(words[-1])
            for d in dests:
                found |= {v[len("@overlay@"):] for v in expand(d, env) if v.startswith("@overlay@/")}
    return {p for p in found if IMAGE.match(p)}


def owners(bdir=HERE):
    """{image install path: [build scripts]}"""
    out = {}
    for path in sorted(glob.glob(os.path.join(bdir, "*.sh"))):
        for image in script_images(path):
            out.setdefault(image, []).append(os.path.basename(path))
    return out


def declared(list_file):
    """the image paths of a list file; an absent file declares none"""
    try:
        with open(list_file) as f:
            return [l.strip() for l in f if l.strip() and not l.lstrip().startswith("#")]
    except OSError:
        return []


def owned_list(list_file):
    """stand-ins with their own builder: checked like the generated stubs, never re-emitted"""
    return os.path.join(os.path.dirname(os.path.abspath(list_file)), "stub-owned-images.txt")


def violations(bdir=HERE):
    built = owners(bdir)
    stubs = set(declared(os.path.join(bdir, "stub-data-images.txt")))
    standins = set(declared(os.path.join(bdir, "stub-owned-images.txt")))
    out = ["%s is in stub-data-images.txt and is built by %s" % (i, " ".join(built[i]))
           for i in sorted(stubs & set(built))]
    out += ["%s is in both stub lists" % i for i in sorted(stubs & standins)]
    out += ["%s is in stub-owned-images.txt and no script builds it" % i for i in sorted(standins - set(built))]
    out += ["%s has %d builders: %s" % (i, len(s), " ".join(s))
            for i, s in sorted(built.items()) if len(s) > 1 and set(s) != TWINS.get(i)]
    return out
# END_IMAGE_OWNERS


def main():
    args = sys.argv[1:]
    check = args[:1] == ["--check"]
    bdir = os.path.abspath(args[check] if len(args) > check else HERE)
    if not check:
        for image, scripts in sorted(owners(bdir).items()):
            print(image, " ".join(scripts))
        return 0
    bad = violations(bdir)
    for v in bad:
        print("image-owners: " + v)
    print("IMAGE-OWNERS %s violations=%d" % ("fail" if bad else "pass", len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
