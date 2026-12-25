"""decoder_onnx.py on small random decoders of several structures: onnxruntime on the exported graph against llm_reference's
float32 forward (two passes, so the second reads caches the first wrote), and onnx_dsp.rb lowering every graph. No board.

    python test_decoder_onnx.py        # needs onnx, onnxruntime, ruby
"""
import os
import subprocess
import tempfile

import numpy as np
import onnxruntime as ort

import decoder_onnx as D

HERE = os.path.dirname(os.path.abspath(__file__))
BASE = dict(model_type="llama", hidden_size=256, intermediate_size=512, num_hidden_layers=2, num_attention_heads=4, num_key_value_heads=2,
            head_dim=64, vocab_size=512, rms_norm_eps=1e-5, rope_theta=10000.0)
CASES = {
    "llama": {},
    "qwen3: q / k norms, a query wider than the hidden state": dict(model_type="qwen3", head_dim=128, rms_norm_eps=1e-6),
    "qwen2: biases on q, k, v; no head_dim": dict(model_type="qwen2", biases="qkv", head_dim=None),
    "one key head a query head": dict(num_key_value_heads=4),
    "one key head": dict(num_key_value_heads=1),
    "tied embedding": dict(tie_word_embeddings=True),
}
LOWER = """require ARGV[0]; m = UopGen::OnnxModel.load(ARGV[1]); c, = UopGen::OnnxDSP.capture(m)
puts c.calls.map(&:name).grep(/attention/).size"""


def model(cfg, rng):
    H, inter, nh = cfg["hidden_size"], cfg["intermediate_size"], cfg["num_attention_heads"]
    hd, nkv = cfg["head_dim"] or H // nh, cfg["num_key_value_heads"]
    r = lambda *s: (rng.standard_normal(s) / np.sqrt(s[-1])).astype(np.float32)  # noqa: E731
    gain = lambda n: (1 + 0.1 * rng.standard_normal(n)).astype(np.float32)  # noqa: E731
    w = {"model.embed_tokens.weight": r(cfg["vocab_size"], H) * 11, "model.norm.weight": gain(H)}
    if not cfg.get("tie_word_embeddings"):
        w["lm_head.weight"] = r(cfg["vocab_size"], H)
    for i in range(cfg["num_hidden_layers"]):
        p = f"model.layers.{i}."
        for k, o, n in (("q", nh * hd, H), ("k", nkv * hd, H), ("v", nkv * hd, H), ("o", H, nh * hd)):
            w[p + f"self_attn.{k}_proj.weight"] = r(o, n)
            if k in cfg.get("biases", ""):
                w[p + f"self_attn.{k}_proj.bias"] = 0.1 * r(o, 1)[:, 0]
        for k, o, n in (("gate", inter, H), ("up", inter, H), ("down", H, inter)):
            w[p + f"mlp.{k}_proj.weight"] = r(o, n)
        for k in ("input_layernorm", "post_attention_layernorm"):
            w[p + k + ".weight"] = gain(H)
        if cfg["model_type"] == "qwen3":
            w[p + "self_attn.q_norm.weight"], w[p + "self_attn.k_norm.weight"] = gain(hd), gain(hd)
    return D.R.Model(cfg, w)


def main():
    rows, C = 8, 64
    for name, change in CASES.items():
        m = model({**BASE, **change}, np.random.default_rng(0))
        ids = np.random.default_rng(1).integers(0, m.vocab, 13)
        want, _ = m.forward_full(ids)
        with tempfile.TemporaryDirectory() as d:
            got = {}
            for head in (0, 3):
                path = os.path.join(d, f"h{head}.onnx")
                D.build(m, range(m.L), path, C, rows, terms=3, head=head)
                s, out = ort.InferenceSession(path), []
                past = {f"past_{x}_{i}": np.zeros((m.nkv, m.hd, C) if x == "k" else (m.nkv, C, m.hd), np.float32)
                        for i in range(m.L) for x in "kv"}
                for at in range(0, len(ids), rows):
                    n = min(rows, len(ids) - at)
                    pos = at + np.minimum(np.arange(rows), n - 1)
                    mask = np.where(np.arange(C) <= pos[:, None], 0, -1e9).astype(np.float32)
                    r = s.run(None, dict(hidden=m.embed(ids[pos]), position_ids=pos, attn_mask=mask, wslot=pos, **past))
                    out.append(r[0][:n])
                    past = {o.name[5:]: v for o, v in zip(s.get_outputs()[1:], r[1:])}
                got[head] = np.concatenate(out)
                k = subprocess.run(["ruby", "-e", LOWER, os.path.join(HERE, "../../../scripts/uopgen/targets/onnx_dsp.rb"), path],
                                   capture_output=True, text=True)
                assert k.returncode == 0 and int(k.stdout) == m.L, f"{name}: {k.stdout}{k.stderr[:400]}"
        x = D.R.rmsnorm(got[0], m.weight("model.norm.weight"), m.eps) @ m.weight(m._head).T
        err = np.abs(x - want).max() / np.abs(want).max()
        same = int((got[3] == want.argmax(-1)).sum())
        print(f"  {name}: logits off by {err:.1e} of the largest, {same} of {len(ids)} choices the same")
        assert err < 0.02 and same >= len(ids) - 1
    print("ok")


if __name__ == "__main__":
    main()
