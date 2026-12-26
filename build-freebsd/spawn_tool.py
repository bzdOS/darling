#!/usr/bin/env python3
"""spawn_tool.py -- one posix_spawn launcher for the build-freebsd scripts.

subprocess.run starts every child with fork(), which copies the page tables of
the caller. A script that first holds a census of the overlay and the images
and then starts hundreds of tools pays most of a second per call on a loaded
FreeBSD host; posix_spawn does not copy those tables. run_tool answers the
subset of subprocess.run the build scripts use, with the same return code,
death by signal, streams and text decoding.
"""
import io
import os
import signal
import subprocess
import tempfile
import time


# START_SPAWN_TOOL
# Contract: run_tool(argv, env=, cwd=, stdin=, stdout=, stderr=, capture_output=, errors=, timeout=) starts argv
# with posix_spawnp and waits for it, returning a CompletedProcess like subprocess.run. env replaces
# the child environment; cwd runs the child in that directory (a small shell cd then exec, because this
# posix_spawn has no chdir file action). stdin: None inherits the parent's stdin, DEVNULL connects
# /dev/null opened read-write (the same fd then serves a read-only stdin and a writable stdout/stderr),
# or an open file object/fd. stdout/stderr are captured to a pipe and returned as text by default;
# capture_output=True is the same. Pass DEVNULL to discard a stream, STDOUT on stderr to merge it into
# stdout's target, or an open file object/fd to write there (the rebuild log). Captured text uses
# universal newlines (CRLF and a lone CR become LF) and errors="replace", like subprocess.run(text=True).
# SIGPIPE stays default in the child so a pipeline such as "yes | head" behaves as under subprocess.
# timeout raises subprocess.TimeoutExpired after killing the child when it does not exit in time.
def run_tool(argv, *, env=None, cwd=None, stdin=None, stdout=None, stderr=None,
             capture_output=False, errors="replace", timeout=None):
    if capture_output:
        stdout = stderr = subprocess.PIPE
    if stdout is None:
        stdout = subprocess.PIPE
    if stderr is None:
        stderr = subprocess.PIPE
    child_env = env if env is not None else os.environ

    spawn_argv = list(argv)
    if cwd is not None:
        spawn_argv = ["/bin/sh", "-c", 'cd "$1" || exit 127; shift; exec "$@"',
                      "sh", cwd, *spawn_argv]

    actions = []
    out_file = err_file = devnull = None
    try:
        if stdin == subprocess.DEVNULL:
            devnull = open(os.devnull, "r+b")
            actions.append((os.POSIX_SPAWN_DUP2, devnull.fileno(), 0))
        elif stdin is not None and stdin != subprocess.PIPE:
            fd = stdin.fileno() if hasattr(stdin, "fileno") else stdin
            actions.append((os.POSIX_SPAWN_DUP2, fd, 0))

        out_fd = None
        if stdout == subprocess.PIPE:
            out_file = tempfile.TemporaryFile()
            out_fd = out_file.fileno()
            actions.append((os.POSIX_SPAWN_DUP2, out_fd, 1))
        elif stdout == subprocess.DEVNULL:
            if devnull is None:
                devnull = open(os.devnull, "r+b")
            out_fd = devnull.fileno()
            actions.append((os.POSIX_SPAWN_DUP2, out_fd, 1))
        elif stdout is not None and stdout != subprocess.STDOUT:
            out_fd = stdout.fileno() if hasattr(stdout, "fileno") else stdout
            actions.append((os.POSIX_SPAWN_DUP2, out_fd, 1))

        if stderr == subprocess.STDOUT:
            if out_fd is not None:
                actions.append((os.POSIX_SPAWN_DUP2, out_fd, 2))
        elif stderr == subprocess.PIPE:
            err_file = tempfile.TemporaryFile()
            actions.append((os.POSIX_SPAWN_DUP2, err_file.fileno(), 2))
        elif stderr == subprocess.DEVNULL:
            if devnull is None:
                devnull = open(os.devnull, "r+b")
            actions.append((os.POSIX_SPAWN_DUP2, devnull.fileno(), 2))
        elif stderr is not None:
            fd = stderr.fileno() if hasattr(stderr, "fileno") else stderr
            actions.append((os.POSIX_SPAWN_DUP2, fd, 2))

        pid = os.posix_spawnp(spawn_argv[0], spawn_argv, child_env,
                              setsigdef=(signal.SIGPIPE,), file_actions=tuple(actions))
        if timeout is None:
            code = os.waitstatus_to_exitcode(os.waitpid(pid, 0)[1])
        else:
            deadline = time.monotonic() + timeout
            while True:
                done, status = os.waitpid(pid, os.WNOHANG)
                if done:
                    code = os.waitstatus_to_exitcode(status)
                    break
                if time.monotonic() >= deadline:
                    os.kill(pid, signal.SIGKILL)
                    os.waitpid(pid, 0)
                    raise subprocess.TimeoutExpired(argv, timeout)
                time.sleep(0.01)

        out_text = err_text = None
        if out_file is not None:
            out_file.seek(0)
            out_text = io.TextIOWrapper(io.BytesIO(out_file.read()),
                                        encoding="utf-8", errors=errors).read()
        if err_file is not None:
            err_file.seek(0)
            err_text = io.TextIOWrapper(io.BytesIO(err_file.read()),
                                        encoding="utf-8", errors=errors).read()
        return subprocess.CompletedProcess(argv, code, out_text, err_text)
    finally:
        for f in (out_file, err_file, devnull):
            if f is not None:
                f.close()
# END_SPAWN_TOOL
