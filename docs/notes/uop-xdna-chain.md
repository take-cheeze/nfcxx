# Planner of multi-row transformer launches on XDNA2 (`UopGen::XdnaChain`)

`scripts/uopgen/targets/xdna_chain.rb` turns an op list into a plan (JSON) that `tools/xdna-llm/rows_design.py` builds
with IRON and runs. It replaces the sizes, the core loop and the DDR transfers that were written by hand for PLaMo 3.

## A launch

NT tokens (16 or 32) go through a list of ops. All 32 cores split every matrix by rows. A core keeps its own rows of the
residual stream; every other value goes through DDR and is broadcast.

| op | |
|---|---|
| `[:matmul, name, k, n]` | x `[k]` -> `[n]`, int4 or int8 weights (the spec's `bits`) with a scale a row |
| `[:residual, gain]` | stream += rmsnorm(x) * gain |
| `[:add]` | stream += x |
| `[:norm, gain]` | x = rmsnorm(stream) * gain |
| `[:swiglu]` | x = silu(first half) * second half |
| `[:output]` | x goes to the host |

A spec is `{hid:, input:, gains:, kinds: {name => ops}}`: `input` is the width of the host's input (the first matmul's),
`gains` how many gain vectors a core keeps, `bits` 4 or 8, `eps` the norms'. It is a name in `SPECS`, a
JSON file, or a pre-norm decoder's Hugging Face `config.json` or ONNX graph (both int8):

```
ruby scripts/uopgen/targets/xdna_chain.rb plamo3 16 > plan.json
```

## Steps

- **`lower`** folds the ops into records: at most one matmul, then residual or add, norm, swiglu, output, in this order.
- **`layouts`** tries input slices of 512, 256 and 128 columns, gives the accumulators what is left of a core's 64 KB, and
  splits a matrix that does not fit them into parts, its input broadcast again for each. A time model picks the slice.
- **`config`** is the op table of the records. The cores' program reads it from the launch's config piece and is the same
  for every op list, so a build's kinds share one xclbin.
- **`steps`** derives the DDR transfers in groups; a group starts when the one before has finished.

For PLaMo 3 it finds what was written by hand: 512 columns, gate_up in 2 parts and the LM head in 10 for 16 rows; 256, 4
and 21 for 32. The results are the same bits at the same speed, and the core program is 2-2.7 KB smaller.

## Other models

`tools/xdna-llm/decoder_xdna.py` runs Qwen3 and Llama, from a checkpoint's `config.json` or from an ONNX file. Beside what
PLaMo 3 uses they need the `add` op and int8 weights (one int4 scale a row is too coarse for Qwen3:
`tools/hexagon-llm/qwen3/README.md`). 224 teacher-forced tokens of one text, 16 rows a pass:

| | from | weights | reference | top-1 as it | perplexity (its) | a pass |
|---|---|---|---|---|---|---|
| Qwen3-0.6B | checkpoint | 601 MB | float32 | 95.1% | 6.202 (6.027) | 16.4 ms |
| Qwen3-1.7B | checkpoint | 1735 MB | float32 | 98.2% | 4.776 (4.654) | 37.6 ms |
| Qwen3-0.6B | ONNX, fp16 | 603 MB | onnxruntime | 94.2% | 6.201 (6.024) | 16.1 ms |
| Llama-3.2-1B-Instruct | ONNX, fp16 | 1247 MB | onnxruntime | 96.0% | 6.344 (6.361) | 26.0 ms |

The pass times are single runs on a shared machine; under more load a 0.6B pass took 22-26 ms.

### ONNX

`xdna_chain_onnx.rb` reads the form of ONNX Runtime GenAI's exporter (onnx-community's `model.onnx` and `model_fp16.onnx`):
one `GroupQueryAttention` a layer, `SimplifiedLayerNormalization` alone or fused with the add before it. It follows the
residual stream from the embedding to the logits and gives the spec and, in the plan's `model`, the names of the weights and
the attention's shape. For Qwen3-0.6B the spec is the one from `config.json`.

An op, attribute, shape or reader that it does not know on this way is an error, and so is any other node that reads what
the layers compute. What the masks compute is not looked at: the runner has one text without padding.

It does not read quantized graphs (`MatMulNBits`), biases, exports with the attention spelled out in basic ops
(`tools/hexagon-llm/qwen3/export_blocks.py`), or mixtures of experts.

## Limits

- The runner's attention: heads of 128 or 64, q/k norms with eps 1e-6 or none.
- A Llama checkpoint with `rope_scaling` only runs from its ONNX file, which has the tables.

- The kernels are still written by hand (`tools/xdna-llm/kernels/rows_chain.cc`): rmsnorm, SiLU and the int4/int8 GEMM only.
- The widths must be multiples of 512 (32 cores x 16 rows), and of the slice for a matmul's input.
- The first op may use the host's input; attention stays on the host, between launches.
- 8 records and one residual stream a launch. PLaMo 3 does not fit with 64 tokens.
- Whether the program fits its 16 KB, and the stack, is only known when IRON builds it.
- The time model is the weight stream plus the cores' element-wise work. It is 2-12% low for whole layers, and misses the
  ~150 us of synchronisation that dominate a launch with one small matrix.

`tests/uop/xdna/run_chain.sh` checks the sizes, walks the plans of several specs (a transfer may only read what was written,
the cores take and give exactly what is moved) and what is refused; for ONNX, graphs in both models' form and 25 changes
to them that must not pass.
