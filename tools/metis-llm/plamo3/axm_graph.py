#!/usr/bin/env python3
"""Merge single-graph alto programs into one multi-graph ("graph"-type) .axm, so one model instance holds them all.

Switching between model instances costs ~3 ms a call on the Metis (measured: two instances of one program
alternated, 4.5 ms a call against ~1.1 ms for one). The SDK's LLM models avoid that: one instance, its kernels
functions of one model.elf, run as named graphs (`instance._run_graph(graph=...)`). This builds that format from
programs compiled by `alto` (default-type .axm: kernels ai_core_kernel_<core>, pools ddr_input / ddr_output /
ddr_constant):

- model.c: every program's kernel sources, the kernel prefix renamed to <graph>_k<core>; compiled by axkernelcc;
- memory pools: one DDR constant pool per program (its blob), one input and one output pool shared by all graphs
  (a graph's buffers at offset 0: graphs run one at a time);
- graphs: <graph>: its input and output, and call_graphs with one list per core holding that core's kernel.

    python axm_graph.py OUT.axm NAME=PROGRAM.axm [NAME=PROGRAM.axm ...]
"""

import json
import re
import subprocess
import sys
import tempfile
import zipfile
from pathlib import Path


def merge(out, programs):
    """programs: {graph name: default-type .axm path}. Writes the graph-type .axm `out`."""
    sources, pools, graphs, blobs = [], [], {}, {}
    in_size = out_size = 0
    in_bufs, out_bufs = [], []
    for g, path in programs.items():
        z = zipfile.ZipFile(path)
        m = json.loads(z.read("model.json"))
        assert m.get("type") == "default", (path, m.get("type"))
        mp = {p["name"]: p for p in m["memory_pools"]}
        const = mp["ddr_constant"]
        cname = f"{g}_const"
        pools.append({"name": cname, "size": const["size"], "alignment": 64, "memory": "ddr", "depth": 1,
                      "blob_file": f"bin/{cname}.bin"})
        blobs[f"bin/{cname}.bin"] = z.read(const["blob_file"])
        (inp,), (outp,) = m["inputs"], m["outputs"]
        in_size, out_size = max(in_size, inp["size"]), max(out_size, outp["size"])
        in_bufs.append({"name": "input_0", "size": inp["size"], "offset": 0, "graph": g})
        out_bufs.append({"name": "output_0", "size": outp["size"], "offset": 0, "graph": g})
        args = {"ddr_constant": (cname, const["size"]), "ddr_input": ("input_pool", inp["size"]),
                "ddr_output": ("output_pool", outp["size"])}
        calls = []
        for k in m["kernels"]:
            name = f"{g}_k{k['name'].rsplit('_', 1)[1]}"
            src = z.read(k["source_file"]).decode()
            src = src.replace(k["name"], name).replace(k["name"].upper(), name.upper())
            sources.append(src)
            calls.append([{"kernel": name, "arguments": [
                {"name": a, "pool": args[a][0], "offset": 0, "size": args[a][1]} for a in k["arguments"]]}])
        graphs[g] = {
            "inputs": [{"name": "input_0", "pool": "input_pool", "offset": 0, "size": inp["size"],
                        "shape": inp["shape"], "dtype": inp["dtype"]}],
            "outputs": [{"name": "output_0", "pool": "output_pool", "offset": 0, "size": outp["size"],
                         "shape": outp["shape"], "dtype": outp["dtype"]}],
            "call_graphs": calls,
        }
        generation = m["generation"]
    pools += [{"name": "input_pool", "size": in_size, "alignment": 64, "memory": "ddr", "depth": 1,
               "buffers": in_bufs},
              {"name": "output_pool", "size": out_size, "alignment": 64, "memory": "ddr", "depth": 1,
               "buffers": out_bufs}]
    model = {"type": "graph", "version": "5.0", "generation": generation, "name": "gemms", "graphs": graphs,
             "memory_pools": pools, "source_file": "model.c"}
    with tempfile.TemporaryDirectory() as tmp:
        c = Path(tmp) / "model.c"
        # one copy of the shared preamble (includes), then every kernel without it
        head = sources[0][:sources[0].index("// Kernel interfaces")]
        c.write_text(head + "".join(s[s.index("// Kernel interfaces"):] for s in sources))
        elf = Path(tmp) / "model.elf"
        subprocess.run(["axkernelcc", "-o", str(elf), "-t", "omega-aicore", str(c)], check=True)
        with zipfile.ZipFile(out, "w", zipfile.ZIP_STORED) as o:
            o.writestr("model.json", json.dumps(model, indent=1))
            o.writestr("model.c", c.read_text())
            o.writestr("model.elf", elf.read_bytes())
            for name, data in blobs.items():
                o.writestr(name, data)
    return out


def merge_sharded(out, kernels, graphs, cores, post=None):
    """One kernel per matrix shape, shared by every graph and core (a core's code memory holds the one model.elf,
    which fits a few kernels only).

    kernels: {shape: 1-core default-type .axm}, compiled for one core's share of the columns. Its constant pool is
    the weights (a placeholder, replaced per graph) followed by the kernel's other constants, which are kept. graphs: {graph: (shape, [weight blob of core 0, ..., core cores-1])}. A graph calls its shape's
    kernel once per core (call_graphs: one list a core), core c with its blob as the constant pool and its output at
    offset c * (the kernel's output size): the graph's output is [core][kernel output].

    post: {shape: (shift, barrier)}: kernels that run after a graph's kernel on every core (graphs[g] = (shape,
    blobs, post shape[, post blobs])). The first kernel's outputs then go to a scratch pool; core c's post kernel
    reads it from byte c * shift on, with its post blob (if any) as its constant pool. barrier: it starts with a
    barrier over the cores (`post_kernels.add_barrier`), to read other cores' outputs. The graph's output is
    [core][post kernel output]."""
    import post_kernels

    post = post or {}
    info, sources = {}, []
    for shape, path in kernels.items():
        z = zipfile.ZipFile(path)
        m = json.loads(z.read("model.json"))
        (k,) = m["kernels"]
        mp = {p["name"]: p for p in m["memory_pools"]}
        (outp,) = m["outputs"]
        # several inputs (one DDR input pool, at offsets): the graph takes them as one flat byte buffer
        ins = m["inputs"]
        inp = ins[0] if len(ins) == 1 else {"size": mp["ddr_input"]["size"], "shape": [mp["ddr_input"]["size"]],
                                             "dtype": "int8"}
        const = z.read(mp["ddr_constant"]["blob_file"]) if "ddr_constant" in mp else b""
        info[shape] = (k["arguments"], const, inp, outp)
        src = z.read(k["source_file"]).decode().replace(k["name"], shape).replace(k["name"].upper(), shape.upper())
        if shape in post and post[shape][1]:
            src = post_kernels.add_barrier(src, shape, cores)
        sources.append(src)
        generation = m["generation"]
    pools, gjson, blobs, in_bufs, out_bufs = [], {}, {}, [], []
    in_size = out_size = scratch_size = 0
    for g, (shape, wblobs, *pk) in graphs.items():
        pk, pblobs = (pk + [None, None])[:2]
        argnames, const, inp, outp = info[shape]
        csize = len(const)
        assert len(wblobs) == cores
        osz = outp["size"]
        gout = info[pk][3] if pk else outp  # the graph's output: [core][the last kernel's output]
        gosz = gout["size"]
        in_size, out_size = max(in_size, inp["size"]), max(out_size, cores * gosz)
        in_bufs.append({"name": "input_0", "size": inp["size"], "offset": 0, "graph": g})
        out_bufs.append({"name": "output_0", "size": cores * gosz, "offset": 0, "graph": g})
        if pk:
            pin = info[pk][2]["size"]  # a post kernel reads every core's output, from its core's shift on
            scratch_size = max(scratch_size, cores * osz, (cores - 1) * post[pk][0] + pin)
        calls = []
        for c, blob in enumerate(wblobs):
            assert len(blob) <= csize, (g, len(blob), csize)
            cname = f"{g}_c{c}"
            pools.append({"name": cname, "size": csize, "alignment": 64, "memory": "ddr", "depth": 1,
                          "blob_file": f"bin/{cname}.bin"})
            # the weights are the pool's first bytes; the rest is the kernel's own constants (the DPU scale literal),
            # unless the blob is the whole pool (a kernel with per-graph constants after the weights)
            blobs[f"bin/{cname}.bin"] = blob + const[len(blob):]
            args = {"ddr_constant": (cname, 0, csize), "ddr_input": ("input_pool", 0, inp["size"]),
                    "ddr_output": ("scratch_pool" if pk else "output_pool", c * osz, osz)}
            calls.append([{"kernel": shape, "arguments": [
                {"name": a, "pool": args[a][0], "offset": args[a][1], "size": args[a][2]} for a in argnames]}])
            if pk:
                pargs = {"ddr_input": ("scratch_pool", c * post[pk][0], info[pk][2]["size"]),
                         "ddr_output": ("output_pool", c * gosz, gosz)}
                if "ddr_constant" in info[pk][0]:
                    pconst = info[pk][1]
                    pb = pblobs[c] if pblobs else b""
                    assert len(pb) <= len(pconst), (g, len(pb), len(pconst))
                    pname = f"{g}_p{c}"
                    pools.append({"name": pname, "size": len(pconst), "alignment": 64, "memory": "ddr", "depth": 1,
                                  "blob_file": f"bin/{pname}.bin"})
                    blobs[f"bin/{pname}.bin"] = pb + pconst[len(pb):]
                    pargs["ddr_constant"] = (pname, 0, len(pconst))
                calls[-1].append({"kernel": pk, "arguments": [
                    {"name": a, "pool": pargs[a][0], "offset": pargs[a][1], "size": pargs[a][2]} for a in info[pk][0]]})
        gjson[g] = {
            "inputs": [{"name": "input_0", "pool": "input_pool", "offset": 0, "size": inp["size"],
                        "shape": inp["shape"], "dtype": inp["dtype"]}],
            "outputs": [{"name": "output_0", "pool": "output_pool", "offset": 0, "size": cores * gosz,
                         "shape": [cores] + gout["shape"], "dtype": gout["dtype"]}],
            "call_graphs": calls,
        }
    if scratch_size:  # no buffers: only kernels read and write it
        pools.append({"name": "scratch_pool", "size": scratch_size, "alignment": 64, "memory": "ddr", "depth": 1})
    pools += [{"name": "input_pool", "size": in_size, "alignment": 64, "memory": "ddr", "depth": 1,
               "buffers": in_bufs},
              {"name": "output_pool", "size": out_size, "alignment": 64, "memory": "ddr", "depth": 1,
               "buffers": out_bufs}]
    return _write(out, {"type": "graph", "version": "5.0", "generation": generation, "name": "gemms",
                        "graphs": gjson, "memory_pools": pools, "source_file": "model.c"}, sources, blobs)


def kernel_info(path):
    """A 1-core default-type program: (its argument names, its constant pool bytes, {pool: size}, inputs, outputs)."""
    z = zipfile.ZipFile(path)
    m = json.loads(z.read("model.json"))
    (k,) = m["kernels"]
    mp = {p["name"]: p for p in m["memory_pools"]}
    const = z.read(mp["ddr_constant"]["blob_file"]) if "ddr_constant" in mp else b""
    return {"args": k["arguments"], "const": const, "sizes": {n: p["size"] for n, p in mp.items()},
            "inputs": m["inputs"], "outputs": m["outputs"], "model": m, "zip": z, "kernel": k}


def merge_chain(out, kernels, graphs, consts, barrier=()):
    """The general form: graphs whose cores each run a chain of kernels, every argument placed explicitly.

    kernels: {name: 1-core default-type .axm}; barrier: kernel names that start with a barrier over the cores
    (`post_kernels.add_barrier`). consts: {pool name: bytes}, constant pools (a pool may serve several graphs); a
    kernel's constant pool is the pool's bytes followed by the rest of its own compiled constants.
    graphs: {graph: {"inputs" / "outputs": [(name, pool, offset, size, shape, dtype)],
                     "calls": [[(kernel, {"ddr_input": (pool, offset), "ddr_output": (pool, offset),
                                          "ddr_constant": const pool name}), ...] for each core]}}.
    The other pools (any names) get the size their furthest use needs."""
    import post_kernels

    info = {n: kernel_info(p) for n, p in kernels.items()}
    cores = max(len(g["calls"]) for g in graphs.values())
    sources = []
    for n, k in info.items():
        src = k["zip"].read(k["kernel"]["source_file"]).decode()
        src = src.replace(k["kernel"]["name"], n).replace(k["kernel"]["name"].upper(), n.upper())
        if n in barrier:
            src = post_kernels.add_barrier(src, n, cores)
        sources.append(src)
    generation = next(iter(info.values()))["model"]["generation"]
    ends, bufs = {}, {}
    pools, blobs, cpools, gjson = [], {}, {}, {}
    for g, spec in graphs.items():
        calls = []
        for chain in spec["calls"]:
            calls.append([])
            for kname, args in chain:
                k = info[kname]
                arglist = []
                for a in k["args"]:
                    size = k["sizes"][a]
                    if a == "ddr_constant":
                        cname = args[a]
                        blob = consts[cname] + k["const"][len(consts[cname]):]
                        if cname in cpools:
                            assert cpools[cname] == len(blob), (g, cname)
                        else:
                            cpools[cname] = len(blob)
                            pools.append({"name": cname, "size": len(blob), "alignment": 64, "memory": "ddr",
                                          "depth": 1, "blob_file": f"bin/{cname}.bin"})
                            blobs[f"bin/{cname}.bin"] = blob
                        arglist.append({"name": a, "pool": cname, "offset": 0, "size": len(blob)})
                    else:
                        pool, off = args[a]
                        assert off % 64 == 0, (g, kname, a, off)
                        ends[pool] = max(ends.get(pool, 0), off + size)
                        arglist.append({"name": a, "pool": pool, "offset": off, "size": size})
                calls[-1].append({"kernel": kname, "arguments": arglist})
        io = {}
        for kind in ("inputs", "outputs"):
            io[kind] = []
            for name, pool, off, size, shape, dtype in spec[kind]:
                ends[pool] = max(ends.get(pool, 0), off + size)
                io[kind].append({"name": name, "pool": pool, "offset": off, "size": size, "shape": list(shape),
                                 "dtype": dtype})
                bufs.setdefault(pool, []).append({"name": name, "size": size, "offset": off, "graph": g})
        gjson[g] = {**io, "call_graphs": calls}
    for pool, end in ends.items():
        if end:
            p = {"name": pool, "size": end, "alignment": 64, "memory": "ddr", "depth": 1}
            if bufs.get(pool):
                p["buffers"] = bufs[pool]
            pools.append(p)
    return _write(out, {"type": "graph", "version": "5.0", "generation": generation, "name": "gemms",
                        "graphs": gjson, "memory_pools": pools, "source_file": "model.c"}, sources, blobs)


def streams_to_ddr(src):
    """Every kernel's packed task stream in DDR (.dea_memory), as alto places streams over 32 KB, not in the code
    memory: a core's 64 KB holds the one model.elf of all kernels, and at ~63.6 KB (6 kernels) the qkv graphs all
    returned the first-run layer's result (the stack running into .bss, it seems)."""
    src = re.sub(r'(?<!aligned\(64\)\)\)\n)(static const uint64_t \w+_packed_tasks\[\] = \{)',
                 r'__attribute__((section(".dea_memory"), aligned(64)))\n\1', src)
    return re.sub(r"task_handler_run_stream_from_mem\((TASK_HANDLER_STREAM_MODE_SW), (&\w+_packed_tasks_stream)\)",
                  r"task_handler_run_stream(\1, \2, 0, 0)", src)


def _write(out, model, sources, blobs):
    sources = [streams_to_ddr(s) for s in sources]
    with tempfile.TemporaryDirectory() as tmp:
        c = Path(tmp) / "model.c"
        head = sources[0][:sources[0].index("// Kernel interfaces")]
        c.write_text(head + "".join(s[s.index("// Kernel interfaces"):] for s in sources))
        elf = Path(tmp) / "model.elf"
        subprocess.run(["axkernelcc", "-o", str(elf), "-t", "omega-aicore", str(c)], check=True)
        with zipfile.ZipFile(out, "w", zipfile.ZIP_STORED) as o:
            o.writestr("model.json", json.dumps(model, indent=1))
            o.writestr("model.c", c.read_text())
            o.writestr("model.elf", elf.read_bytes())
            for name, data in blobs.items():
                o.writestr(name, data)
    return out


if __name__ == "__main__":
    merge(sys.argv[1], dict(a.split("=", 1) for a in sys.argv[2:]))
