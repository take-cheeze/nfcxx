"""Where a run's time goes: python trace.py KERNEL.c OUTPUT.npy (build.rb --trace --keep DIR; DIR/k0.c, the program's output)"""
import collections
import re
import sys

import numpy as np

KINDS = "stem stem_out norm dw gelu grn scale_w scale_y out down down_out head head_out".split()


def table(src, name):
    body = src[src.index(name + "] = {") + len(name) + 5:]
    return [list(map(int, re.findall(r"-?\d+", x))) for x in body[:body.index("};")].split("\n")]


def main():
    src = open(sys.argv[1]).read()
    tasks, jobs = table(src, "TASK[NTASK"), table(src, "JOB[NJOB")
    y = np.load(sys.argv[2])
    t = np.frombuffer(y.tobytes(), np.uint32)[1024:][:2 * (len(tasks) + len(jobs))].reshape(-1, 2).astype(np.int64)
    t = (t - t.min()) / 19.2  # us
    tt, tj = t[:len(tasks)], t[len(tasks):]
    end = t.max()
    print("%.0f us; HVX tasks busy %.0f of %.0f thread-us (the matrix thread's included), HMX busy %.0f us" % (end, np.ptp(tt, 1).sum(), 4 * end, np.ptp(tj, 1).sum()))
    busy, count = collections.Counter(), collections.Counter()
    for k, (a, b) in zip(tasks, tt):
        busy[k[1], KINDS[k[0]]] += b - a
        count[k[1], KINDS[k[0]]] += 1
    for s in range(4):
        i = [n for n, k in enumerate(tasks) if k[1] == s]
        a, b = tt[i].min(), tt[i].max()
        h = [np.ptp(x) for x in tj if a <= x[0] < b]
        print("stage %d: %.0f us, HVX %.0f, HMX %.0f | " % (s + 1, b - a, np.ptp(tt[i], 1).sum(), sum(h))
              + ", ".join("%s %.0f (%d)" % (k, v, count[q, k]) for (q, k), v in busy.most_common() if q == s))


main()
