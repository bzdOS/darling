#!/usr/bin/env python3
"""
syscall-arg-width-check.py - a BSD syscall handler must take every argument XNU's prototype gives, at its width.

A handler declared with an int where XNU has a 64-bit size cuts the size without a word: 4 GiB + 8 reads 8 bytes.
XNU's prototypes (bsd/kern/syscalls.master) are compared with the handlers the syscall table names, with every other
declaration of those handlers, and with the functions that carry an argument on to the host.

Usage:
  syscall-arg-width-check.py --xnu <xnu source directory>
  syscall-arg-width-check.py --selftest

Prints "ARG-WIDTH pass checked=N" or "ARG-WIDTH FAIL findings=K" and one line per finding.
Exit status: 0 pass, 1 findings, 2 a source could not be read.
"""

import argparse
import os
import re
import sys

MASTER = "bsd/kern/syscalls.master"
EMULATION = "darling/src/libsystem_kernel/emulation"
TABLE = "src/xnu_syscall/bsd/bsd_syscall_table.c"

# How many bits of a register each type stands for. A pointer or an array is 64-bit and needs no entry;
# a type listed in neither set is a finding, so that a new one is looked at rather than guessed.
WIDE = {
    "long", "unsigned long", "long long", "unsigned long long", "size_t", "ssize_t", "__SIZE_TYPE__", "off_t",
    "uint64_t", "int64_t", "u_int64_t", "u_long", "uintptr_t", "intptr_t", "caddr_t", "user_addr_t", "user_size_t",
    "user_ssize_t", "user_long_t", "user_ulong_t", "mach_vm_address_t", "mach_vm_size_t", "vm_address_t",
    "vm_size_t", "guardid_t", "semun_t", "union xnu_semun",
}
NARROW = {
    "char", "unsigned char", "short", "unsigned short", "int", "unsigned", "unsigned int", "uint8_t", "uint16_t",
    "uint32_t", "int8_t", "int32_t", "u_int", "u_int32_t", "uid_t", "gid_t", "pid_t", "id_t", "idtype_t", "mode_t",
    "dev_t", "key_t", "socklen_t", "sigset_t", "au_id_t", "au_asid_t", "mach_port_t", "mach_port_name_t",
    "sae_associd_t", "sae_connid_t",
}

# Arguments a handler leaves out on purpose: (handler, argument number from 0, or None for all of them) -> why.
LEFT_OUT = {
    ("sys_sigreturn", None): "the host returns from a signal by its own call, nothing here reads the context",
    ("sys_bsdthread_register", 6): "libpthread passes six arguments, the offset is in the registration data",
}

# Functions below a handler that take an argument XNU has at 64 bits: (name, argument number from 0) -> why.
CARRIERS = {
    ("__real_ioctl", 1): "a request cut to int reaches the host sign-extended",
}

# Words that can stand before "name(" and are not a return type
NOT_A_TYPE = {"return", "else", "case", "do", "sizeof", "goto"}


def strip_comments(text):
    """Comments become blanks; string and character literals stay as they are."""
    token = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'|/\*.*?\*/|//[^\n]*', re.S)
    return token.sub(lambda m: m[0] if m[0][0] in "\"'" else " ", text)


def split_params(params):
    params = params.strip()
    if params in ("", "void"):
        return []
    out, depth, current = [], 0, ""
    for c in params:
        depth += {"(": 1, ")": -1}.get(c, 0)
        if c == "," and depth == 0:
            out.append(current)
            current = ""
        else:
            current += c
    out.append(current)
    return [" ".join(p.split()) for p in out]


def type_of(param):
    """'int fd' -> 'int'. A parameter without a name is its own type."""
    words = [w for w in re.findall(r"[A-Za-z_]\w*", param)
             if w not in ("const", "volatile", "restrict", "__restrict", "register")]
    if len(words) > 1 and words[-1] not in ("long", "int", "short", "char"):
        words = words[:-1]
    return " ".join(words)


def width(param):
    if "*" in param or "[" in param:
        return "wide"
    name = type_of(param)
    if name in WIDE:
        return "wide"
    if name in NARROW:
        return "narrow"
    return "unknown"


def parse_master(text):
    """number -> [(return type, name, parameters)], one item for each prototype line of that number."""
    protos = {}
    line_re = re.compile(r"^(\d+)\s+\S+\s+\S+\s+\{\s*(.+?)\b(\w+)\s*\((.*)\)[^)}]*;\s*\}", re.M)
    for number, ret, name, params in line_re.findall(text):
        protos.setdefault(int(number), []).append((ret.strip(), name, split_params(params)))
    return protos


def parse_table(text):
    return {int(n): f for n, f in re.findall(r"\[(\d+)\]\s*=\s*(\w+)", strip_comments(text))}


def parse_functions(sources):
    """name -> [(path, return type, parameters, body or None for a declaration)]"""
    head = re.compile(
        r"^[ \t]*(?:(?:extern|static|inline|__attribute__\s*\(\([^\n]*?\)\))\s+)*"
        r"((?:(?:unsigned|long)\s+)*[A-Za-z_]\w*(?:\s*\*+)?)\s+\*?\s*(sys_\w+|__real_\w+)\s*\(([^;{}]*?)\)\s*"
        r"(?:__attribute__\s*\(\([^;{}]*?\)\)\s*)?([;{])", re.M)
    functions = {}
    for path in sorted(sources):
        text = strip_comments(sources[path])
        for match in head.finditer(text):
            ret, name, params, end = match.groups()
            if ret in NOT_A_TYPE:
                continue
            body = None
            if end == "{":
                depth, i = 1, match.end()
                while i < len(text) and depth:
                    depth += {"{": 1, "}": -1}.get(text[i], 0)
                    i += 1
                body = text[match.end():i - 1]
            functions.setdefault(name, []).append((path, ret, split_params(params), body))
    return functions


def expand_generics(sources):
    """
    Some handlers are one generic file included under FUNC_NAME, with #if switches in the parameter list:
    returns the sources with that text, expanded, added to the file that includes it.
    """
    expanded = dict(sources)
    for path, text in sources.items():
        name = re.search(r"^#define\s+FUNC_NAME\s+(\w+)", text, re.M)
        if not name:
            continue
        defines = dict(re.findall(r"^#define\s+(\w+)\s+([01])\s*$", text, re.M))
        for included in re.findall(r"^#include\s+<darling/emulation/(\S+\.c)>", text, re.M):
            kept, stack = [], []
            for line in sources.get("include/" + included, "").split("\n"):
                directive = re.match(r"\s*#\s*(if|ifdef|ifndef|else|elif|endif)\b\s*(\w*)", line)
                if not directive:
                    if False not in stack:
                        kept.append(line)
                    continue
                word, macro = directive.groups()
                if word.startswith("if"):
                    known = word == "if" and macro in defines
                    stack.append(defines[macro] == "1" if known else None)
                elif word in ("else", "elif") and stack and stack[-1] is not None:
                    stack[-1] = not stack[-1]
                elif word == "endif" and stack:
                    stack.pop()
            expanded[path] += "\n" + "\n".join(kept).replace("FUNC_NAME", name[1])
    return expanded


def is_refusal(body):
    return re.fullmatch(r"\s*return\s+-\s*\w+\s*;\s*", body) is not None


def choose(candidates, handler):
    """The master lists a number once for each configuration: take the line that names the handler."""
    real = [c for c in candidates if c[1] not in ("nosys", "enosys")]
    named = [c for c in real if c[1] in (handler, handler[len("sys_"):])]
    return (named or real or [None])[0]


def check(master, table, sources):
    """Returns (handlers compared, findings)."""
    protos = parse_master(master)
    handlers = parse_table(table)
    functions = parse_functions(expand_generics(sources))
    findings = []
    checked = 0

    for number in sorted(handlers):
        handler = handlers[number]
        proto = choose(protos.get(number, []), handler)
        if proto is None:
            continue
        xnu_ret, _, xnu_params = proto
        found = functions.get(handler, [])
        definitions = [f for f in found if f[3] is not None]
        if not definitions:
            findings.append(f"syscall {number} {handler}: no definition found")
            continue
        checked += 1
        for path, ret, params, body in definitions:
            where = f"syscall {number} {handler} ({path})"
            # A handler with no parameters may only refuse the call: any other result claims work it could not do
            if not params and xnu_params and (handler, None) not in LEFT_OUT:
                if not is_refusal(body):
                    findings.append(f"{where}: takes no arguments and does not just return an error")
                continue
            for i, xnu_param in enumerate(xnu_params):
                if width(xnu_param) == "unknown":
                    findings.append(f"{where}: width of XNU type '{type_of(xnu_param)}' is not in the table")
                elif i >= len(params):
                    if (handler, i) not in LEFT_OUT and (handler, None) not in LEFT_OUT:
                        findings.append(f"{where}: argument {i} '{xnu_param}' is missing")
                elif width(params[i]) == "unknown":
                    findings.append(f"{where}: width of type '{type_of(params[i])}' is not in the table")
                elif width(xnu_param) == "wide" and width(params[i]) == "narrow":
                    findings.append(f"{where}: argument {i} is '{params[i]}', XNU has 64-bit '{xnu_param}'")
            if xnu_ret in WIDE and ret not in WIDE and not ret.endswith("*"):
                findings.append(f"{where}: returns '{ret}', XNU has 64-bit '{xnu_ret}'")

        # A declaration that disagrees makes the caller cut or widen the argument before the handler sees it
        defined = [width(p) for p in definitions[0][2]]
        for path, ret, params, body in found:
            if body is not None:
                continue
            short = xnu_ret in WIDE and ret not in WIDE and not ret.endswith("*")
            if short or (params and [width(p) for p in params] != defined):
                findings.append(f"syscall {number} {handler} ({path}): declaration disagrees with the definition")

    for (name, i), why in sorted(CARRIERS.items()):
        found = functions.get(name, [])
        if not any(f[3] is not None for f in found):
            findings.append(f"{name}: no definition found")
        for path, _, params, _ in found:
            if i >= len(params) or width(params[i]) != "wide":
                findings.append(f"{name} ({path}): argument {i} must be 64-bit: {why}")

    return checked, findings


def read(path):
    with open(path, encoding="utf-8", errors="replace") as f:
        return f.read()


def check_tree(xnu):
    emulation = os.path.join(xnu, EMULATION)
    sources = {}
    for directory, _, names in os.walk(emulation):
        for name in names:
            if name.endswith((".c", ".h")):
                path = os.path.join(directory, name)
                sources[os.path.relpath(path, emulation)] = read(path)
    return check(read(os.path.join(xnu, MASTER)), read(os.path.join(emulation, TABLE)), sources)


def selftest():
    master = """
3	AUE_NULL	ALL	{ user_ssize_t read(int fd, user_addr_t cbuf, user_size_t nbyte); }
54	AUE_IOCTL	ALL	{ int ioctl(int fd, u_long com, caddr_t data) NO_SYSCALL_STUB; }
116	AUE_NULL	ALL	{ int gettimeofday(struct timeval *tp, struct timezone *tzp, uint64_t *mach_absolute_time); }
#if CONFIG_EXAMPLE
222	AUE_NULL	ALL	{ int getdirentriesattr(int fd, struct attrlist *alist); }
#else
222	AUE_NULL	ALL	{ int nosys(void); }
#endif
228	AUE_NULL	ALL	{ int flist(int fd, user_addr_t buf, size_t size); }
"""
    table = "[3] = sys_read, [54] = sys_ioctl, [116] = sys_gettimeofday, [222] = sys_getdirentriesattr, [228] = sys_flist,"
    good = {
        "read.h": "long sys_read(int fd, void* mem, unsigned long len);\n",
        "read.c": "long sys_read(int fd, void* mem, unsigned long len)\n{\n\treturn sys_read(fd, mem, len);\n}\n",
        "ioctl.c": "long __real_ioctl(int fd, unsigned long req, void* arg) { return 0; }\n"
                   "long sys_ioctl(int fd, unsigned long cmd, void* arg) { return 0; }\n",
        "time.c": "long sys_gettimeofday(struct timeval* tv, struct timezone* tz, uint64_t* mach) { return 0; }\n",
        "stub.c": "long sys_getdirentriesattr()\n{\n\treturn -ENOTSUP;\n}\n",
        "list.c": "#define HAS_PATH 0\n#define FUNC_NAME sys_flist\n#include <darling/emulation/list_generic.c>\n",
        "include/list_generic.c": "long\nFUNC_NAME(int fd,\n#if HAS_PATH\n const char* path,\n#endif\n"
                                  " void* buf, unsigned long size)\n{\n\treturn 0;\n}\n",
    }
    # name of the case -> (file, text to replace, replacement, what the one finding must say)
    bad = {
        "size cut to int": ("read.c", "unsigned long len)", "int len)", "XNU has 64-bit"),
        "stale declaration": ("read.h", "unsigned long len", "int len", "declaration disagrees"),
        "missing argument": ("time.c", ", uint64_t* mach", "", "is missing"),
        "stub that succeeds": ("stub.c", "return -ENOTSUP;", "return 0;", "does not just return an error"),
        "narrow carrier": ("ioctl.c", "__real_ioctl(int fd, unsigned long req", "__real_ioctl(int fd, int req",
                           "must be 64-bit"),
        "unlisted type": ("read.c", "unsigned long len)", "count_type len)", "is not in the table"),
        "generic cut to int": ("include/list_generic.c", "unsigned long size", "int size", "XNU has 64-bit"),
    }
    failures = []
    checked, findings = check(master, table, good)
    if findings or checked != 5:
        failures.append(f"good sources: checked={checked} findings={findings}")
    for name, (path, old, new, expected) in bad.items():
        assert good[path].count(old) == 1, (name, old)
        _, findings = check(master, table, dict(good, **{path: good[path].replace(old, new)}))
        # an unlisted or changed definition also disagrees with its declaration
        if not any(expected in f for f in findings):
            failures.append(f"{name}: expected '{expected}', got {findings}")
    if failures:
        print(f"ARG-WIDTH selftest FAIL cases={len(failures)}")
        for failure in failures:
            print("  " + failure)
        return 1
    print(f"ARG-WIDTH selftest pass cases={len(bad) + 1}")
    return 0


def main():
    parser = argparse.ArgumentParser(description=__doc__.strip().splitlines()[0])
    group = parser.add_mutually_exclusive_group(required=True)
    group.add_argument("--xnu", help="xnu source directory, with the patch series applied")
    group.add_argument("--selftest", action="store_true", help="check the checker on known bad sources")
    args = parser.parse_args()
    if args.selftest:
        return selftest()
    try:
        checked, findings = check_tree(args.xnu)
    except OSError as error:
        print(f"ARG-WIDTH FAIL unreadable: {error}")
        return 2
    if not checked:
        print("ARG-WIDTH FAIL findings=1\n  no syscall handler could be compared")
        return 1
    if findings:
        print(f"ARG-WIDTH FAIL findings={len(findings)}")
        for finding in findings:
            print("  " + finding)
        return 1
    print(f"ARG-WIDTH pass checked={checked}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
