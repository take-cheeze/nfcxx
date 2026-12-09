#!/usr/bin/env python3
"""Record what the tinygrad fork's examples/dsp_graph_onnx.py hands its graph emitter, so scripts/uopgen/targets/dsp_graph.rb can
replay it and be compared with the fork's own output byte for byte (tests/uop/hexagon_graph).

  TINYGRAD_ROOT=... dump_dsp_capture.py model.onnx OUTDIR [dsp_graph_onnx.py's other arguments, e.g. --arch v68]

Runs dsp_graph_onnx.py as usual (the same environment: HMX, DSP_THREADS, ...; it writes OUTDIR/g and OUTDIR/model.tghx) and also
writes, in OUTDIR:
  capture.json   the raw capture (before dsp_graph_onnx's call reordering) and the emit() arguments: regions, calls, inputs,
                 output, state, the environment emit() reads, and the call order emit() was given
  regions.bin    the bytes of every region no call writes and no input is (the weights), at capture.json's "data" offsets
  g/             the fork's own emit() output (graph.h, k<n>.c, blob.bin)
  program.txt    the artifact's I/O contract lines (pack()'s program_lines)
"""
import json, os, pathlib, sys

root = os.environ.get("TINYGRAD_ROOT")
if not root: sys.exit("set TINYGRAD_ROOT to the tinygrad fork checkout")
sys.path.insert(0, root)
sys.path.insert(0, os.path.join(root, "examples"))

import importlib.abc, importlib.machinery  # noqa: E402
import dsp_graph_onnx  # noqa: E402  (imports no tinygrad until its main() has set the environment tinygrad reads at import)

EMIT_ENV = ["DSP_V65_VGATHER", "DSP_GRAPH_HMX_OVERLAP", "DSP_GRAPH_HMX_OVERLAP_BUDGET", "DSP_GRAPH_REUSE", "DSP_GRAPH_VTCM_KB",
            "DSP_GRAPH_VTCM_REFILL", "DSP_GRAPH_VTCM_NOFETCH", "HMX_VTCM_KB", "DSP_V65_PERF_VOTE"]
PASS_ENV = ["DSP_GRAPH_SINK", "DSP_GRAPH_HMX_HOIST", "DSP_GRAPH_RAW_PULL"]


class _Patch(importlib.abc.MetaPathFinder):
    """runs patches[name](module) right after the named module is first imported"""
    def __init__(self, patches): self.patches = patches

    def find_spec(self, name, path, target=None):
        if name not in self.patches: return None
        spec = importlib.machinery.PathFinder.find_spec(name, path)
        run, patch = spec.loader.exec_module, self.patches[name]
        def exec_module(module): run(module); patch(module)
        spec.loader.exec_module = exec_module
        return spec


def main():
    onnx_path, out = sys.argv[1], pathlib.Path(sys.argv[2])
    out.mkdir(parents=True, exist_ok=True)
    rec = {}
    regions, data = {}, bytearray()

    def region(base):
        k = id(base)
        if k not in regions:
            regions[k] = {"id": len(regions), "nbytes": base.nbytes, "data": None, "_base": base}
        return regions[k]["id"]

    def call_rec(calls, bufs):
        return [{"name": name, "src": src, "args": [[region(bufs[b][0].base), bufs[b][0].offset, bufs[b][0].nbytes] for b in ids],
                 "outs": sorted(outs), "nthreads": nthreads} for name, src, ids, outs, nthreads in calls]

    def patch_graph(dsp_graph):
        capture = dsp_graph.capture

        def capture_rec(fn):
            calls, bufs = capture(fn)
            rec["calls"] = call_rec(calls, bufs)
            rec["_ids"] = {id(c): i for i, c in enumerate(calls)}
            return calls, bufs
        dsp_graph.capture = capture_rec

    def patch_v65(dsp_graph_v65):
        emit, pack = dsp_graph_v65.emit, dsp_graph_v65.pack

        def emit_rec(outdir, calls, bufs, inputs, output, state=None):
            rec["order"] = [rec["_ids"][id(c)] for c in calls]
            rec["inputs"] = [region(x.base) for x in inputs]
            rec["output"] = [region(output.base), output.offset, output.nbytes]
            rec["state"] = [list(s) for s in (state or [])]
            rec["env"] = {k: os.environ[k] for k in EMIT_ENV + PASS_ENV if k in os.environ}
            return emit(outdir, calls, bufs, inputs, output, state)

        def pack_rec(outdir, artifact_path, program_lines, arch="v65"):
            (out / "program.txt").write_text("\n".join(program_lines) + "\n")
            rec["arch"] = arch
            return pack(outdir, artifact_path, program_lines, arch)
        dsp_graph_v65.emit, dsp_graph_v65.pack = emit_rec, pack_rec

    sys.meta_path.insert(0, _Patch({"tinygrad.runtime.support.dsp_graph": patch_graph,
                                    "tinygrad.runtime.support.dsp_graph_v65": patch_v65}))

    sys.argv = ["dsp_graph_onnx.py", onnx_path, str(out / "g"), "--artifact", str(out / "model.tghx"), *sys.argv[3:]]
    dsp_graph_onnx.main()

    written = {a[0] for c in rec["calls"] for j, a in enumerate(c["args"]) if j in c["outs"]} | set(rec["inputs"])
    for r in sorted(regions.values(), key=lambda r: r["id"]):
        if r["id"] not in written:
            r["data"] = len(data)
            data += bytes(r["_base"].as_memoryview())
    rec["regions"] = [{k: v for k, v in r.items() if k != "_base"} for r in sorted(regions.values(), key=lambda r: r["id"])]
    del rec["_ids"]
    (out / "regions.bin").write_bytes(bytes(data))
    (out / "capture.json").write_text(json.dumps(rec, indent=0))
    print(f"capture: {len(rec['calls'])} calls, {len(rec['regions'])} regions, {len(data)} bytes of region data -> {out}")


if __name__ == "__main__":
    main()
