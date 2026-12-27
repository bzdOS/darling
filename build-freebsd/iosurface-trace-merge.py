#!/usr/bin/env python3
"""iosurface-trace-merge.py DIR - merge per-process IOSurface mmap rings by time.

Each ring is <DIR>/ios-trace-<pid>.ring: a 32-byte header followed by 4096
64-byte records. Records carry monotonic nanoseconds, pid, tid, surface id,
seed, op (1 lock, 2 unlock), rw (0 read-only, 1 read-write), and for rw unlocks
8 middle bytes of planes Y and UV. Every read reports the last rw unlock that
completed before the read started, and flags a write active or finishing during
the read interval."""
import glob
import os
import struct
import sys

MAGIC = 0x494F535452414345
VERSION = 1
HEADER = struct.Struct('<QIIIIQ')
RECORD = struct.Struct('<QQIIIIII8s8sII')


def load(path):
    data = open(path, 'rb').read()
    if len(data) < HEADER.size:
        raise ValueError('%s: short header %d' % (path, len(data)))
    magic, version, rsize, cap, _reserved, _seq = HEADER.unpack_from(data, 0)
    if magic != MAGIC or version != VERSION or rsize != RECORD.size or cap != 4096:
        raise ValueError('%s: bad header magic=%x version=%u rsize=%u cap=%u' %
                         (path, magic, version, rsize, cap))
    want = HEADER.size + cap * RECORD.size
    if len(data) < want:
        raise ValueError('%s: short ring %d < %d' % (path, len(data), want))
    out = {}
    for i in range(cap):
        r = RECORD.unpack_from(data, HEADER.size + i * RECORD.size)
        if r[0] == 0:
            continue
        key = (r[2], r[0])
        out[key] = dict(seq=r[0], time_ns=r[1], pid=r[2], tid=r[3],
                        surface_id=r[4], seed=r[5], op=r[6], rw=r[7],
                        y=r[8].hex(), uv=r[9].hex())
    return out


def main(argv):
    if len(argv) != 2:
        print('usage: iosurface-trace-merge.py DIR', file=sys.stderr)
        return 2
    paths = sorted(glob.glob(os.path.join(argv[1], 'ios-trace-*.ring')))
    if not paths:
        print('TRACE-MERGE FAIL no rings in %s' % argv[1])
        return 1
    records = {}
    for path in paths:
        try:
            records.update(load(path))
        except (OSError, ValueError) as e:
            print('TRACE-MERGE FAIL %s: %s' % (os.path.basename(path), e))
            return 1
    events = sorted(records.values(), key=lambda r: (r['time_ns'], r['pid'], r['seq']))
    writes = {}
    read_locks = {}
    overlaps = 0
    reads = 0
    for r in events:
        sid = r['surface_id']
        writes.setdefault(sid, [])
        read_locks.setdefault(sid, [])
        if r['op'] == 1 and r['rw'] == 0:
            read_locks[sid].append(dict(lock=r, unlock=None))
        elif r['op'] == 2 and r['rw'] == 1:
            writes[sid].append(r)
            print('WRITE surface=%u writer=%u:%u unlock_ns=%u seed=%u y=%s uv=%s' %
                  (sid, r['pid'], r['tid'], r['time_ns'], r['seed'], r['y'], r['uv']))
        elif r['op'] == 2 and r['rw'] == 0:
            pending = next((p for p in reversed(read_locks[sid]) if p.get('unlock') is None), None)
            if pending is None:
                print('READ surface=%u reader=%u:%u orphan-unlock ns=%u' %
                      (sid, r['pid'], r['tid'], r['time_ns']))
                continue
            pending['unlock'] = r
            start, end = pending['lock']['time_ns'], r['time_ns']
            before = [w for w in writes[sid] if w['time_ns'] <= start]
            during = [w for w in writes[sid] if start < w['time_ns'] <= end]
            lock_times = [e['time_ns'] for e in events
                          if e['surface_id'] == sid and e['op'] == 1 and e['rw'] == 1]
            active = sum(1 for t in lock_times if t <= start) - len(before)
            overlap = bool(during) or active > 0
            if overlap:
                overlaps += 1
            reads += 1
            last = before[-1] if before else None
            print('READ surface=%u reader=%u:%u lock_ns=%u unlock_ns=%u '
                  'last-writer=%s seed=%s age_ns=%s y=%s uv=%s overlap=%s' %
                  (sid, r['pid'], r['tid'], start, end,
                   ('%u:%u' % (last['pid'], last['tid'])) if last else 'none',
                   last['seed'] if last else '-',
                   (start - last['time_ns']) if last else '-',
                   last['y'] if last else '--', last['uv'] if last else '--',
                   'yes' if overlap else 'no'))
            for w in during:
                print('DURING-READ surface=%u writer=%u:%u unlock_ns=%u seed=%u y=%s uv=%s' %
                      (sid, w['pid'], w['tid'], w['time_ns'], w['seed'], w['y'], w['uv']))
    print('TRACE-MERGE files=%d records=%d reads=%d writes=%d overlaps=%d' %
          (len(paths), len(events), reads, sum(len(w) for w in writes.values()), overlaps))
    print('TRACE-MERGE-OK')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
