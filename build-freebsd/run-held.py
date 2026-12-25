#!/usr/bin/env python3
# START_AI_HEADER
# MODULE: build-freebsd/run-held.py
# PURPOSE: the processes of a command end with it: nothing it started stays behind to hold a pipe, a socket or a log.
# INTENT: the holder is the reaper of the command's tree (procctl), so a process whose parent has ended stays under it and
#         is found by pid; nothing is looked up by name or by process group.
# DEPENDENCIES: python3, ps(1); "sudo -n kill" for a process of another user (RUN_HELD_SUDO replaces "sudo -n").
# PUBLIC_API: run-held.py COMMAND [ARG...]  runs it with RUN_HELD_BY=<holder pid> and answers its status (128+n: signal n).
#             TERM, INT or HUP to the holder is passed to the command as TERM; RUN_HELD_GRACE (10) seconds later, or
#             when the command has ended, what is left gets TERM and after as long again KILL.
#             RUN_HELD_LEFT=FILE  gets a line left=PID:NAME for every process ended that way: the caller judges them.
#             run-held.py --kill PID  SIGKILL to PID and everything under it; returns once they have ended.
# END_AI_HEADER
import ctypes
import os
import select
import signal
import subprocess
import sys
import time

GRACE = float(os.environ.get('RUN_HELD_GRACE', '10'))
SUDO = os.environ.get('RUN_HELD_SUDO', '/usr/local/bin/sudo -n').split()
P_PID, PROC_REAP_ACQUIRE = 0, 2  # sys/wait.h, sys/procctl.h


# START_TREE
def under(top):
    """{pid: name} of the live processes under top."""
    ps = subprocess.Popen(['ps', '-ax', '-o', 'pid=', '-o', 'ppid=', '-o', 'state=', '-o', 'comm='],
                          stdout=subprocess.PIPE, text=True, errors='replace')
    listing = ps.communicate()[0]
    if ps.returncode:
        raise OSError('ps ended with %d' % ps.returncode)
    children = {}
    for row in (line.split(None, 3) for line in listing.splitlines()):
        if len(row) >= 3 and int(row[0]) != ps.pid:
            children.setdefault(int(row[1]), []).append((int(row[0]), row[2], row[-1]))
    found, seen, walk = {}, {top}, [top]
    while walk:
        for pid, state, name in children.get(walk.pop(), ()):
            if pid not in seen:
                seen.add(pid)
                walk.append(pid)
                if not state.startswith('Z'):
                    found[pid] = name
    return found


def send(pids, sig):
    foreign = []
    for pid in pids:
        try:
            os.kill(pid, sig)
        except ProcessLookupError:
            pass
        except PermissionError:
            foreign.append(str(pid))
    if foreign:
        subprocess.run(SUDO + ['kill', '-%d' % sig] + foreign, stderr=subprocess.DEVNULL, check=False)


def kill_under(top, also=()):
    """SIGSTOP until nothing new appears, so that none forks out of reach, then SIGKILL; answers what was killed."""
    held = dict.fromkeys(also, '')
    send(held, signal.SIGSTOP)
    for _ in range(50):
        new = {pid: name for pid, name in under(top).items() if pid not in held}
        if not new:
            break
        send(new, signal.SIGSTOP)
        held.update(new)
    send(held, signal.SIGKILL)
    return held


def running(pids):
    """True while one of pids is still on its way out."""
    states = subprocess.run(['ps', '-o', 'state=', '-p', ','.join(map(str, pids))], capture_output=True, text=True,
                            check=False).stdout.split()
    return any(not state.startswith('Z') for state in states)


def comm_of(pid):
    """Current name of a live pid, read when the record is written, not when it was listed."""
    out = subprocess.run(['ps', '-o', 'comm=', '-p', str(pid)], capture_output=True,
                         text=True, check=False).stdout.strip()
    return out.splitlines()[0].strip() if out else None
# END_TREE


def say(text):
    try:
        print('RUN-HELD ' + text, flush=True)
    except OSError:
        pass  # the reader of the pipe is gone; the processes still have to end


def record(left):
    """What is ended here is gone from every later listing of processes; the file named by the caller still tells it."""
    path = os.environ.get('RUN_HELD_LEFT')
    if not path:
        return
    try:
        with open(path, 'a', encoding='utf-8') as notes:
            for pid in sorted(left):
                notes.write('left=%d:%s\n' % (pid, comm_of(pid) or left[pid]))
    except OSError as error:
        say('FAIL the record of what was left: %s' % error)


# START_HOLD
def hold(argv):
    libc = ctypes.CDLL(None, use_errno=True)
    if libc.procctl(P_PID, ctypes.c_int64(os.getpid()), PROC_REAP_ACQUIRE, None):
        sys.exit('RUN-HELD FAIL procctl errno=%d' % ctypes.get_errno())
    stops = []
    woken, wake = os.pipe()
    os.set_blocking(woken, False)
    os.set_blocking(wake, False)
    signal.set_wakeup_fd(wake, warn_on_full_buffer=False)
    signal.signal(signal.SIGCHLD, lambda *_: None)
    for sig in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
        # one which the caller ignores stays ignored, in the command too
        if signal.getsignal(sig) != signal.SIG_IGN:
            signal.signal(sig, lambda number, _: stops.append(number))
    environment = dict(os.environ, RUN_HELD_BY=str(os.getpid()))
    environment.pop('RUN_HELD_LEFT', None)  # the record of this holder, not of one inside the command
    command = subprocess.Popen(argv, close_fds=False, env=environment)
    status = None

    def wait(done, seconds):
        """Collects ended children (orphans are handed to the holder) until done() or the seconds are over."""
        nonlocal status
        end = None if seconds is None else time.monotonic() + seconds
        while True:
            try:
                while True:
                    pid, raw = os.waitpid(-1, os.WNOHANG)
                    if not pid:
                        break
                    if pid == command.pid:
                        status = raw
            except ChildProcessError:
                pass
            if done() or (end is not None and time.monotonic() >= end):
                return
            if select.select([woken], [], [], 0.2)[0]:
                os.read(woken, 512)

    def empty():
        return not under(os.getpid())

    wait(lambda: status is not None or stops, None)
    if status is None:
        send([command.pid], signal.SIGTERM)  # its own teardown comes first
        wait(lambda: status is not None, GRACE)
    wait(empty, 3)  # what is just ending (a last sleep of a watcher) is not left behind
    left = under(os.getpid())
    if left:
        say('ending %d left behind: %s' % (len(left), ' '.join('%d:%s' % item for item in sorted(left.items()))))
        record(left)
        send(left, signal.SIGTERM)
        send(left, signal.SIGCONT)
        wait(empty, GRACE)
        kill_under(os.getpid())
        wait(empty, GRACE)
        left = under(os.getpid())
        if left:
            say('survived SIGKILL: %s' % ' '.join('%d:%s' % item for item in sorted(left.items())))
    command.returncode = 0  # collected above
    if stops:
        return 128 + stops[0]
    code = os.waitstatus_to_exitcode(status)
    return code if code >= 0 else 128 - code
# END_HOLD


def main(args):
    if len(args) == 2 and args[0] == '--kill' and args[1].isdigit():
        killed = kill_under(int(args[1]), [int(args[1])])
        end = time.monotonic() + GRACE  # no one else waits for them: SIGKILL is delivered later than it is sent
        while running(killed) and time.monotonic() < end:
            time.sleep(0.05)
        return 0
    if not args or args[0].startswith('-'):
        sys.stderr.write('usage: run-held.py COMMAND [ARG...] | run-held.py --kill PID\n')
        return 2
    return hold(args)


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
