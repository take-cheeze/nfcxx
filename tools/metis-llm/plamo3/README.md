# PLaMo 3 Translate 2B on the Axelera Metis 113m (Voyager SDK 1.9, `axelera.transformers`)

The SDK's LLM path compiles Llama/Qwen3-style decoders: the backbone (all decoder layers, int8 SmoothQuant weights,
static KV cache) runs on the card; the embedding and the LM head run on the host. `plamo3_ax.py` maps PLaMo 3 onto it
(see its docstring for the four norms, the two RoPE tables and the fused projections).

```sh
python plamo3_ax.py check CHECKPOINT                    # eager SDK model vs the numpy reference (float)
python build.py CHECKPOINT CALIB.jsonl OUT --device cpu --num-cal 128   # PTQ + compile for METIS, max_seq_len 512
TOKENIZER_PYTHON=... python run_metis.py CHECKPOINT OUT --text "今日はとても良い天気なので、公園を散歩しました。"
```

`CALIB.jsonl` rows are `{"ids": [...]}` in PLaMo's translate-prompt format (we used Medusa's generated set). The float
model is 11 GB: PTQ runs on the CPU (~4 min with 128 samples), the compile takes ~16 min and 33 GB of RAM, so build on
a large host and copy `OUT` (without `quantized_model/`) to the machine with the card. `TOKENIZER_PYTHON` names a Python
with the tokenizer's dependencies (numba).

Things the SDK did not do for us:

- **`dtype=torch.float32` in the config.** Without it the default causal mask fails (`finfo(None)`).
- **`export_components_to_graph_modules()` before `optimize()`.** `from_pretrained` does it for the SDK's own models.
- **Two RoPE inputs.** The card's rotary op takes its cos/sin table in f32 only, and the compiler makes any op between a
  graph input and it f16, a slice included. So the local and the full layers' tables are separate backbone inputs, and
  `_SplitRope` splits the host's table in front of the backbone (the SDK's forward is reused).
- **A slim `model.axm`.** The compiled archive is 11.7 GB, 9.3 GB of it the float32 matrices from before int8 folding,
  which the program does not reference. `build.py` drops them (2.4 GB left; `--keep-float` keeps them). The members must
  be written whole: the runtime's loader rejects zip entries with data descriptors.

## Results (Metis 113m on a Core 3 304 host, 6 GB, PCIe Gen3 x2)

Greedy output matches the float reference token for token on the test sentence ("The weather is very nice today, so I
took a walk in the park."); the fake-quantized model on the host gives the same tokens.

| | ms |
|---|---|
| decode, a token | 220 |
| -- backbone on the card | 175 |
| -- LM head on the host (107520 x 2560, fp32) | 41 |
| prefill (padded to 512) | 1966 |

The backbone reads 2.4 GB of int8 weights a token: 175 ms is ~14 GB/s, compute is idle.
