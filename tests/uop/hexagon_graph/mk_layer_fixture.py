#!/usr/bin/env python3
"""Make test_onnx_dsp_layer.rb's fixture: a tiny PLaMo 3 decoder layer (and the LM head) in the form nfcxx compiles --
tools/hexagon-llm/plamo3/export_q8b.py --std (standard int4 DequantizeLinear, RMSNormalization, RotaryEmbedding, Softmax,
ArgMax) with onnxsim.fuse_dequantize_matmul_nbits applied -- over a made-up model: hidden 256, 4 query and 2 key/value heads
of 64, MLP 512, vocabulary 512, 8 rows, 128 cache slots, positions up to 256. The weights are random (seed 0). Also the same
layer exported with --scatter (the cache rows written by ScatterElements at wslot).

  PYTHONPATH=<onnxsim checkout> mk_layer_fixture.py OUTDIR [--scatter]
      (writes OUTDIR/plamo_layer_tiny.onnx, or with --scatter OUTDIR/plamo_layer_tiny_scatter.onnx)
"""
import os, pathlib, sys

import numpy as np
import onnx

import onnxsim

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parents[2] / "tools" / "hexagon-llm" / "plamo3"))
import export_q8b as E  # noqa: E402

E.MAX_POS = 256


class TinyModel:
    H, nh, nkv, hd, I, L, pattern = 256, 4, 2, 64, 512, 1, 8
    conc = 1.0

    def __init__(self):
        r = np.random.default_rng(0)
        self.inv_full = 1.0 / 1000000 ** (np.arange(0, self.hd, 2) / self.hd)
        self.inv_local = 1.0 / 10000 ** (np.arange(0, self.hd, 2) / self.hd)
        p = "model.layers.layers.0."
        q = (self.nh + 2 * self.nkv) * self.hd
        shapes = {p + "mixer.qkv_proj.weight": (q, self.H), p + "mixer.o_proj.weight": (self.H, self.nh * self.hd),
                  p + "mlp.gate_up_proj.weight": (2 * self.I, self.H), p + "mlp.down_proj.weight": (self.H, self.I),
                  "lm_head.weight": (512, self.H)}
        self.ws = {k: (r.standard_normal(s) / np.sqrt(s[1])).astype(np.float32) for k, s in shapes.items()}
        for n, d in (("pre_mixer_norm", self.H), ("post_mixer_norm", self.H), ("pre_mlp_norm", self.H), ("post_mlp_norm", self.H),
                     ("mixer.q_norm", self.hd), ("mixer.k_norm", self.hd)):
            self.ws[p + n + ".weight"] = (0.1 * r.standard_normal(d)).astype(np.float32)
        self.ws["model.norm.weight"] = (0.1 * r.standard_normal(self.H)).astype(np.float32)
        self._cache = {}

    def w(self, name):
        return self.ws[name]


def main():
    out = pathlib.Path(sys.argv[1])
    scatter = "--scatter" in sys.argv[2:]
    out.mkdir(parents=True, exist_ok=True)
    raw = out / "plamo_layer_tiny.raw.onnx"
    E.build_block(TinyModel(), [0], str(raw), 128, 8, head_terms=1, kt_cache=True, split_attn=True, write_first=True, std=True,
                  scatter=scatter)
    m = onnxsim.fuse_dequantize_matmul_nbits(onnx.load(str(raw)))
    onnx.save(m, str(out / ("plamo_layer_tiny_scatter.onnx" if scatter else "plamo_layer_tiny.onnx")))
    os.remove(raw)


if __name__ == "__main__":
    main()
