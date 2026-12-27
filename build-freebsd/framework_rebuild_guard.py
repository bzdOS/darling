#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/framework_rebuild_guard.py
# PURPOSE: one pass over an image list: decide and record every row; a source file is hashed once per command run.
# INTENT: same hashes, messages, records and exit codes as the shell guard it replaces; no cache between runs,
#         because a branch switch touches files without changing them and a replacement can keep mtime and size.
# DEPENDENCIES: framework-stage-list.txt or guest-image-list.txt, submodule-sync.py --key, stub_data_rules.py, md5, stat, freebsd-version.
# PUBLIC_API: framework_rebuild_guard.py [--rebuild [image]|--check|--key|--nm <binary> <expected-kct>]
#             framework_rebuild_guard.py --inputs <image> | --record <image> <inputs>
# END_AI_HEADER
import concurrent.futures
import ctypes
import hashlib
import locale
import os
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from spawn_tool import run_tool  # noqa: E402
from stub_data_rules import run_gate  # noqa: E402

READ_CHUNK = 1 << 20
WORKERS = 8
VIS_FLAGS = 0x0001 | 0x0002 | 0x0008 | 0x0010 | 0x0100 | 0x2000 | 0x4000
STRNVIS = ctypes.CDLL('libc.so.7').strnvis
STRNVIS.argtypes = [ctypes.c_char_p, ctypes.c_size_t, ctypes.c_char_p, ctypes.c_int]
STRNVIS.restype = ctypes.c_int
UNREAD = object()


# START_HASH_UTIL
# Contract: md5_text is the shell's printf | md5 -q; md5_file is md5 -q on a readable file, None on any error.
def md5_text(data):
    return hashlib.md5(data).hexdigest()


def md5_file(path):
    h = hashlib.md5()
    try:
        with open(path, 'rb') as f:
            while True:
                chunk = f.read(READ_CHUNK)
                if not chunk:
                    break
                h.update(chunk)
    except OSError:
        return None
    return h.hexdigest()
# END_HASH_UTIL


# START_NAME_QUOTING
# Contract: vis_path quotes a name as md5 -r does: strnvis(VIS_NL|VIS_TAB|VIS_GLOB|VIS_SHELL|VIS_CSTYLE|VIS_OCTAL)
#           of the C locale, byte by byte. md5 sets no locale, and strnvis of a process that did keeps the bytes
#           which that locale prints, whatever VIS_NOLOCALE says: the hash would follow the caller's LC_CTYPE.
def vis_table():
    saved = locale.setlocale(locale.LC_CTYPE)
    locale.setlocale(locale.LC_CTYPE, 'C')
    table = [b'\0']
    buf = ctypes.create_string_buffer(8)
    for byte in range(1, 256):
        STRNVIS(buf, len(buf), bytes([byte]), VIS_FLAGS)
        table.append(buf.value)
    locale.setlocale(locale.LC_CTYPE, saved)
    return table


VIS = vis_table()


def vis_path(name):
    return b''.join(VIS[byte] for byte in name)
# END_NAME_QUOTING


# START_DIR_WALK
# Contract: walk one source directory the way find . -type f and -type l do, without following symlinks;
#           return byte-sorted relative file paths, symlink (path, target) pairs and whether the walk failed.
def walk_source_dir(root):
    files = []
    links = []
    broken = [False]

    def onerror(_err):
        broken[0] = True

    for base, dirs, names in os.walk(root, followlinks=False, onerror=onerror):
        rel_base = os.path.relpath(base, root)
        for name in dirs:
            full = os.path.join(base, name)
            rel = os.fsencode(name if rel_base == '.' else os.path.join(rel_base, name))
            try:
                if os.path.islink(full):
                    links.append((b'./' + rel, os.fsencode(os.readlink(full))))
            except OSError:
                broken[0] = True
        for name in names:
            full = os.path.join(base, name)
            rel = os.fsencode(name if rel_base == '.' else os.path.join(rel_base, name))
            try:
                st = os.lstat(full)
                if os.path.islink(full):
                    links.append((b'./' + rel, os.fsencode(os.readlink(full))))
                elif (st.st_mode & 0o170000) == 0o100000:
                    files.append(b'./' + rel)
            except OSError:
                broken[0] = True
    files.sort()
    links.sort(key=lambda item: item[0])
    if broken[0]:
        return None, None, True
    return files, links, False
# END_DIR_WALK


# START_SOURCE_IDS
# Contract: source_id of a path ending in / is md5 of "md5 -r" lines plus "stat -f %N %Y" lines of its symlinks,
#           in LC_ALL=C order; a file is its md5; submodule and tool identities keep the shell's own commands.
class SourceIds:
    def __init__(self, src, build, tool_path):
        self.src = src
        self.build = build
        self.tool_path = tool_path
        self.file_md5 = {}
        self.dir_files = {}
        self.dir_links = {}
        self.dir_broken = {}
        self.tool_ids = {}

    def resolve(self, source):
        if source.startswith('build:'):
            return os.path.join(self.build, source[6:]), 'file'
        if source.startswith('submodule:') or source.startswith('tool:'):
            return None, source.split(':', 1)[0]
        return os.path.join(self.src, source), 'file'

    def ensure(self, sources):
        """Hash what these sources name and is not hashed yet."""
        for source in sources:
            path, kind = self.resolve(source)
            if kind != 'file':
                continue
            if not path.endswith('/'):
                self.file_md5.setdefault(path, UNREAD)
            elif path not in self.dir_files:
                files, links, broken = walk_source_dir(path)
                self.dir_broken[path] = broken
                self.dir_files[path] = files or []
                self.dir_links[path] = links or []
                for name in self.dir_files[path]:
                    self.file_md5.setdefault(os.path.join(path, os.fsdecode(name)), UNREAD)
        need = [path for path, digest in self.file_md5.items() if digest is UNREAD]
        if need:
            with concurrent.futures.ThreadPoolExecutor(max_workers=WORKERS) as pool:
                for path, digest in zip(need, pool.map(md5_file, need)):
                    self.file_md5[path] = digest

    def forget(self):
        for table in (self.file_md5, self.dir_files, self.dir_links, self.dir_broken, self.tool_ids):
            table.clear()

    def path_id(self, path):
        if not path.endswith('/'):
            return self.file_md5.get(path)
        if not os.path.isdir(path) or self.dir_broken.get(path, True):
            return None
        lines = []
        for name in self.dir_files[path]:
            digest = self.file_md5[os.path.join(path, os.fsdecode(name))]
            if digest is None:
                return None
            lines.append(digest.encode('ascii') + b' ' + vis_path(name))
        for name, target in self.dir_links[path]:
            lines.append(name + b' ' + target)
        return md5_text(b'\n'.join(lines) + (b'\n' if lines else b''))

    def tool_id(self, name):
        if name in self.tool_ids:
            return self.tool_ids[name]
        script = ('_tp=$(PATH="$1"; command -v "$2") || { printf \'tool-missing\\n\'; exit 0; }\n'
                  '_tv=$("$_tp" --version) || exit 1\n'
                  'printf \'%s\\n%s\\n%s\\n\' "$_tv" "$(stat -L -f \'%z %m\' "$_tp")" "$(freebsd-version -u)" | md5 -q')
        r = run_tool(['/bin/sh', '-c', script, 'sh', self.tool_path, name], capture_output=True)
        ident = r.stdout.strip()
        if r.returncode == 0 and ident == 'tool-missing':
            self.tool_ids[name] = None
            return None
        if r.returncode != 0:
            why = (r.stderr.strip().splitlines() or ['exit %d' % r.returncode])[0]
            raise SystemExit('tool-id failed for %s: %s' % (name, why))
        if not ident:
            raise SystemExit('tool-id failed for %s: empty version identity' % name)
        self.tool_ids[name] = ident
        return ident

    def source_id(self, source, keys):
        if source.startswith('submodule:'):
            return keys.get(source[10:])
        if source.startswith('tool:'):
            return self.tool_id(source[5:])
        path, _ = self.resolve(source)
        if source.startswith('build:') and not self.build:
            return None
        return self.path_id(path)
# END_SOURCE_IDS


# START_RECORD_FILE
# Contract: the record file holds "image md5 source-hash" for the last successful build of each image;
#           the first line for an image wins, and a rewrite goes through a 644 temp file beside it.
def read_record(path, cache):
    if path not in cache:
        table = {}
        try:
            with open(path, errors='surrogateescape') as f:
                for line in f:
                    parts = line.split()
                    if parts and parts[0] not in table:
                        table[parts[0]] = parts
        except OSError:
            pass
        cache[path] = table
    return cache[path]


def recorded(path, cache, image, n):
    parts = read_record(path, cache).get(image)
    return parts[n - 1] if parts and len(parts) >= n else ''


def write_record(path, cache, image, md5, source_hash):
    parent = os.path.dirname(path)
    table = read_record(path, cache)
    kept = []
    try:
        with open(path, errors='surrogateescape') as f:
            for line in f:
                parts = line.split()
                if not parts or parts[0] != image:
                    kept.append(line if line.endswith('\n') else line + '\n')
    except OSError:
        kept = []
    body = ''.join(kept) + '%s %s %s\n' % (image, md5, source_hash)
    fd = None
    tmp = None
    try:
        fd, tmp = tempfile.mkstemp(prefix=os.path.basename(path) + '.', dir=parent)
        with os.fdopen(fd, 'wb') as f:
            fd = None
            f.write(body.encode('utf-8', 'surrogateescape'))
        os.chmod(tmp, 0o644)
        os.replace(tmp, path)
        table.pop(image, None)
        table[image] = [image, md5, source_hash]
        return True
    except OSError:
        if fd is not None:
            os.close(fd)
        if tmp:
            try:
                os.unlink(tmp)
            except OSError:
                pass
        return False
# END_RECORD_FILE


# START_SUBMODULE_KEYS
# Contract: one run of submodule-sync.py identifies every submodule the list names; KEYS holds "name key" lines.
def load_keys(list_path, src, only):
    names = []
    seen = set()
    with open(list_path, errors='surrogateescape') as f:
        for line in f:
            parts = line.rstrip('\n').split('|', 2)
            images = parts[0].strip()
            if not images or images.startswith('#'):
                continue
            if only and only not in images.split() and not images.startswith('resources:'):
                continue
            sources = parts[1].strip() if len(parts) > 1 else ''
            for s in sources.split():
                if s.startswith('submodule:'):
                    name = s[10:]
                    if name not in seen:
                        seen.add(name)
                        names.append(name)
    if not names:
        return {}
    try:
        out = run_gate(['python3', os.path.join(src, 'build-freebsd/submodule-sync.py'), '--key'] + names,
                       env=dict(os.environ, DARLING_SRC_DIR=src))
    except SystemExit as exc:
        # --key prints "-" for a name absent from gitlinks and exits 1: a legitimate answer, not a tool crash
        if "(exit 1): -" in str(exc) or "SUBMODULE-SYNC FAIL not a submodule under src/external:" in str(exc):
            return {}
        raise SystemExit('submodule-sync.py --key failed: %s' % exc)
    keys = {}
    for name, line in zip(names, out.splitlines()):
        if len(line) == 64 and all(c in '0123456789abcdef' for c in line):
            keys[name] = line
    return keys
# END_SUBMODULE_KEYS


def main():
    args = sys.argv[1:]
    mode = args[0] if args else '--check'
    only = args[1] if mode == '--rebuild' and len(args) > 1 else ''
    try:
        sys.stdout.reconfigure(line_buffering=True)
    except Exception:
        pass
    src = os.environ.get('DARLING_SRC_DIR') or os.path.abspath(os.path.join(os.path.dirname(__file__), os.pardir))
    overlay = os.environ.get('OVERLAY', '')
    build = os.environ.get('BUILD', '')
    list_path = os.environ.get('FRAMEWORK_LIST') or os.path.join(src, 'build-freebsd/framework-stage-list.txt')
    md5f = os.environ.get('FRAMEWORK_MD5') or os.path.join(build, 'framework-build-md5.txt')
    log = os.environ.get('FRAMEWORK_LOG') or os.path.join(build, 'framework-rebuild.log')
    md5b = os.environ.get('FRAMEWORK_BUILD_MD5') or md5f
    tool_path = os.environ.get('FRAMEWORK_TOOL_PATH') or '/usr/local/bin:/usr/local/sbin:/usr/bin:/bin:/sbin:/usr/sbin'

    if not os.path.isfile(list_path):
        print('FRAMEWORK-GUARD FAIL no stage list ' + list_path)
        return 1
    if mode != '--inputs' and not (mode == '--record' and len(args) > 1 and args[1].startswith('build:')):
        if not overlay or not build:
            print('FRAMEWORK-GUARD FAIL OVERLAY/BUILD unset')
            return 1
    elif mode == '--record' and not build:
        print('FRAMEWORK-GUARD FAIL BUILD unset')
        return 1

    if mode == '--nm':
        binary = args[1] if len(args) > 1 else ''
        want = args[2] if len(args) > 2 else '10'
        if not os.path.isfile(binary):
            print('STAGECHK FAIL framework=CoreText nm=missing')
            return 1
        try:
            nm_out = run_gate(['nm', '-g', binary])
        except SystemExit as exc:
            print('STAGECHK FAIL framework=CoreText nm=tool-error: %s' % exc)
            return 1
        got = sum(1 for line in nm_out.splitlines() if ' _kCT' in line)
        if str(got) != want:
            print('STAGECHK FAIL framework=CoreText nm_kCT=%d expected=%s' % (got, want))
            return 1
        print('FRAMEWORK-NM ok framework=CoreText kCT=%d' % got)
        return 0

    def image_path(rel):
        if rel.startswith('build:'):
            return '%s/%s' % (build, rel[6:])
        if rel.startswith('src:'):
            return '%s/%s' % (src, rel[4:])
        return '%s/%s' % (overlay, rel)

    def record_file(rel):
        return md5b if rel.startswith(('build:', 'src:')) else md5f

    file_md5 = {}

    def m(path):
        if path not in file_md5:
            file_md5[path] = md5_file(path)
        return file_md5[path] or 'none'

    if mode == '--record':
        rel = args[1]
        path = image_path(rel)
        digest = m(path)
        if digest == 'none':
            print('STAGECHK FAIL framework=%s nothing to record at %s' % (os.path.basename(rel), path))
            return 1
        if not write_record(record_file(rel), {}, rel, digest, args[2] if len(args) > 2 else ''):
            print('STAGECHK FAIL framework=%s record=FAIL' % os.path.basename(rel))
            return 1
        return 0

    # START_ROW_PARSE
    # Contract: split('|', 2) keeps a command with | or || whole and missing fields empty; a row with
    #           one or two fields is kept (like shell IFS='|' read -r images srcs cmd), not dropped.
    rows = []
    with open(list_path, errors='surrogateescape') as f:
        for line in f:
            parts = line.rstrip('\n').split('|', 2)
            images = parts[0].strip()
            if not images or images.startswith('#'):
                continue
            srcs = parts[1].strip() if len(parts) > 1 else ''
            cmd = parts[2].strip() if len(parts) > 2 else ''
            rows.append((images, srcs, cmd))
    # END_ROW_PARSE

    keys = load_keys(list_path, src, only)
    ids = SourceIds(src, build, tool_path)

    def src_hash(srcs):
        ids.ensure(srcs.split())
        acc = ''
        for s in srcs.split():
            ident = ids.source_id(s, keys)
            if not ident:
                return None, s
            acc += '%s:%s ' % (s, ident)
        return md5_text(acc.encode('utf-8', 'surrogateescape')), None

    def source_parts(srcs):
        out = []
        sm = []
        for s in srcs.split():
            if s.startswith('submodule:'):
                sm.append(s[10:])
            else:
                ident = ids.source_id(s, keys)
                if not ident:
                    return None
                out.append('%s %s\n' % (s, ident))
        if sm:
            # a failed --parts is a source error; run_gate names the failure instead of dropping the parts
            argv = ['python3', os.path.join(src, 'build-freebsd/submodule-sync.py'), '--parts'] + sm
            try:
                out.append(run_gate(argv, env=dict(os.environ, DARLING_SRC_DIR=src)))
            except SystemExit as exc:
                raise SystemExit('submodule-sync.py --parts failed: %s' % exc)
        return ''.join(out)

    rec_cache = {}
    parts_dir = os.path.join(build, 'source-parts') if build else ''

    def save_parts(srcs, sh):
        if not parts_dir:
            return
        try:
            os.makedirs(parts_dir, exist_ok=True)
        except OSError:
            return
        pf = os.path.join(parts_dir, sh)
        if os.path.exists(pf) or not os.access(parts_dir, os.W_OK):
            return
        content = source_parts(srcs)
        if content is None:
            return
        fd = None
        tmp = None
        try:
            fd, tmp = tempfile.mkstemp(prefix=sh + '.', dir=parts_dir)
            with os.fdopen(fd, 'wb') as f:
                fd = None
                f.write(content.encode('utf-8', 'surrogateescape'))
            os.chmod(tmp, 0o644)
            os.replace(tmp, pf)
        except OSError:
            if fd is not None:
                os.close(fd)
            if tmp:
                try:
                    os.unlink(tmp)
                except OSError:
                    pass

    def parts_table(path):
        table = {}
        try:
            with open(path, errors='surrogateescape') as f:
                for line in f:
                    parts = line.split()
                    if len(parts) >= 2 and parts[0] not in table:
                        table[parts[0]] = parts[1]
        except OSError:
            return None
        return table

    def label(rel, res):
        return rel.removeprefix('System/Library/Frameworks/') if res else os.path.basename(rel)

    def report_changed(images, srcs, sh, res=''):
        for rel in images.split():
            if image_state(rel, sh) != 'source-changed':
                continue
            was = parts_table(os.path.join(parts_dir, recorded(record_file(rel), rec_cache, rel, 3)))
            if was is None:
                return
            now_text = source_parts(srcs)
            if now_text is None:
                return
            now = {}
            for line in now_text.splitlines():
                parts = line.split()
                if len(parts) >= 2 and parts[0] not in now:
                    now[parts[0]] = parts[1]
            names = [name for name, ident in now.items() if was.get(name) != ident]
            names += sorted(name for name in was if name not in now)
            print('FRAMEWORK-CHK changed framework=%s sources=%s' %
                  (label(rel, res), ','.join(names) or 'order-of-patches'))
            return

    def image_state(rel, sh):
        ib = m(image_path(rel))
        rs = recorded(record_file(rel), rec_cache, rel, 3)
        if ib == 'none':
            return 'missing'
        if not rs:
            return 'no-record'
        if rs != sh:
            return 'source-changed'
        if ib != recorded(record_file(rel), rec_cache, rel, 2):
            return 'md5-drift'
        return ''

    def log_line(text):
        with open(log, 'a') as f:
            f.write('%s %s\n' % (time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()), text))

    def rebuild_row(images, srcs, cmd, sh, res=''):
        save_parts(srcs, sh)
        report_changed(images, srcs, sh, res)
        why = ''
        for rel in images.split():
            w = image_state(rel, sh)
            if w:
                why = (why + ',' if why else '') + '%s:%s' % (label(rel, res), w)
        if not why:
            if res:
                print('FRAMEWORK-REBUILD keep resources=%s files=%d' % (res, len(images.split())))
            else:
                for rel in images.split():
                    print('FRAMEWORK-REBUILD keep fw=%s installed=%s' % (os.path.basename(rel), m(image_path(rel))))
            return True
        if not cmd:
            print('STAGECHK FAIL framework-rebuild=FAIL reason=%s: the row has no command' % why)
            return False
        print('FRAMEWORK-REBUILD stale ' + why)
        sys.stdout.flush()
        # START_FAILURE_LOG_TAIL
        # Contract: a failed command prints only the log bytes written by this run, the command line
        # first, so an older failure's lines never appear under a new verdict.
        log_offset = os.path.getsize(log) if os.path.exists(log) else 0
        log_line('REBUILD reason=%s src_hash=%s command: %s' % (why, sh, cmd))
        with open(log, 'ab') as lf:
            r = run_tool(['/bin/sh', '-c', cmd], cwd=src,
                         env=dict(os.environ, SRC=src, OVERLAY=overlay, BUILD=build),
                         stdout=lf, stderr=subprocess.STDOUT, stdin=subprocess.DEVNULL)
        # START_SOURCE_REFRESH_AFTER_COMMAND
        # Contract: a command may write what a later row reads, also when it fails, and may record an image itself,
        #           so nothing hashed or read before it is kept. The submodule keys stay: no command of a list
        #           changes a submodule commit or its patches.
        ids.forget()
        file_md5.clear()
        rec_cache.clear()
        # END_SOURCE_REFRESH_AFTER_COMMAND
        if r.returncode != 0:
            log_line('REBUILD FAIL reason=' + why)
            with open(log, 'rb') as lf:
                lf.seek(log_offset)
                lines = lf.read().splitlines()[-40:]
            sys.stdout.flush()
            sys.stdout.buffer.write(b'\n'.join(lines) + (b'\n' if lines else b''))
            sys.stdout.buffer.flush()
            print('STAGECHK FAIL framework-rebuild=FAIL reason=%s log=%s' % (why, log))
            return False
        # END_FAILURE_LOG_TAIL
        for rel in images.split():
            nb = m(image_path(rel))
            if nb == 'none':
                lbl = label(rel, res)
                print('STAGECHK FAIL framework=%s the command did not install it' % lbl)
                return False
            if not write_record(record_file(rel), rec_cache, rel, nb, sh):
                print('STAGECHK FAIL framework=%s record=FAIL' % label(rel, res))
                return False
            log_line('REBUILD OK fw=%s md5_after=%s src_hash=%s' % (label(rel, res), nb, sh))
            if not res:
                print('FRAMEWORK-REBUILD rebuilt fw=%s md5_after=%s' % (os.path.basename(rel), nb))
        if res:
            print('FRAMEWORK-REBUILD rebuilt resources=%s files=%d' % (res, len(images.split())))
        return True

    rc = 0
    listed = False
    for images, srcs, cmd in rows:
        if mode not in ('--check', '--key', '--rebuild', '--inputs'):
            print('FRAMEWORK-GUARD FAIL unknown mode ' + mode)
            return 1
        images = images.strip()
        if not images or images.startswith('#'):
            continue
        res = ''
        if images.startswith('resources:'):
            res = images[len('resources:'):]
            try:
                listing = run_gate(['python3', os.path.join(src, 'build-freebsd/framework-resources.py'),
                                    '--src', src, '--list', res])
            except SystemExit as exc:
                print('STAGECHK FAIL framework=%s resources=no-list: framework-resources.py: %s' % (res, exc))
                sys.stderr.flush()
                rc = 1
                continue
            if not listing.strip():
                print('STAGECHK FAIL framework=%s resources=no-list' % res)
                rc = 1
                continue
            images = ' '.join(listing.split())
        img_list = images.split()
        # filter rows the way the shell does, before hashing, so a row that exists but has a bad source
        # does not also print "no row lists".
        if mode == '--inputs':
            target = args[1] if len(args) > 1 else ''
            if target not in img_list:
                continue
            listed = True
        if only:
            if only not in img_list:
                continue
            listed = True
        srcs = srcs.strip()
        cmd = cmd.strip()
        sh, bad_src = src_hash(srcs)
        if sh is None:
            print('STAGECHK FAIL framework=%s no such source: %s' % (os.path.basename(img_list[0]), bad_src))
            rc = 1
            continue
        if mode == '--inputs':
            save_parts(srcs, sh)
            print(sh)
            return 0
        if mode == '--rebuild':
            if not rebuild_row(images, srcs, cmd, sh, res):
                rc = 1
        elif mode == '--check':
            good = 0
            for rel in images.split():
                why = image_state(rel, sh)
                if why:
                    lbl = label(rel, res)
                    print('STAGECHK FAIL framework=%s installed=%s reason=%s' %
                          (lbl, m(image_path(rel)), why))
                    rc = 1
                elif res:
                    good += 1
                else:
                    print('FRAMEWORK-CHK ok framework=%s installed=%s' %
                          (os.path.basename(rel), m(image_path(rel))))
            if res:
                print('FRAMEWORK-CHK resources=%s ok=%d' % (res, good))
            report_changed(images, srcs, sh, res)
        elif mode == '--key':
            good = 0
            allc = 0
            for rel in images.split():
                ri = recorded(record_file(rel), rec_cache, rel, 2)
                if not res:
                    sys.stdout.write('fw=%s:%s==%s ' % (os.path.basename(rel), m(image_path(rel)), ri or 'none'))
                else:
                    allc += 1
                    if m(image_path(rel)) == (ri or 'none'):
                        good += 1
            if res:
                sys.stdout.write('resources=%s:%d/%d ' % (res, good, allc))
    if mode == '--inputs' and not listed:
        print('FRAMEWORK-GUARD FAIL no row lists ' + (args[1] if len(args) > 1 else ''))
        rc = 1
    if only and not listed:
        print('FRAMEWORK-GUARD FAIL no row lists ' + only)
        rc = 1
    return rc


if __name__ == '__main__':
    sys.exit(main())
