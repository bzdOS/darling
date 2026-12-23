#!/usr/bin/env python3
# cpu-speed.py [workers] [seconds] - how much slower than undisturbed the processors of this machine run right now.
# Contract:
#   out: one line "CPU-SPEED workers=N slow=X worst=Y longest-stall-ms=Z"; X = median over the workers of
#        (time spent / chunks * fastest chunk), 1.0 = undisturbed; exit 0
#   why: inside a virtual machine the load average does not show that the host has given the processors to somebody
#        else, and a run on such a machine starts several times slower than the same run on a quiet one
# The reference is the fastest chunk of the same sample, so there is nothing to calibrate or to store.
import multiprocessing
import os
import statistics
import sys
import time


def work(seconds, out):
    def chunk():
        begin = time.monotonic_ns()
        total = 0
        for i in range(20000):
            total += i
        return time.monotonic_ns() - begin

    end = time.monotonic() + seconds
    took = []
    while time.monotonic() < end:
        took.append(chunk())
    out.put((sum(took) / (len(took) * min(took)), max(took) / 1e6))


def main():
    workers = int(sys.argv[1]) if len(sys.argv) > 1 else max(1, (os.cpu_count() or 1) // 2)
    seconds = float(sys.argv[2]) if len(sys.argv) > 2 else 2.0
    out = multiprocessing.SimpleQueue()
    running = [multiprocessing.Process(target=work, args=(seconds, out)) for _ in range(workers)]
    for process in running:
        process.start()
    got = [out.get() for _ in running]
    for process in running:
        process.join()
    slow = [ratio for ratio, _ in got]
    print("CPU-SPEED workers=%d slow=%.2f worst=%.2f longest-stall-ms=%.0f"
          % (workers, statistics.median(slow), max(slow), max(stall for _, stall in got)))


if __name__ == "__main__":
    main()
