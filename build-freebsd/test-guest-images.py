#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/test-guest-images.py
# PURPOSE: guest-images.sh on a throwaway tree with a stand-in cmake, ninja and make: what it builds, installs,
#          refuses, that the two guest launchers stop on stale images and that launch-dynamic is built again.
# DEPENDENCIES: python3, sh, md5. Run: python3 build-freebsd/test-guest-images.py [GuestImages.test_name ...]
# END_AI_HEADER
import concurrent.futures
import hashlib
import os
import re
import shutil
import struct
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
import sys
sys.path.insert(0, HERE)
from guard_stand import copy_stand
KERNEL = "usr/lib/system/libsystem_kernel.dylib"
TARGET = "src/external/xnu/darling/src/libsystem_kernel/libsystem_kernel.dylib"
PLATFORM = "usr/lib/system/libsystem_platform.dylib"
DYLD = "usr/lib/dyld"
INFO = "usr/lib/system/libsystem_info.dylib"
LIBC = "usr/lib/system/libsystem_c.dylib"
UMBRELLA = "usr/lib/libSystem.B.dylib"
ASL = "usr/lib/system/libsystem_asl.dylib"
PREBUILT = b"prebuilt dyld\n"
MLDR = "dserver/mldr-real/mldr"
LAUNCHER = "launch-dynamic"
LAUNCHER_SOURCE = "tests/launch-dynamic-smoke.c"
KERNEL_ROW = (KERNEL + " " + PLATFORM + " | src/libsimple/ build-freebsd/narrow-build-kernel.sh"
              " | sh build-freebsd/narrow-build-kernel.sh\n")
PREBUILT_ROW = (DYLD + " | build-freebsd/guest-dyld.md5 build-freebsd/build-dyld-only.sh"
                " build-freebsd/guest-dyld.rpc src/external/darlingserver/scripts/generate-rpc-wrappers.py"
                " | sh build-freebsd/build-dyld-only.sh --prebuilt\n")
TREE_ROW = DYLD + " | src/libsimple/ build-freebsd/build-dyld-only.sh | sh build-freebsd/build-dyld-only.sh\n"
# ninja -C <build> (-t inputs <target> | -t deps | <target>); the "image" is a Mach-O header plus the sources
FAKE_NINJA = """#!/bin/sh
bd=$2; shift 2
case "$1 $2" in
"-t inputs") cat "$FAKE/inputs" ;;
"-t deps") [ ! -f "$FAKE/deps" ] || cat "$FAKE/deps" ;;
*) echo "$1" >>"$FAKE/builds"; mkdir -p "$(dirname "$bd/$1")"; cat "$FAKE/header" "$DARLING_SRC_DIR"/src/libsimple/* >"$bd/$1" ;;
esac
"""
# cc -o <out> <source> -lpthread: the "binary" is the source; a source that says BROKEN does not compile
FAKE_CC = r"""#!/bin/sh
[ "$1" != --version ] || { echo "stand-in cc"; exit 0; }
# like a linker that fails half way, it spoils the file it was told to write
! grep BROKEN "$3" >&2 || { : >"$2"; exit 1; }
echo cc >>"$FAKE/compiles"
{ echo '#!/bin/sh'; sed 's/^/# /' "$3"; } >"$2"
"""
# llvm-objdump --macho --lazy-bind <image>: a stand-in image is not a file it can read, its table is $FAKE/lazy-bind
FAKE_OBJDUMP = """#!/bin/sh
[ ! -f "$FAKE/lazy-bind" ] || cat "$FAKE/lazy-bind"
"""
FAKE_CMAKE = """#!/bin/sh
[ "$1" != . ] || exit 0
while [ $# -gt 0 ]; do case "$1" in -S) s=$2; shift ;; -B) b=$2; shift ;; esac; shift; done
mkdir -p "$b"; : >"$b/build.ninja"; echo configure >>"$FAKE/configures"
printf '%s\n' "CMAKE_HOME_DIRECTORY:INTERNAL=$s" CMAKE_BUILD_TYPE:STRING= COMPONENTS:STRING=system >"$b/CMakeCache.txt"
"""
# the make of the mldr build: one object, its depfile naming what $FAKE/mldr-reads lists, the sources as "binary"
FAKE_MAKE = r"""#!/bin/sh
src=$(sed -n 's/^set(SRC  *\(.*\))$/\1/p' CMakeLists.txt)
echo mldr >>"$FAKE/builds"
mkdir -p CMakeFiles/mldr.dir
: >CMakeFiles/mldr.dir/mldr.c.o
{ printf 'CMakeFiles/mldr.dir/mldr.c.o: \\\n'; sed 's/$/ \\/' "$FAKE/mldr-reads"; echo; } >CMakeFiles/mldr.dir/mldr.c.o.d
cat "$src"/startup/mldr/*.c >mldr
"""


# the submodule-sync.py of the test tree: it notes each run; a submodule is what its directory holds
FAKE_SYNC = """import hashlib, os, sys
with open(os.environ["FAKE"] + "/syncs", "a") as log:
    log.write(" ".join(["run"] + sys.argv[1:]) + "\\n")
for name in sys.argv[2:] if sys.argv[1:2] == ["--key"] else []:
    digest = hashlib.sha256(name.encode())
    for top, dirs, files in sorted(os.walk(os.path.join(os.environ["DARLING_SRC_DIR"], "src/external", name))):
        for leaf in sorted(files):
            with open(os.path.join(top, leaf), "rb") as f:
                digest.update(f.read())
    print(digest.hexdigest())
"""


class GuestImages(unittest.TestCase):
    def setUp(self):
        self.top = tempfile.mkdtemp(prefix="guest-images-test.")
        self.addCleanup(shutil.rmtree, self.top)
        self.src, self.bd, self.od = (os.path.join(self.top, n) for n in ("src", "build", "overlay"))
        for name in ("guest-images.sh", "narrow-build-kernel.sh", "build-dyld-only.sh",
                     "guest-probe.sh", "chrome-wl-run.sh"):
            os.makedirs(self.src + "/build-freebsd", exist_ok=True)
            shutil.copy(os.path.join(HERE, name), self.src + "/build-freebsd")
        copy_stand(self.src + "/build-freebsd")
        self.rows(KERNEL_ROW, PREBUILT_ROW)
        self.put(self.src + "/build-freebsd/guest-dyld.md5", "# declared\n%s\n" % hashlib.md5(PREBUILT).hexdigest())
        self.generator("rules one\n")
        self.checked_against("rules one\n")
        self.put(self.src + "/build-freebsd/submodule-sync.py", FAKE_SYNC)
        self.put(self.src + "/build-freebsd/probe-launch.sh", "")
        self.put(self.src + "/src/libsimple/a.c", "one\n")
        self.put(self.src + "/src/other/x.h", "x\n")
        self.put(self.src + "/build-host-tools/ld64/x86_64-apple-darwin20-ld", "", 0o755)
        self.put(self.src + "/build-host-tools/build-mig", "", 0o755)
        self.put(self.top + "/bin/llvm-objdump", FAKE_OBJDUMP, 0o755)
        self.put(self.top + "/bin/ninja", FAKE_NINJA, 0o755)
        self.put(self.top + "/bin/cmake", FAKE_CMAKE, 0o755)
        self.put(self.top + "/bin/cc", FAKE_CC, 0o755)
        self.put(self.top + "/inputs", self.src + "/src/libsimple/a.c\n")
        self.filetype(6)
        self.put(self.od + "/" + KERNEL, "old kernel\n")
        self.put(self.od + "/" + DYLD, PREBUILT)

    def generator(self, text):
        self.put(self.src + "/src/external/darlingserver/scripts/generate-rpc-wrappers.py", text)

    def checked_against(self, text):
        self.put(self.src + "/build-freebsd/guest-dyld.rpc", "# checked\n%s\n" % hashlib.md5(text.encode()).hexdigest())

    def put(self, path, data, mode=0o644):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data.encode() if isinstance(data, str) else data)
        os.chmod(path, mode)

    def get(self, path):
        with open(path, "rb") as f:
            return f.read()

    def rows(self, *rows):
        self.put(self.src + "/build-freebsd/guest-image-list.txt", "".join(rows))

    def filetype(self, n):
        self.put(self.top + "/header", struct.pack("<IIIIIIII", 0xfeedfacf, 0x01000007, 3, n, 0, 0, 0, 0))

    def environ(self, locale="C"):
        return dict(os.environ, DARLING_SRC_DIR=self.src, DARLING_BUILD_DIR=self.bd, DARLING_OVERLAY=self.od,
                    FAKE=self.top, PATH=self.top + "/bin:" + os.environ["PATH"], LC_ALL=locale, TMPDIR=self.top,
                    INSTALL_CANON_LOCK=self.top + "/install.lock", DARLING_INSTALLED_LIBEXEC=self.top + "/installed",
                    FRAMEWORK_TOOL_PATH=self.top + "/bin:/usr/bin:/bin")

    def run_guest(self, mode, rc=0, locale="C"):
        r = subprocess.run(["sh", self.src + "/build-freebsd/guest-images.sh", mode],
                           env=self.environ(locale), capture_output=True, text=True)
        log = self.bd + "/guest-rebuild.log"
        out = r.stdout + r.stderr + (self.get(log).decode(errors="replace") if os.path.exists(log) else "")
        self.assertEqual(r.returncode, rc, out)
        return out

    def launch(self, script, *args):
        env = dict(os.environ, DARLING_SRC_DIR=self.src, DARLING_BUILD_DIR=self.bd, DARLING_OVERLAY=self.od,
                   CHROME_APP=self.top, XDG_RUNTIME_DIR=self.top, WAYLAND_DISPLAY="wayland-test", FAKE=self.top)
        for name in ("CHROME_SR_LAUNCH", "BSD_SDK_FLAT"):
            env.pop(name, None)
        r = subprocess.run(["sh", self.src + "/build-freebsd/" + script, *args], env=env, capture_output=True, text=True)
        return r.returncode, r.stdout, r.stderr

    # START_BUILDER_STAND_INS
    # Contract: a script of this tree which a row runs, and which the test tree has not, is stood in for by one that
    # installs every image of the rows running it. A source stand-in would be executed in its place.
    def builder_stand_ins(self, rows):
        made = {}
        for images, _, command in (row.split("|", 2) for row in rows):
            for word in re.split(r"""[\s"';&()]+""", command):
                name = re.sub(r"^(\$\{?SRC\}?)?/", "", word)
                if (name.endswith((".sh", ".py")) and os.path.isfile(os.path.join(os.path.dirname(HERE), name))
                        and not os.path.exists(os.path.join(self.src, name))):
                    made.setdefault(name, []).extend(images.split())
        for name, images in made.items():
            body = ("""#!/bin/sh
set -e
for image in %s; do
	case $image in
	build:*) path=$DARLING_BUILD_DIR/${image#build:} ;;
	src:*) path=$DARLING_SRC_DIR/${image#src:} ;;
	*) path=$DARLING_OVERLAY/$image ;;
	esac
	mkdir -p "$(dirname "$path")"
	echo "stand-in build of $image" >"$path"
done
""" % " ".join(images))
            if name.endswith(".py"):
                body = "import subprocess\nsubprocess.run(['sh', '-c', %r], check=True)\n" % body
            self.put(os.path.join(self.src, name), body, 0o755)
    # END_BUILDER_STAND_INS

    def real_rows(self, prefix):
        """The rows of guest-image-list.txt of this tree whose image starts so, with stand-ins for what they run
        and read."""
        text = self.get(HERE + "/guest-image-list.txt").decode()
        rows = [line + "\n" for line in text.splitlines() if line.startswith(prefix)]
        self.rows(*rows)
        self.builder_stand_ins(rows)
        for row in (line.split("|") for line in rows):
            for name in row[1].split():
                if name.startswith("submodule:"):
                    name = "src/external/%s/" % name[len("submodule:"):]
                elif name.startswith("tool:"):
                    continue
                path = os.path.join(self.src, name)
                if name.endswith("/"):
                    self.put(path + "stand-in", "one\n")
                elif not os.path.exists(path):
                    # a name list stays empty: the fake images define no symbol
                    self.put(path, "" if "/guest-exports/" in path else "one\n")

    def mldr_tree(self):
        """The mldr row of this tree and the script it names, compiled by a stand-in make."""
        self.real_rows("build:dserver/")
        for name in ("build-mldr-only.sh", "install-under-canon-lock.sh", "tree-owner.sh"):
            shutil.copy(os.path.join(HERE, name), self.src + "/build-freebsd")
        copy_stand(self.src + "/build-freebsd")
        self.generator("# rules one\n")
        self.put(self.src + "/build-freebsd/xlate-table-check.sh", "exit 0\n")
        self.put(self.src + "/src/startup/mldr/mldr.c", "mldr one\n")
        self.put(self.top + "/bin/make", FAKE_MAKE, 0o755)
        self.put(self.top + "/bin/sysctl", "#!/bin/sh\necho 1\n", 0o755)
        self.put(self.top + "/mldr-reads", self.src + "/src/startup/mldr/mldr.c\n")
        self.put(self.bd + "/" + MLDR, "old mldr\n", 0o755)

    def build_mldr(self, rc=0):
        """With no overlay and no source directory in the environment, as a run by hand."""
        env = self.environ()
        del env["DARLING_SRC_DIR"], env["DARLING_OVERLAY"]
        r = subprocess.run(["sh", self.src + "/build-freebsd/build-mldr-only.sh"],
                           env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, rc, r.stdout + r.stderr)
        return r.stdout + r.stderr

    def lines(self, name):
        path = self.top + "/" + name
        return len(self.get(path).split()) if os.path.exists(path) else 0

    def builds(self):
        return self.lines("builds")

    def test_builds_once_and_then_only_hashes(self):
        self.run_guest("--rebuild")
        self.assertTrue(self.get(self.od + "/" + KERNEL).endswith(b"one\n"))
        self.assertEqual(self.get(self.od + "/" + KERNEL + ".prev"), b"old kernel\n")
        self.run_guest("--check")
        self.assertIn("keep fw=libsystem_kernel.dylib", self.run_guest("--rebuild"))
        self.assertEqual(self.builds(), 2)   # one target for each image of the kernel row

    def test_the_stage_list_is_rebuilt_and_checked_with_the_guest_images(self):
        source, staged = self.src + "/build-freebsd/staged.c", self.od + "/usr/lib/staged.dylib"
        self.put(source, "one\n")
        self.put(self.src + "/build-freebsd/framework-stage-list.txt", "usr/lib/staged.dylib | build-freebsd/staged.c"
                 ' | cat build-freebsd/staged.c >"$OVERLAY/usr/lib/staged.dylib"\n')
        self.run_guest("--rebuild-guest")
        self.assertFalse(os.path.exists(staged))
        self.assertIn("STAGECHK FAIL staged images", self.run_guest("--check", rc=1))
        self.run_guest("--rebuild")
        self.run_guest("--check")
        self.put(source, "two\n")
        self.assertIn("reason=source-changed", self.run_guest("--check", rc=1))
        self.run_guest("--rebuild")
        self.assertEqual(self.get(staged), b"two\n")

    def test_output_older_than_the_linker_is_linked_again(self):
        self.run_guest("--rebuild")
        # a ninja that links only what is missing, as it does when nothing it knows of changed
        self.put(self.top + "/bin/ninja", FAKE_NINJA.replace("*) echo", '*) [ ! -f "$bd/$1" ] || exit 0; echo'), 0o755)

        def build():
            r = subprocess.run(["sh", self.src + "/build-freebsd/guest-images.sh", "--build", TARGET, KERNEL, "6"],
                               env=self.environ(), capture_output=True, text=True)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            return self.builds()

        before = self.builds()
        self.assertEqual(build(), before)
        os.utime(self.src + "/build-host-tools/ld64/x86_64-apple-darwin20-ld", (4e9, 4e9))
        self.assertEqual(build(), before + 1)

    def test_lock_library_that_calls_the_loader_is_not_installed(self):
        self.put(self.od + "/" + PLATFORM, "old platform\n")
        self.put(self.src + "/src/libsimple/a.c", "\0_close\0_dladdr\0_mprotect\0")
        self.assertIn("calls dladdr mprotect, a lock must not", self.run_guest("--rebuild", rc=1))
        self.assertEqual(self.get(self.od + "/" + PLATFORM), b"old platform\n")

    def test_lock_library_that_uses_stdio_is_not_installed(self):
        self.put(self.od + "/" + PLATFORM, "old platform\n")
        self.put(self.src + "/src/libsimple/a.c", "\0___stderrp\0_fflush\0_fprintf\0_fputs$UNIX2003\0")
        self.assertIn("calls __stderrp fflush fprintf fputs, a lock must not", self.run_guest("--rebuild", rc=1))
        self.assertEqual(self.get(self.od + "/" + PLATFORM), b"old platform\n")
        # the formatter of the library itself and the raw write take no lock
        self.put(self.src + "/src/libsimple/a.c", "\0__simple_dprintf\0___write_nocancel\0_write\0")
        self.run_guest("--rebuild")

    def test_library_of_signal_handlers_with_lazy_binds_is_not_installed(self):
        self.put(self.od + "/" + PLATFORM, "old platform\n")
        self.put(self.top + "/lazy-bind", "Lazy bind table:\n__DATA __la_symbol_ptr 0x1000 0x0000 libSystem _write\n")
        self.assertIn("libsystem_platform.dylib has 1 lazy bind entries", self.run_guest("--rebuild", rc=1))
        self.assertEqual(self.get(self.od + "/" + PLATFORM), b"old platform\n")

    def test_changed_source_stops_the_check_until_rebuilt(self):
        self.run_guest("--rebuild")
        self.put(self.src + "/src/libsimple/a.c", "two\n")
        self.assertIn("reason=source-changed", self.run_guest("--check", rc=1))
        self.run_guest("--rebuild")
        self.run_guest("--check")
        self.assertTrue(self.get(self.od + "/" + KERNEL).endswith(b"two\n"))

    def test_retargeted_symlink_is_a_changed_source(self):
        link = self.src + "/src/libsimple/link"
        os.symlink("a.c", link)
        self.run_guest("--rebuild")
        self.run_guest("--check")
        os.remove(link)
        os.symlink("../other/x.h", link)
        self.assertIn("reason=source-changed", self.run_guest("--check", rc=1))

    def test_refused_submodule_sync_builds_and_records_nothing(self):
        self.put(self.src + "/build-freebsd/submodule-sync.py", "raise SystemExit(1)\n")
        self.assertIn("submodules are not the recorded commits plus patches/series", self.run_guest("--rebuild", rc=1))
        self.assertEqual(self.builds(), 0)
        self.assertEqual(self.get(self.od + "/" + KERNEL), b"old kernel\n")
        self.assertFalse(os.path.exists(self.od + "/usr/lib/guest-build-md5.txt"))

    def test_record_holds_under_another_locale(self):
        # C orders B.c before a.c, a language locale orders them the other way round
        self.put(self.src + "/src/libsimple/B.c", "upper\n")
        self.run_guest("--rebuild")
        self.run_guest("--check", locale="en_US.UTF-8")

    def test_installed_image_of_somebody_else_is_caught_and_replaced(self):
        self.run_guest("--rebuild")
        built = self.get(self.od + "/" + KERNEL)
        self.put(self.od + "/" + KERNEL, "hand relinked\n")
        self.assertIn("reason=md5-drift", self.run_guest("--check", rc=1))
        self.run_guest("--rebuild")
        self.assertEqual(self.get(self.od + "/" + KERNEL), built)

    def test_overlay_without_record_does_not_pass(self):
        out = self.run_guest("--check", rc=1)
        self.assertIn("STAGECHK FAIL framework=libsystem_kernel.dylib", out)
        self.assertIn("reason=no-record", out)

    def test_other_prebuilt_dyld_is_refused(self):
        self.run_guest("--rebuild")
        self.put(self.od + "/" + DYLD, "another dyld\n")
        self.assertIn("reason=md5-drift", self.run_guest("--check", rc=1))
        self.assertIn("not the declared prebuilt", self.run_guest("--rebuild", rc=1))
        self.assertEqual(self.get(self.od + "/" + DYLD), b"another dyld\n")

    def test_prebuilt_dyld_is_not_taken_for_an_unchecked_rpc_generator(self):
        self.run_guest("--rebuild")
        self.generator("rules two\n")
        self.assertIn("framework=dyld installed=%s reason=source-changed" % hashlib.md5(PREBUILT).hexdigest(),
                      self.run_guest("--check", rc=1))
        self.assertIn("was not checked against the RPC generator", self.run_guest("--rebuild", rc=1))
        self.checked_against("rules two\n")
        self.run_guest("--rebuild")
        self.run_guest("--check")
        # the gate only runs --check, so the prebuilt row of this tree has to name the generator as its source
        for row in self.get(HERE + "/guest-image-list.txt").decode().splitlines():
            if row.startswith(DYLD + " ") and row.endswith(" --prebuilt"):
                self.assertIn("src/external/darlingserver/scripts/generate-rpc-wrappers.py", row.split("|")[1].split())

    def test_source_that_no_row_names_is_refused(self):
        self.put(self.top + "/inputs", self.src + "/src/libsimple/a.c\n" + TARGET + ".o\n")
        self.put(self.top + "/deps", "%s.o: #deps 1, deps mtime 1 (VALID)\n    %s/src/other/x.h\n\n" % (TARGET, self.src))
        self.assertIn("reads src/other/x.h, the row of %s names no source for it" % KERNEL, self.run_guest("--rebuild", rc=1))
        self.assertEqual(self.get(self.od + "/" + KERNEL), b"old kernel\n")
        self.run_guest("--check", rc=1)

    def test_image_made_with_a_host_tool_names_the_submodules_of_the_tool(self):
        tool = "build-host-tools/migcom/migcom"
        row = "src:%s | submodule:bootstrap_cmds | :\n" % tool
        self.put(self.src + "/" + tool, "", 0o755)
        self.put(self.src + "/src/external/bootstrap_cmds/user.c", "one\n")
        self.put(self.top + "/inputs", "%s/src/libsimple/a.c\n%s/%s\n" % (self.src, self.src, tool))
        self.rows(row, KERNEL_ROW)
        self.assertIn("reads %s, the row of %s names no source for it (submodule:bootstrap_cmds)" % (tool, KERNEL),
                      self.run_guest("--rebuild", rc=1))
        self.assertEqual(self.get(self.od + "/" + KERNEL), b"old kernel\n")
        self.rows(row, KERNEL_ROW.replace(" | src/", " | submodule:bootstrap_cmds src/"))
        self.run_guest("--rebuild")
        self.put(self.src + "/src/external/bootstrap_cmds/user.c", "two\n")
        self.assertIn("framework=libsystem_kernel.dylib", self.run_guest("--check", rc=1))

    def test_image_of_the_wrong_type_stays_out_of_the_overlay(self):
        self.rows(KERNEL_ROW, TREE_ROW)
        self.filetype(2)
        self.assertIn("filetype", self.run_guest("--rebuild", rc=1))
        self.assertEqual(self.get(self.od + "/" + DYLD), PREBUILT)
        self.assertEqual(self.get(self.od + "/" + KERNEL), b"old kernel\n")

    def test_dyld_from_the_tree_replaces_the_prebuilt_one(self):
        # one fake header for both targets: the kernel row would refuse a dylinker, so it is left out
        self.rows(TREE_ROW)
        self.filetype(7)
        self.run_guest("--rebuild")
        self.assertNotEqual(self.get(self.od + "/" + DYLD), PREBUILT)
        self.assertEqual(self.get(self.od + "/" + DYLD + ".prev"), PREBUILT)

    def image(self, *names):
        """What the fake ninja builds from now on: an x86_64 dylib whose symbol table defines the names."""
        strings, table = b"\0", b""
        for name in names:
            table += struct.pack("<IBBHQ", len(strings), 0x0f, 1, 0, 0)
            strings += name.encode() + b"\0"
        head = struct.pack("<IIIIIIII", 0xfeedfacf, 0x01000007, 3, 6, 1, 24, 0, 0)
        symtab = struct.pack("<IIIIII", 2, 24, 56, len(names), 56 + len(table), len(strings))
        self.put(self.top + "/header", head + symtab + table + strings)
        self.put(self.src + "/src/libsimple/a.c", "%s\n" % " ".join(names))

    def test_image_that_lacks_a_listed_name_stays_out_of_the_overlay(self):
        self.put(self.src + "/build-freebsd/guest-exports/libsystem_kernel.dylib.txt", "_one\n_two\n")
        self.image("_one")
        self.assertIn("lacks 1 names of guest-exports/libsystem_kernel.dylib.txt: _two", self.run_guest("--rebuild", rc=1))
        self.assertEqual(self.get(self.od + "/" + KERNEL), b"old kernel\n")
        self.image("_one", "_two", "_three")
        self.assertIn("listed=2 missing=0 unlisted=1", self.run_guest("--rebuild"))
        self.assertNotEqual(self.get(self.od + "/" + KERNEL), b"old kernel\n")

    def test_build_dir_of_another_tree_is_refused(self):
        self.put(self.bd + "/build.ninja", "")
        self.put(self.bd + "/CMakeCache.txt", "CMAKE_HOME_DIRECTORY:INTERNAL=%s\n" % self.top)
        self.assertIn("is configured for", self.run_guest("--rebuild", rc=1))
        self.assertEqual(self.builds(), 0)

    def test_build_dir_with_other_options_is_configured_again(self):
        self.run_guest("--rebuild")
        self.assertEqual(self.lines("configures"), 1)
        for n, (name, value) in enumerate((("CMAKE_BUILD_TYPE", "Release"), ("COMPONENTS", "stock")), 2):
            cache = self.get(self.bd + "/CMakeCache.txt").decode()
            self.put(self.bd + "/CMakeCache.txt",
                     "".join(line if not line.startswith(name + ":") else "%s:STRING=%s\n" % (name, value)
                             for line in cache.splitlines(True)))
            self.put(self.src + "/src/libsimple/a.c", "%d\n" % n)
            self.run_guest("--rebuild")
            self.assertEqual(self.lines("configures"), n)

    def test_probe_does_not_run_on_stale_images(self):
        os.makedirs(self.bd)
        rc, out, err = self.launch("guest-probe.sh", "x")
        self.assertEqual((rc, out), (2, "PROBE-FAIL x not run: guest images are stale\n"), err)
        self.run_guest("--rebuild")
        # current images: the probe goes on to its own setup, which this tree does not have
        self.assertIn("no flattened SDK", self.launch("guest-probe.sh", "x")[2])

    def test_chrome_does_not_run_on_stale_images(self):
        os.makedirs(self.bd)
        rc, out, err = self.launch("chrome-wl-run.sh", "t", "1")
        self.assertEqual(rc, 1, out + err)
        self.assertIn("STAGECHK FAIL guest images are not the build of this tree", out)
        self.assertEqual(os.listdir(self.bd), [])

    def test_check_starts_submodule_sync_once_for_all_submodules(self):
        self.rows(KERNEL_ROW.replace("src/libsimple/", "src/libsimple/ submodule:aaa submodule:bbb"),
                  PREBUILT_ROW.replace(" | build-freebsd/", " | submodule:bbb submodule:ccc build-freebsd/", 1))
        self.run_guest("--rebuild")
        os.remove(self.top + "/syncs")
        self.run_guest("--check")
        self.assertEqual(self.get(self.top + "/syncs"), b"run --key aaa bbb ccc\n")
        self.put(self.src + "/src/external/ccc/x.c", "changed\n")
        self.assertIn("framework=dyld installed=%s reason=source-changed" % hashlib.md5(PREBUILT).hexdigest(),
                      self.run_guest("--check", rc=1))

    def test_libplatform_of_this_tree_follows_its_bytes_and_sources(self):
        self.real_rows("usr/")
        self.put(self.od + "/" + PLATFORM, "old platform\n")
        self.run_guest("--rebuild")
        self.run_guest("--check")
        self.assertRegex(self.run_guest("--provenance"),
                         "image=libsystem_platform.dylib md5=%s .* from=tree state=current"
                         % hashlib.md5(self.get(self.od + "/" + PLATFORM)).hexdigest())
        self.put(self.od + "/" + PLATFORM, "of somebody else\n")
        self.assertRegex(self.run_guest("--check", rc=1),
                         "framework=libsystem_platform.dylib installed=[0-9a-f]+ reason=md5-drift")
        self.run_guest("--rebuild")
        self.run_guest("--check")
        self.put(self.src + "/src/external/libplatform/src/os/lock.c", "changed\n")
        self.assertRegex(self.run_guest("--check", rc=1),
                         "framework=libsystem_platform.dylib installed=[0-9a-f]+ reason=source-changed")

    def test_mldr_of_this_tree_follows_its_sources(self):
        self.mldr_tree()
        self.assertRegex(self.run_guest("--check", rc=1), "framework=mldr installed=[0-9a-f]+ reason=no-record")
        self.build_mldr()
        self.run_guest("--check")
        built = self.get(self.bd + "/" + MLDR)
        self.assertRegex(self.run_guest("--provenance"), "PROVENANCE host image=mldr md5=%s inputs=[0-9a-f]{32}"
                         " from=tree state=current" % hashlib.md5(built).hexdigest())
        self.put(self.src + "/src/startup/mldr/mldr.c", "mldr two\n")
        self.assertRegex(self.run_guest("--check", rc=1), "framework=mldr installed=[0-9a-f]+ reason=source-changed")
        self.assertIn("state=stale reason=source-changed", self.run_guest("--provenance"))
        self.run_guest("--rebuild")
        self.run_guest("--check")
        self.assertNotEqual(self.get(self.bd + "/" + MLDR), built)
        self.put(self.bd + "/" + MLDR, "of somebody else\n", 0o755)
        self.assertRegex(self.run_guest("--check", rc=1), "framework=mldr installed=[0-9a-f]+ reason=md5-drift")

    def tree_of_all_images(self):
        """The rows of this tree for the loader and every guest image, built. Returns the names of the images of the
        rows that name a submodule: the libraries built from the guest tree."""
        self.mldr_tree()
        self.checked_against("# rules one\n")   # the prebuilt dyld row, against the generator of this tree
        self.real_rows(("usr/", "build:"))
        self.run_guest("--rebuild")
        self.assertEqual(self.stale(), [])
        text = self.get(HERE + "/guest-image-list.txt").decode()
        rows = [line.split("|") for line in text.splitlines() if line.startswith("usr/")]
        self.own_rows = [(images.split(), sources.split())
                         for images, sources, _ in rows if "submodule:" not in sources]
        return {os.path.basename(image) for images, sources, _ in rows if "submodule:" in sources
                for image in images.split()}

    def naming(self, path):
        """The images of the rows of no submodule whose sources hold the file."""
        return {os.path.basename(image) for images, sources in self.own_rows for image in images
                if any(path == s or s.endswith("/") and path.startswith(s) for s in sources)}

    def change(self, path):
        self.put(self.src + "/" + path, "two\n")
        return self.naming(path)

    def stale(self):
        out = self.run_guest("--provenance")
        return sorted(re.findall(r"PROVENANCE \w+ image=(\S+) .* state=(?!current)", out))

    # A library of the guest tree that does not follow a source is named here; a new row follows all of them. A row
    # that names no submodule follows the files it names and nothing else.
    def test_change_of_the_loader_leaves_the_guest_images_of_this_tree_current(self):
        images = self.tree_of_all_images()
        own = self.change("src/startup/mldr/mldr.c")
        self.assertEqual(self.stale(), sorted(own | {"mldr"}))
        self.run_guest("--rebuild")
        # the other sources of elfcalls/ are the loader's alone, the headers there are compiled by both sides
        own = self.change("src/startup/mldr/elfcalls/threads.c")
        self.assertEqual(self.stale(), sorted(own | {"mldr"}))
        self.run_guest("--rebuild")
        own = self.change("src/startup/mldr/elfcalls/elfcalls.h")
        self.assertIn("libdarling_vulkan_icd.dylib", own)   # it is compiled against the header
        self.assertEqual(self.stale(), sorted(images - {"dyld", "libsystem_m.dylib"} | own | {"mldr"}))
        self.run_guest("--rebuild")
        own = self.change("src/external/darlingserver/include/darlingserver/shared.h")
        self.assertEqual(self.stale(), sorted(images - {"dyld"} | own | {"mldr"}))

    def test_change_of_a_guest_library_of_this_tree_leaves_the_loader_current(self):
        images = self.tree_of_all_images()
        own = self.change("src/external/Libinfo/lookup.subproj/two.c")
        self.assertEqual(self.stale(), sorted(images - {"dyld", "libsystem_kernel.dylib", "libsystem_m.dylib",
                                                        "libsystem_platform.dylib"} | own))
        self.run_guest("--rebuild")
        # the event queue is linked into the C library and the umbrella, the other images compile its headers:
        # rows name whole submodules, so all of them follow it, and the loader does not
        own = self.change("src/external/libkqueue/src/linux/kqchan.c")
        self.assertEqual(self.stale(), sorted(images - {"dyld"} | own))
        self.run_guest("--rebuild")
        own = self.change("src/startup/rtsig.c")
        self.assertEqual(self.stale(), sorted(images - {"dyld", "libsystem_m.dylib"} | own))
        # a guest build that starts to read the directory of the loader is refused, not left unseen
        header = self.src + "/src/startup/mldr/include/new.h"
        self.put(header, "new\n")
        self.put(self.top + "/inputs", self.src + "/src/libsimple/a.c\n" + header + "\n")
        self.assertIn("reads src/startup/mldr/include/new.h, the row of %s names no source for it" % KERNEL,
                      self.run_guest("--rebuild", rc=1))

    def test_rebuild_does_not_guess_where_the_loader_is_installed(self):
        self.mldr_tree()
        self.put(self.src + "/build-freebsd/build-mldr-only.sh", ': >"$FAKE/loader-built"\n')   # installs nothing
        env = self.environ()
        del env["DARLING_INSTALLED_LIBEXEC"]
        r = subprocess.run(["sh", self.src + "/build-freebsd/guest-images.sh", "--rebuild"],
                           env=env, capture_output=True, text=True)
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertIn("DARLING_INSTALLED_LIBEXEC", r.stdout)
        self.assertFalse(os.path.exists(self.top + "/loader-built"))

    def test_mldr_build_that_reads_outside_its_row_installs_nothing(self):
        self.mldr_tree()
        self.put(self.top + "/mldr-reads", "%s/src/startup/mldr/mldr.c\n%s/src/other/x.h\n" % (self.src, self.src))
        self.assertIn("reads src/other/x.h, the row of build:%s names no source for it" % MLDR, self.build_mldr(rc=1))
        self.assertEqual(self.get(self.bd + "/" + MLDR), b"old mldr\n")
        self.assertIn("reason=no-record", self.run_guest("--check", rc=1))

    def test_install_takes_a_lock_that_the_user_may_not_write(self):
        self.mldr_tree()
        self.put(self.top + "/install.lock", "", 0o444)   # as root left it
        self.assertIn("rc=0 via=user", self.build_mldr())
        self.assertNotEqual(self.get(self.bd + "/" + MLDR), b"old mldr\n")

    def test_provenance_names_bytes_and_sources(self):
        self.run_guest("--rebuild")
        out = self.run_guest("--provenance")
        for image, origin in ((KERNEL, "tree"), (DYLD, "prebuilt")):
            md5 = hashlib.md5(self.get(self.od + "/" + image)).hexdigest()
            self.assertRegex(out, "PROVENANCE guest image=%s md5=%s inputs=[0-9a-f]{32} from=%s state=current"
                             % (os.path.basename(image), md5, origin))
        self.put(self.src + "/src/libsimple/a.c", "two\n")
        self.assertIn("state=source-changed", self.run_guest("--provenance"))

    def test_launcher_is_built_again_when_its_source_changed_and_only_then(self):
        self.real_rows("build:./")
        source, launcher = self.src + "/" + LAUNCHER_SOURCE, self.bd + "/" + LAUNCHER
        self.put(launcher, "built by hand from an older source\n", 0o755)
        self.assertIn("rebuilt fw=launch-dynamic", self.run_guest("--check"))
        self.assertIn(b"# one", self.get(launcher))
        inode = os.stat(launcher).st_ino
        # a branch switch changes the time of a file, not what it says
        later = os.stat(source).st_mtime + 100
        os.utime(source, (later, later))
        self.run_guest("--check")
        self.assertEqual((self.lines("compiles"), os.stat(launcher).st_ino), (1, inode))
        self.put(source, "two\n")
        self.run_guest("--check")
        self.assertIn(b"# two", self.get(launcher))
        self.put(launcher, "of somebody else\n", 0o755)
        self.run_guest("--check")
        self.assertIn(b"# two", self.get(launcher))
        self.assertEqual(self.lines("compiles"), 3)

    def test_launcher_that_does_not_compile_is_red(self):
        self.real_rows("build:./")
        self.run_guest("--check")
        built = self.get(self.bd + "/" + LAUNCHER)
        self.put(self.src + "/" + LAUNCHER_SOURCE, "BROKEN\n")
        out = self.run_guest("--check", rc=1)
        self.assertIn("BROKEN", out)
        self.assertIn("launch-dynamic is not built from this tree", out)
        self.assertEqual(self.get(self.bd + "/" + LAUNCHER), built)
        self.assertEqual([n for n in os.listdir(self.bd) if n.startswith(LAUNCHER + ".")], [])

    def test_full_rebuild_builds_the_launcher_and_provenance_names_it(self):
        self.real_rows("build:./")
        self.assertIn("rebuilt fw=launch-dynamic", self.run_guest("--rebuild"))
        md5 = hashlib.md5(self.get(self.bd + "/" + LAUNCHER)).hexdigest()
        self.assertRegex(self.run_guest("--provenance"), "PROVENANCE host image=launch-dynamic md5=%s"
                         " inputs=[0-9a-f]{32} from=tree state=current" % md5)

    def test_guest_launchers_bring_the_launcher_up_to_date(self):
        """With the compiler of the host: the launchers set their own PATH."""
        self.real_rows("build:./")
        source = self.src + "/" + LAUNCHER_SOURCE
        self.put(source, "int main(void) { return 0; }\n")
        self.put(self.bd + "/" + LAUNCHER, "stale\n", 0o755)
        rc, out, err = self.launch("guest-probe.sh", "probe")   # goes on to stop at the SDK the tree has not
        self.assertIn("no flattened SDK", err, out)
        self.assertNotEqual(self.get(self.bd + "/" + LAUNCHER), b"stale\n")
        self.put(source, "int main(void) { return }\n")
        rc, out, err = self.launch("guest-probe.sh", "probe")
        self.assertEqual(rc, 2, out + err)
        self.assertIn("PROBE-FAIL probe not run", out)
        rc, out, err = self.launch("chrome-wl-run.sh")
        self.assertEqual(rc, 1, out + err)
        self.assertIn("launch-dynamic is not built from this tree", out)

    def test_rows_of_this_tree_name_existing_sources(self):
        src = os.environ.get("DARLING_SRC_DIR") or os.path.dirname(HERE)
        text = self.get(HERE + "/guest-image-list.txt").decode()
        rows = [line.lstrip("#").split("|") for line in text.splitlines() if line.count("|") == 2]
        # a row of one of these may move, never go; the list may grow
        self.assertLessEqual({"build:./" + LAUNCHER, "build:" + MLDR, "src:build-host-tools/build-mig",
                              "src:build-host-tools/ld64/x86_64-apple-darwin20-ld", "src:build-host-tools/migcom/migcom",
                              DYLD, UMBRELLA, ASL, LIBC, INFO, KERNEL, PLATFORM},
                             {i for r in rows for i in r[0].split()})
        links = subprocess.run(["git", "-C", src, "ls-files", "-s", "src/external"],
                               capture_output=True, text=True, check=True).stdout
        for row in (r for r in rows if r[0].strip().startswith(("usr/", "build:", "src:"))):
            for name in row[1].split():
                if name.startswith("submodule:"):
                    self.assertIn("\tsrc/external/%s\n" % name[len("submodule:"):], links)
                elif not name.startswith("tool:"):
                    base = os.path.dirname(HERE) if name.startswith("build-freebsd/") else src
                    self.assertTrue(os.path.exists(os.path.join(base, name)), name)


def run_all():
    """Every test in a process of its own, a few at a time: each has its own tree, and one after another they take
    half of the time limit of the gate on a free machine. The answer is red unless every test says it ran and passed."""
    names = [test.id().split(".", 1)[1] for test in unittest.defaultTestLoader.loadTestsFromTestCase(GuestImages)]

    def run(name):
        r = subprocess.run([sys.executable, "-B", os.path.abspath(__file__), name], capture_output=True, text=True)
        return r.returncode == 0 and "Ran 1 test in" in r.stderr, name, r.stdout + r.stderr
    with concurrent.futures.ThreadPoolExecutor(max_workers=min(8, os.cpu_count() or 1)) as pool:
        bad = [(name, out) for ok, name, out in pool.map(run, names) if not ok]
    for name, out in bad:
        print("FAIL %s\n%s" % (name, out))
    print("GUEST-IMAGES-TEST %s run=%d failed=%d" % ("FAIL" if bad or not names else "pass", len(names), len(bad)))
    return 1 if bad or not names else 0


if __name__ == "__main__":
    if len(sys.argv) > 1:
        unittest.main()
    sys.exit(run_all())
