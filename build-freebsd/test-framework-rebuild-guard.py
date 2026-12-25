#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/test-framework-rebuild-guard.py
# PURPOSE: framework-rebuild-guard.sh on a throwaway tree: what makes it rebuild, what does not, what it refuses.
# DEPENDENCIES: git, python3, sh, md5. Run: python3 build-freebsd/test-framework-rebuild-guard.py
# END_AI_HEADER
import os
import re
import shutil
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
IDENTITY = {"GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@t", "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@t"}
ROW = "lib/One lib/Two | submodule:foo src/dir/ src/one.c | sh build.sh\n"


class Guard(unittest.TestCase):
    """One command installs two images from a submodule, a directory and a file."""

    def setUp(self):
        self.top = tempfile.mkdtemp(prefix="framework-guard-test.")
        self.addCleanup(shutil.rmtree, self.top)
        self.src = os.path.join(self.top, "src")
        subprocess.run(["git", "init", "-q", self.src], check=True)
        os.mkdir(os.path.join(self.src, "build-freebsd"))
        for name in ("framework-rebuild-guard.sh", "submodule-sync.py"):
            shutil.copy(os.path.join(HERE, name), os.path.join(self.src, "build-freebsd"))
        self.put("build-freebsd/patches/series", "foo fix.patch\n")
        self.put("build-freebsd/patches/fix.patch", "first version\n")
        self.put("build-freebsd/framework-stage-list.txt", ROW)
        self.put("src/dir/a b.h", "a\n")
        self.put("src/one.c", "one\n")
        self.put("build.sh", 'echo run >>"$BUILD/runs"; mkdir -p "$OVERLAY/lib"\n'
                             'date +%N >"$OVERLAY/lib/One"; echo two >"$OVERLAY/lib/Two"\n')
        self.point_submodule("1" * 40)
        os.mkdir(os.path.join(self.top, "build"))

    def put(self, path, text):
        full = os.path.join(self.src, path)
        os.makedirs(os.path.dirname(full), exist_ok=True)
        with open(full, "w") as f:
            f.write(text)

    def point_submodule(self, commit):
        subprocess.run(["git", "-C", self.src, "update-index", "--add", "--cacheinfo",
                        "160000,%s,src/external/foo" % commit], check=True, env=dict(os.environ, **IDENTITY))

    def guard(self, mode, rc=0):
        env = dict(os.environ, DARLING_SRC_DIR=self.src, OVERLAY=self.top + "/overlay", BUILD=self.top + "/build")
        r = subprocess.run(["sh", self.src + "/build-freebsd/framework-rebuild-guard.sh", mode],
                           env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, rc, r.stdout + r.stderr)
        return r.stdout

    def runs(self):
        with open(self.top + "/build/runs") as f:
            return len(f.readlines())

    def test_one_command_run_covers_every_image_of_the_row(self):
        out = self.guard("--rebuild")
        self.assertEqual(self.runs(), 1)
        self.assertIn("rebuilt fw=One", out)
        self.assertIn("rebuilt fw=Two", out)
        self.guard("--check")
        self.assertIn("keep fw=Two", self.guard("--rebuild"))
        self.assertEqual(self.runs(), 1)

    def test_any_changed_source_rebuilds(self):
        self.guard("--rebuild")
        changes = [lambda: self.put("build-freebsd/patches/fix.patch", "second version\n"),
                   lambda: self.point_submodule("2" * 40),
                   lambda: self.put("src/dir/new.h", "new\n"),
                   lambda: self.put("src/one.c", "changed\n")]
        for n, change in enumerate(changes, 2):
            change()
            self.assertIn("reason=source-changed", self.guard("--check", rc=1))
            self.guard("--rebuild")
            self.assertEqual(self.runs(), n)

    def test_a_stale_image_names_what_changed(self):
        self.guard("--rebuild")
        series = "foo fix.patch\nfoo more.patch\n"
        changes = [("build-freebsd/patches/fix.patch",
                    lambda: self.put("build-freebsd/patches/fix.patch", "second version\n")),
                   ("build-freebsd/patches/more.patch",
                    lambda: (self.put("build-freebsd/patches/more.patch", "more\n"),
                             self.put("build-freebsd/patches/series", series))),
                   ("order-of-patches",
                    lambda: self.put("build-freebsd/patches/series", "foo more.patch\nfoo fix.patch\n")),
                   ("build-freebsd/patches/more.patch",
                    lambda: self.put("build-freebsd/patches/series", "foo fix.patch\n")),
                   ("src/external/foo", lambda: self.point_submodule("2" * 40)),
                   ("src/one.c", lambda: self.put("src/one.c", "changed\n"))]
        for name, change in changes:
            change()
            out = self.guard("--check", rc=1)
            self.assertEqual([l for l in out.splitlines() if " changed " in l],
                             ["FRAMEWORK-CHK changed framework=One sources=" + name])
            self.assertIn("changed framework=One sources=" + name, self.guard("--rebuild"))
        self.assertNotIn(" changed ", self.guard("--check"))

    def test_newer_file_with_the_same_content_is_kept(self):
        self.guard("--rebuild")
        os.utime(self.src + "/src/one.c", (4e9, 4e9))
        self.guard("--rebuild")
        self.assertEqual(self.runs(), 1)

    def test_replaced_image_is_rebuilt(self):
        self.guard("--rebuild")
        with open(self.top + "/overlay/lib/Two", "w") as f:
            f.write("somebody else's\n")
        self.assertIn("framework=Two", self.guard("--check", rc=1))
        self.assertIn("Two:md5-drift", self.guard("--rebuild"))

    def test_failed_build_is_not_recorded(self):
        self.guard("--rebuild")
        self.put("build.sh", "echo broken source; exit 3\n")
        self.put("src/one.c", "changed\n")
        for _ in range(2):
            self.assertIn("broken source", self.guard("--rebuild", rc=1))

    def test_image_of_the_source_tree(self):
        self.put("build-freebsd/framework-stage-list.txt", "src:tool/ld | src/one.c | sh tool.sh\n")
        self.put("tool.sh", 'echo run >>"$BUILD/runs"; mkdir -p "$SRC/tool"; cp "$SRC/src/one.c" "$SRC/tool/ld"\n')
        self.assertIn("rebuilt fw=ld", self.guard("--rebuild"))
        self.assertIn("keep fw=ld", self.guard("--rebuild"))
        self.put("src/one.c", "changed\n")
        self.assertIn("reason=source-changed", self.guard("--check", rc=1))
        self.guard("--rebuild")
        self.assertEqual(self.runs(), 2)
        os.remove(self.src + "/tool/ld")
        self.assertIn("reason=missing", self.guard("--check", rc=1))

    def test_missing_source_is_an_error(self):
        self.put("build-freebsd/framework-stage-list.txt", ROW.replace("src/one.c", "src/gone.c"))
        self.assertIn("no such source: src/gone.c", self.guard("--rebuild", rc=1))
        self.put("build-freebsd/framework-stage-list.txt", ROW.replace("submodule:foo", "submodule:bar"))
        self.assertIn("no such source: submodule:bar", self.guard("--rebuild", rc=1))

    def test_image_the_command_does_not_install_is_an_error(self):
        self.put("build-freebsd/framework-stage-list.txt", ROW.replace("lib/Two", "lib/Three"))
        self.assertIn("framework=Three the command did not install it", self.guard("--rebuild", rc=1))

    def test_a_resources_row_holds_every_listed_file(self):
        """A row of resources:<framework> takes its images from the framework's CMakeLists.txt, each one checked."""
        shutil.copy(os.path.join(HERE, "framework-resources.py"), os.path.join(self.src, "build-freebsd"))
        appkit = "src/external/cocotron/AppKit/"
        cmake = ('set(FRAMEWORK_VERSION "C")\nset(AppKit_resources\n Info.plist Info.plist\n en.lproj/A.nib a.nib\n)\n'
                 "add_framework(AppKit CURRENT_VERSION RESOURCES ${AppKit_resources} VERSION ${FRAMEWORK_VERSION})\n")
        self.put(appkit + "CMakeLists.txt", cmake)
        self.put(appkit + "Info.plist", "plist\n")
        self.put(appkit + "a.nib", "nib\n")
        self.put("build-freebsd/framework-stage-list.txt", "resources:AppKit | %s | python3 build-freebsd/"
                 'framework-resources.py --install --src "$SRC" --overlay "$OVERLAY" AppKit\n' % appkit)
        self.assertIn("rebuilt resources=AppKit files=2", self.guard("--rebuild"))
        self.assertIn("resources=AppKit ok=2", self.guard("--check"))
        self.assertIn("resources=AppKit:2/2", self.guard("--key"))
        nib = "AppKit.framework/Versions/C/Resources/en.lproj/A.nib"
        installed = self.top + "/overlay/System/Library/Frameworks/" + nib
        os.remove(installed)
        out = self.guard("--check", rc=1)
        self.assertIn("framework=%s installed=none reason=missing" % nib, out)
        self.assertIn("resources=AppKit ok=1", out)
        self.guard("--rebuild")
        with open(installed, "w") as f:
            f.write("another\n")
        self.assertIn("reason=md5-drift", self.guard("--check", rc=1))
        self.guard("--rebuild")
        self.put(appkit + "a.nib", "changed\n")
        self.assertIn("reason=source-changed", self.guard("--check", rc=1))
        self.guard("--rebuild")
        with open(installed) as f:
            self.assertEqual(f.read(), "changed\n")
        self.put(appkit + "CMakeLists.txt", "add_framework(AppKit)\n")
        self.assertIn("framework=AppKit resources=no-list", self.guard("--check", rc=1))

    def test_the_tree_list_runs_the_stub_generator_when_its_inputs_change(self):
        """The tree's own row, on the throwaway tree with a stand-in for the generator's script."""
        with open(os.path.join(HERE, "framework-stage-list.txt")) as f:
            rows = [r for r in f.read().splitlines() if r.strip() and not r.startswith("#")]
        stub = [n for n, r in enumerate(rows) if "build-stub-data.sh --install" in r]
        self.assertEqual(stub, [len(rows) - 1], "one row runs the generator, after the frameworks it reads")
        listed = [i for r in rows for i in r.split("|")[0].split()]
        self.assertEqual(sorted({i for i in listed if listed.count(i) > 1}), [], "an image has one row")
        images, sources, command = (c.strip() for c in rows[-1].split("|"))
        self.assertIn("usr/lib/darling-extras.dylib", images.split())
        fake = []
        for s in sources.split():
            if s.startswith("submodule:"):
                fake.append("submodule:foo")
                continue
            self.assertTrue(os.path.exists(os.path.join(HERE, os.pardir, s)), "no such source in the tree: " + s)
            self.put(s + "behaviors/x.c" if s.endswith("/") else s, "first\n")
            fake.append(s)
        self.put("build-freebsd/build-stub-data.sh", 'echo "$@" >>"$BUILD/runs"\nfor i in %s; do\n'
                 '\tmkdir -p "$OVERLAY/${i%%/*}"; echo built >"$OVERLAY/$i"\ndone\n' % images)
        self.put("build-freebsd/framework-stage-list.txt", "%s | %s | %s\n" % (images, " ".join(fake), command))
        self.guard("--rebuild")
        self.guard("--rebuild")
        with open(self.top + "/build/runs") as f:
            self.assertEqual(f.read(), "--install\n")
        changed = ["build-freebsd/rebuild-stub-data.py", "build-freebsd/stub-data-images.txt",
                   "build-freebsd/stub-frameworks/behaviors/x.c"]
        for n, path in enumerate(changed, 2):
            self.put(path, "second\n")
            self.assertIn("darling-extras.dylib:source-changed", self.guard("--rebuild"))
            self.assertEqual(self.runs(), n)

    def test_a_row_names_what_its_sources_run_and_load(self):
        """A script that a source runs, a module or a list that it imports or opens beside itself changes what the row
        builds, as the source does: a row without it keeps a stale image."""
        loads = {
            ".sh": r"""(?:\bsh|\bpython3|^[ \t]*\.)[ \t]+(?:-\w+[ \t]+)*"(?:\$\{?SRC\}?/build-freebsd|\$\{?HERE\}?|"""
                   r"""\$\(dirname "\$0"\))/([\w.-]+\.(?:sh|py))\"""",
            ".py": r"""^\s*(?:from|import)\s+(\w+)|\bjoin\([^\n]*,\s*["']([\w.-]+\.(?:py|txt))["']\)""",
        }
        # two judge whether an image is stale; the third brings a submodule to the state a row names as submodule:
        not_inputs = {"guest-images.sh", "framework-rebuild-guard.sh", "submodule-sync.py"}
        # its stand-in pass re-makes two images of the generator row, which names the generator
        other_row = {("build-foundation-only.sh", "rebuild-stub-data.py")}
        with open(os.path.join(HERE, "framework-stage-list.txt")) as f:
            rows = [r.split("|") for r in f.read().splitlines() if r.count("|") == 2 and not r.startswith("#")]
        missing = []
        for images, sources, _command in rows:
            named = set(sources.split())
            todo = [s[len("build-freebsd/"):] for s in named if re.match(r"build-freebsd/[^/]+\.(sh|py)$", s)]
            loaded = set(todo)
            while todo:
                script = todo.pop()
                kind = os.path.splitext(script)[1]
                with open(os.path.join(HERE, script)) as f:
                    body = "\n".join(l for l in f.read().split("\n") if not l.lstrip().startswith("#"))
                for found in re.findall(loads[kind], body, re.M):
                    name = found if kind == ".sh" else found[1] or found[0] + ".py"
                    if (script, name) in other_row or name in loaded | not_inputs:
                        continue
                    if os.path.isfile(os.path.join(HERE, name)):
                        loaded.add(name)
                        if name.endswith((".sh", ".py")):
                            todo.append(name)
            missing += [(images.split()[0].rsplit("/", 1)[-1], n) for n in sorted(loaded)
                        if "build-freebsd/" + n not in named]
        self.assertEqual(missing, [])


if __name__ == "__main__":
    unittest.main()
