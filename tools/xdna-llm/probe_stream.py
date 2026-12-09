#!/usr/bin/env python3
"""DDR -> core weight-streaming bandwidth probe for XDNA2 (decode GEMV is bound by this).

Each used column reads its share of a weight buffer through `streams` shim channels; each stream
goes shim -> memtile -> split to the column's cores (chunk bytes each).  Cores checksum (or just
release) every chunk.  Output: 32 int32 per core.
"""
import argparse, sys, time
from pathlib import Path
import numpy as np
import aie.iron as iron
from aie.iron import CompileTime, ExternalFunction, In, ObjectFifo, Out, Program, Runtime, Worker
from aie.iron.controlflow import range_
from aie.iron.dataflow import ObjectFifoLink
from aie.iron.device import NPU2, Tile
from aie.iron.runtime import TaskGroup

HERE = Path(__file__).parent

@iron.jit
def build(w: In, y: Out, *, cols: CompileTime[int], cores: CompileTime[int], chunk: CompileTime[int],
          nchunks: CompileTime[int], compute: CompileTime[int], depth: CompileTime[int], l2: CompileTime[int]):
    dev = iron.get_current_device()
    total_cores = cols * cores
    chunk_ty = np.ndarray[(chunk,), np.dtype[np.int8]]
    col_ty = np.ndarray[(chunk * cores,), np.dtype[np.int8]]
    acc_ty = np.ndarray[(32,), np.dtype[np.int32]]
    colacc_ty = np.ndarray[(32 * cores,), np.dtype[np.int32]]
    ksum = ExternalFunction("probe_sum", source_file=str(HERE / "kernels/probe.cc"),
                            arg_types=[chunk_ty, acc_ty, np.int32])
    kzero = ExternalFunction("probe_zero", source_file=str(HERE / "kernels/probe_zero.cc"), arg_types=[acc_ty])

    def core_fn(w, o, ksum, kzero):
        acc = o.acquire(1)
        kzero(acc)
        for _ in range_(nchunks):
            c = w.acquire(1)
            if compute:
                ksum(c, acc, chunk)
            w.release(1)
        o.release(1)

    workers, ins, outs = [], [], []
    for col in range(cols):
        if l2:
            src = ObjectFifo(col_ty, depth=depth, name=f"w{col}")
            core_w = [ObjectFifo(chunk_ty, depth=depth, name=f"w{col}_{i}") for i in range(cores)]
            ObjectFifoLink(src.cons(), [f.prod() for f in core_w], dst_offsets=[i * chunk for i in range(cores)])
        else:
            src = None
            core_w = [ObjectFifo(chunk_ty, depth=depth, name=f"w{col}_{i}") for i in range(cores)]
        core_o = [ObjectFifo(acc_ty, depth=1, name=f"o{col}_{i}") for i in range(cores)]
        col_o = ObjectFifo(colacc_ty, depth=1, name=f"o{col}")
        ObjectFifoLink([f.cons() for f in core_o], col_o.prod(), src_offsets=[i * 32 for i in range(cores)])
        for i in range(cores):
            workers.append(Worker(core_fn, fn_args=[core_w[i].cons(), core_o[i].prod(), ksum, kzero],
                                  tile=Tile(col, 2 + i)))
        ins.append([src] if l2 else core_w)
        outs.append(col_o)
    per_col = nchunks * chunk * cores
    w_ty = np.ndarray[(cols * per_col,), np.dtype[np.int8]]
    y_ty = np.ndarray[(total_cores * 32,), np.dtype[np.int32]]
    flat_in = [f for col in ins for f in col]

    def seq(w, y, *h):
        prods, cons = h[:len(flat_in)], h[len(flat_in):]
        g = TaskGroup()
        k = 0
        for col in range(cols):
            if l2:
                prods[k].fill(w, group=g, offset=col * per_col, sizes=[1, 1, nchunks, cores * chunk],
                              strides=[0, 0, cores * chunk, 1], transfer_len=per_col)
                k += 1
            else:
                for i in range(cores):
                    prods[k].fill(w, group=g, offset=col * per_col + i * chunk, sizes=[1, 1, nchunks, chunk],
                                  strides=[0, 0, cores * chunk, 1], transfer_len=nchunks * chunk)
                    k += 1
        for col in range(cols):
            cons[col].drain(y, wait=True, group=g, offset=col * cores * 32, sizes=[1, 1, 1, cores * 32],
                            strides=[0, 0, 0, 1], transfer_len=cores * 32)
        g.finish()

    rt = Runtime(seq, [w_ty, y_ty, *[f.prod() for f in flat_in], *[f.cons() for f in outs]])
    return Program(dev, rt, workers=workers).resolve_program()

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--cols", type=int, default=8)
    ap.add_argument("--cores", type=int, default=4)
    ap.add_argument("--chunk", type=int, default=4096)
    ap.add_argument("--nchunks", type=int, default=512)
    ap.add_argument("--depth", type=int, default=2)
    ap.add_argument("--l2", type=int, default=1)
    ap.add_argument("--nocompute", action="store_true")
    ap.add_argument("--out", required=True)
    ap.add_argument("--compile-only", action="store_true")
    ap.add_argument("--reps", type=int, default=20)
    a = ap.parse_args()
    out = Path(a.out); out.mkdir(parents=True, exist_ok=True)
    iron.set_current_device(NPU2())
    d = build.specialize(cols=a.cols, cores=a.cores, chunk=a.chunk, nchunks=a.nchunks,
                         compute=0 if a.nocompute else 1, depth=a.depth, l2=a.l2)
    t = time.time()
    d.compile(xclbin_path=out / "final.xclbin", inst_path=out / "insts.bin")
    print(f"compiled in {time.time()-t:.1f}s")
    if a.compile_only:
        return
    from xdna_rt import Runner
    k = Runner(out / "final.xclbin")
    k.add_insts("p", out / "insts.bin")
    total = a.cols * a.cores * a.chunk * a.nchunks
    w = k.buf(0, total, np.int8)
    y = k.buf(1, a.cols * a.cores * 32 * 4, np.int32)
    rng = np.random.default_rng(0)
    w.a[:] = rng.integers(-8, 8, total, dtype=np.int8)
    w.to_dev()
    ts = []
    for _ in range(a.reps):
        t = time.perf_counter(); k.run("p", w, y); ts.append(time.perf_counter() - t)
    y.from_dev()
    got = y.a.reshape(a.cols, a.cores, 32).astype(np.int64)
    ref = w.a.reshape(a.cols, a.nchunks, a.cores, a.chunk // 64, 2, 32).astype(np.int64).sum(axis=(1, 3, 4))
    ok = "skip" if a.nocompute else bool((got == ref).all())
    best = min(ts)
    print(f"{total/2**20:.0f} MiB  best {best*1e3:.2f} ms  {total/best/1e9:.1f} GB/s  median {np.median(ts)*1e3:.2f} ms  check={ok}")

if __name__ == "__main__":
    main()
