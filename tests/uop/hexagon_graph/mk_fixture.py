#!/usr/bin/env python3
"""Make the fixtures of test_dsp_graph.rb: a tiny PLaMo 3 (hidden 128, 2 layers, random weights) exported as the Q8B program
(tools/hexagon-llm/plamo3/export_q8b.py: 8 rows, 120 cache slots, int4 weights, the LM head and argmax on the DSP), compiled by
the tinygrad fork with tools/hexagon-llm/common/dump_dsp_capture.py recording what its graph emitter is given.

  TINYGRAD_ROOT=... HEXAGON_SDK_ROOT=... HEXAGON_TOOLCHAIN=... mk_fixture.py OUTDIR

OUTDIR/<case>/ for each case: capture.json, regions.bin, program.txt and the fork's g/{graph.h,k<n>.c,blob.bin}. The test keeps
capture.json, regions.bin and digests of the fork's files.
"""
import json, os, pathlib, subprocess, sys
import numpy as np

HERE = pathlib.Path(__file__).resolve().parent
TOOLS = HERE.parents[2] / "tools" / "hexagon-llm"
CFG = {"hidden_size": 128, "intermediate_size": 256, "num_attention_heads": 2, "num_key_value_heads": 1, "head_dim": 128,
       "num_hidden_layers": 2, "sliding_window_pattern": 2, "window_size": 2048, "vocab_size": 512, "rms_norm_eps": 1e-6,
       "rope_local_theta": 10000, "rope_theta": 1000000, "rope_scaling_factor": 256.0,
       "rope_parameters": {"full_attention": {"rope_type": "yarn", "rope_theta": 1000000, "factor": 256.0,
                                              "original_max_position_embeddings": 4096, "beta_fast": 32.0, "beta_slow": 1.0,
                                              "truncate": False},
                           "sliding_attention": {"rope_type": "default", "rope_theta": 10000}}}  # (the checkpoint's)
CASES = {"default": ("plamo", {}), "overlap_vtcm64": ("plamo", {"DSP_GRAPH_HMX_OVERLAP": "1", "DSP_GRAPH_VTCM_KB": "64"}),
         "threads": ("attn", {"DSP_GRAPH_HMX_OVERLAP": "1"})}


def attention(onnx_dir):
    """softmax(q k^T) v for 8 heads of 256 x 64 against 512 keys, a projection, and an independent sigmoid-sum: kernels big
    enough to be threaded, some beside HMX calls"""
    import onnx
    from onnx import TensorProto as T, helper as h, numpy_helper as nh
    rng = np.random.default_rng(1)
    i = lambda n, s: h.make_tensor_value_info(n, T.FLOAT, s)
    w = nh.from_array((rng.standard_normal((512, 128)) * 0.05).astype(np.float32), "w")
    sc = nh.from_array(np.array(0.125, np.float32), "sc")
    nodes = [h.make_node("MatMul", ["q", "kt"], ["s"]), h.make_node("Mul", ["s", "sc"], ["s2"]),
             h.make_node("Softmax", ["s2"], ["p"], axis=-1), h.make_node("MatMul", ["p", "v"], ["o"]),
             h.make_node("Transpose", ["o"], ["ot"], perm=[1, 0, 2]), h.make_node("Reshape", ["ot", "shp"], ["o2"]),
             h.make_node("MatMul", ["o2", "w"], ["y0"]),
             # an independent branch, threaded HVX work the emitter can run beside the HMX matmuls (DSP_GRAPH_HMX_OVERLAP)
             h.make_node("Sigmoid", ["x"], ["xs"]), h.make_node("ReduceSum", ["xs", "ax"], ["xr"], keepdims=1),
             h.make_node("Add", ["y0", "xr"], ["y"])]
    shp = nh.from_array(np.array([256, 512], np.int64), "shp")
    ax = nh.from_array(np.array([-1], np.int64), "ax")
    g = h.make_graph(nodes, "attn", [i("q", [8, 256, 64]), i("kt", [8, 64, 512]), i("v", [8, 512, 64]), i("x", [256, 4096])],
                     [i("y", [256, 128])], initializer=[w, sc, shp, ax])
    path = onnx_dir / "attn.onnx"
    onnx.save(h.make_model(g, opset_imports=[h.make_opsetid("", 17)]), str(path))
    return path


def export(onnx_dir):
    sys.path.insert(0, str(TOOLS / "plamo3"))
    sys.path.insert(0, str(TOOLS / "common"))
    import export_q8b as E
    import plamo3_reference as R
    E.MAX_POS = 128  # (the RoPE tables: 120 + 8 positions)
    H, I, nh, nkv, hd, V = (CFG[k] for k in ("hidden_size", "intermediate_size", "num_attention_heads", "num_key_value_heads",
                                             "head_dim", "vocab_size"))
    rng = np.random.default_rng(0)
    shapes = {"lm_head.weight": (V, H), "model.norm.weight": (H,)}
    for i in range(CFG["num_hidden_layers"]):
        p = f"model.layers.layers.{i}."
        shapes.update({p + "mixer.qkv_proj.weight": ((nh + 2 * nkv) * hd, H), p + "mixer.o_proj.weight": (H, nh * hd),
                       p + "mixer.q_norm.weight": (hd,), p + "mixer.k_norm.weight": (hd,), p + "mlp.gate_up_proj.weight": (2 * I, H),
                       p + "mlp.down_proj.weight": (H, I), **{p + n + ".weight": (H,) for n in
                                                              ("pre_mixer_norm", "post_mixer_norm", "pre_mlp_norm", "post_mlp_norm")}})
    weights = {k: (rng.standard_normal(s) * (0.1 if len(s) == 1 else 0.05)).astype(np.float32) for k, s in shapes.items()}

    class W:
        def f32(self, name): return weights[name]
    m = R.Plamo3Reference(CFG, W())
    path = onnx_dir / "chunk_00_01.onnx"
    E.build_block(m, range(CFG["num_hidden_layers"]), str(path), 120, 8, head_terms=1)  # 120 + 8 = 128 positions
    return path


def main():
    out = pathlib.Path(sys.argv[1])
    out.mkdir(parents=True, exist_ok=True)
    paths = {"plamo": export(out), "attn": attention(out)}
    env = {**os.environ, "HEXAGON_ARCH": "v68", "ONNX_Q4_HMX": "1", "GEMM_FP16": "1", "HMX": "1", "HMX_VTCM_KB": "3072",
           "HMX_PF_AHEAD": "0", "HVX_EW_DROP_MASKED": "1", "PYTHONPATH": os.environ["TINYGRAD_ROOT"], "CC": os.environ.get("CC", "clang-19")}
    for case, (model, extra) in CASES.items():
        subprocess.run([sys.executable, str(TOOLS / "common" / "dump_dsp_capture.py"), str(paths[model]), str(out / case), "--arch", "v68"],
                       env={**env, **extra}, check=True)


if __name__ == "__main__":
    main()
