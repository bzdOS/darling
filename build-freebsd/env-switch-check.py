#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/env-switch-check.py
# PURPOSE: a switch of this project read from the environment goes through darling/env_switch.h, so NAME=0 means off
#          in the loader, the server, the guest libraries and the probes alike.
# INTENT: a plain getenv("DARLING_…") is red unless the name is listed here as carrying a value, or as a switch that
#         only "1" turns on and the code right after compares with '1'.
# DEPENDENCIES: python3; build-freebsd/patches/series names the submodules whose sources are read too.
# PUBLIC_API: python3 build-freebsd/env-switch-check.py SRC_DIR | --selftest
# END_AI_HEADER
import os
import re
import sys
import tempfile

# START_ENV_SWITCH_NAMES
OURS = re.compile(r'(?:DARLING|MLDR|DSERVER|DTAPE)_\w+\Z')
OTHER_OURS = {'CFDBG', 'OBJC_FWD_FATAL'}
# these carry a path, a number, an address or a list: zero and empty mean what they say
VALUES = {
    'DARLING_BUILD_DIR', 'DARLING_DYLD_ROOT', 'DARLING_GUEST_COPY', 'DARLING_GUEST_DEV', 'DARLING_GUEST_EXPOSE',
    'DARLING_GUEST_MKDIR', 'DARLING_INSERT_EXTRA', 'DARLING_IOSURFACE_TRACE', 'DARLING_MLDR_PATH', 'DARLING_OVERLAY',
    'DARLING_PREFIX',
    'DARLING_SRC_DIR', 'DARLING_STAGING_TREES', 'DARLING_TEST_ARGS', 'DARLING_TEST_BINARY',
    'DARLING_TEST_EXTRA_BINARIES', 'DARLING_VCHROOT', 'DARLING_VCHROOT_PATH', 'DARLING_VULKAN_DRIVER',
    'DSERVER_DIAG_RING', 'DSERVER_INIT',
    'DSERVER_LIFETIME_FD', 'DSERVER_LOG_LEVEL', 'DSERVER_PSYNCH_RING_CLASSES', 'DSERVER_PSYNCH_RING_SIZE',
    'DSERVER_SELFTEST_SUSPEND_DELAY_US', 'DSERVER_SOCKET_RCVBUF', 'MLDR_TRAP_AT', 'MLDR_TRAP_RESUME_AT',
    'MLDR_TRAP_STR', 'MLDR_TRAP_WATCH', 'MLDR_TRAP_WATCH_OFF',
}
# only "1" turns these on (the server also takes "t")
STRICT = {'DARLING_BUILT_TREE', 'DSERVER_LOG_STDERR', 'MLDR_ABORT_TRACE', 'OBJC_FWD_FATAL'}
# set to a "true" value, set to anything else and not set are three different answers
TRISTATE = {('src/external/darlingserver/src/darlingserver.cpp', 'DARLING_NOOVERLAYFS')}
# END_ENV_SWITCH_NAMES

SOURCES = ('.c', '.cc', '.cpp', '.h', '.hpp', '.m', '.mm')
TOKENS = re.compile(r'//[^\n]*|(?s:/\*.*?\*/)|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'')
READ = re.compile(r'\b(?:secure_)?getenv\s*\(\s*"(\w+)"\s*\)')
WRAPPED = re.compile(r'darling_env_value_on(?:_by_default)?\s*\(\s*(?:\w+\s*=\s*)?(?:std::|::)?\Z')
ASSIGNED = re.compile(r'(\w+)\s*=\s*(?:std::|::)?\Z')


# START_ENV_SWITCH_SCAN
# Contract: (line, name) of every read of a switch of ours that neither goes through the helper nor is listed above.
def bad_reads(text, path):
    code = TOKENS.sub(lambda t: t.group() if t.group()[0] in '"\'' else '\n' * t.group().count('\n') or ' ', text)
    for read in READ.finditer(code):
        name = read.group(1)
        if not (OURS.match(name) or name in OTHER_OURS) or name in VALUES or (path, name) in TRISTATE:
            continue
        before = code[max(0, read.start() - 160):read.start()]
        if WRAPPED.search(before):
            continue
        if name in STRICT:
            variable = ASSIGNED.search(before)
            if variable and re.search(r"\b%s\[0\]\s*==\s*'1'" % variable.group(1), code[read.end():read.end() + 400]):
                continue
        yield code.count('\n', 0, read.start()) + 1, name


def roots(tree):
    yield 'src', 'src/external'
    yield 'tests', None
    yield 'build-freebsd', 'build-freebsd/patches'
    with open(os.path.join(tree, 'build-freebsd/patches/series'), encoding='utf-8') as series:
        patched = {line.split()[0] for line in series if line.strip() and not line.startswith('#')}
    for submodule in sorted(patched):
        yield 'src/external/' + submodule, None


def check(tree):
    files = 0
    bad = []
    if not os.path.isfile(os.path.join(tree, 'src/include/darling/env_switch.h')):
        bad.append('src/include/darling/env_switch.h is missing')
    for root, skip in roots(tree):
        for folder, folders, names in os.walk(os.path.join(tree, root)):
            here = os.path.relpath(folder, tree)
            folders[:] = sorted(f for f in folders if os.path.join(here, f) != skip)
            for name in sorted(n for n in names if n.endswith(SOURCES)):
                path = os.path.join(here, name)
                if not os.path.isfile(os.path.join(tree, path)):
                    continue
                files += 1
                with open(os.path.join(tree, path), encoding='latin-1') as source:
                    text = source.read()
                if 'getenv' in text:
                    bad.extend('%s:%d %s' % (path, line, switch) for line, switch in bad_reads(text, path))
    if not files:
        bad.append('no sources under ' + tree)
    return files, bad
# END_ENV_SWITCH_SCAN


# START_ENV_SWITCH_SELFTEST
# Contract: every way of testing "is it set" is red, every accepted form is not, and only the listed places are read.
RED = [
    'x = getenv("DARLING_A") != NULL;', 'if (getenv("MLDR_B") == NULL) return;', 'if (!getenv("DSERVER_C")) f();',
    'if (getenv("DTAPE_D")) f();', 'on = getenv(\n    "CFDBG") != 0;', 'const char* v = std::getenv("DARLING_E");',
    'x = atoi(getenv("DARLING_F"));', 'const char *e = getenv("DARLING_BUILT_TREE"); if (e) f();',
    'const char *e = getenv("MLDR_ABORT_TRACE"); if (other[0] == \'1\') f();', 's = "//"; x = getenv("DARLING_G");',
]
GREEN = [
    'x = darling_env_switch("DARLING_A");', 'x = envSwitchOn("DARLING_A");',
    'x = darling_env_value_on_by_default(getenv("DARLING_A"));',
    'if (!darling_env_value_on(v = getenv("MLDR_B"))) f();',
    'p = getenv("DARLING_PREFIX");', 'n = getenv("MLDR_TRAP_AT");', 'h = getenv("HOME"); s = getenv("STUB_VERBOSE");',
    'const char *e = getenv("OBJC_FWD_FATAL");\n    if (e && e[0] == \'1\') f();',
    'auto val = getenv("DSERVER_LOG_STDERR"); return val && (val[0] == \'t\' || val[0] == \'1\');',
    '// getenv("DARLING_A")\n/* if (getenv("DARLING_A")) */', 's = "getenv(\\"DARLING_A\\")";',
    'DARLING_ENV_SWITCH_CACHED(traced, "DARLING_A")',
]


def selftest():
    failed = ['missed: ' + case for case in RED if not list(bad_reads(case, 'x.c'))]
    failed += ['false alarm: ' + case for case in GREEN if list(bad_reads(case, 'x.c'))]
    with tempfile.TemporaryDirectory() as tree:
        def put(path, text):
            os.makedirs(os.path.dirname(os.path.join(tree, path)), exist_ok=True)
            with open(os.path.join(tree, path), 'w', encoding='utf-8') as out:
                out.write(text)
        put('src/include/darling/env_switch.h', '')
        put('build-freebsd/patches/series', '# comment\npatched one.patch\n')
        for read in ('src/a.c', 'tests/src/b.mm', 'build-freebsd/probes/c.c', 'src/external/patched/d.cpp'):
            put(read, 'x = getenv("DARLING_A");\n')
        for skipped in ('src/external/other/e.c', 'build-freebsd/patches/f.c', 'src/g.py'):
            put(skipped, 'x = getenv("DARLING_A");\n')
        found = sorted(line.split(':')[0] for line in check(tree)[1])
        wanted = ['build-freebsd/probes/c.c', 'src/a.c', 'src/external/patched/d.cpp', 'tests/src/b.mm']
        if found != wanted:
            failed.append('walk read %s, wanted %s' % (found, wanted))
    for line in failed:
        print('ENV-SWITCH selftest ' + line)
    print('ENV-SWITCH selftest %s red=%d green=%d' % ('FAIL' if failed else 'pass', len(RED), len(GREEN)))
    return 1 if failed else 0
# END_ENV_SWITCH_SELFTEST


def main(args):
    if args == ['--selftest']:
        return selftest()
    if len(args) != 1:
        print('usage: env-switch-check.py SRC_DIR | --selftest')
        return 2
    files, bad = check(args[0])
    for line in bad:
        print('ENV-SWITCH ' + line + ' -- read it with darling/env_switch.h')
    print('ENV-SWITCH FAIL bad=%d' % len(bad) if bad else 'ENV-SWITCH pass files=%d' % files)
    return 1 if bad else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
