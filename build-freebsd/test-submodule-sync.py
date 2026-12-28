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

    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        # every case starts from the same trunk+slot fixture: build it once, copy the directory per test
        cls.tpl_top = tempfile.mkdtemp(prefix="submodule-sync-tpl.")
        top = cls.tpl_top
        trunk, slot = os.path.join(top, "trunk"), os.path.join(top, "slot")
        gitdir = os.path.join(trunk, ".git/modules", SUB)
        tsub = os.path.join(trunk, SUB)
        os.makedirs(tsub)
        git(top, "init", "-q", "-b", "main", trunk)
        os.makedirs(os.path.dirname(gitdir))
        git(tsub, "init", "-q", "-b", "main", "--separate-git-dir", gitdir, ".")
        put(tsub, "a.c", "one\n")
        put(tsub, "b.c", "keep\n")
        git(tsub, "add", "-A")
        git(tsub, "commit", "-qm", "first")
        put(trunk, "build-freebsd/patches/series", "# order\n")
        git(trunk, "update-index", "--add", "--cacheinfo",
            "160000,%s,%s" % (git(tsub, "rev-parse", "HEAD"), SUB))
        git(trunk, "add", "build-freebsd")
        git(trunk, "commit", "-qm", "record")
        git(top, "clone", "-q", trunk, slot)
        cls.tpl_trunk, cls.tpl_slot = trunk, slot

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tpl_top, ignore_errors=True)
        super().tearDownClass()

    def _relocate(self, old_top, new_top):
        # the template's absolute paths are in submodule .git pointers and git configs; point the copy at itself
        for base in (os.path.join(new_top, "trunk"), os.path.join(new_top, "slot")):
            for root, _dirs, files in os.walk(base):
                for fn in files:
                    if fn not in (".git", "config", "gitdir", "commondir"):
                        continue
                    path = os.path.join(root, fn)
                    try:
                        with open(path, "r", errors="replace") as f:
                            data = f.read()
                    except OSError:
                        continue
                    if old_top in data:
                        with open(path, "w") as f:
                            f.write(data.replace(old_top, new_top))

    def setUp(self):
        self.top = tempfile.mkdtemp(prefix="submodule-sync-test.")
        self.addCleanup(shutil.rmtree, self.top)
        self.trunk, self.slot = os.path.join(self.top, "trunk"), os.path.join(self.top, "slot")
        shutil.copytree(self.tpl_trunk, self.trunk, symlinks=True)
        shutil.copytree(self.tpl_slot, self.slot, symlinks=True)
        self._relocate(self.tpl_top, self.top)
        self.tsub, self.ssub = os.path.join(self.trunk, SUB), os.path.join(self.slot, SUB)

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

    def test_file_restored_to_the_commit_gets_its_patches_again(self):
        self.patched()
        git(self.ssub, "restore", "--staged", "--worktree", "a.c")
        self.assertEqual(get(self.ssub, "a.c"), "one\n")
        out = self.sync("--check")
        self.assertIn("DIFFERS foo", out)
        self.assertIn("SUBMODULE-REVERT foo: a.c back at commit", out)
        out = self.sync()
        self.assertIn("SYNCED foo", out)
        self.assertIn("SUBMODULE-REVERT foo: a.c back at commit", out)
        self.assertEqual(get(self.ssub, "a.c"), "two\n")
        self.assertNotIn("SUBMODULE-REVERT", self.sync())               # what the sync wrote is no revert
        put(self.ssub, "b.c", "my work\n")                             # a real edit beside it is still refused
        git(self.ssub, "restore", "a.c")
        self.refused("b.c")
        self.assertEqual((get(self.ssub, "a.c"), get(self.ssub, "b.c")), ("one\n", "my work\n"))

    def test_first_patch_of_a_file_is_not_a_revert(self):
        self.sync()
        self.settle()
        self.add_patch("p1.patch", "one", "two")
        self.record()
        self.pull()
        self.assertNotIn("SUBMODULE-REVERT", self.sync("--check"))
        self.assertNotIn("SUBMODULE-REVERT", self.sync())
        self.assertEqual(get(self.ssub, "a.c"), "two\n")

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

    # START_STAMP_CASES
    def settle(self):
        """Sync until the stamp answers: the run that writes files records none, the next one checks and records."""
        self.sync()
        self.sync()
        self.assertIn(" unchanged=1 ", self.sync())

    def patched(self):
        self.add_patch("p1.patch", "one", "two")
        self.record()
        self.pull()
        self.settle()

    def shim_git(self):
        """git that logs its arguments and, with RACE_FILE set, writes that file after the content was read."""
        bin_dir, log = os.path.join(self.top, "bin"), os.path.join(self.top, "git.log")
        put(bin_dir, "git", '#!/bin/sh\necho "$@" >>"%s"\n'
            'if [ "$3" = write-tree ] && [ -n "$RACE_FILE" ]; then echo mine >"$RACE_FILE"; fi\n'
            'exec %s "$@"\n' % (log, shutil.which("git")))
        os.chmod(os.path.join(bin_dir, "git"), 0o755)
        path = os.environ["PATH"]
        os.environ["PATH"] = bin_dir + os.pathsep + path
        self.addCleanup(os.environ.__setitem__, "PATH", path)
        self.addCleanup(os.environ.pop, "RACE_FILE", None)
        return log

    def refused(self, name):
        out = self.sync(rc=1)
        self.assertIn("edits that the branch does not record", out)
        self.assertIn(name, out)

    def test_unchanged_submodule_is_answered_without_git(self):
        self.patched()
        log = self.shim_git()
        self.sync()
        self.sync("--check")
        with open(log) as f:
            self.assertEqual([line for line in f if line.startswith("-C %s " % self.ssub)], [])

    def test_stamp_edit_of_a_patched_file_is_seen(self):
        self.patched()
        path = os.path.join(self.ssub, "a.c")
        before = os.stat(path)
        put(self.ssub, "a.c", "TWO\n")                                 # same size
        os.utime(path, ns=(before.st_atime_ns, before.st_mtime_ns))     # same mtime
        self.refused("a.c")
        self.assertEqual(get(self.ssub, "a.c"), "TWO\n")

    def test_stamp_edit_of_a_patch_is_seen(self):
        self.patched()
        name = os.path.join(self.trunk, "build-freebsd/patches/p1.patch")
        with open(name) as f:
            body = f.read()
        with open(name, "w") as f:
            f.write(body.replace("+two", "+six"))
        self.record()
        self.pull()
        self.assertIn("SYNCED foo", self.sync())
        self.assertEqual(get(self.ssub, "a.c"), "six\n")

    def test_stamp_moved_pointer_is_seen(self):
        self.settle()
        put(self.tsub, "a.c", "newer\n")
        self.commit_sub("second")
        self.record()
        self.pull()
        self.assertIn("SYNCED foo", self.sync())
        self.assertEqual(get(self.ssub, "a.c"), "newer\n")

    def test_stamp_deleted_file_is_seen(self):
        self.patched()
        os.unlink(os.path.join(self.ssub, "a.c"))
        self.refused("a.c")

    def test_stamp_other_changes_of_the_worktree_are_seen(self):
        os.makedirs(os.path.join(self.tsub, "dir"))
        put(self.tsub, "dir/c.c", "c\n")
        self.commit_sub("dir")
        self.record()
        self.pull()
        self.settle()
        os.makedirs(os.path.join(self.ssub, "dir/empty"))
        self.settle()                                   # an empty directory is no change, and is watched from now on
        put(self.ssub, "dir/empty/new.c", "x\n")
        self.refused("dir/empty/new.c")
        os.unlink(os.path.join(self.ssub, "dir/empty/new.c"))
        self.settle()
        os.chmod(os.path.join(self.ssub, "b.c"), 0o755)
        self.refused("b.c")

    def test_stamp_commit_inside_the_submodule_is_seen(self):
        self.settle()
        git(self.ssub, "commit", "-q", "--allow-empty", "-m", "local work")
        self.assertIn("is not recorded by the branch", self.sync(rc=1))

    def test_stamp_is_not_taken_of_a_file_written_during_the_check(self):
        self.sync()
        self.shim_git()
        os.environ["RACE_FILE"] = os.path.join(self.ssub, "b.c")
        self.assertIn(" unchanged=0 ", self.sync())     # checked, and written right after its content was read
        del os.environ["RACE_FILE"]
        self.refused("b.c")

    def test_stamp_edit_in_a_nested_submodule_is_seen(self):
        dep, modules = os.path.join(self.tsub, "dep"), os.path.join(self.trunk, ".git/modules", SUB, "modules/dep")
        os.makedirs(dep)
        os.makedirs(os.path.dirname(modules))
        git(dep, "init", "-q", "-b", "main", "--separate-git-dir", modules, ".")
        put(dep, "d.c", "d\n")
        git(dep, "add", "-A")
        git(dep, "commit", "-qm", "dep")
        self.commit_sub("with dep")
        self.record()
        self.pull()
        self.sync()
        self.sync()
        self.assertIn(" unchanged=2 ", self.sync())
        put(os.path.join(self.ssub, "dep"), "d.c", "mine\n")
        self.refused("d.c")
    # END_STAMP_CASES


if __name__ == "__main__":
    unittest.main()
