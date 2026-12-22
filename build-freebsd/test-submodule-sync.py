#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/test-submodule-sync.py
# PURPOSE: submodule-sync.py on throwaway repositories: what it writes, what it refuses to lose.
# DEPENDENCIES: git, python3. Run: python3 build-freebsd/test-submodule-sync.py
# END_AI_HEADER
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
SUB = "src/external/foo"
IDENTITY = {"GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@t", "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@t",
            "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_SYSTEM": "/dev/null"}


def git(repo, *args):
    r = subprocess.run(["git", "-C", repo, *args], env=dict(os.environ, **IDENTITY), capture_output=True, text=True)
    assert r.returncode == 0, (args, r.stderr)
    return r.stdout.strip()


def put(root, path, text):
    os.makedirs(os.path.dirname(os.path.join(root, path)), exist_ok=True)
    with open(os.path.join(root, path), "w") as f:
        f.write(text)


def get(root, path):
    with open(os.path.join(root, path)) as f:
        return f.read()


class SubmoduleSync(unittest.TestCase):
    """trunk = the checkout that has every commit; slot = a tree without submodule content."""

    def setUp(self):
        self.top = tempfile.mkdtemp(prefix="submodule-sync-test.")
        self.addCleanup(shutil.rmtree, self.top)
        self.trunk, self.slot = os.path.join(self.top, "trunk"), os.path.join(self.top, "slot")
        gitdir = os.path.join(self.trunk, ".git/modules", SUB)
        self.tsub, self.ssub = os.path.join(self.trunk, SUB), os.path.join(self.slot, SUB)
        os.makedirs(self.tsub)
        git(self.top, "init", "-q", "-b", "main", self.trunk)
        os.makedirs(os.path.dirname(gitdir))
        git(self.tsub, "init", "-q", "-b", "main", "--separate-git-dir", gitdir, ".")
        put(self.tsub, "a.c", "one\n")
        put(self.tsub, "b.c", "keep\n")
        self.commit_sub("first")
        put(self.trunk, "build-freebsd/patches/series", "# order\n")
        self.record()
        git(self.top, "clone", "-q", self.trunk, self.slot)

    def commit_sub(self, message):
        git(self.tsub, "add", "-A")
        git(self.tsub, "commit", "-qm", message)

    def record(self):
        """Commit the superproject of trunk with the current submodule commit."""
        git(self.trunk, "update-index", "--add", "--cacheinfo",
            "160000,%s,%s" % (git(self.tsub, "rev-parse", "HEAD"), SUB))
        git(self.trunk, "add", "build-freebsd")
        git(self.trunk, "commit", "-qm", "record")

    def add_patch(self, name, old, new):
        body = "--- a/a.c\n+++ b/a.c\n@@ -1 +1 @@\n-%s\n+%s\n" % (old, new)
        put(self.trunk, "build-freebsd/patches/" + name, body)
        with open(os.path.join(self.trunk, "build-freebsd/patches/series"), "a") as f:
            f.write("foo %s\n" % name)

    def pull(self):
        git(self.slot, "-c", "submodule.recurse=false", "pull", "-q", "--no-recurse-submodules")

    def sync(self, *args, rc=0):
        env = dict(os.environ, DARLING_SRC_DIR=self.slot, **IDENTITY)
        r = subprocess.run([sys.executable, os.path.join(HERE, "submodule-sync.py"), *args], env=env,
                           capture_output=True, text=True)
        self.assertEqual(r.returncode, rc, r.stdout + r.stderr)
        return r.stdout

    def test_empty_slot_gets_commit_and_patches(self):
        self.add_patch("p1.patch", "one", "two")
        self.add_patch("p2.patch", "two", "three")
        self.record()
        self.pull()
        self.sync()
        self.assertEqual((get(self.ssub, "a.c"), get(self.ssub, "b.c")), ("three\n", "keep\n"))
        self.assertEqual(git(self.ssub, "rev-parse", "HEAD"), git(self.tsub, "rev-parse", "HEAD"))
        self.assertEqual(git(self.ssub, "status", "--porcelain"), "M a.c")

    def test_second_run_changes_nothing_and_new_commit_touches_only_its_files(self):
        self.sync()
        os.utime(os.path.join(self.ssub, "b.c"), (1, 1))
        self.assertNotIn("SYNCED", self.sync())
        put(self.tsub, "a.c", "newer\n")
        self.commit_sub("second")
        self.record()
        self.pull()
        self.assertIn("SYNCED foo", self.sync())
        self.assertEqual(get(self.ssub, "a.c"), "newer\n")
        self.assertEqual(os.stat(os.path.join(self.ssub, "b.c")).st_mtime, 1)

    def test_first_sync_of_an_old_tree_saves_what_was_there(self):
        self.sync()
        for name in ("darling-sync.json", "darling-sync.index"):
            os.unlink(os.path.join(self.slot, ".git/modules", SUB, name))
        put(self.ssub, "a.c", "stale\n")
        put(self.ssub, "extra.c", "x\n")
        self.assertIn("SAVED foo", self.sync())
        self.assertEqual(get(self.ssub, "a.c"), "one\n")
        self.assertFalse(os.path.exists(os.path.join(self.ssub, "extra.c")))
        ref = git(self.ssub, "for-each-ref", "--format=%(refname)", "refs/darling/replaced")
        self.assertEqual(git(self.ssub, "show", ref + ":a.c"), "stale")
        self.assertEqual(git(self.ssub, "show", ref + ":extra.c"), "x")

    def test_unrecorded_edit_is_refused_and_kept(self):
        self.sync()
        put(self.ssub, "a.c", "my work\n")
        put(self.ssub, "new.c", "my file\n")
        out = self.sync(rc=1)
        self.assertIn("a.c, new.c", out)
        self.assertEqual((get(self.ssub, "a.c"), get(self.ssub, "new.c")), ("my work\n", "my file\n"))

    def test_edit_recorded_as_a_patch_is_accepted(self):
        self.sync()
        put(self.ssub, "a.c", "two\n")
        self.add_patch("p1.patch", "one", "two")
        self.record()
        self.pull()
        self.assertNotIn("SYNCED", self.sync())
        self.assertEqual(get(self.ssub, "a.c"), "two\n")

    def test_submodule_commit_must_be_staged_in_the_superproject(self):
        self.sync()
        put(self.ssub, "a.c", "two\n")
        git(self.ssub, "commit", "-qam", "local work")
        self.assertIn("a.c", self.sync(rc=1))
        git(self.slot, "add", SUB)
        self.sync()
        self.assertEqual(get(self.ssub, "a.c"), "two\n")

    def test_patch_already_in_the_commit_is_named(self):
        put(self.tsub, "a.c", "two\n")
        self.commit_sub("folded")
        self.add_patch("p1.patch", "one", "two")
        self.record()
        self.pull()
        self.assertIn("p1.patch is already part of commit", self.sync(rc=1))

    def test_patch_that_does_not_apply_is_named(self):
        self.add_patch("p1.patch", "other", "two")
        self.record()
        self.pull()
        self.assertIn("p1.patch does not apply to commit", self.sync(rc=1))

    def test_commit_missing_everywhere_is_an_error(self):
        self.sync()
        git(self.slot, "update-index", "--cacheinfo", "160000,%s,%s" % ("1" * 40, SUB))
        self.assertIn("push it there", self.sync(rc=1))

    def test_submodule_never_checked_out_is_left_alone(self):
        git(self.slot, "update-index", "--add", "--cacheinfo", "160000,%s,src/external/bar" % ("2" * 40))
        self.assertIn("ABSENT bar", self.sync())

    def test_check_touches_no_file(self):
        self.sync()
        put(self.tsub, "a.c", "newer\n")
        self.commit_sub("second")
        self.record()
        self.pull()
        self.assertIn("DIFFERS foo", self.sync("--check"))
        self.assertEqual(get(self.ssub, "a.c"), "one\n")

    def test_key_follows_the_commit_and_the_patches_only(self):
        first = self.sync("--key", "foo")
        put(self.ssub, "a.c", "edited, not recorded\n")
        self.assertEqual(self.sync("--key", "foo"), first)
        self.add_patch("p1.patch", "one", "two")
        self.record()
        self.pull()
        patched = self.sync("--key", "foo")
        self.assertNotEqual(patched, first)
        put(self.tsub, "b.c", "newer\n")
        self.commit_sub("second")
        self.record()
        self.pull()
        self.assertNotIn(self.sync("--key", "foo"), (first, patched))
        self.sync("--key", "nosuch", rc=1)

    def test_keys_of_several_names_are_one_line_each_in_order(self):
        one = self.sync("--key", "foo")
        self.assertEqual(self.sync("--key", "foo", "foo"), one * 2)
        self.assertEqual(self.sync("--key", "nosuch", "foo", rc=1).splitlines()[:2], ["-", one.strip()])


if __name__ == "__main__":
    unittest.main()
