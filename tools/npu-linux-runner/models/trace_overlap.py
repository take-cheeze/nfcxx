"""How well a compiled NPU blob overlaps transfers with compute, from its per-task trace.

Input: the JSON trace prof_parser writes (`prof_parser -b BLOB -p RAW -f json`); see "Task timeline" in README.md for
how to get the raw profiling buffer. Per trace it prints:

  - DPU and DMA busy time, how much of the DMA time runs under DPU work, and the exposed transfers (DMA with no DPU
    task running), largest first, with their layer names;
  - the plain overlap bound max(DPU busy, busiest DMA engine);
  - an ideal-schedule estimate (--ideal): the same DPU task order and durations, weight loads moved as early as a
    budget of prefetched weight bytes allows, every other transfer kept after the DPU task it followed, two DMA
    engines. The "replay" line (no early prefetch) checks the model against the measured span.

Trace times assume a 400 MHz profiling clock and come out 1.25 to 1.6 times the wall-clock latency: compare ratios.

Usage:
  python trace_overlap.py TRACE.json [TRACE.json ...] [--top 12] [--ideal]
"""
import argparse
import json
import re
import sys


def union(iv):
    out = []
    for a, b in sorted(iv):
        if out and a <= out[-1][1]:
            out[-1][1] = max(out[-1][1], b)
        else:
            out.append([a, b])
    return out


def length(u):
    return sum(b - a for a, b in u)


def overlap(u, v):
    i = j = 0
    t = 0.0
    while i < len(u) and j < len(v):
        a, b = max(u[i][0], v[j][0]), min(u[i][1], v[j][1])
        if a < b:
            t += b - a
        if u[i][1] < v[j][1]:
            i += 1
        else:
            j += 1
    return t


def uncovered(a, b, u):
    """Length of [a, b) not covered by the sorted union u."""
    cur, t = a, 0.0
    for x, y in u:
        if y <= cur or x >= b:
            continue
        if x > cur:
            t += x - cur
        cur = max(cur, y)
        if cur >= b:
            return t
    return t + max(0.0, b - cur)


def load(path):
    tr = json.load(open(path))["traceEvents"]
    threads = {(e["pid"], e["tid"]): e["args"]["name"] for e in tr if e.get("name") == "thread_name"}
    ev = [e for e in tr if e.get("ph") == "X" and e.get("cat") in ("DPU", "DMA")]
    for e in ev:
        e["engine"] = threads.get((e["pid"], e["tid"]), str(e["tid"]))
    return sorted(ev, key=lambda e: e["ts"])


def report(path, top):
    ev = load(path)
    t0 = ev[0]["ts"]
    span = max(e["ts"] + e["dur"] for e in ev) - t0
    dpu = union([(e["ts"], e["ts"] + e["dur"]) for e in ev if e["cat"] == "DPU"])
    dma_ev = [e for e in ev if e["cat"] == "DMA"]
    dma = union([(e["ts"], e["ts"] + e["dur"]) for e in dma_ev])
    engines = {}
    for e in dma_ev:
        engines.setdefault(e["engine"], []).append((e["ts"], e["ts"] + e["dur"]))
    per_engine = {k: length(union(v)) for k, v in engines.items()}
    hidden = overlap(dpu, dma)
    print(path)
    print("  span %.0f; DPU busy %.0f (%.0f%%); DMA busy %.0f (%.0f%%), %.0f%% of it under DPU work; exposed DMA %.0f "
          "(%.0f%% of the span); both idle %.0f" % (
              span, length(dpu), 100 * length(dpu) / span, length(dma), 100 * length(dma) / span,
              100 * hidden / max(length(dma), 1e-9), length(dma) - hidden, 100 * (length(dma) - hidden) / span,
              span - length(union([(a, b) for a, b in dpu] + [(a, b) for a, b in dma]))))
    print("  per DMA engine: " + ", ".join("%s %.0f" % kv for kv in sorted(per_engine.items())))
    bound = max(length(dpu), max(per_engine.values()))
    print("  overlap bound max(DPU, busiest engine) = %.0f, %.1f%% below the span" % (bound, 100 * (1 - bound / span)))
    exposed = {}
    for e in dma_ev:
        t = uncovered(e["ts"], e["ts"] + e["dur"], dpu)
        if t > 0:
            key = e["name"].split("?")[0] + " | " + (e["name"].split("?")[1][:70] if "?" in e["name"] else "")
            exposed.setdefault(key, [0.0, e["ts"] - t0])[0] += t
    if top:
        print("  largest exposed transfers (time exposed @ start):")
        for k, (t, at) in sorted(exposed.items(), key=lambda kv: -kv[1][0])[:top]:
            print("    %6.0f @%6.0f  %s" % (t, at, k))
    return ev, span


def is_weight_load(e):
    n = e["name"]
    return e["args"].get("Source memory:") == "DDR" and ("fused_constant" in n or "weights" in n)


def size_of(e):
    m = re.search(r"\[(\d+)x", e["args"].get("Output tensor shape", ""))
    return int(m.group(1)) if m else 0


def ideal(ev, span):
    dpu = [e for e in ev if e["cat"] == "DPU"]
    starts = [d["ts"] for d in dpu]
    ends = [d["ts"] + d["dur"] for d in dpu]
    tasks = []
    for e in (x for x in ev if x["cat"] == "DMA"):
        end = e["ts"] + e["dur"]
        cons = next((i for i, s in enumerate(starts) if s >= end - 1e-6), len(dpu))
        prod = max((i for i, t in enumerate(ends) if t <= e["ts"] + 1e-6), default=-1)
        tasks.append(dict(dur=e["dur"], size=size_of(e), weight=is_weight_load(e), cons=cons, prod=prod))
    durs = [d["dur"] for d in dpu]

    def simulate(budget, prefetch=True):
        eng = [0.0, 0.0]
        dpu_end = [None] * len(durs)
        resident = []  # [release time or None, bytes, consumer]
        t_dpu = 0.0
        by_cons = {}
        for t in tasks:
            by_cons.setdefault(t["cons"], []).append(t)
        for k in range(len(durs) + 1):
            ready = 0.0
            for t in by_cons.get(k, []):
                early = prefetch and t["weight"]
                after = dpu_end[t["prod"]] if t["prod"] >= 0 else None
                start = 0.0 if early or after is None else after
                e_i = 0 if eng[0] <= eng[1] else 1
                start = max(start, eng[e_i])
                if early and budget is not None:
                    while True:
                        live = [r for r in resident if r[0] is None or r[0] > start]
                        if sum(r[1] for r in live) + t["size"] <= budget:
                            break
                        known = [r[0] for r in live if r[0] is not None]
                        if not known:
                            break
                        start = max(start, min(known))
                eng[e_i] = start + t["dur"]
                ready = max(ready, eng[e_i])
                if early:
                    resident.append([None, t["size"], k])
            if k == len(durs):
                break
            t_dpu = max(t_dpu, ready) + durs[k]
            dpu_end[k] = t_dpu
            for r in resident:
                if r[2] == k:
                    r[0] = t_dpu
        return max([t_dpu] + eng)

    w = [t for t in tasks if t["weight"]]
    print("  ideal schedule (%d weight loads, %.1f MB): replay without early prefetch %.0f against the measured %.0f" % (
        len(w), sum(t["size"] for t in w) / 1e6, simulate(None, prefetch=False), span))
    for mb in (1, 2, 4, 8, None):
        m = simulate(None if mb is None else mb * 1e6)
        print("    prefetch budget %-9s %.0f (%+.1f%% against the span)" % (
            "unlimited" if mb is None else "%g MB" % mb, m, 100 * (m / span - 1)))


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("traces", nargs="+")
    ap.add_argument("--top", type=int, default=12, help="exposed transfers to list")
    ap.add_argument("--ideal", action="store_true", help="also estimate the ideal schedule")
    args = ap.parse_args()
    for path in args.traces:
        ev, span = report(path, args.top)
        if args.ideal:
            ideal(ev, span)
    return 0


if __name__ == "__main__":
    sys.exit(main())
