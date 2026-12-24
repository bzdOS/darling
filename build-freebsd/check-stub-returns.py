#!/usr/bin/env python3
"""check-stub-returns.py -- a stub must leave a defined result for the type its function returns. Reads sources only.

"xor eax, eax; ret" answers a caller that reads eax. A caller of a double reads xmm0, a caller of a CGRect passes a
buffer in rdi and reads that: both get garbage. The return types of stubbed functions are in stub-return-types.txt;
this check refuses the tree when
  1. the table cannot be read;
  2. a row disagrees with the header it names, or that header no longer declares the function, or its return type is
     one this check does not know; an api row disagrees with its own type column, or with a declaration that a
     framework header of the tree has after all;
  3. a python script under this directory writes a stub body of its own instead of taking it from stub_data_rules,
     or a stub generator emits C stubs without checking the type;
  4. a hand written C definition of a double or struct returning function is declared with another kind of type;
  5. the struct return (objc_msgSend_stret) forward handler leaves the caller's buffer alone.

usage: check-stub-returns.py [--root TREE] [--sdk SDK] [--selftest]
"""
import argparse
import ast
import glob
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import stub_data_rules as R  # noqa: E402

SDK_IN_TREE = "Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk"

FP = {"double", "float", "CGFloat", "CFTimeInterval", "CFAbsoluteTime", "Float32", "Float64", "NSTimeInterval"}
FP2 = {"CGPoint", "CGSize", "CGVector", "NSPoint", "NSSize"}
INT2 = {"NSRange", "CFRange", "CVTime"}
MEM = {"CGRect": 32, "NSRect": 32, "NSEdgeInsets": 32, "CMTime": 24, "CMTimeRange": 48,
       "CGAffineTransform": 48, "CATransform3D": 128}
INTEGER = {"int", "char", "short", "long", "unsigned", "signed", "bool", "Boolean", "BOOL", "UInt8", "UInt16",
           "UInt32", "UInt64", "SInt16", "SInt32", "SInt64", "OSStatus", "OSErr", "CGError", "CGLError", "DAReturn",
           "CFIndex", "CFTypeID", "CTFontSymbolicTraits", "FSEventStreamEventId", "AudioComponent", "CVReturn",
           "CGDirectDisplayID", "IOSurfaceID", "OSType"}
# where the declaration of an api row is looked for
API_HEADERS = ("src/frameworks/**/*.h", "src/external/cocotron/**/*.h")

# generators of function stubs; each must take the body (or at least the type) from the shared rules
GENERATORS = ("gen-cg-supl.py", "rebuild-stub-data.py", "build-extras-objc-classes.py", "gen-iokit-stubs.py")
TYPE_CHECKS = ("R.func_stub_asm(", "R.require_typed(", "not_integer(")
RAW_BODY = (re.compile(r"""xorl\s+%%?eax,\s*%%?eax(?:\\n|[\s"',;])*retq?\b"""), re.compile(r"void\s+(%s|\{[^}\n]*\})\s*\(\s*void\s*\)\s*\{\{?\s*\}"))

# hand written C that defines functions of the table
C_SOURCES = ("build-freebsd/stub-frameworks/*.[cm]", "build-freebsd/stub-frameworks/behaviors/*/*.[cm]",
             "src/freebsd-shims/*.[cm]", "src/frameworks/MediaAccessibility/src/*.c")
FORWARD_SOURCE = "build-freebsd/stub-frameworks/behaviors/FoundationExtras.dylib/forward.c"

ANNOTATION = {"__attribute__", "__asm", "__attribute", "__printflike", "__scanflike", "__deprecated_msg",
              "__OSX_AVAILABLE_STARTING"}
QUALIFIER = {"extern", "static", "inline", "__inline", "__inline__", "const", "volatile", "register", "restrict",
             "__restrict", "__const", "OBJC_EXPORT", "__unsafe_unretained", "__unused", "__nullable", "__nonnull",
             "_Null_unspecified", "__autoreleasing", "__strong", "struct", "enum", "union", "__private_extern__",
             "cf_returns_retained"}


def blank(m):
    return re.sub(r"[^\n]", " ", m.group(0))


def clean(text):
    """comments, string literals and preprocessor lines replaced by blanks"""
    text = re.sub(r'/\*.*?\*/|//[^\n]*|"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'', blank, text, flags=re.S)
    return re.sub(r"^[ \t]*#(?:[^\n]*\\\n)*[^\n]*", blank, text, flags=re.M)


def after_group(s, start):
    """index behind the parenthesised group that opens at s[start]"""
    depth = 0
    for i in range(start, len(s)):
        if s[i] == "(":
            depth += 1
        elif s[i] == ")":
            depth -= 1
            if not depth:
                return i + 1
    return len(s)


def return_type(specifiers):
    """the type words of the text in front of a function name, annotations and qualifiers dropped"""
    words, stars, i = [], 0, 0
    while i < len(specifiers):
        m = re.compile(r"[A-Za-z_]\w*").match(specifiers, i)
        if m:
            w, i = m.group(0), m.end()
            j = i
            while j < len(specifiers) and specifiers[j].isspace():
                j += 1
            if w in ANNOTATION or (re.match(r"^[A-Z0-9_]+$", w) and "_" in w) or w.startswith(("__OSX", "__IOS")):
                if j < len(specifiers) and specifiers[j] == "(":
                    i = after_group(specifiers, j)
                continue
            if w in QUALIFIER or w.startswith(("_Nullable", "_Nonnull")):
                continue
            words.append(w)
        elif specifiers[i] == "<":
            j = specifiers.find(">", i)
            i = len(specifiers) if j < 0 else j + 1
        else:
            stars += specifiers[i] == "*"
            i += 1
    return words, stars


def class_of_type(words, stars):
    """return class of a C type, None for a type this check does not know"""
    if stars:
        return "int"
    if words == ["void"]:
        return "void"
    if words == ["long", "double"]:
        return "x87"
    if not words:
        return None
    name = words[-1]
    if name in FP:
        return "fp"
    if name in FP2:
        return "fp2"
    if name in INT2:
        return "int2"
    if name in MEM:
        return "mem:%d" % MEM[name]
    if name in INTEGER or name == "id" or name.endswith(("Ref", "_t")) or re.match(r"^u?int\d+$", name):
        return "int"
    return None


def declared(text, name):
    """(class, type, line, parameters) of every declaration of the function in a cleaned header text"""
    found = []
    for m in re.finditer(r"(?<![\w])%s(?=\s*\()" % re.escape(name), text):
        k = max(text.rfind(c, 0, m.start()) for c in ";{}")
        seg = text[k + 1:m.start()]
        if "typedef" in seg or "=" in seg or "(*" in seg.replace(" ", "") or re.search(r"\breturn\b", seg):
            continue
        words, stars = return_type(seg)
        if words or stars:
            start = text.index("(", m.end())
            found.append((class_of_type(words, stars), " ".join(words) + "*" * stars,
                          text.count("\n", 0, m.start()) + 1, text[start + 1:after_group(text, start) - 1].strip()))
    return found


def declarations(text, name):
    """return classes of every declaration of the function in a header text"""
    return [d[:2] for d in declared(clean(text), name)]


def check_rows(rows, read_header):
    """rows: (symbol, class, type, evidence); read_header(path) gives the text or None"""
    bad, cache = [], {}
    for sym, cls, _ctype, evidence in rows:
        if not evidence.startswith("header:"):
            continue
        path = evidence[len("header:"):]
        if path not in cache:
            cache[path] = read_header(path)
        if cache[path] is None:
            bad.append("table: %s: header %s cannot be read" % (sym, path))
            continue
        found = declarations(cache[path], sym[1:])
        if not found:
            bad.append("table: %s: %s does not declare it" % (sym, path))
        for got, spelled in found:
            if got is None:
                bad.append("table: %s: %s returns %s, a type this check does not know" % (sym, path, spelled))
            elif got != cls:
                bad.append("table: %s: class %s, but %s returns %s (%s)" % (sym, cls, path, spelled, got))
    return bad


# START_API_ROWS: a row without a header of its own is held to its type column, and to a declaration if one turns up
def check_api_rows(rows, headers):
    """rows as in check_rows; headers: (path, text) pairs"""
    bad, api = [], {}
    for sym, cls, ctype, evidence in rows:
        if evidence != "api":
            continue
        api[sym[1:]] = cls
        fits = cls in ("int", "data") if ctype == "-" else class_of_type(*return_type(ctype)) == cls
        if not fits:
            bad.append("table: %s: class %s does not follow from the type %s" % (sym, cls, ctype))
    word, names = re.compile(r"[A-Za-z_]\w*"), set(api)
    for path, text in headers:
        here = names.intersection(word.findall(text))
        if not here:
            continue
        text = clean(text)
        for name in sorted(here):
            for got, spelled, line, parameters in declared(text, name):
                # "void* name(void)" is what a placeholder header says of every function: it proves nothing
                if spelled == "void*" and parameters in ("", "void"):
                    continue
                if got is None:
                    bad.append("table: _%s: %s:%d returns %s, a type this check does not know"
                               % (name, path, line, spelled))
                elif got != api[name]:
                    bad.append("table: _%s: class %s, but %s:%d returns %s (%s)"
                               % (name, api[name], path, line, spelled, got))
    return bad
# END_API_ROWS


def without_prose(text):
    """the script with comment lines and docstrings blanked: they may name the refused body"""
    lines = text.split("\n")
    try:
        nodes = list(ast.walk(ast.parse(text)))
    except SyntaxError:
        nodes = []
    for node in nodes:
        if isinstance(node, (ast.Module, ast.ClassDef, ast.FunctionDef)) and ast.get_docstring(node) is not None:
            for i in range(node.body[0].lineno - 1, node.body[0].end_lineno):
                lines[i] = ""
    return re.sub(r"(?m)^[ \t]*#.*$", "", "\n".join(lines))


def check_generator(label, text, listed=True):
    text = without_prose(text)
    bad = []
    for pattern in RAW_BODY:
        m = pattern.search(text)
        if m:
            bad.append("generator: %s:%d: writes a stub body of its own (%r)"
                       % (label, text.count("\n", 0, m.start()) + 1, m.group(0)))
    if listed and not any(c in text for c in TYPE_CHECKS):
        bad.append("generator: %s: emits stubs without asking for the return type" % label)
    return bad


def definitions(text):
    """(name, line, type words, stars) of every non static function defined at the top level"""
    text = clean(text)
    depth = start = 0
    for i, c in enumerate(text):
        if c == "{":
            if not depth:
                head = text[start:i]
                head = re.sub(r"@(implementation|interface)[^\n]*|@end", blank, head)
                head = re.sub(r"__attribute__\s*\(\((?:[^()]|\([^()]*\))*\)\)", blank, head)
                m = re.match(r"^(.*?)\b([A-Za-z_]\w*)\s*\(.*\)\s*(?:__asm\s*\(.*\))?\s*$", head, re.S)
                if m and m.group(1).strip() and not m.group(1).strip().startswith(("-", "+", "@")) \
                        and "=" not in m.group(1) and not re.search(r"\b(typedef|static)\b", m.group(1)):
                    words, stars = return_type(m.group(1))
                    yield m.group(2), text.count("\n", 0, start + m.start(2)) + 1, words, stars
            depth += 1
        elif c == "}":
            depth -= 1
            if not depth:
                start = i + 1
        elif c == ";" and not depth:
            start = i + 1


def check_c_source(label, text, types):
    bad = []
    for name, line, words, stars in definitions(text):
        cls = types.get("_" + name)
        if cls is None or cls == "data":
            continue
        got = class_of_type(words, stars)
        in_rax = ("void", "int")   # a status type defined as void or the reverse leaves no memory or xmm unset
        if got != cls and not (cls in in_rax and got in in_rax + (None,)):
            bad.append("definition: %s:%d: %s returns %s, the table says %s"
                       % (label, line, name, " ".join(words) + "*" * stars, cls))
    return bad


def check_forward(label, text):
    m = re.search(r'"(?:\.globl [^\n"]*\\n)?_ext_fwd_handler_stret:\\n"(.*?)\);', text, re.S)
    if not m:
        return ["forward: %s: no struct return handler found" % label]
    body = m.group(1)
    if "call _ext_fwd_zero_stret" not in body:
        return ["forward: %s: the struct return handler leaves the caller's buffer unset" % label]
    return []


def read(path):
    try:
        with open(path, errors="replace") as f:
            return f.read()
    except OSError:
        return None


def run(root, sdk):
    table = os.path.join(HERE, "stub-return-types.txt")
    text = read(table)
    if text is None:
        return ["table: %s cannot be read" % table], 0
    try:
        types = R.parse_return_types(text, table)
    except SystemExit as e:
        return ["table: %s" % e], 0
    rows = [tuple(l.split("\t")) for l in text.splitlines() if l.strip() and not l.startswith("#")]
    bad = check_rows(rows, lambda p: read(os.path.join(root if p.startswith("src/") else sdk, p)))
    headers = []
    for pattern in API_HEADERS:
        paths = sorted(glob.glob(os.path.join(root, pattern), recursive=True))
        if not paths:
            bad.append("table: nothing matches %s under %s" % (pattern, root))
        headers += paths
    bad += check_api_rows(rows, ((os.path.relpath(p, root), read(p) or "") for p in headers))
    for g in GENERATORS:
        t = read(os.path.join(HERE, g))
        bad += check_generator(g, t) if t is not None else ["generator: %s cannot be read" % g]
    # any other script here: a stub written past the shared rules is found without being listed first
    seen = GENERATORS + ("stub_data_rules.py", "check-stub-returns.py")
    for p in sorted(glob.glob(os.path.join(HERE, "**", "*.py"), recursive=True)):
        if os.path.basename(p) not in seen:
            bad += check_generator(os.path.relpath(p, HERE), read(p) or "", listed=False)
    for pattern in C_SOURCES:
        paths = sorted(glob.glob(os.path.join(root, pattern)))
        if not paths:
            bad.append("definition: nothing matches %s under %s" % (pattern, root))
        for p in paths:
            bad += check_c_source(os.path.relpath(p, root), read(p) or "", types)
    bad += check_forward(FORWARD_SOURCE, read(os.path.join(root, FORWARD_SOURCE)) or "")
    return bad, len(rows)


def selftest():
    """every check must refuse a knowingly wrong stub and accept the right one"""
    header = "extern CFTimeInterval Seconds(int state);\nCG_EXTERN CGRect\nBounds(void) CF_AVAILABLE(10_0, NA);\n" \
             "OSStatus Status(void);\nfoo_s Odd(void);\n"
    row = lambda name, cls: [("_" + name, cls, "-", "header:h.h")]
    hdr = lambda _p: header
    stret_bad = '"_ext_fwd_handler_stret:\\n"\n"    movq %rdi, %rax\\n"\n"    ret\\n");\n'
    stret_good = '"_ext_fwd_handler_stret:\\n"\n"    call _ext_fwd_zero_stret\\n"\n"    ret\\n");\n'
    api = lambda name, cls, ctype, text=header: check_api_rows([("_" + name, cls, ctype, "api")], [("h.h", text)])
    cases = [
        ("double typed int", check_rows(row("Seconds", "int"), hdr), True),
        ("double typed fp", check_rows(row("Seconds", "fp"), hdr), False),
        ("CGRect typed int", check_rows(row("Bounds", "int"), hdr), True),
        ("CGRect typed mem:32", check_rows(row("Bounds", "mem:32"), hdr), False),
        ("status typed int", check_rows(row("Status", "int"), hdr), False),
        ("unknown type", check_rows(row("Odd", "int"), hdr), True),
        ("not declared", check_rows(row("Missing", "int"), hdr), True),
        ("raw asm body", check_generator("g", 'R.func_stub_asm(n)\nL += ["    xorl %eax, %eax", "    retq"]'), True),
        ("raw format body", check_generator("g", 'R.require_typed(f, "g")\nw("%s:\\n    xorl %%eax, %%eax\\n    retq" % n)'), True),
        ("raw C body", check_generator("g", 'R.require_typed(f, "g")\nc = "void %s(void) {}" % n'), True),
        ("no type check", check_generator("g", 'L += [name + ":"]'), True),
        ("rules body", check_generator("g", "# not: xorl %eax\nL += R.func_stub_asm(name)"), False),
        ("pointer for double", check_c_source("c", "void* Seconds(void)\n{\n    return 0;\n}\n",
                                              {"_Seconds": "fp"}), True),
        ("double for double", check_c_source("c", "double Seconds(void) { return 0; }", {"_Seconds": "fp"}), False),
        ("void for CGRect", check_c_source("c", "void Bounds(void) {}", {"_Bounds": "mem:32"}), True),
        ("stret untouched", check_forward("f", stret_bad), True),
        ("stret zeroed", check_forward("f", stret_good), False),
        ("unlisted script body", check_generator("g", 'w("    xorl %eax, %eax\\n    ret\\n")', listed=False), True),
        ("unlisted script clean", check_generator("g", "x = 1", listed=False), False),
        ("docstring only", check_generator("g", '"""xorl %eax, %eax; ret"""\nx = 1', listed=False), False),
        ("api class of its type", api("Absent", "mem:32", "CGRect"), False),
        ("api class not of its type", api("Absent", "mem:24", "CGRect"), True),
        ("api struct without a type", api("Absent", "mem:32", "-"), True),
        ("api integer without a type", api("Absent", "int", "-"), False),
        ("api against a declaration", api("Seconds", "int", "-"), True),
        ("api with its declaration", api("Seconds", "fp", "double"), False),
        ("api under a placeholder", api("Seconds", "fp", "double", "void* Seconds(void);\n"), False),
    ]
    failed = [name for name, result, wanted in cases if bool(result) != wanted]
    for name in failed:
        print("selftest FAIL: " + name)
    print("check-stub-returns selftest: %d cases, %d failed" % (len(cases), len(failed)))
    return 1 if failed else 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", default=os.path.dirname(HERE), help="source tree (default: above this script)")
    ap.add_argument("--sdk", help="SDK the header rows are checked against (default: the one in the tree)")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args()
    if a.selftest:
        return selftest()
    bad, rows = run(a.root, a.sdk or os.path.join(a.root, SDK_IN_TREE))
    for line in bad:
        print(line)
    print("check-stub-returns: %d table rows, %d problem(s)" % (rows, len(bad)))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
