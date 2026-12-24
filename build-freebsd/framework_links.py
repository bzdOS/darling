#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/framework_links.py
# PURPOSE: a versioned framework bundle has the symlinks macOS gives it, so X.framework/X opens the image that
#          X.framework/Versions/<v>/X is. Programs dlopen that short path.
# INTENT: the build scripts put a binary under Versions/<v> and stop there; this is the one place that links.
# DEPENDENCIES: python3.
# PUBLIC_API: framework_links.py [--link] <guest root>   report; with --link make what is missing first.
#             Exit 1 while a bundle is not in order. run(root, make) is the same for image-coverage.py.
# END_AI_HEADER
import os
import sys

ROOTS = ("System/Library/Frameworks", "System/Library/PrivateFrameworks")


# START_BUNDLES
def versions(fw):
    """The version directories of a bundle."""
    top = os.path.join(fw, "Versions")
    return sorted(v for v in os.listdir(top)
                  if v != "Current" and os.path.isdir(os.path.join(top, v)) and not os.path.islink(os.path.join(top, v)))


def bundles(root):
    """Every versioned framework under the roots, with the ones nested in a version."""
    todo = [os.path.join(root, r) for r in ROOTS]
    while todo:
        top = todo.pop(0)
        if not os.path.isdir(top):
            continue
        for name in sorted(os.listdir(top)):
            fw = os.path.join(top, name)
            if name.endswith(".framework") and not os.path.islink(fw) and os.path.isdir(os.path.join(fw, "Versions")):
                yield fw
                todo += [os.path.join(fw, "Versions", v, "Frameworks") for v in versions(fw)]
# END_BUNDLES


# START_WANTED
# Contract: Versions/Current names a version; the binary, Resources, Frameworks and Libraries which that version has
# are reached from the top of the bundle through Current. A version is chosen only when there is no choice.
def wanted(fw):
    """(version, [(link, target)]) of the bundle; ValueError when its current version cannot be told."""
    have = versions(fw)
    current = os.path.join(fw, "Versions", "Current")
    if os.path.islink(current):
        version = os.readlink(current).rstrip("/")
    elif not os.path.lexists(current) and len(have) == 1:
        version = have[0]
    else:
        raise ValueError("no Versions/Current link and not one version: %s" % " ".join(have))
    if version not in have:
        raise ValueError("Versions/Current -> %s is no version of it" % version)
    name = os.path.basename(fw)[:-len(".framework")]
    links = [("Versions/Current", version)]
    links += [(n, "Versions/Current/" + n) for n in (name, "Resources", "Frameworks", "Libraries")
              if os.path.exists(os.path.join(fw, "Versions", version, n))]
    return version, links
# END_WANTED


# START_FAULTS
# Contract: a link that is missing or leads nowhere is made again. A file or a directory in the place of a link is
# somebody's content: it is reported and left alone, and so is a link to another file.
def faults(fw, make):
    """[(link, what is wrong)] of one bundle, after making the links when asked to."""
    version, links = wanted(fw)
    bad = []
    for link, target in links:
        path = os.path.join(fw, link)
        if make and (not os.path.lexists(path) or (os.path.islink(path) and not os.path.exists(path))):
            if os.path.islink(path):
                os.remove(path)
            os.symlink(target, path)
            print("FRAMEWORK-LINKS made %s -> %s" % (path, target))
        if not os.path.lexists(path):
            bad.append((link, "missing"))
        elif not os.path.islink(path):
            bad.append((link, "a copy where a link belongs"))
        elif (link != "Versions/Current" and os.path.exists(path)
              and not os.path.samefile(path, os.path.join(fw, "Versions", version, link))):
            bad.append((link, "leads to another file than the current version has"))
    for entry in sorted(os.listdir(fw)):
        path = os.path.join(fw, entry)
        if os.path.islink(path) and not os.path.exists(path):
            bad.append((entry, "leads nowhere"))
    return bad
# END_FAULTS


def run(root, make=False):
    """Print what is not in order; (bundles seen, bundles not in order)."""
    seen = broken = 0
    for fw in bundles(root):
        seen += 1
        try:
            bad = faults(fw, make)
        except ValueError as e:
            bad = [("Versions", str(e))]
        for link, what in bad:
            print("FRAMEWORK-LINKS fail %s %s: %s" % (os.path.relpath(fw, root), link, what))
        broken += bool(bad)
    return seen, broken


def main():
    args = sys.argv[1:]
    make = "--link" in args
    args = [a for a in args if a != "--link"]
    if len(args) != 1 or not os.path.isdir(args[0]):
        sys.exit("usage: framework_links.py [--link] <guest root>")
    seen, broken = run(args[0], make)
    print("FRAMEWORK-LINKS %s bundles=%d broken=%d" % ("fail" if broken else "pass", seen, broken))
    return 1 if broken else 0


if __name__ == "__main__":
    sys.exit(main())
