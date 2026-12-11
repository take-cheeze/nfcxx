#!/usr/bin/env python3
"""tests/ast/jitcount_check.py COUNTS VG: the per-instruction counts of the nfcast JIT's counters (NFCAST_JIT_COUNT with
NFCAST_JIT_COUNT_INSTR=1: "0xADDR LINE N" per instruction of each loop) set against callgrind's run of the same process
(--dump-instr=yes --compress-pos=no --compress-strings=no): every instruction counted must have run as often in callgrind.
Prints a line per loop, exits 1 on a difference."""
import sys


def per_address(path):
    """address -> self Ir, and the counts file's loops (fn -> [addresses])"""
    cost, loops, fn, events_ok = {}, {}, None, True
    after_calls = False
    with open(path) as f:
        for raw in f:
            line = raw.rstrip("\n")
            if not line or line.startswith("#"):
                continue
            if line.startswith("fn="):
                fn = line[3:]
                loops.setdefault(fn, [])
                continue
            if line.startswith("calls="):
                after_calls = True
                continue
            if "=" in line.split(" ")[0] or ":" in line.split(" ")[0]:
                continue
            parts = line.split()
            if not parts[0].startswith("0x"):
                continue
            if after_calls:  # the inclusive cost of a call, not self cost
                after_calls = False
                continue
            addr, ir = int(parts[0], 16), int(parts[2]) if len(parts) > 2 else 0
            cost[addr] = cost.get(addr, 0) + ir
            loops[fn].append(addr)
    return cost, loops


ours, loops = per_address(sys.argv[1])
vg, _ = per_address(sys.argv[2])
bad = 0
for fn, addrs in loops.items():
    if not addrs:
        continue
    diff = [a for a in addrs if vg.get(a, 0) != ours[a]]
    total = sum(ours[a] for a in addrs)
    print(f"{'ok  ' if not diff else 'DIFF'} {fn}: {len(addrs)} instructions, {total} Ir" +
          ("" if not diff else f", {len(diff)} differ, e.g. {diff[0]:#x}: counters {ours[diff[0]]}, callgrind {vg.get(diff[0], 0)}"))
    bad |= bool(diff)
sys.exit(1 if bad else 0)
