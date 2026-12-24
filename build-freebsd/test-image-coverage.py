#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/test-image-coverage.py
# PURPOSE: image-coverage.py and framework_links.py over a made-up guest root, and the debt list of this tree
#          against its row lists.
# DEPENDENCIES: python3; runs on the host.
# PUBLIC_API: python3 build-freebsd/test-image-coverage.py
# END_AI_HEADER
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
MACHO = b"\xcf\xfa\xed\xfe" + b"\0" * 28
ONE = "System/Library/Frameworks/One.framework"
TWO = "System/Library/PrivateFrameworks/Two.framework"


class Coverage(unittest.TestCase):
    def setUp(self):
        self.top = tempfile.mkdtemp()
        self.addCleanup(shutil.rmtree, self.top)
        self.build = os.path.join(self.top, "build-freebsd")
        self.root = os.path.join(self.top, "root")
        os.makedirs(self.build)
        for name in ("image-coverage.py", "framework_links.py", "image_owners.py"):
            shutil.copy(os.path.join(HERE, name), self.build)
        self.lists(stage="%s/Versions/A/One usr/lib/one.dylib | one.sh | sh one.sh\n" % ONE,
                   guest="usr/lib/dyld src:tool/ld | two.sh | sh two.sh\n",
                   debt="%s/Versions/C/Two base\n" % TWO)
        for image in (ONE + "/Versions/A/One", TWO + "/Versions/C/Two", "usr/lib/one.dylib", "usr/lib/dyld"):
            self.image(image)

    def lists(self, stage=None, guest=None, debt=None):
        for name, text in (("framework-stage-list.txt", stage), ("guest-image-list.txt", guest),
                           ("image-debt-list.txt", debt)):
            if text is not None:
                with open(os.path.join(self.build, name), "w") as f:
                    f.write("# comment | with | bars\n" + text)

    def image(self, rel, body=MACHO):
        path = os.path.join(self.root, rel)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(body)

    def run_tool(self, *words):
        r = subprocess.run([sys.executable, "-B", os.path.join(self.build, words[0])] + list(words[1:]),
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
        return r.returncode, r.stdout

    def check(self):
        return self.run_tool("image-coverage.py", self.root)

    def link(self):
        return self.run_tool("framework_links.py", "--link", self.root)

    def test_links_missing_then_made(self):
        rc, out = self.check()
        self.assertEqual(rc, 1, out)
        self.assertIn("bundles=2 broken=2", out)
        rc, out = self.link()
        self.assertEqual(rc, 0, out)
        for bundle, name, version in ((ONE, "One", "A"), (TWO, "Two", "C")):
            at = os.path.join(self.root, bundle)
            self.assertEqual(os.readlink(os.path.join(at, "Versions/Current")), version)
            self.assertEqual(os.readlink(os.path.join(at, name)), "Versions/Current/" + name)
            self.assertTrue(os.path.isfile(os.path.join(at, name)))
        rc, out = self.check()
        self.assertEqual(rc, 0, out)
        self.assertIn("images=4 rowed=3 debt=1 unowned=0 paid=0 bundles=2 broken=0", out)

    def test_present_things_are_not_replaced(self):
        at = os.path.join(self.root, ONE)
        with open(os.path.join(at, "One"), "w") as f:
            f.write("kept")
        os.makedirs(os.path.join(at, "Resources"))
        os.makedirs(os.path.join(at, "Versions/A/Resources"))
        os.symlink("Versions/Gone/Headers", os.path.join(at, "Headers"))
        rc, out = self.link()
        self.assertEqual(rc, 1, out)
        self.assertIn("Headers: leads nowhere", out)
        with open(os.path.join(at, "One")) as f:
            self.assertEqual(f.read(), "kept")
        self.assertFalse(os.path.islink(os.path.join(at, "Resources")))

    def test_unowned_paid_and_reasonless(self):
        self.link()
        self.image("usr/lib/hand.dylib")
        rc, out = self.check()
        self.assertEqual(rc, 1, out)
        self.assertIn("unowned usr/lib/hand.dylib", out)
        self.lists(debt="%s/Versions/C/Two base\nusr/lib/hand.dylib orphan\nusr/lib/one.dylib base\n" % TWO)
        rc, out = self.check()
        self.assertEqual(rc, 1, out)
        self.assertIn("paid usr/lib/one.dylib", out)
        self.assertIn("unowned=0 paid=1", out)
        self.lists(debt="%s/Versions/C/Two\n" % TWO)
        rc, out = self.check()
        self.assertEqual(rc, 1, out)
        self.assertIn("no reason given", out)

    def test_what_is_no_installed_image(self):
        self.image("usr/lib/script.dylib", b"#!/bin/sh\n")
        self.image("usr/lib/one.dylib.prev")
        self.image("private/tmp/usr/lib/scratch.dylib")
        self.image("System/Library/Frameworks/One.framework/Versions/A/Resources/helper")
        self.link()
        os.symlink("one.dylib", os.path.join(self.root, "usr/lib/other-name.dylib"))
        rc, out = self.check()
        self.assertEqual(rc, 0, out)
        self.image("System/Library/Frameworks/One.framework/Versions/A/Backends/x.backend/Versions/A/x")
        rc, out = self.check()
        self.assertEqual(rc, 1, out)
        self.assertIn("unowned=1", out)


class ThisTree(unittest.TestCase):
    def test_debt_lines_have_a_reason_and_no_row(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location("coverage", os.path.join(HERE, "image-coverage.py"))
        coverage = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(coverage)
        owed = coverage.debt()
        self.assertTrue(owed)
        self.assertEqual(sorted(coverage.rowed() & set(owed)), [])
        for why in owed.values():
            self.assertIn(why.split()[0], ("manual", "cmake", "base", "orphan"))


if __name__ == "__main__":
    unittest.main()
