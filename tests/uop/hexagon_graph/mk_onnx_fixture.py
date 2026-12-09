#!/usr/bin/env python3
"""Make the fixtures of test_onnx_dsp.rb: small int4 matmul models in two forms -- the tinygrad fork's (plamo3_onnx's unpacking
arithmetic, which its ONNX_Q4_HMX lowering matches) and standard int4 DequantizeLinear + MatMul fused by onnxsim into
com.microsoft::MatMulNBits (onnxsim.fuse_dequantize_matmul_nbits) -- and what the fork's graph emitter is given for the first
(tools/hexagon-llm/common/dump_dsp_capture.py), with the settings tools/hexagon-llm uses for the Q8B.

  TINYGRAD_ROOT=... HEXAGON_SDK_ROOT=... HEXAGON_TOOLCHAIN=... PYTHONPATH=<onnxsim checkout> mk_onnx_fixture.py OUTDIR

OUTDIR/onnx_dsp.json: per case the MatMulNBits model (base64), the fork's calls (name, kernel source before the boilerplate, args,
outs, threads), the sha256 of each region's bytes, inputs, output, env and program.txt. The weights follow a fixed pattern (not
random) so the models compress.
"""
import base64, hashlib, json, os, pathlib, subprocess, sys, tempfile

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

import onnxsim

HERE = pathlib.Path(__file__).resolve().parent
COMMON = HERE.parents[2] / "tools" / "hexagon-llm" / "common"
sys.path.insert(0, str(COMMON))
import plamo3_onnx as P  # noqa: E402

ENV = {"HEXAGON_ARCH": "v68", "ONNX_Q4_HMX": "1", "GEMM_FP16": "1", "HMX": "1", "HMX_VTCM_KB": "3072", "HMX_PF_AHEAD": "0"}
# name: input dims, then (K, N) per chained matmul
CASES = {"q4_8x256x512": ([8, 256], [(256, 512)]), "q4_8x10240x64": ([8, 10240], [(10240, 64)]),
         "q4_1x4x256x96": ([1, 4, 256], [(256, 96)]), "q4_chain_8x256x128x256": ([8, 256], [(256, 128), (128, 256)])}


def weight(k, n, seed):
    """int4 codes in -8..7 and fp32 group scales (k / 128 x n), a fixed pattern"""
    kk, nn = np.meshgrid(np.arange(k), np.arange(n), indexing="ij")
    q = ((kk * 7 + nn * 3 + seed) % 16) - 8
    s = (0.01 + 0.001 * ((np.arange(k // 128)[:, None] * 5 + np.arange(n)[None, :] + seed) % 7)).astype(np.float16).astype(np.float32)
    return q, s


class B:  # the builder plamo3_onnx's helpers take
    def __init__(self): self.nodes, self.inits, self.n = [], [], 0

    def const(self, name, arr):
        self.inits.append(numpy_helper.from_array(np.asarray(arr), name)); return name

    def node(self, op, ins, **kw):
        self.n += 1; out = f"t{self.n}"
        self.nodes.append(helper.make_node(op, ins, [out], **kw)); return out


def models(dims, mats):
    fork, dq = B(), B()
    xf = xd = "x"
    for i, (k, n) in enumerate(mats):
        q, s = weight(k, n, i)
        xf = fork.node("MatMul", [xf, P._qconst4_grouped(fork, f"w{i}", q, s)])
        dq.inits += [helper.make_tensor(f"W{i}", TensorProto.INT4, [k, n], q.reshape(-1).tolist()), numpy_helper.from_array(s, f"s{i}")]
        xd = dq.node("MatMul", [xd, dq.node("DequantizeLinear", [f"W{i}", f"s{i}"], axis=0, block_size=128)])
    out_dims = dims[:-1] + [mats[-1][1]]
    res = []
    for b, y, opset in [(fork, xf, 17), (dq, xd, 21)]:
        b.nodes.append(helper.make_node("Identity", [y], ["y"]))
        g = helper.make_graph(b.nodes, "g", [helper.make_tensor_value_info("x", TensorProto.FLOAT, dims)],
                              [helper.make_tensor_value_info("y", TensorProto.FLOAT, out_dims)], b.inits)
        res.append(helper.make_model(g, opset_imports=[helper.make_opsetid("", opset)], ir_version=10))
    fused = onnxsim.fuse_dequantize_matmul_nbits(res[1])
    # the Identity onnxsim's simplifier would drop (the pass leaves other nodes alone)
    ident = [n for n in fused.graph.node if n.op_type == "Identity"][0]
    prod = [n for n in fused.graph.node if ident.input[0] in n.output][0]
    prod.output[0] = "y"
    fused.graph.node.remove(ident)
    return res[0], fused


def main():
    out = pathlib.Path(sys.argv[1]); out.mkdir(parents=True, exist_ok=True)
    fix = {}
    for name, (dims, mats) in CASES.items():
        fork, fused = models(dims, mats)
        with tempfile.TemporaryDirectory() as td:
            fp = os.path.join(td, "m.onnx"); onnx.save(fork, fp)
            subprocess.run([sys.executable, str(COMMON / "dump_dsp_capture.py"), fp, os.path.join(td, "c"), "--arch", "v68"],
                           env={**os.environ, **ENV, "PYTHONPATH": os.environ["TINYGRAD_ROOT"]}, check=True)
            cap = json.loads(pathlib.Path(td, "c", "capture.json").read_text())
            blob = pathlib.Path(td, "c", "regions.bin").read_bytes()
            program = pathlib.Path(td, "c", "program.txt").read_text()
        regions = [hashlib.sha256(blob[r["data"]:r["data"] + r["nbytes"]]).hexdigest() if r["data"] is not None else None
                   for r in cap["regions"]]
        fix[name] = {"model": base64.b64encode(fused.SerializeToString()).decode(),
                     "calls": [{"name": c["name"], "src": c["src"].split("/* DSP boilerplate */")[0], "args": c["args"],
                                "outs": c["outs"], "nthreads": c["nthreads"]} for c in cap["calls"]],
                     "regions": [{"nbytes": r["nbytes"], "sha256": h} for r, h in zip(cap["regions"], regions)],
                     "inputs": cap["inputs"], "output": cap["output"], "env": cap["env"], "order": cap["order"],
                     "program": program}
        print(name, [c["name"] for c in cap["calls"]], file=sys.stderr)
    (out / "onnx_dsp.json").write_text(json.dumps(fix, indent=1))


if __name__ == "__main__":
    main()
