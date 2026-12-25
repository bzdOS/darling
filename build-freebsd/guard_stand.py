#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/guard_stand.py
# PURPOSE: one list of the files a framework-rebuild-guard stand needs, derived from the guard module's imports.
# DEPENDENCIES: framework_rebuild_guard.py, framework-rebuild-guard.sh. Run: python3 build-freebsd/guard_stand.py [--cp DIR]
# END_AI_HEADER
# START_GUARD_STAND
# Contract: LOADS is the one loader of build-freebsd scripts and modules; loaded_from() walks what a script runs,
# imports or opens beside itself. stand_files() is the one list of files to copy into a guard stand: the guard
# shell script, the guard module and every local module or list the guard loads, transitively. copy_stand() installs
# that list into a directory; --cp DIR does the same from the shell.
import os
import re
import shutil
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LOADS = {
    ".sh": r"""(?:\bsh|\bpython3|^[ \t]*\.)[ \t]+(?:-\w+[ \t]+)*"(?:\$\{?SRC\}?/build-freebsd|\$\{?HERE\}?|\$\(dirname "\$0"\))/([\w.-]+\.(?:sh|py))""",
    ".py": r"""^\s*(?:from|import)\s+(\w+)|\bjoin\([^\n]*,\s*["']([\w.-]+\.(?:py|txt))["']\)""",
}
NOT_INPUTS = {"guest-images.sh", "framework-rebuild-guard.sh", "submodule-sync.py"}
OTHER_ROW = {("build-foundation-only.sh", "rebuild-stub-data.py")}
GUARD_MODULE = "framework_rebuild_guard.py"
GUARD_SHELL = "framework-rebuild-guard.sh"


def loaded_from(script, here=HERE, not_inputs=NOT_INPUTS, other_row=OTHER_ROW):
    """Every local script, module or list that running or importing SCRIPT loads, transitively."""
    todo = [script]
    loaded = {script}
    while todo:
        name = todo.pop()
        kind = os.path.splitext(name)[1]
        if kind not in LOADS:
            continue
        with open(os.path.join(here, name), errors="replace") as f:
            body = "\n".join(l for l in f.read().split("\n") if not l.lstrip().startswith("#"))
        for found in re.findall(LOADS[kind], body, re.M):
            dep = found if kind == ".sh" else found[1] or found[0] + ".py"
            if (name, dep) in other_row or dep in loaded | not_inputs:
                continue
            if os.path.isfile(os.path.join(here, dep)):
                loaded.add(dep)
                if dep.endswith((".sh", ".py")):
                    todo.append(dep)
    return loaded


def stand_files(here=HERE):
    """The one list of files a guard stand needs, derived from the guard module's imports."""
    return [GUARD_SHELL, GUARD_MODULE] + sorted(loaded_from(GUARD_MODULE, here) - {GUARD_MODULE})


def copy_stand(dst, here=HERE):
    for name in stand_files(here):
        shutil.copy(os.path.join(here, name), dst)


if __name__ == "__main__":
    if len(sys.argv) == 3 and sys.argv[1] == "--cp":
        copy_stand(sys.argv[2])
    elif len(sys.argv) == 1:
        print("\n".join(stand_files()))
    else:
        sys.exit("usage: guard_stand.py [--cp DIR]")
# END_GUARD_STAND
