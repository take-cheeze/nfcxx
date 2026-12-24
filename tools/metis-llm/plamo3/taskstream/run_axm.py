#!/usr/bin/env python3
"""Run a default-type .axm on the Metis: run_axm.py AXM IN.npy OUT.npy [--calls N] [--cores C]. Prints the aicore0 log
and the median wall of the calls."""
import sys, time, re, argparse
import numpy as np
from axelera.runtime import Context
ap = argparse.ArgumentParser()
ap.add_argument("axm"); ap.add_argument("inp"); ap.add_argument("out")
ap.add_argument("--calls", type=int, default=1); ap.add_argument("--cores", type=int, default=1)
ap.add_argument("--shape"); ap.add_argument("--dtype", default="int8")
a = ap.parse_args()
x = np.load(a.inp)
ctx = Context()
conn = ctx.device_connect(None, num_sub_devices=a.cores)
inst = conn.load_model_instance(ctx.load_model(a.axm), num_sub_devices=a.cores, aipu_cores=a.cores)
dev = ctx.list_devices()[0]
o = np.zeros(tuple(int(s) for s in a.shape.split(",")), a.dtype)
ctx.device_set_log_level(dev, "aicore0", "wrn")
ctx.device_clear_log(dev, "aicore0")
inst.run([x], [o])
log1 = ctx.device_peek_log(dev, "aicore0")
walls = []
for _ in range(a.calls - 1):
    t = time.perf_counter(); inst.run([x], [o]); walls.append(time.perf_counter() - t)
log = ctx.device_peek_log(dev, "aicore0")
print("first-call log:\n" + log1.strip()[-2000:])
cyc = sorted(int(v) for v in re.findall(r"\[M\] \S+ (\d+) cycles", log))
if walls: print(f"wall median {sorted(walls)[len(walls)//2]*1e3:.3f} ms over {len(walls)} calls")
if cyc: print(f"kernel cycles median {cyc[len(cyc)//2]} ({cyc[len(cyc)//2]/800:.1f} us @800MHz) n={len(cyc)}")
np.save(a.out, o)
