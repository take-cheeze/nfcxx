"""Small Qwen3 checkpoints with random weights, and the reference's logits for them (tools/hexagon-llm/common/llm_reference.py).

The weights are multiples of a scale for each group of 32, as the engine stores them, so its quantization loses nothing and the logits
must agree. usage: make_checkpoint.py OUT_DIR TOKENIZER_JSON
"""

import json
import os
import shutil
import struct
import sys

import numpy as np

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../hexagon-llm/common"))
from llm_reference import Model  # noqa: E402

MODELS = {
    # grouped keys, a tied head, more tokens than one chunk of the attention
    "tied": dict(hidden_size=96, num_hidden_layers=2, num_attention_heads=4, num_key_value_heads=2, head_dim=16, intermediate_size=160,
                 tie_word_embeddings=True),
    # heads wider than an attention block, more than 64 groups in a row, a head of its own
    "wide": dict(hidden_size=64, num_hidden_layers=2, num_attention_heads=2, num_key_value_heads=1, head_dim=160, intermediate_size=2112,
                 tie_word_embeddings=False),
}


def weights(rng, rows, cols, bits, size):
    """Codes times scales that the engine's pack_group finds again: each group has the farthest code, the scales are 8 bits wide."""
    pad = (cols + 31) // 32 * 32
    peak = 8 if bits == 4 else 127
    codes = rng.integers(-peak, peak, (rows, pad // 32, 32))
    codes[:, :, 0] = -peak
    scale = np.ldexp(rng.integers(128, 256, (rows, pad // 32, 1)).astype(np.float32), -8) * np.float32(size / peak)
    scale = (scale.view(np.uint32) & np.uint32(0xFFFF0000)).view(np.float32)
    return (codes.astype(np.float32) * scale).reshape(rows, pad)[:, :cols]


def save(path, tensors):
    header, data = {}, b""
    for name, t in tensors.items():
        raw = t.astype("<f4").tobytes()
        header[name] = {"dtype": "F32", "shape": list(t.shape), "data_offsets": [len(data), len(data) + len(raw)]}
        data += raw
    text = json.dumps(header).encode()
    with open(path, "wb") as f:
        f.write(struct.pack("<Q", len(text)) + text + data)


def main(out, tokenizer):
    with open(tokenizer, encoding="utf-8") as f:
        t = json.load(f)
    vocab = max([*t["model"]["vocab"].values(), *(a["id"] for a in t["added_tokens"])]) + 1
    eos = next(a["id"] for a in t["added_tokens"] if a["content"] == "<|im_end|>")
    for number, (name, sizes) in enumerate(MODELS.items()):
        rng = np.random.default_rng(number + 1)
        cfg = dict(sizes, model_type="qwen3", vocab_size=vocab, rms_norm_eps=1e-6, rope_theta=1000000.0, eos_token_id=eos,
                   max_position_embeddings=1024)
        h, f, d = cfg["hidden_size"], cfg["intermediate_size"], cfg["head_dim"]
        q, k = cfg["num_attention_heads"] * d, cfg["num_key_value_heads"] * d
        w = {"model.embed_tokens.weight": weights(rng, vocab, h, 8, 1.0), "model.norm.weight": rng.uniform(0.5, 1.5, h)}
        if not cfg["tie_word_embeddings"]:
            w["lm_head.weight"] = weights(rng, vocab, h, 8, 0.2)
        for n in range(cfg["num_hidden_layers"]):
            p = f"model.layers.{n}."
            for m, (rows, cols) in {"self_attn.q_proj": (q, h), "self_attn.k_proj": (k, h), "self_attn.v_proj": (k, h),
                                    "self_attn.o_proj": (h, q), "mlp.gate_proj": (f, h), "mlp.up_proj": (f, h), "mlp.down_proj": (h, f)}.items():
                w[p + m + ".weight"] = weights(rng, rows, cols, 4, 4 / np.sqrt(cols))
            for m, size in {"input_layernorm": h, "post_attention_layernorm": h, "self_attn.q_norm": d, "self_attn.k_norm": d}.items():
                w[p + m + ".weight"] = rng.uniform(0.5, 1.5, size)
        path = os.path.join(out, name)
        os.makedirs(path)
        save(os.path.join(path, "model.safetensors"), w)
        with open(os.path.join(path, "config.json"), "w") as file:
            json.dump(cfg, file)
        shutil.copy(tokenizer, os.path.join(path, "tokenizer.json"))
        ids = rng.integers(0, vocab, 300)
        logits, _ = Model.load(path).forward_full(ids)
        ids.astype("<i4").tofile(os.path.join(path, "ids.bin"))
        logits.astype("<f4").tofile(os.path.join(path, "logits.bin"))


if __name__ == "__main__":
    main(*sys.argv[1:])
