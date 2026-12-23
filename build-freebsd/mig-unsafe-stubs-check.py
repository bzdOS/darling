#!/usr/bin/env python3
"""No Mach subroutine a guest can call may end the server.

Usage: mig-unsafe-stubs-check.py SRC_DIR OBJ_DIR
       mig-unsafe-stubs-check.py --selftest

dtape_stub_unsafe() aborts darlingserver, and with it every process of every
guest. SRC_DIR is duct-tape/src, OBJ_DIR the objects build-dtape.sh has just
compiled (-ffunction-sections). The subroutines are those mig generates from the
.defs files and ipc_kobject.c puts into mig_e[]; the check follows the
relocations from that table, so wrappers, port conversions and destructors are
covered. It fails on a reached function of SRC_DIR that holds
dtape_stub_unsafe(). Not seen: calls through pointers stored at run time, and
callers other than MIG (server calls, traps, signal delivery).
"""
import collections, glob, os, re, struct, subprocess, sys, tempfile

UNSAFE = re.compile(r'\bdtape_stub_unsafe\s*\(')


def blank(text):
    """the text without comments, literals, preprocessor lines and #if 0 branches; line numbers stay"""
    keep_lines = lambda m: ' ' + '\n' * m.group(0).count('\n')
    text = re.sub(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', keep_lines, text, flags=re.S)
    text = re.sub(r'\\\n', '\x00', text)  # one directive, one line
    out, taken = [], []  # per open #if: is this branch compiled; unknown conditions count as yes
    for line in text.split('\n'):
        directive = re.match(r'[ \t]*#[ \t]*(\w+)[ \t]*(.*?)[ \t]*$', line)
        if directive:
            word, rest = directive.groups()
            if word in ('if', 'ifdef', 'ifndef'):
                constant = rest if word == 'if' and rest in ('0', '1') else None
                taken.append([constant != '0', constant])
            elif word in ('else', 'elif') and taken:
                taken[-1][0] = word == 'elif' or taken[-1][1] != '1'
            elif word == 'endif' and taken:
                taken.pop()
        kept = not directive and all(branch for branch, _ in taken)
        out.append((line if kept else '') + '\n' * line.count('\x00'))
    return '\n'.join(out)


def unsafe_functions(src_dir):
    """[(name, file, line)] of the top-level functions whose body calls dtape_stub_unsafe()"""
    found = []
    for path in sorted(glob.glob(os.path.join(src_dir, '*.c'))):
        text = blank(open(path, errors='replace').read())
        depth, last_end, start, calls, attributed = 0, 0, 0, len(UNSAFE.findall(text)), 0
        for m in re.finditer(r'[{};]', text):
            c, at = m.group(0), m.start()
            if c == '{':
                if depth == 0:
                    start = at
                depth += 1
            elif c == '}':
                depth -= 1
                if depth == 0:
                    here = len(UNSAFE.findall(text, start, at))
                    if here:
                        head = re.sub(r'__attribute__\s*\(\(.*?\)\)', ' ', text[last_end:start], flags=re.S)
                        name = re.search(r'(\w+)\s*\)?\s*\(', head)
                        if name:
                            found.append((name.group(1), os.path.basename(path), text.count('\n', 0, start) + 1))
                            attributed += here
                    last_end = at + 1
            elif depth == 0:
                last_end = at + 1
        if calls != attributed or depth != 0:
            sys.exit('ERROR mig-unsafe-stubs: %s: cannot follow the source (%d unnamed dtape_stub_unsafe(), brace depth %d)'
                     % (path, calls - attributed, depth))
    return found


def read_object(path):
    """(section headers, symbols, relocations) of an ELF64 little-endian object"""
    data = open(path, 'rb').read()
    if data[:6] != b'\x7fELF\x02\x01':
        sys.exit('ERROR mig-unsafe-stubs: %s is not an ELF64 object' % path)
    machine, = struct.unpack_from('<H', data, 0x12)
    shoff, = struct.unpack_from('<Q', data, 0x28)
    shentsize, shnum = struct.unpack_from('<HH', data, 0x3a)
    sections = [struct.unpack_from('<IIQQQQIIQQ', data, shoff + i * shentsize) for i in range(shnum)]
    symbols = []
    for sh in sections:
        if sh[1] != 2:  # SHT_SYMTAB
            continue
        strings = sections[sh[6]][4]
        for o in range(sh[4], sh[4] + sh[5], 24):
            name, info, _, shndx, value, size = struct.unpack_from('<IBBHQQ', data, o)
            text = data[strings + name:data.index(b'\0', strings + name)].decode() if name else ''
            symbols.append((text, info & 15, info >> 4, shndx, value, size))
    relocations = []
    for sh in sections:
        if sh[1] != 4 or not sections[sh[7]][2] & 2:  # SHT_RELA of an allocated section
            continue
        for o in range(sh[4], sh[4] + sh[5], 24):
            offset, info, addend = struct.unpack_from('<QQq', data, o)
            kind = info & 0xffffffff
            # x86-64 pc-relative addends count from the end of the field
            if machine == 62 and kind in (2, 4):
                addend += 4
            relocations.append((sh[7], offset, info >> 32, addend))
    return symbols, relocations


def reference_graph(objects):
    """{node: referenced nodes}; a node is (object, name) for a local symbol, ('', name) otherwise"""
    graph = collections.defaultdict(set)
    for path in objects:
        tag = os.path.basename(path)
        symbols, relocations = read_object(path)
        inside = collections.defaultdict(list)
        for name, kind, bind, shndx, value, size in symbols:
            if name and kind in (0, 1, 2) and 0 < shndx < 0xff00:
                inside[shndx].append((value, size, (tag if bind == 0 else '', name)))

        def owner(shndx, offset):
            members = inside.get(shndx, ())
            if len(members) == 1:
                return members[0][2]
            for value, size, node in members:
                if value <= offset < value + max(size, 1):
                    return node
            return None

        for section, offset, index, addend in relocations:
            name, kind, bind, shndx, _, _ = symbols[index]
            source = owner(section, offset)
            if kind == 3:  # section symbol
                target = owner(shndx, addend)
            else:
                target = (tag if bind == 0 else '', name) if name else None
            if source and target:
                graph[source].add(target)
    return graph


def check(src_dir, obj_dir):
    unsafe = unsafe_functions(src_dir)
    objects = sorted(glob.glob(os.path.join(obj_dir, '*.o')))
    graph = reference_graph(objects)
    nodes = set(graph).union(*graph.values()) if graph else set()
    roots = [n for n in nodes if n[1] == 'mig_e']
    if not roots:
        sys.exit('ERROR mig-unsafe-stubs: no mig_e[] in the %d objects of %s' % (len(objects), obj_dir))
    parent = {r: None for r in roots}
    queue = collections.deque(roots)
    while queue:
        node = queue.popleft()
        for target in sorted(graph.get(node, ())):
            if target not in parent:
                parent[target] = node
                queue.append(target)

    bad = []
    for name, file, line in unsafe:
        for node in parent:
            tag = node[0]
            if node[1] != name or (tag and tag != file + '.o' and not tag.endswith('_src_%s.o' % file)):
                continue
            path = []
            while node:
                path.append(node[1])
                node = parent[node]
            bad.append('  %s (duct-tape/src/%s:%d), reached as %s' % (name, file, line, ' > '.join(path[::-1][-5:])))
            break
    if bad:
        print('FAIL mig-unsafe-stubs: a guest can end the server through %d function(s); answer with an error instead:'
              % len(bad))
        print('\n'.join(bad))
        return 1
    print('OK mig-unsafe-stubs: %d function(s) with dtape_stub_unsafe(), none of them reached from mig_e[] (%d symbols reached)'
          % (len(unsafe), len(parent)))
    return 0


# START_SELFTEST
TABLE = '''
void routine_a(void);
void routine_b(void);
void *convert_port(void);
void routine_c(void *);
void thing_deallocate(void *);
/* as mig writes a handler: convert the port, call, release */
static void _Xroutine_c(void) { void *thing = convert_port(); routine_c(thing); thing_deallocate(thing); }
static void (*const mig_e[])(void) = { routine_a, routine_b, _Xroutine_c };
void (*const *table(void))(void) { return mig_e; }
'''
IMPL = '''
#define dtape_stub_unsafe() __builtin_trap()
static int helper(int x) { %s return x; }
void routine_a(void) { helper(1); }
void routine_b(void) { %s }
void *convert_port(void) { return 0; }
void routine_c(void *thing) { }
void thing_deallocate(void *thing) { %s }
void unreached(void) { dtape_stub_unsafe(); }
'''


def selftest():
    cases = [
        ('a static helper of a routine', 'dtape_stub_unsafe();', '', '', ['helper']),
        ('a routine itself', '', 'dtape_stub_unsafe();', '', ['routine_b']),
        ('the destructor a handler calls after the routine', '', '', 'dtape_stub_unsafe();', ['thing_deallocate']),
        ('a mention in a comment, an unreached function', '', '/* dtape_stub_unsafe() */', '', []),
    ]
    compiler = os.environ.get('CC', 'clang')
    with tempfile.TemporaryDirectory(prefix='mig-unsafe-') as tmp:
        for what, in_helper, in_routine, in_destructor, expected in cases:
            for name, text in (('table.c', TABLE), ('impl.c', IMPL % (in_helper, in_routine, in_destructor))):
                open(os.path.join(tmp, name), 'w').write(text)
                subprocess.run([compiler, '-c', '-O0', '-ffunction-sections', '-fdata-sections', '-o',
                                os.path.join(tmp, name + '.o'), os.path.join(tmp, name)], check=True)
            run = subprocess.run([sys.executable, os.path.abspath(__file__), tmp, tmp], capture_output=True, text=True)
            named = re.findall(r'^  (\w+) \(', run.stdout, flags=re.M)
            if run.returncode != (1 if expected else 0) or named != expected:
                print('FAIL mig-unsafe-stubs self-test: %s: exit %d, named %s, expected %s\n%s%s'
                      % (what, run.returncode, named, expected, run.stdout, run.stderr))
                return 1
    print('OK mig-unsafe-stubs self-test: %d cases' % len(cases))
    return 0
# END_SELFTEST


if __name__ == '__main__':
    if sys.argv[1:] == ['--selftest']:
        sys.exit(selftest())
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    sys.exit(check(sys.argv[1], sys.argv[2]))
