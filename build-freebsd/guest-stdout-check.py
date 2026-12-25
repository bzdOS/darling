#!/usr/bin/env python3
"""No guest library writes to the program's standard output.

A library's diagnostics there are lost when the process is killed (into a pipe or
a file the stream is fully buffered) and are mixed into what the program prints.
On macOS the system libraries report on standard error.

One form is let through wherever it stands: the `if (verbose) puts("STUB: f
called");` of the stubs generated earlier, in a file where only STUB_VERBOSE
turns `verbose` on. Nothing is printed there unless somebody asks.

Usage: guest-stdout-check.py SRC_DIR
       guest-stdout-check.py --selftest
"""
import os
import re
import sys
import tempfile

# Guest library sources, relative to the source tree. Imported third-party
# libraries are not listed: their output is upstream's.
ROOTS = (
    "src",
    "src/external/cocotron",
    "src/external/foundation",
    "src/external/corefoundation",
    "src/external/xnu/darling/src/libsystem_kernel",
    "src/external/xnu/libsyscall",
    # Of configd, what is built into the framework and libsystem_configuration.
    "src/external/configd/darling/src",
    "src/external/configd/nwi",
    "src/external/configd/libSystemConfiguration",
    "src/external/configd/config-agent-info",
    "src/external/libxpc",
)

# Programs, whose standard output is their result, and sources nothing builds.
SKIP = (
    "src/external",
    "src/bsdln",
    "src/buildtools",
    "src/clt",
    "src/hosttools",
    "src/launchd",
    "src/native/vulkan/smoke.c",
    "src/libelfloader/wrapgen",
    "src/PlistBuddy",
    "src/shellspawn",
    "src/startup",
    "src/tools",
    "src/unxip",
    "src/vchroot",
    "src/xcselect/xcrun.c",
    "src/xcselect/xcrun-shim.c",
    "src/xcselect/xcode-select.c",
    "src/private-frameworks/CoreSymbolication/src/daemon.c",
    "src/frameworks/CoreServices/src/FSEvents/fseventsd.m",
    "src/CoreAudio/AudioFileTools",
    "src/CoreAudio/CoreAudioUtilityClasses",
    "src/external/foundation/tools",
    "src/external/corefoundation/Examples",
    "src/external/corefoundation/submodules",
    "src/external/libxpc/test",
)

# Writes to standard output by contract: (file, function or None) -> why.
ALLOWED = {
    ("src/external/corefoundation/CFString.c", "CFShowStr"): "prints to stdout on macOS too",
    ("src/external/corefoundation/CFURL.c", "CFShowURL"): "prints to stdout on macOS too",
    ("src/CoreAudio/AudioToolbox/AudioToolbox.cpp", "CAShow"): "prints to stdio on macOS too",
    ("src/CoreAudio/CoreAudio/AudioHardwareImpl.cpp", "AudioHardwareImpl::show"):
        "AudioObjectShow, which prints to standard output on macOS too",
    ("src/external/configd/nwi/network_information.c", "nwi_ifstate_print"):
        "the test program under #ifdef TEST_NWI",
    ("src/external/configd/nwi/network_information.c", "traverse_ifstates"):
        "the test program under #ifdef TEST_NWI",
    ("src/external/configd/nwi/network_information.c", "nwi_state_print_common"):
        "the test program under #ifdef TEST_NWI",
    ("src/external/configd/nwi/network_information.c", "nwi_state_print_diff"):
        "the test program under #ifdef TEST_NWI",
    ("src/external/corefoundation/plconvert.c", None): "a program",
    ("src/external/foundation/src/NSPredicateLexer.m", None):
        "flex's default stream; ECHO, its only user, is redefined to stderr",
    ("src/external/foundation/src/NSTask.m", "-launchWithDictionary"):
        "a local NSFileHandle named stdout, not the stream",
    ("src/xtrace/xtracelib.cpp", "xtrace_log_v"): "the trace that whoever runs xtrace asked for",
    ("src/external/xnu/darling/src/libsystem_kernel/emulation/src/common/simple.c",
     "__simple_vprintf"): "carries the trace that whoever runs xtrace asked for",
    ("src/external/xnu/darling/src/libsystem_kernel/emulation/src/linux_premigration/"
     "vchroot_userspace.c", "main"): "the test program under #ifdef TEST",
}

# Printed only when STUB_VERBOSE asks for it: the notices of the stubs generated
# earlier. Their sources are kept as generated; the generators now use stderr.
NOTICE = re.compile(r'\bif \(verbose\) puts\("STUB: [A-Za-z_]\w* called"\);')
SWITCH = 'getenv("STUB_VERBOSE") != NULL'
ASSIGNED = re.compile(r"\bverbose[ \t]*=(?!=)[ \t]*([^;\n]*);")

SOURCES = (".c", ".m", ".mm", ".cpp", ".cc", ".h")
FD1 = r"(?:1|STDOUT_FILENO)\b\s*,"
WRITES = re.compile(
    r"(?<![\w.>])(?:printf|vprintf|puts|putchar|wprintf|vwprintf|putwchar)\s*\("
    r"|(?<![\w.>])(?<!void )__simple_vprintf\s*\("
    r"|(?<![\w.>])(?<!fflush\()stdout\b"
    r"|(?<![\w.>])w?cout\b"
    r"|(?<![\w.>])(?:write|writev|dprintf|vdprintf|__simple_fprintf|__simple_vfprintf)\s*\(\s*" + FD1 +
    r"|\b__NR_write\w*\s*,\s*" + FD1
)
TOKENS = re.compile(r"//[^\n]*|/\*.*?\*/|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'", re.S)
DIRECTIVE = re.compile(r"[ \t]*#[ \t]*(\w+)[ \t]*(.*?)[ \t]*$")
FUNCTION = re.compile(r"(?:[A-Za-z_][\w \t*&:<>,]*?[ \t*&])??([A-Za-z_~][\w:~]*)[ \t]*\(")
METHOD = re.compile(r"[ \t]*([-+])[ \t]*\([^()]*(?:\([^()]*\))?[^()]*\)[ \t]*(\w+)")
NOT_NAMES = {"if", "for", "while", "switch", "return", "sizeof", "defined", "__attribute__"}


# START_SCAN
def blank(text):
    """text with comments and literal contents removed, line numbers kept"""
    def keep(match):
        found = match.group(0)
        lines = "\n" * found.count("\n")
        return found[0] + lines + found[0] if found[0] in "\"'" else " " + lines

    return TOKENS.sub(keep, text)


def dead_lines(lines):
    """numbers of the lines the preprocessor always drops: #if 0, #else of #if 1"""
    dead, stack = set(), []
    for number, line in enumerate(lines, 1):
        directive = DIRECTIVE.match(line)
        if directive:
            word, rest = directive.groups()
            if word in ("if", "ifdef", "ifndef"):
                constant = rest if word == "if" and rest in ("0", "1") else None
                stack.append([constant == "0", constant])
            elif word in ("else", "elif") and stack:
                stack[-1][0] = stack[-1][1] == "1"
            elif word == "endif" and stack:
                stack.pop()
        if any(entry[0] for entry in stack):
            dead.add(number)
    return dead


def function_at(lines, number):
    """name of the function or method whose text holds line `number`"""
    for index in range(number - 1, -1, -1):
        line = lines[index]
        if line.startswith("}") and index != number - 1:
            break
        method = METHOD.match(line)
        if method:
            return method.group(1) + method.group(2)
        found = FUNCTION.match(line)
        if found and found.group(1) not in NOT_NAMES and not line.rstrip().endswith((";", "\\")):
            return found.group(1)
    return "<top>"


def requested(text):
    """(text without the notices only STUB_VERBOSE turns on, how many they were)"""
    values = set(ASSIGNED.findall(text))
    if SWITCH not in values or not values <= {SWITCH, "0"}:
        return text, 0
    return NOTICE.subn(lambda match: " " * len(match.group(0)), text)


def writes(text):
    """[(line number, function)] of every write to standard output in a source"""
    lines = blank(requested(text)[0]).split("\n")
    dead = dead_lines(lines)
    code = "\n".join("" if number in dead else line for number, line in enumerate(lines, 1))
    found = []
    for match in WRITES.finditer(code):
        number = code.count("\n", 0, match.start()) + 1
        if not found or found[-1][0] != number:
            found.append((number, function_at(lines, number)))
    return found


def sources(tree):
    """relative paths of the guest library sources under `tree`"""
    for root in ROOTS:
        top = os.path.join(tree, root)
        for base, dirs, files in os.walk(top):
            here = os.path.relpath(base, tree).replace(os.sep, "/")
            dirs[:] = sorted(d for d in dirs if here + "/" + d not in SKIP)
            for name in sorted(files):
                path = here + "/" + name
                if (name.endswith(SOURCES) and path not in SKIP
                        and not os.path.islink(os.path.join(base, name))):
                    yield path
# END_SCAN


# START_CHECK
def check(tree, allowed):
    """(number of sources read, list of complaints, notices behind STUB_VERBOSE)"""
    complaints, used, count, notices = [], set(), 0, 0
    for root in ROOTS:
        top = os.path.join(tree, root)
        if not os.path.isdir(top) or not os.listdir(top):
            complaints.append("%s: missing or empty, nothing to check there" % root)
    for path in sources(tree):
        count += 1
        with open(os.path.join(tree, path), encoding="latin-1", newline="") as handle:
            text = handle.read()
        if not any(word in text for word in ("print", "put", "stdout", "write", "STDOUT", "cout")):
            continue
        notices += requested(text)[1]
        for number, function in writes(text):
            keys = [key for key in ((path, function), (path, None)) if key in allowed]
            if keys:
                used.add(keys[0])
            else:
                line = text.split("\n")[number - 1].strip()
                complaints.append("%s:%d: %s: %s" % (path, number, function, line[:100]))
    for key in sorted(set(allowed) - used, key=str):
        complaints.append("%s: %s is allowed to write to stdout and does not: drop the entry"
                          % (key[0], key[1] or "the file"))
    return count, complaints, notices
# END_CHECK


# START_SELFTEST
BAD = {
    "src/a/plain.c": 'void f(void)\n{\n\tprintf("x\\n");\n}\n',
    "src/a/puts.c": 'void* f(void) { if (v) puts("STUB"); return 0; }\n',
    "src/a/stream.c": 'void f(void)\n{\n\tfprintf(stdout, "x");\n}\n',
    "src/a/alias.c": "static FILE* log_to(void)\n{\n\treturn stdout;\n}\n",
    "src/a/macro.m": '#define CHECK(x) \\\n\tif (!(x)) printf("no\\n");\n',
    "src/a/raw.c": "void f(void)\n{\n\twrite(STDOUT_FILENO, b, n);\n}\n",
    "src/a/syscall.c": "void f(void)\n{\n\tLINUX_SYSCALL3(__NR_write, 1, b, n);\n}\n",
    "src/a/trace.c": "void f(void)\n{\n\t__simple_vprintf(fmt, args);\n}\n",
    "src/a/cout.cpp": "void f()\n{\n\tstd::cout << \"x\";\n}\n",
    "src/a/wcout.cpp": "void f()\n{\n\tstd::wcout << L\"x\";\n}\n",
    "src/a/using.cpp": "using namespace std;\nvoid f() { cout << 1; }\n",
    "src/a/else.c": '#if 1\n#else\n#endif\n#if 0\n#else\nvoid f(void) { printf("live"); }\n#endif\n',
    "src/external/libxpc/src/x.m": 'void f(void)\n{\n\tprintf("x");\n}\n',
    "src/external/cocotron/AppKit/x.m": '- (void)draw {\n    printf("STUB %s\\n", __PRETTY_FUNCTION__);\n}\n',
}
GOOD = {
    "src/a/error.c": 'void f(void)\n{\n\tfprintf(stderr, "printf to stdout");\n\tfputs("puts(x)", stderr);\n}\n',
    "src/a/words.c": "/* printf(x) */\n// puts(y)\nvoid f(void) __attribute__((format(printf, 1, 2)));\n",
    "src/a/names.c": "void f(void)\n{\n\t__simple_printf(\"x\");\n\tsnprintf(b, n, \"x\");\n\tfflush(stdout);\n\to->puts(1);\n}\n",
    "src/a/dead.c": '#if 0\nvoid f(void) { printf("x"); }\n#endif\n',
    "src/a/dup.c": "void f(void)\n{\n\tdup2(fd, STDOUT_FILENO);\n\twrite(2, b, n);\n}\n",
    "src/clt/tool.c": 'int main(void) { printf("result\\n"); }\n',
    "src/a/proto.h": "void __simple_vprintf(const char* format, va_list args);\n",
    "src/a/cerr.cpp": "void f()\n{\n\tstd::cerr << 1;\n\tstd::clog << 2;\n\to.cout << 3;\n\taccount << 4;\n}\n",
    "src/xcselect/xcrun.c": 'int main(void) { printf("x"); }\n',
    "src/external/foundation/tools/tool.m": 'int main(void) { putchar(1); }\n',
    "src/external/perl/x.c": 'void f(void) { printf("x"); }\n',
    "src/external/libxpc/test/t.c": 'int main(void) { printf("x"); }\n',
}
# A generated stub file: the notice as generated passes, everything next to it is red.
SWITCHED = ('static int verbose = 0;\nstatic void initme(void) {\n'
            '    verbose = getenv("STUB_VERBOSE") != NULL;\n}\n')
NOTE = 'if (verbose) puts("STUB: f called");'
GOOD["src/a/stubs.c"] = SWITCHED + "void* f(void)\n{\n    %s\n    return 0;\n}\nvoid* g(void) { %s return 0; }\n" % (NOTE, NOTE)
BAD["src/a/stubs_more.c"] = SWITCHED + 'void f(void) { %s }\nvoid g(void) { puts("g"); }\n' % NOTE
BAD["src/a/stubs_line.c"] = SWITCHED + 'void f(void) { %s printf("x"); }\n' % NOTE
BAD["src/a/stubs_words.c"] = SWITCHED + 'void f(void) { if (verbose) puts("STUB: f called (why?)"); }\n'
BAD["src/a/stubs_always.c"] = "static int verbose = 1;\nvoid f(void) { %s }\n" % NOTE
BAD["src/a/stubs_forced.c"] = SWITCHED + "void f(void) { verbose = 1; %s }\n" % NOTE
BAD["src/a/stubs_unswitched.c"] = "static int verbose = 0;\nvoid f(void) { %s }\n" % NOTE
SHOW = "src/external/corefoundation/CFString.c"


def selftest():
    failures = []
    with tempfile.TemporaryDirectory() as tree:
        files = dict(BAD, **GOOD)
        files[SHOW] = ('void CFShowStr(CFStringRef str) {\n    fprintf(stdout, "x");\n}\n\n'
                       'static void __CFStrOther(void)\n{\n    printf("x");\n}\n')
        for root in ROOTS:
            files.setdefault(root + "/empty.c", "")
        for path, text in files.items():
            os.makedirs(os.path.dirname(os.path.join(tree, path)), exist_ok=True)
            with open(os.path.join(tree, path), "w") as handle:
                handle.write(text)
        allowed = {(SHOW, "CFShowStr"): "public", ("src/a/error.c", None): "stale"}
        complaints, notices = check(tree, allowed)[1:]
    for path in BAD:
        if not any(c.startswith(path + ":") for c in complaints):
            failures.append("missed " + path)
    for path in GOOD:
        if path != "src/a/error.c" and any(c.startswith(path + ":") for c in complaints):
            failures.append("false alarm in " + path)
    shown = [c for c in complaints if c.startswith(SHOW + ":")]
    if len(shown) != 1 or "__CFStrOther" not in shown[0]:
        failures.append("the allowance is not held to its function: %r" % shown)
    if not any("drop the entry" in c for c in complaints):
        failures.append("a stale allowance passed")
    if not any("-draw" in c for c in complaints):
        failures.append("a method is not named")
    beside = [c for c in complaints if c.startswith("src/a/stubs_more.c:")]
    if len(beside) != 1 or 'puts("g")' not in beside[0]:
        failures.append("the notice rule is not held to the notice: %r" % beside)
    if notices != 4:
        failures.append("counted %d notices of 4" % notices)
    for failure in failures:
        print("selftest: " + failure)
    print("guest-stdout-check selftest: %s (%d bad, %d good sources)"
          % ("FAIL" if failures else "ok", len(BAD), len(GOOD)))
    return 1 if failures else 0
# END_SELFTEST


def main(argv):
    if argv == ["--selftest"]:
        return selftest()
    if len(argv) != 1 or argv[0].startswith("-"):
        sys.stderr.write(__doc__.split("\n\n")[-1])
        return 2
    count, complaints, notices = check(argv[0], ALLOWED)
    for complaint in complaints:
        print(complaint)
    if complaints:
        print("guest-stdout-check: FAIL, %d places in %d sources" % (len(complaints), count))
        return 1
    print("guest-stdout-check: ok, %d sources, %d stub notices behind STUB_VERBOSE" % (count, notices))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
