#!/usr/bin/env python3
"""tool-rc-check.py [--selftest] [FILE...] -- AST guard for unchecked subprocess.run.

Contract: a build script that calls subprocess.run or run_tool without check=True must read the
returncode of that call in the same function; otherwise a failed utility looks like an empty
name list. run_gate (stub_data_rules.py) is the shared helper that enforces this for image tools,
so these scripts call it instead.
"""
import ast
import os
import sys
import tempfile
import threading
import time


# START_TOOL_RC_CHECK
# Contract: flag every unchecked subprocess.run (including aliases) and run_tool wrapper call whose
# result's returncode is never read in the same function; report file:line and exit non-zero.
# Exemptions are test harnesses and process-control/diagnostic scripts that deliberately do not
# read a tool's output as a verdict.
EXEMPT = {
    "run-held.py": "process control: signal delivery and ps, check=False is deliberate",
    "ds_microthreads_dump.py": "procstat guest-process map diagnostic, not an image tool",
}
WRAPPER_MODULES = {"spawn_tool", "stub_data_rules"}


def pos(node):
    return (getattr(node, "lineno", 0), getattr(node, "col_offset", 0))


def imports(tree):
    """Module aliases and direct function names that start a child process."""
    sub_modules, wrap_modules, direct_run, direct_tool = set(), set(), set(), set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for a in node.names:
                if a.name == "subprocess":
                    sub_modules.add(a.asname or a.name)
                elif a.name in WRAPPER_MODULES:
                    wrap_modules.add(a.asname or a.name)
        elif isinstance(node, ast.ImportFrom):
            if node.module == "subprocess":
                for a in node.names:
                    if a.name == "run":
                        direct_run.add(a.asname or a.name)
            elif node.module in WRAPPER_MODULES:
                for a in node.names:
                    if a.name == "run_tool":
                        direct_tool.add(a.asname or a.name)
    return sub_modules, wrap_modules, direct_run, direct_tool


def true_names(tree):
    """Module-level names assigned True, so check=FLAG is recognised."""
    names = set()
    for node in tree.body:
        if isinstance(node, ast.Assign) and len(node.targets) == 1 and isinstance(node.targets[0], ast.Name):
            target, value = node.targets[0], node.value
        elif isinstance(node, ast.AnnAssign) and isinstance(node.target, ast.Name) and node.value is not None:
            target, value = node.target, node.value
        else:
            continue
        if isinstance(value, ast.Constant) and value.value is True:
            names.add(target.id)
    return names


def is_target(call, aliases):
    sub_mods, wrap_mods, direct_run, direct_tool = aliases
    f = call.func
    if isinstance(f, ast.Name):
        return f.id in direct_run or f.id in direct_tool
    if isinstance(f, ast.Attribute) and isinstance(f.value, ast.Name):
        return ((f.value.id in sub_mods and f.attr == "run")
                or (f.value.id in wrap_mods and f.attr == "run_tool"))
    return False


def is_checked(call, true_consts):
    for k in call.keywords:
        if k.arg == "check":
            if isinstance(k.value, ast.Constant) and k.value.value is True:
                return True
            if isinstance(k.value, ast.Name) and k.value.id in true_consts:
                return True
    return False


def call_binding(call, parent_map):
    """(name, assignment node, holds_completed) for a call whose result is bound to a Name."""
    node = call
    completed = True
    while node in parent_map:
        p = parent_map[node]
        if isinstance(p, ast.Attribute):
            if p.attr != "returncode":
                completed = False
            node = p
            continue
        if isinstance(p, ast.Subscript):
            node = p
            continue
        value = getattr(p, "value", None)
        if value is node:
            if isinstance(p, ast.Assign) and isinstance(p.value, (ast.Call, ast.Attribute, ast.Subscript)):
                for t in p.targets:
                    if isinstance(t, ast.Name):
                        return t.id, p, completed
                return None, None, completed
            if isinstance(p, (ast.AnnAssign, ast.NamedExpr)) and isinstance(p.target, ast.Name):
                return p.target.id, p, completed
        break
    return None, None, completed


def rc_name(value):
    """Name whose result's returncode is read, or None for unrelated attribute chains."""
    if isinstance(value, ast.Name):
        return value.id
    if isinstance(value, ast.Subscript):
        node = value
        while isinstance(node, ast.Subscript):
            node = node.value
        if isinstance(node, ast.Name):
            return node.id
    return None


def check_source(source, label):
    tree = ast.parse(source, filename=label)
    aliases = imports(tree)
    true_consts = true_names(tree)
    bad = []
    for node in ast.walk(tree):
        if not isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
            continue
        parent_map = {c: p for p in ast.walk(node) for c in ast.iter_child_nodes(p)}
        assigns = {}
        direct_rc = set()
        named_rc = set()
        rc_reads = []
        for sub in ast.walk(node):
            if isinstance(sub, ast.Attribute) and sub.attr == "returncode" and isinstance(sub.ctx, ast.Load):
                root = sub.value
                while isinstance(root, (ast.Attribute, ast.Subscript)):
                    root = root.value
                if isinstance(root, ast.Call):
                    direct_rc.add(root)
                elif isinstance(root, ast.NamedExpr):
                    named_rc.add(root)
                else:
                    name = rc_name(sub.value)
                    if name is not None:
                        rc_reads.append((pos(sub), name))
            pairs = []
            if isinstance(sub, ast.Assign):
                pairs = [(t.id, sub.value) for t in sub.targets if isinstance(t, ast.Name)]
            elif isinstance(sub, ast.AnnAssign) and isinstance(sub.target, ast.Name) and sub.value is not None:
                pairs = [(sub.target.id, sub.value)]
            elif isinstance(sub, ast.NamedExpr) and isinstance(sub.target, ast.Name):
                pairs = [(sub.target.id, sub.value)]
            for name, _ in pairs:
                assigns.setdefault(name, []).append((pos(sub), sub, None, False))
        for sub in ast.walk(node):
            if not (isinstance(sub, ast.Call) and is_target(sub, aliases)):
                continue
            if is_checked(sub, true_consts) or sub in direct_rc:
                continue
            name, stmt, completed = call_binding(sub, parent_map)
            if name is not None and completed:
                for i, row in enumerate(assigns[name]):
                    if row[1] is stmt:
                        assigns[name][i] = (row[0], stmt, sub, True)
                        break
        for sub in ast.walk(node):
            if not (isinstance(sub, ast.Call) and is_target(sub, aliases)):
                continue
            if is_checked(sub, true_consts) or sub in direct_rc:
                continue
            name, stmt, completed = call_binding(sub, parent_map)
            if isinstance(stmt, ast.NamedExpr) and completed and stmt in named_rc:
                continue
            if name is not None and completed:
                seen = False
                for rpos, rname in rc_reads:
                    if rname != name or rpos < pos(stmt):
                        continue
                    before = [r for r in assigns[name] if r[0] <= rpos]
                    latest = max(before, key=lambda r: r[0]) if before else None
                    if latest is not None and latest[2] is sub:
                        seen = True
                        break
                if seen:
                    continue
            bad.append("%s:%d: subprocess.run without check=True or returncode read in %s"
                       % (label, sub.lineno, node.name))
    return bad


def scan_files(files):
    bad = []
    for path in files:
        name = os.path.basename(path)
        if name.startswith("test-") or name in EXEMPT:
            continue
        try:
            source = open(path, errors="replace").read()
        except OSError as exc:
            bad.append("%s: cannot read: %s" % (path, exc))
            continue
        try:
            bad.extend(check_source(source, path))
        except SyntaxError as exc:
            bad.append("%s:%d: syntax error: %s" % (path, exc.lineno, exc.msg))
    return bad


def selftest():
    bad_case = (
        "import subprocess\n"
        "def read(path):\n"
        "    return subprocess.run(['llvm-nm', path], capture_output=True, text=True).stdout\n"
    )
    good_case = (
        "import subprocess\n"
        "def read(path):\n"
        "    r = subprocess.run(['llvm-nm', path], capture_output=True, text=True)\n"
        "    if r.returncode:\n"
        "        raise SystemExit('failed')\n"
        "    return r.stdout\n"
    )
    alias_case = (
        "import subprocess as sp\n"
        "from spawn_tool import run_tool\n"
        "CHECK = True\n"
        "def read(a, b):\n"
        "    sp.run(['llvm-nm', a], check=CHECK)\n"
        "    r = run_tool(['llvm-nm', b])\n"
        "    r = subprocess_run(r.stdout)\n"
        "    if r.returncode:\n"
        "        raise SystemExit('failed')\n"
    )
    reuse_case = (
        "import subprocess\n"
        "def read(a, b):\n"
        "    r = subprocess.run(['llvm-nm', a])\n"
        "    if r.returncode:\n"
        "        raise SystemExit('failed')\n"
        "    r = subprocess.run(['llvm-nm', b])\n"
        "    return r.stdout\n"
    )
    with tempfile.TemporaryDirectory() as td:
        bp, gp, ap, rp = (os.path.join(td, n) for n in ("bad.py", "good.py", "alias.py", "reuse.py"))
        open(bp, "w").write(bad_case)
        open(gp, "w").write(good_case)
        open(ap, "w").write(alias_case)
        open(rp, "w").write(reuse_case)
        red = scan_files([bp])
        green = scan_files([gp])
        alias = scan_files([ap])
        reuse = scan_files([rp])
    ok = (len(red) == 1 and ":3:" in red[0] and not green
          and len(alias) == 1 and ":6:" in alias[0]
          and len(reuse) == 1 and ":6:" in reuse[0])
    if not ok:
        print("TOOL-RC-CHECK-SELFTEST fail red=%r green=%r alias=%r reuse=%r" % (red, green, alias, reuse))
        return 1
    here = os.path.dirname(os.path.abspath(__file__))
    if here not in sys.path:
        sys.path.insert(0, here)
    from stub_data_rules import run_gate
    key = "TOOL_RC_ENV_PROBE"
    child = (
        "import os, sys, time\n"
        "open(sys.argv[1], 'w').write(os.environ.get('TOOL_RC_ENV_PROBE', ''))\n"
        "while not os.path.exists(sys.argv[2]):\n"
        "    time.sleep(0.01)\n"
    )
    with tempfile.TemporaryDirectory() as td:
        ready, go = os.path.join(td, "ready"), os.path.join(td, "go")
        before = os.environ.get(key)
        os.environ[key] = "parent-only"
        child_env = dict(os.environ, **{key: "child-only"})
        result = []
        worker = threading.Thread(target=lambda: result.append(
            run_gate([sys.executable, "-c", child, ready, go], env=child_env)))
        worker.start()
        for _ in range(500):
            if os.path.isfile(ready):
                break
            time.sleep(0.01)
        during = os.environ.get(key)
        open(go, "w").close()
        worker.join(timeout=30)
        after = os.environ.get(key)
        got = open(ready).read() if os.path.isfile(ready) else "<no-ready>"
        if before is None:
            os.environ.pop(key, None)
        else:
            os.environ[key] = before
    env_ok = (got == "child-only" and during == "parent-only" and after == "parent-only"
              and result and result[0] == "")
    if not env_ok:
        print("TOOL-RC-CHECK-SELFTEST fail env child=%r during=%r after=%r rc=%r"
              % (got, during, after, result))
        return 1
    print("TOOL-RC-CHECK-SELFTEST pass red=%s green=0 alias=1 reuse=1 env=child-only,parent-unchanged"
          % red[0].split(": ", 1)[1])
    return 0
# END_TOOL_RC_CHECK


def main(argv):
    if argv == ["--selftest"]:
        return selftest()
    here = os.path.dirname(os.path.abspath(__file__))
    files = argv or sorted(
        os.path.join(dp, n)
        for dp, _, names in os.walk(here)
        for n in names if n.endswith(".py")
    )
    bad = scan_files(files)
    for line in bad:
        print("BAD " + line)
    if bad:
        print("TOOL-RC-CHECK FAIL files=%d errors=%d" % (len(files), len(bad)))
        return 1
    print("TOOL-RC-CHECK pass files=%d" % len(files))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
