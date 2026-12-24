#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/image-coverage.py
# PURPOSE: nobody keeps an image of the guest root by hand without anyone knowing: every installed one has a row
#          which rebuilds it from its sources, or a line of image-debt-list.txt which says why it has none. And
#          every framework of the root opens by its short path (framework_links.py).
# INTENT: the freshness of an image is checked by the row lists; this checks that the lists are complete.
# DEPENDENCIES: framework-stage-list.txt, guest-image-list.txt, image-debt-list.txt, image_owners.py,
#               framework_links.py, python3.
# PUBLIC_API: image-coverage.py <guest root>   exit 1 on an image without owner, on a debt line which a row has
#             paid, on a framework whose links are not in order.
# END_AI_HEADER
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import framework_links  # noqa: E402
import image_owners  # noqa: E402

LISTS = ("framework-stage-list.txt", "guest-image-list.txt")
DEBT = "image-debt-list.txt"
# parts of a guest root which are the host's or scratch, not installed images
SKIP = ("private", "proc", "dev", "tmp", "Volumes")
MACHO = (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xca\xfe\xba\xbe", b"\xca\xfe\xba\xbf")


# START_INSTALLED
# Contract: an image is a Mach-O file, not a link to one, at a place where the loader takes images from: the
# binary of a framework, a dylib of usr/lib, the loader, a bundle under Backends. Copies kept aside under
# another name are none.
def installed(root):
    """paths under the root of the installed images"""
    for where, dirs, files in os.walk(root):
        if where == root:
            dirs[:] = [d for d in dirs if d not in SKIP]
        for leaf in files:
            path = os.path.join(where, leaf)
            rel = os.path.relpath(path, root)
            guest = "/" + rel
            if not (image_owners.IMAGE.match(guest) or guest == "/usr/lib/dyld" or "/Backends/" in guest):
                continue
            if os.path.islink(path) or not os.path.isfile(path):
                continue
            with open(path, "rb") as f:
                if f.read(4) in MACHO:
                    yield rel
# END_INSTALLED


# START_OWNERS
# Contract: the images a row installs under the guest root, and the ones listed as having none.
def lines(name):
    with open(os.path.join(HERE, name)) as f:
        return [line.strip() for line in f if line.strip() and not line.lstrip().startswith("#")]


def rowed():
    found = set()
    for name in LISTS:
        for line in lines(name):
            if line.count("|") >= 2:
                found |= {i for i in line.split("|", 1)[0].split() if not i.startswith(("build:", "src:"))}
    return found


def debt():
    """{image: why it has no row}; a line without a reason is an error"""
    out = {}
    for line in lines(DEBT):
        words = line.split(None, 1)
        if len(words) != 2:
            sys.exit("IMAGE-COVERAGE fail %s: no reason given for %s" % (DEBT, words[0]))
        out[words[0]] = words[1]
    return out
# END_OWNERS


def main():
    if len(sys.argv) != 2 or not os.path.isdir(sys.argv[1]):
        sys.exit("usage: image-coverage.py <guest root>")
    root = os.path.abspath(sys.argv[1])
    have, rows, owed = set(installed(root)), rowed(), debt()
    unowned = sorted(have - rows - set(owed))
    paid = sorted(rows & set(owed))
    for image in unowned:
        print("IMAGE-COVERAGE unowned %s: give it a row of %s" % (image, " or ".join(LISTS)))
    for image in paid:
        print("IMAGE-COVERAGE paid %s has a row now: take it off %s" % (image, DEBT))
    bundles, broken = framework_links.run(root)
    bad = bool(unowned or paid or broken)
    print("IMAGE-COVERAGE %s images=%d rowed=%d debt=%d unowned=%d paid=%d bundles=%d broken=%d"
          % ("fail" if bad else "pass", len(have), len(have & rows), len(have & set(owed)), len(unowned), len(paid),
             bundles, broken))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
