"""PLaMo 3 as an Axelera Voyager SDK LLM (`axelera.transformers`), for the Metis 113m.

The SDK compiles Llama/Qwen3-style decoders (`AxLMTransformerForCausalLM`): its backbone runs on the card with
a static KV cache there, the embedding and the LM head stay on the host. PLaMo 3 differs from Qwen3 in three
places, handled here:

- four RMSNorms a layer: the post-attention and post-MLP norms act on the sublayer outputs before each residual
  add. PLaMo's gain is `offset + weight` (offsets 1, 1/5, 1, 1/5**1.5; q/k and final norms 1): the offsets are
  folded into plain `nn.RMSNorm` weights.
- RoPE: the full-attention layers (every 8th) use base 1e6 with YaRN (factor 256, cos/sin times the YaRN
  concentration), the others base 1e4. The SDK feeds one cos/sin pair [B, S, head_dim / 2] to the backbone;
  here the backbone takes two pairs, the local layers' and the full layers'. They are separate graph inputs,
  not halves of one: the card's rotary op takes its table in f32 only, and the compiler makes any op between
  a graph input and the rotary op (a slice included) f16. The host computes one [B, S, head_dim] table (local
  half, then full half) and `_SplitRope` splits it in front of the backbone, so the SDK's forward is reused.
- fused projections: qkv and gate|up are split into the SDK's q/k/v and gate/up linears.

The 2048-token sliding window of the local layers is not applied: the compiled context is shorter than the
window, where it is a no-op.

  plamo3_ax.py check CHECKPOINT                      # eager SDK model vs the numpy reference (float)
"""

import json
import math
import os
import sys

import torch
from torch import nn

import axelera.transformers.task_wrappers.optimum.causal_lm  # noqa: F401  (import order of the SDK)
from axelera.transformers.base.compile_types import ComponentCompileData
from axelera.transformers.model_architectures import lm_transformer as lmt
from axelera.transformers.model_configs.lm_transformer_config import AxLMTransformerConfig

import axelera.axaten.ops
import transformers

POST_MIXER_OFFSET = 1.0 / 5
POST_MLP_OFFSET = 1.0 / 5**1.5


class AxPlamo3Config(AxLMTransformerConfig):
    model_type = "ax_plamo3"

    def __init__(self, rope_local_theta=10000.0, rope_yarn=None, sliding_window_pattern=8, prefill_lens=(),
                 **kwargs):
        self.rope_local_theta = rope_local_theta
        self.prefill_lens = list(prefill_lens)  # shorter prefill graphs, against the same max_seq_len KV cache
        self.rope_yarn = rope_yarn  # {"rope_theta", "factor", "original_max_position_embeddings", "beta_fast", ...}
        self.sliding_window_pattern = sliding_window_pattern
        super().__init__(**kwargs)

    def is_full(self, layer_idx):
        return (layer_idx + 1) % self.sliding_window_pattern == 0


def plamo_inv_freq(dim, base, yarn=None):
    """PLaMo's RotaryEmbedding._compute_buffers: (inv_freq [dim / 2], cos/sin multiplier)."""
    freq = base ** (torch.arange(0, dim, 2).float() / dim)
    if yarn is None:
        return 1.0 / freq, 1.0
    d_h = dim // 2
    low = d_h * math.log(yarn["original_max_position_embeddings"] / (yarn["beta_fast"] * 2 * math.pi)) / math.log(base)
    high = d_h * math.log(yarn["original_max_position_embeddings"] / (yarn["beta_slow"] * 2 * math.pi)) / math.log(base)
    ramp = (torch.arange(d_h).float() - low) / (high - low)
    mask = 1 - torch.clamp(ramp, 0, 1)
    inv_freq = 1.0 / (yarn["factor"] * freq) * (1.0 - mask) + 1.0 / freq * mask
    return inv_freq, 0.1 * math.log(yarn["factor"]) + 1.0


class Plamo3Rope(nn.Module):
    """cos, sin [B, S, head_dim]: the local layers' half-table, then the full layers'."""

    def __init__(self, config):
        super().__init__()
        inv_l, self.mul_l = plamo_inv_freq(config.head_dim, config.rope_local_theta)
        inv_f, self.mul_f = plamo_inv_freq(config.head_dim, config.rope_yarn["rope_theta"], config.rope_yarn)
        self.register_buffer("inv_l", inv_l, persistent=False)
        self.register_buffer("inv_f", inv_f, persistent=False)

    @torch.no_grad()
    def forward(self, x, position_ids):
        p = position_ids.float()[..., None]
        fl, ff = p * self.inv_l.float(), p * self.inv_f.float()
        cos = torch.cat([fl.cos() * self.mul_l, ff.cos() * self.mul_f], -1)
        sin = torch.cat([fl.sin() * self.mul_l, ff.sin() * self.mul_f], -1)
        return cos.to(x.dtype), sin.to(x.dtype)


class Plamo3DecoderLayer(lmt.LMDecoderLayer):
    def __init__(self, config, layer_idx):
        super().__init__(config, layer_idx)
        self.post_attention_norm = nn.RMSNorm(config.hidden_size, eps=config.rms_norm_eps)
        self.post_mlp_norm = nn.RMSNorm(config.hidden_size, eps=config.rms_norm_eps)

    def forward(self, hidden_states, attention_mask=None, position_embedding_cos=None, position_embedding_sin=None):
        cos, sin = position_embedding_cos, position_embedding_sin
        residual = hidden_states
        h = self.self_attn(
            hidden_states=self.input_layernorm(hidden_states),
            attention_mask=attention_mask,
            position_embedding_cos=cos,
            position_embedding_sin=sin,
        )
        hidden_states = residual + self.post_attention_norm(h)
        h = self.mlp(self.post_attention_layernorm(hidden_states))
        return hidden_states + self.post_mlp_norm(h)


class Plamo3Backbone(lmt.LMTransformerBackbone):
    def __init__(self, config):
        super().__init__(config)
        self.layers = nn.ModuleList([Plamo3DecoderLayer(config, i) for i in range(config.num_hidden_layers)])

    def get_torch_export_data(self):
        data = super().get_torch_export_data()
        for k in ("cos", "sin"):
            data.kwargs["position_embedding_%s_full" % k] = torch.randn_like(data.kwargs["position_embedding_" + k])
            data.dynamic_shapes["position_embedding_%s_full" % k] = data.dynamic_shapes["position_embedding_" + k]
        return data

    def forward(self, inputs_embeds, attention_mask, position_embedding_cos, position_embedding_sin,
                position_embedding_cos_full, position_embedding_sin_full):
        h = inputs_embeds
        for i, layer in enumerate(self.layers):
            full = self.config.is_full(i)
            h = layer(
                h,
                attention_mask=attention_mask,
                position_embedding_cos=position_embedding_cos_full if full else position_embedding_cos,
                position_embedding_sin=position_embedding_sin_full if full else position_embedding_sin,
            )
        return lmt.BaseModelOutputWithPast(last_hidden_state=self.norm(h))


class _SplitRope(nn.Module):
    """Stands in for the backbone during the SDK's forward: splits the [B, S, head_dim] cos/sin it passes into
    the local and full halves. The runtime is called positionally (embeds, mask, cos, sin, seq_pos), the eager
    or exported backbone with keywords."""

    def __init__(self, inner, half):
        super().__init__()
        self.inner, self.half = inner, half

    def forward(self, *args, **kw):
        h = self.half
        if args:
            embeds, mask, cos, sin, *rest = args
            return self.inner(embeds, mask, cos[..., :h].contiguous(), sin[..., :h].contiguous(),
                              cos[..., h:].contiguous(), sin[..., h:].contiguous(), *rest)
        cos, sin = kw.pop("position_embedding_cos"), kw.pop("position_embedding_sin")
        return self.inner(**kw, position_embedding_cos=cos[..., :h], position_embedding_sin=sin[..., :h],
                          position_embedding_cos_full=cos[..., h:], position_embedding_sin_full=sin[..., h:])


class AxPlamo3ForCausalLM(lmt.AxLMTransformerForCausalLM):
    config_class = AxPlamo3Config

    def __init__(self, config):
        super().__init__(config)
        self.rotary_emb = Plamo3Rope(self.config)
        self.backbone = Plamo3Backbone(self.config)

    def forward(self, *args, **kw):
        inner = self._modules["backbone"]
        self._modules["backbone"] = _SplitRope(inner, self.config.head_dim // 2)
        try:
            return super().forward(*args, **kw)
        finally:
            self._modules["backbone"] = inner

    def quantize_lm_head(self):
        """The host LM head (107520 x 2560) as a dynamic int8 Linear: reading 275 MB a token in place of 1.1 GB,
        8.5 ms in place of 38 on a 5-thread Core 3 host."""
        import warnings

        with warnings.catch_warnings():
            warnings.simplefilter("ignore")
            # in place: a copy of the fp32 head (1.1 GB) does not fit next to the runtime on a 6 GB host
            self.lm_head.linear = torch.ao.quantization.quantize_dynamic(
                nn.Sequential(self.lm_head.linear), {nn.Linear}, dtype=torch.qint8, inplace=True
            )
        return self

    def _load_runtime(self, compiled_model_dir, device_id=0):
        super()._load_runtime(compiled_model_dir, device_id)
        if isinstance(self.backbone, lmt.AxComponentRunner):
            # embeds, mask (-10000 like the SDK), cos, sin, cos_full, sin_full, seq_pos
            self.backbone._pad_values = (0.0, -10000.0, 0.0, 0.0, 0.0, 0.0, 0)

    def generate_compile_example_io(self):
        """Example inputs and outputs per compiled graph, as the SDK's LMTransformer makes them (a prefill and a
        decode backbone graph per sequence length, a 1-row and a full LM head graph), with the full layers' cos/sin
        as two more inputs, and a shorter prefill graph per config.prefill_lens, against the same KV cache: the
        runtime picks the smallest graph a prompt fits."""
        from axelera.transformers.utils.graph_runner import run_graph_module

        c, gms = self.config, self.get_components_graph_modules()
        B, Hd, D, dt, dev = c.compile_batch_size, c.hidden_size, c.head_dim, c.dtype, self.device
        result = {}
        with torch.no_grad():
            if "backbone" in gms:
                ins, outs = {}, {}
                for S in c.compile_seq_lens:
                    qs = [("backbone_prefill_%d_%d" % (q, S), q) for q in c.prefill_lens if 1 < q < S]
                    for name, q in [("backbone_prefill_%d" % S, S)] + qs + [("backbone_decode_%d" % S, 1)]:
                        inp = {
                            "inputs_embeds": torch.randn(B, q, Hd, dtype=dt, device=dev),
                            "attention_mask": torch.ones(B, 1, q, S, dtype=dt, device=dev),
                            "position_embedding_cos": torch.randn(B, q, D // 2, dtype=dt, device=dev),
                            "position_embedding_sin": torch.randn(B, q, D // 2, dtype=dt, device=dev),
                            "position_embedding_cos_full": torch.randn(B, q, D // 2, dtype=dt, device=dev),
                            "position_embedding_sin_full": torch.randn(B, q, D // 2, dtype=dt, device=dev),
                            "seq_pos": torch.tensor([0], dtype=torch.uint64, device=dev),
                        }
                        for i in range(c.num_hidden_layers):
                            for kv in ("key", "value"):
                                inp["%s_cache_%d" % (kv, i)] = torch.zeros(
                                    B, c.num_key_value_heads, S, D, dtype=dt, device=dev
                                )
                        axelera.axaten.ops.set_kv_cache(transformers.cache_utils.DynamicCache())
                        ins[name], outs[name] = inp, run_graph_module(gms["backbone"], inp)
                seq, total = torch.export.Dim("seq_len"), torch.export.Dim("max_seq_len")
                shapes = {
                    "inputs_embeds": {1: seq},
                    "attention_mask": {2: seq, 3: total},
                    "position_embedding_cos": {1: seq},
                    "position_embedding_sin": {1: seq},
                    "position_embedding_cos_full": {1: seq},
                    "position_embedding_sin_full": {1: seq},
                    "seq_pos": {},
                }
                for i in range(c.num_hidden_layers):
                    shapes["key_cache_%d" % i] = shapes["value_cache_%d" % i] = {2: total}
                result["backbone"] = ComponentCompileData(ins, outs, shapes)
            if "lm_head" in gms:
                ins, outs = {}, {}
                for name, q in [("lm_head_single", 1)] + [("lm_head_prefill_%d" % S, S) for S in c.compile_seq_lens]:
                    ins[name] = {"hidden_states": torch.randn(B, q, Hd, dtype=dt, device=dev)}
                    outs[name] = run_graph_module(gms["lm_head"], ins[name])
                result["lm_head"] = ComponentCompileData(ins, outs, {"hidden_states": {1: torch.export.Dim("seq_len")}})
        axelera.axaten.ops.set_kv_cache(axelera.axaten.ops.NoCache())
        return result


def config_from_plamo(ckpt, **kw):
    c = json.load(open(os.path.join(ckpt, "config.json")))
    yarn = dict(c["rope_parameters"]["full_attention"])
    return AxPlamo3Config(
        vocab_size=c["vocab_size"],
        hidden_size=c["hidden_size"],
        intermediate_size=c["intermediate_size"],
        num_hidden_layers=c["num_hidden_layers"],
        num_attention_heads=c["num_attention_heads"],
        num_key_value_heads=c["num_key_value_heads"],
        head_dim=c["head_dim"],
        rms_norm_eps=c["rms_norm_eps"],
        hidden_act="silu",
        qk_rms_norms=True,
        rope_theta=c["rope_local_theta"],
        rope_local_theta=c["rope_local_theta"],
        rope_yarn=yarn,
        sliding_window_pattern=c["sliding_window_pattern"],
        pad_token_id=c["pad_token_id"],
        bos_token_id=c["bos_token_id"],
        eos_token_id=c["eos_token_id"],
        tie_word_embeddings=False,
        dtype=torch.float32,
        **kw,
    )


def plamo_state_dict(ckpt, config):
    """The checkpoint's tensors under the SDK model's names, norm offsets folded in, fused linears split."""
    from safetensors import safe_open

    idx = json.load(open(os.path.join(ckpt, "model.safetensors.index.json")))["weight_map"]
    src = {}
    for shard in sorted(set(idx.values())):
        with safe_open(os.path.join(ckpt, shard), "pt") as f:
            for k in f.keys():
                src[k] = f.get_tensor(k).float()
    H, D = config.num_attention_heads * config.head_dim, config.num_key_value_heads * config.head_dim
    I = config.intermediate_size
    sd = {
        "embed_tokens.embedding.weight": src["model.embed_tokens.weight"],
        "lm_head.linear.weight": src["lm_head.weight"],
        "backbone.norm.weight": src["model.norm.weight"] + 1.0,
    }
    for i in range(config.num_hidden_layers):
        s, d = "model.layers.layers.%d." % i, "backbone.layers.%d." % i
        qkv = src[s + "mixer.qkv_proj.weight"]
        gu = src[s + "mlp.gate_up_proj.weight"]
        sd.update({
            d + "input_layernorm.weight": src[s + "pre_mixer_norm.weight"] + 1.0,
            d + "post_attention_norm.weight": src[s + "post_mixer_norm.weight"] + POST_MIXER_OFFSET,
            d + "post_attention_layernorm.weight": src[s + "pre_mlp_norm.weight"] + 1.0,
            d + "post_mlp_norm.weight": src[s + "post_mlp_norm.weight"] + POST_MLP_OFFSET,
            d + "self_attn.q_proj.weight": qkv[:H],
            d + "self_attn.k_proj.weight": qkv[H : H + D],
            d + "self_attn.v_proj.weight": qkv[H + D :],
            d + "self_attn.o_proj.weight": src[s + "mixer.o_proj.weight"],
            d + "self_attn.q_norm.weight": src[s + "mixer.q_norm.weight"] + 1.0,
            d + "self_attn.k_norm.weight": src[s + "mixer.k_norm.weight"] + 1.0,
            d + "mlp.gate_proj.weight": gu[:I],
            d + "mlp.up_proj.weight": gu[I:],
            d + "mlp.down_proj.weight": src[s + "mlp.down_proj.weight"],
        })
    return sd


def from_plamo(ckpt, **kw):
    config = config_from_plamo(ckpt, **kw)
    model = AxPlamo3ForCausalLM(config)
    missing, unexpected = model.load_state_dict(plamo_state_dict(ckpt, config), strict=False)
    missing = [k for k in missing if not k.endswith(("inv_freq", "inv_l", "inv_f"))]
    if missing or unexpected:
        raise ValueError("state dict mismatch: missing %s, unexpected %s" % (missing[:8], unexpected[:8]))
    return model


def check(ckpt):
    """Last-position logits of the eager SDK model against the numpy reference, on a short prompt."""
    sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "..", "hexagon-llm", "common"))
    import numpy as np
    import plamo3_reference as ref

    model = from_plamo(ckpt).eval()
    ids = [1, 3049, 291, 6513, 1048, 1312, 29404, 12, 4110, 15, 2097, 1032, 29899, 40, 2013, 299]
    with torch.no_grad():
        got = model(input_ids=torch.tensor([ids]), use_cache=True).logits[0, -1].numpy()
    want = ref.Plamo3Reference.from_checkpoint(ckpt).logits(np.array(ids))[-1]
    err = np.abs(got - want).max() / np.abs(want).max()
    print("max |logit diff| / max |logit| = %.2e; argmax %d vs %d" % (err, got.argmax(), want.argmax()))


if __name__ == "__main__":
    if sys.argv[1] == "check":
        check(sys.argv[2])
