#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/test-script-exec-bit.py
# PURPOSE: a tree shell script invoked as a command without `sh` although git tracks it 100644 is red;
#          runs the check on a red and a green fixture, then on the tree.
# DEPENDENCIES: git, python3. Run: python3 build-freebsd/test-script-exec-bit.py [tree-root]
# END_AI_HEADER
import os
import posixpath
import re
import shlex
import subprocess
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))

# START_SCRIPT_EXEC_BIT
# Contract: check_tree(root) returns (scanned, bad): every tracked shell script line whose command word is a
# tree .sh file without a leading interpreter (sh, bash, dash, ksh, zsh, source, .) is bad when git ls-files -s
# records that target as 100644. The self-test builds a red and a green git fixture and checks both verdicts.
ASSIGN = re.compile(r'^[A-Za-z_][A-Za-z0-9_]*=')
WRAPPERS = {'exec', 'command', 'time', 'nohup', 'nice', 'setsid', 'env', 'sudo', 'builtin'}
KEYWORDS = {'then', 'do', 'else', 'elif', 'if', 'while', 'until', '!', '{', '}', 'fi', 'done'}
SEPARATORS = {';', '&&', '||', '|', '&', '(', ')', ';;'}
HEREDOC = re.compile(r'(?<!<)<<(-?)[ \t]*(?:\'([^\']+)\'|"([^"]+)"|\\?([A-Za-z_][A-Za-z0-9_]*))')


def tracked_files(root):
    r = subprocess.run(['git', '-C', root, 'ls-files', '-s'], capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError('git ls-files -s failed rc=%d: %s' % (r.returncode, r.stderr.strip()[:200]))
    files = {}
    for line in r.stdout.splitlines():
        meta, sep, path = line.partition('\t')
        if not sep:
            continue
        w = meta.split()
        if len(w) >= 3 and w[0] in ('100644', '100755'):
            files[path] = w[0]
    return files


def advance_quote(q, s):
    i = 0
    while i < len(s):
        c = s[i]
        if q == "'":
            if c == "'":
                q = None
        elif q == '"':
            if c == '\\':
                i += 1
            elif c == '"':
                q = None
        else:
            if c == '\\':
                if i + 1 >= len(s):
                    break
                i += 1
            elif c in ('"', "'"):
                q = c
        i += 1
    return q


def strip_comment(s):
    q = None
    i = 0
    while i < len(s):
        c = s[i]
        if q == "'":
            if c == "'":
                q = None
        elif q == '"':
            if c == '\\':
                i += 1
            elif c == '"':
                q = None
        else:
            if c == '\\':
                i += 1
            elif c in ('"', "'"):
                q = c
            elif c == '#' and (i == 0 or s[i - 1] in ' \t;&|()'):
                return s[:i]
        i += 1
    return s


def logical_lines(text):
    lines = text.split('\n')
    i, n = 0, len(lines)
    while i < n:
        if lines[i].lstrip().startswith('#'):
            i += 1
            continue
        start = i + 1
        buf = ''
        q = None
        while i < n:
            raw = lines[i]
            i += 1
            seg = raw if q is not None else strip_comment(raw)
            q_end = advance_quote(q, seg)
            bs = 0
            for c in reversed(raw):
                if c == '\\':
                    bs += 1
                else:
                    break
            cont = q_end != "'" and bs % 2 == 1
            if q_end is not None or cont:
                buf = buf + (seg[:-1] if cont and q_end != "'" else seg) + ' '
                q = q_end
                continue
            buf = buf + seg
            q = None
            break
        yield start, buf
        delims = []
        for m in HEREDOC.finditer(strip_comment(buf)):
            delim = m.group(2) or m.group(3) or m.group(4)
            if delim:
                delims.append((delim, bool(m.group(1))))
        while delims and i < n:
            raw = lines[i]
            i += 1
            for k, (delim, tabs) in enumerate(delims):
                cand = raw.lstrip('\t') if tabs else raw
                if cand == delim:
                    delims.pop(k)
                    break


def collapse_expansions(line):
    out = []
    i = 0
    q = None
    while i < len(line):
        c = line[i]
        if q == "'":
            out.append(c)
            if c == "'":
                q = None
            i += 1
            continue
        if q == '"':
            if c == '\\' and i + 1 < len(line):
                out.append(line[i:i + 2])
                i += 2
                continue
            if c == '"':
                q = None
            if c == '$' and i + 1 < len(line) and line[i + 1] in ('{', '('):
                if line[i + 1] == '{':
                    depth, j = 1, i + 2
                    while j < len(line) and depth:
                        if line[j] == '\\':
                            j += 2
                            continue
                        if line[j] == '{':
                            depth += 1
                        elif line[j] == '}':
                            depth -= 1
                        j += 1
                    if depth == 0:
                        out.append('$__VAR__')
                        i = j
                        continue
                elif line[i + 1:i + 3] == '((':
                    depth, j = 2, i + 3
                    while j < len(line) and depth:
                        if line[j] == '(':
                            depth += 1
                        elif line[j] == ')':
                            depth -= 1
                        j += 1
                    if depth == 0:
                        out.append('$__VAR__')
                        i = j
                        continue
            out.append(c)
            i += 1
            continue
        if c == '\\' and i + 1 < len(line):
            out.append(line[i:i + 2])
            i += 2
            continue
        if c in ('"', "'"):
            q = c
            out.append(c)
            i += 1
            continue
        if c == '$' and i + 1 < len(line) and line[i + 1] == '{':
            depth, j = 1, i + 2
            while j < len(line) and depth:
                if line[j] == '\\':
                    j += 2
                    continue
                if line[j] == '{':
                    depth += 1
                elif line[j] == '}':
                    depth -= 1
                j += 1
            if depth == 0:
                out.append('$__VAR__')
                i = j
                continue
        if c == '$' and line[i:i + 3] == '$((':
            depth, j = 2, i + 3
            while j < len(line) and depth:
                if line[j] == '(':
                    depth += 1
                elif line[j] == ')':
                    depth -= 1
                j += 1
            if depth == 0:
                out.append('$__VAR__')
                i = j
                continue
        out.append(c)
        i += 1
    return ''.join(out)


def shell_tokens(line):
    lex = shlex.shlex(line, posix=True, punctuation_chars=True)
    lex.whitespace_split = True
    lex.commenters = ''
    out = []
    try:
        while True:
            t = lex.get_token()
            if t is None:
                break
            out.append(t)
    except ValueError:
        return line.split()
    return out


def command_words(line, state):
    toks = shell_tokens(collapse_expansions(strip_comment(line)))
    words = []
    i = 0
    cmdpos = True
    prev = ''
    stack = state.setdefault('stack', [])
    case_mode = state.get('case_mode', False)
    case_pat = state.get('case_pat', False)
    while i < len(toks):
        t = toks[i]
        if case_mode:
            if case_pat:
                if t == ')':
                    case_pat = False
                    cmdpos = True
                elif t == ';;':
                    pass
                elif t == 'esac':
                    case_mode = False
                    case_pat = False
                    cmdpos = False
                i += 1
                continue
            if t == ';;':
                case_pat = True
                cmdpos = False
                i += 1
                continue
            if t == 'esac':
                case_mode = False
                cmdpos = False
                i += 1
                continue
        if t == 'case' and cmdpos:
            case_mode = True
            case_pat = True
            cmdpos = False
            prev = t
            i += 1
            continue
        if t in SEPARATORS:
            if t == '(':
                kind = 'subst' if prev.endswith('$') or prev.endswith('=(') else 'plain'
                stack.append(kind)
                cmdpos = True
            elif t == ')':
                kind = stack.pop() if stack else 'plain'
                cmdpos = False if kind == 'subst' else True
            else:
                cmdpos = True
            prev = t
            i += 1
            continue
        if t in KEYWORDS:
            cmdpos = True
            prev = t
            i += 1
            continue
        if not cmdpos:
            prev = t
            i += 1
            continue
        if ASSIGN.match(t):
            prev = t
            i += 1
            continue
        if t in WRAPPERS:
            prev = t
            i += 1
            while i < len(toks) and (ASSIGN.match(toks[i]) or toks[i].startswith('-')):
                if toks[i] in ('-n', '-c', '-u', '-g') and i + 1 < len(toks) and t == 'nice':
                    i += 1
                i += 1
            continue
        words.append(t)
        cmdpos = False
        prev = t
        i += 1
    state['case_mode'] = case_mode
    state['case_pat'] = case_pat
    state['stack'] = stack
    return words


def resolve_target(tracked, caller, token):
    def norm(p):
        p = posixpath.normpath(p)
        return '' if p == '.' else p

    cdir = posixpath.dirname(caller)
    if not re.search(r'[$`]', token):
        direct = token[2:] if token.startswith('./') else token
        for p in (norm(posixpath.join(cdir, direct)), norm(direct)):
            if p in tracked:
                return p
        return None
    tail = re.sub(r'\$\{[^}]*\}', '', token)
    tail = re.sub(r'\$[A-Za-z_][A-Za-z0-9_]*', '', tail)
    tail = re.sub(r'^[`]+', '', tail)
    if not tail or '`' in tail:
        return None
    while tail.startswith('./'):
        tail = tail[2:]
    tail = tail.lstrip('/')
    while tail.startswith('../'):
        tail = tail[3:]
    if not tail:
        return None
    if tail in tracked:
        return tail
    joined = norm(posixpath.join(cdir, tail))
    if joined in tracked:
        return joined
    if '/' not in tail:
        for p in (norm(posixpath.join(cdir, tail)), tail):
            if p in tracked:
                return p
        hits = [p for p in tracked if posixpath.basename(p) == tail]
        if len(hits) == 1:
            return hits[0]
        return None
    hits = [p for p in tracked if p.endswith('/' + tail)]
    if len(hits) == 1:
        return hits[0]
    return None


def check_tree(root):
    tracked = tracked_files(root)
    scanned = 0
    bad = []
    for caller in sorted(tracked):
        if not caller.endswith(('.sh', '.bash')):
            base = posixpath.basename(caller)
            if '.' in base:
                continue
            full = os.path.join(root, caller)
            try:
                first = open(full, errors='replace').readline()
            except OSError:
                continue
            if not re.match(r'^#!.*\b(sh|bash|dash|ksh|zsh)\b', first):
                continue
        full = os.path.join(root, caller)
        if not os.path.isfile(full):
            continue
        text = open(full, errors='replace').read()
        scanned += 1
        state = {}
        for lineno, line in logical_lines(text):
            for word in command_words(line, state):
                if not word.endswith('.sh') or '${' in word or word.startswith('$('):
                    continue
                target = resolve_target(tracked, caller, word)
                if target and tracked.get(target) == '100644':
                    bad.append('%s:%d: %s is 100644 in git but called without sh: %s'
                               % (caller, lineno, target, line.strip()[:160]))
    return scanned, bad


def git_fixture(root, files):
    subprocess.run(['git', 'init', '-q', root], check=True)
    for rel, (content, mode) in files.items():
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, 'w') as f:
            f.write(content)
        os.chmod(p, mode)
    subprocess.run(['git', '-C', root, 'add', '-A'], check=True)


def selftest():
    tmp = tempfile.mkdtemp(prefix='script-exec-bit.')
    try:
        red = os.path.join(tmp, 'red')
        git_fixture(red, {
            'sub/helper.sh': ('#!/bin/sh\necho helper\n', 0o644),
            'sub/caller.sh': ('#!/bin/sh\nHERE=$(cd "$(dirname "$0")" && pwd)\n"$HERE/helper.sh" arg\n', 0o644),
        })
        rscan, rbad = check_tree(red)
        red_ok = rscan == 2 and len(rbad) == 1 and rbad[0].startswith('sub/caller.sh:3:') and 'sub/helper.sh' in rbad[0]
        green = os.path.join(tmp, 'green')
        git_fixture(green, {
            'sub/helper.sh': ('#!/bin/sh\necho helper\n', 0o644),
            'sub/exec.sh': ('#!/bin/sh\necho exec\n', 0o755),
            'sub/caller.sh': ('#!/bin/sh\nHERE=$(cd "$(dirname "$0")" && pwd)\nsh "$HERE/helper.sh" arg\n"$HERE/exec.sh" arg\n',
                              0o644),
        })
        gscan, gbad = check_tree(green)
        green_ok = gscan == 3 and not gbad
        if not red_ok or not green_ok:
            print('SCRIPT-EXEC-BIT FAIL selftest red=%s green=%s red_bad=%s' % (red_ok, green_ok, rbad))
            return False
        print('SCRIPT-EXEC-BIT-SELFTEST pass red=%d green=%d' % (len(rbad), len(gbad)))
        return True
    finally:
        subprocess.run(['rm', '-rf', tmp])


def main():
    if not selftest():
        return 1
    root = sys.argv[1] if len(sys.argv) > 1 else os.path.dirname(HERE)
    try:
        scanned, bad = check_tree(root)
    except Exception as e:
        print('SCRIPT-EXEC-BIT FAIL %s' % e)
        return 1
    for b in bad:
        print('BAD %s' % b)
    if bad:
        print('SCRIPT-EXEC-BIT FAIL files=%d bad=%d' % (scanned, len(bad)))
        return 1
    print('SCRIPT-EXEC-BIT pass files=%d bad=0' % scanned)
    return 0


if __name__ == '__main__':
    sys.exit(main())
# END_SCRIPT_EXEC_BIT
