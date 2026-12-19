#!/bin/sh
# guest-threads-snapshot.sh PID LOG - stack of every guest thread of a running mldr process.
#   PID  the mldr process (guest Mach-O runs inside it); LOG  the run log (its "[dyld-trace] [i] mh=0x... name" lines
#        map load addresses to images).
# Mechanism: lldb attaches (briefly stops the process), dumps rip/rsp/rbp of each thread and walks the guest
# frame-pointer chain (up to DEPTH, default 40) through process memory, then detaches. Frames print as
# image+offset, plus the nearest export of system dylibs under $DARLING_OVERLAY (llvm-nm) when found.
# SCAN=1 additionally lists words on each stack that point into loaded images (conservative, noisy).
# CORE=<file>[:<mldr path>] reads an (uncompressed) mldr core instead of attaching (PID is then ignored; use 0).
# Output: "THREAD <n> lwp=<id> state=<wchan>" followed by "  #i image+0xoff[=sym]" lines.
# GUEST-TID sections: one "GUEST-TID tid=0x..." per active guest mach tid found in the LOG ULOCK-OP ring,
# with this-run caller frames resolved against the LOG image table.
# Needs root (sudo) to attach. Exit 0 if at least one thread was dumped.
PID="${1:?usage: guest-threads-snapshot.sh PID LOG}"; LOG="${2:?}"
[ -r "$LOG" ] || { echo "unreadable $LOG" >&2; exit 2; }
# START_SNAPSHOT_LIVENESS
# Contract: outside CORE mode the snapshot attaches only to a LIVE pid. A pid kill -0 cannot
# reach (or a zombie) is refused with one line and exit 1: lldb on a dead pid only answers
# "Cannot get process architecture", which reads like a tool failure instead of a dead pid.
if [ -z "${CORE:-}" ] && { ! kill -0 "$PID" 2>/dev/null || [ "$(ps -o stat= -p "$PID" 2>/dev/null | cut -c1)" = Z ]; }; then
	echo "SNAPSHOT pid=$PID not alive (attach skipped)"
	exit 1
fi
# END_SNAPSHOT_LIVENESS
DEPTH=${DEPTH:-40}
T=$(mktemp -t gts) || exit 2
trap 'rm -f "$T" "$T.k"' EXIT
# kernel-side wait channel per thread, before the attach
procstat -t "$PID" 2>/dev/null > "$T.k"
LLDB=$(command -v lldb19 || command -v lldb)
cat > "$T.py" <<'PY'
import lldb, struct, sys
p = lldb.debugger.GetSelectedTarget().GetProcess()
import sys
e = lldb.SBError()
def rd(a):
    r = p.ReadMemory(a, 16, e)
    return struct.unpack('<QQ', r) if e.Success() and r and len(r) == 16 else None
import os
depth = int(os.environ.get('DEPTH', '40'))
for t in p:
    f = t.GetFrameAtIndex(0)
    pc = f.GetPC(); rsp = f.FindRegister('rsp').GetValueAsUnsigned(); fp = f.FindRegister('rbp').GetValueAsUnsigned()
    print('TH %d %d' % (t.GetIndexID(), t.GetThreadID()))
    print('FR %d 0 0x%x' % (t.GetIndexID(), pc))
    # leaf may not have pushed rbp: also report the word at rsp as a candidate return address
    w = p.ReadMemory(rsp, 8, e)
    if e.Success() and w: print('FR %d s 0x%x' % (t.GetIndexID(), struct.unpack('<Q', w)[0]))
    if os.environ.get('SCAN', '0') == '1':
        n = int(os.environ.get('SCAN_BYTES', '12288'))
        b = p.ReadMemory(rsp, n, e)
        if not (e.Success() and b):
            b = b''
        for k in range(0, len(b) - 7, 8):
            print('SC %d %d 0x%x' % (t.GetIndexID(), k, struct.unpack_from('<Q', b, k)[0]))
    for i in range(1, depth):
        if fp == 0 or fp & 7: break
        r = rd(fp)
        if not r or r[1] == 0: break
        print('FR %d %d 0x%x' % (t.GetIndexID(), i, r[1]))
        if r[0] <= fp: break
        fp = r[0]
PY
if [ -n "$CORE" ]; then
	CF=${CORE%%:*}; CB=${CORE#*:}; [ "$CB" = "$CORE" ] && CB=${DARLING_BUILD_DIR:?set DARLING_BUILD_DIR or CORE=file:mldr}/dserver/mldr-real/mldr
	OUT=$(env DEPTH=$DEPTH SCAN=${SCAN:-0} SCAN_BYTES=${SCAN_BYTES:-12288} "$LLDB" --batch --no-lldbinit -c "$CF" -o "script exec(open('$T.py').read())" "$CB" 2>&1 </dev/null)
else
	OUT=$(sudo -n env DEPTH=$DEPTH SCAN=${SCAN:-0} SCAN_BYTES=${SCAN_BYTES:-12288} "$LLDB" --batch --no-lldbinit -o "process attach --pid $PID" -o "script exec(open('$T.py').read())" -o "detach" 2>&1 </dev/null)
fi
printf '%s\n' "$OUT" > "$T.raw"
python3 -I - "$LOG" "$T.raw" "$T.k" <<'PY'
import sys, re, os, subprocess
log, raw, kf = sys.argv[1:4]
imgs = {}
for ln in open(log, 'rb').read().decode('latin-1').split('\n'):
    m = re.match(r'\[dyld-trace\]\s+\[\d+\] mh=(0x[0-9a-f]+) (.+?)( <-NEW)?$', ln)
    if m and m.group(2) not in imgs: imgs[m.group(2)] = int(m.group(1), 16)
table = sorted((v, k) for k, v in imgs.items())
def where(a):
    best = None
    for b, n in table:
        if b <= a < b + 0x20000000: best = (n, a - b)
    return best
ov = os.environ.get('DARLING_OVERLAY', '')
cache = {}
def sym(name, off):
    if name not in cache:
        s = []
        for d in ('usr/lib/system', 'usr/lib'):
            p = os.path.join(ov, d, os.path.basename(name))
            if ov and os.path.isfile(p):
                o = subprocess.run(['llvm-nm', '-n', '--defined-only', p], capture_output=True, text=True).stdout
                for l in o.split('\n'):
                    m = re.match(r'([0-9a-f]+) [A-Za-z] (\S+)', l)
                    if m: s.append((int(m.group(1), 16), m.group(2)))
                break
        cache[name] = s
    b = None
    for a, n in cache[name]:
        if a <= off: b = (a, n)
        else: break
    return '=%s+0x%x' % (b[1], off - b[0]) if b and off - b[0] < 0x4000 else ''
wch = {}
for l in open(kf).read().split('\n')[1:]:
    f = l.split()
    if len(f) >= 7: wch[f[1]] = f[-2] if len(f) > 7 else f[-1]
def fmt(a):
    w = where(a)
    if not w: return '0x%x(mldr/native/unmapped)' % a
    n, o = w
    n = n.replace('Google Chrome for Testing Framework', 'ChromeFW')
    return '%s+0x%x%s' % (n, o, sym(n, o) if n != 'ChromeFW' else '')
ths = {}; order = []
for ln in open(raw, errors='replace'):
    m = re.match(r'TH (\d+) (\d+)', ln)
    if m: ths[m.group(1)] = {'lwp': m.group(2), 'fr': []}; order.append(m.group(1))
    m = re.match(r'FR (\d+) (\w+) (0x[0-9a-f]+)', ln)
    if m and m.group(1) in ths: ths[m.group(1)]['fr'].append((m.group(2), int(m.group(3), 16)))
    m = re.match(r'SC (\d+) (\d+) (0x[0-9a-f]+)', ln)
    if m and m.group(1) in ths and where(int(m.group(3), 16)): ths[m.group(1)].setdefault('sc', []).append((m.group(2), int(m.group(3), 16)))
if not ths:
    print('SNAPSHOT no threads (attach failed?)'); print(open(raw, errors='replace').read()[-600:]); sys.exit(1)
print('SNAPSHOT threads=%d' % len(ths))
for k in order:
    t = ths[k]
    print('THREAD %s lwp=%s state=%s' % (k, t['lwp'], wch.get(t['lwp'], '?')))
    for tag, a in t['fr']:
        print('  #%s %s' % (tag, fmt(a)))
    sc = t.get('sc', [])
    if sc:
        print('  stack-scan (words at rsp+off that point into guest images, first 48):')
        for off, a in sc[:48]:
            print('    +%s %s' % (off, fmt(a)))
# START_GUEST_TID_RING
# Contract: additive, read-only pass over the run LOG ULOCK-OP ring. The ring carries the
# guest mach tid (e.g. 0x307) with op/addr/caller. The dserver Thread._tid/_nstid and the
# host-lwp THREAD sections above are host-scale and are NOT guest tids, so this never
# rewrites an lwp and never reads dserver memory. Emits one GUEST-TID section per active
# guest tid with this-run resolved caller frames. No ring / parse error -> note only; the
# lwp THREAD output above is always left intact.
try:
    _rx = re.compile(r'ULOCK-OP.*?op=(\S+).*?addr=(0x[0-9a-fA-F]+).*?tid=(0x[0-9a-fA-F]+).*?caller=(0x[0-9a-fA-F]+)')
    _tids = {}
    _order_t = []
    for _rl in open(log, 'rb').read().decode('latin-1').split('\n'):
        _mm = _rx.search(_rl)
        if not _mm:
            continue
        _op, _addr_s, _tid_s, _cal_s = _mm.groups()
        _tid = int(_tid_s, 16)
        if _tid not in _tids:
            _tids[_tid] = {'n': 0, 'ops': {}, 'addr': {}, 'cal': {}, 'last': None}
            _order_t.append(_tid)
        _d = _tids[_tid]
        _d['n'] += 1
        _d['ops'][_op] = _d['ops'].get(_op, 0) + 1
        _d['addr'][_addr_s] = _d['addr'].get(_addr_s, 0) + 1
        _cal = int(_cal_s, 16)
        _d['cal'][_cal] = _d['cal'].get(_cal, 0) + 1
        _d['last'] = (_op, _addr_s, _cal)
    if not _tids:
        print('# GUEST-TID no ULOCK-OP ring lines in LOG')
    def _tid_rank(_tid):
        return ({0x307: 0, 0xe03: 1, 0xf03: 2}.get(_tid, 9), -_tids[_tid]['n'])
    _shown = 0
    for _tid in sorted(_order_t, key=_tid_rank):
        if _shown >= 8:
            break
        _d = _tids[_tid]
        print('GUEST-TID tid=0x%x (source=ULOCK-ring LOG; guest mach tid, not host lwp; ops=%d)' % (_tid, _d['n']))
        _ops_s = ' '.join('%s=%d' % (k, v) for k, v in sorted(_d['ops'].items(), key=lambda kv: -kv[1])[:6])
        _top_addr = sorted(_d['addr'].items(), key=lambda kv: -kv[1])[:1]
        print('  ops: %s ; top addr %s' % (_ops_s, _top_addr[0][0] if _top_addr else '-'))
        if _d['last']:
            _lop, _la, _lc = _d['last']
            print('  last: op=%s addr=%s caller=%s' % (_lop, _la, fmt(_lc)))
        print('  ring callers (this run):')
        for _cal, _cnt in sorted(_d['cal'].items(), key=lambda kv: -kv[1])[:6]:
            print('    x%d %s' % (_cnt, fmt(_cal)))
        _shown += 1
except Exception as _re:
    print('# GUEST-TID ring parse skipped: %r' % (_re,))
# END_GUEST_TID_RING
PY
