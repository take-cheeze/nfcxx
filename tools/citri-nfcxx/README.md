# Qwen3 for citri, on nfcxx's kernels

An engine for [citri](https://github.com/kazuho/citri) (its OpenAI-compatible server and chat UI) that runs the dense Qwen3 models on a
Vulkan GPU. The kernels are CUDA source that nfcxx compiles to SPIR-V (`docs/notes/cuda-vulkan.md`).

```sh
scripts/setup-edg.sh && scripts/setup-pathb.sh      # once
ninja -C tools/pathb-ptx-emit && ninja -C tools/pathb-vulkan-emit
tools/citri-nfcxx/build.sh                          # build/libnfcllm.so; glslc and current Vulkan headers are needed
gem install citri
citri -I tools/citri-nfcxx/lib -e Qwen3/NFCXX --listen                  # downloads Qwen/Qwen3-1.7B
citri -I tools/citri-nfcxx/lib -e Qwen3/NFCXX -m DIR --listen           # a Hugging Face checkpoint directory
```

`citri -I tools/citri-nfcxx/lib -e Qwen3/NFCXX --help` lists the options. `NFCXX_VK_DEVICE=RADV` picks the GPU and `NFCXX_VK_PROFILE=1`
gives the time of each kernel at the exit.

| file | what |
|---|---|
| `src/engine.cu` | the kernels, the order they run in, the C API |
| `src/weights.cpp` | mapped safetensors, and their quantization when the model is loaded |
| `lib/citri/engine/qwen3/nfcxx.rb`, `nfcxx/` | the engine: checkpoint, tokenizer, chat template and function calls, sampling |
| `test/run.sh` | the tests, below |
| `bench.rb` | the speed of prefill and decoding, without the server |
| `dev/` | the logits of a real model against float32 ones, and the kernels' machine code |

## How it works

- **Weights.** 4 bits for the layers and 8 for the output matrix by default, in groups of 32 columns with one scale (the upper half of a
  float). They are quantized from the checkpoint at each start. The embedding stays in the file: a token needs one row.
- **A matrix product** goes by tiles of 16 rows: 64 threads share the columns, and each uses the inputs it read for all 16 rows. A prompt's
  tokens go four at a time through one kernel, so the codes are unpacked once for the four. The inner loops have `#pragma unroll`: an array
  that a loop's variable indexes is in registers, and without it RADV makes a chain of comparisons of each access.
- **Seven launches a layer**, as each waits for the one before. The queries, keys and values are one matrix, and so are the gate and what it
  gates; the norm before a product, the gate and the sum after one are in the product's kernel.
- **Attention** computes the softmax of 128 positions at a time, and keeps each part's largest score and sum, from which the last step makes
  the softmax of all. The keys and values are 16-bit floats.
- **No warp operations.** The kernels work on any subgroup size, so the tests run on Mesa's CPU device.
- **The next token** is chosen on the host from all logits, natively: 0.1 ms for Qwen3's vocabulary.
- **The prompt cache** is the one conversation on the device: a request keeps what it has in common with the one before.

## The kernels' code without the GPU

`dev/isa.sh` has RADV compile the kernels for a GPU that need not be there, and counts registers, scratch memory and instructions. For a group of 32
columns and 16 rows of 4 bits the Radeon 8060S executes, by a count over that code:

| kernel | instructions | with the loops as they were |
|---|---|---|
| one token | 1301 | 2700 |
| four tokens | 2150 | 5902 |

## Tests

`test/run.sh [CITRI_LIB]` makes two small checkpoints with random weights that the quantization keeps exactly, and compares the logits with
the numpy reference (`tools/hexagon-llm/common/llm_reference.py`). The largest error is 2e-5 of the largest logit on lavapipe. The tokenizer
is compared with Hugging Face's `tokenizers` (`test/tokens.json`) and the chat with Qwen3-1.7B's own template (`test/chat.json`).

By hand (`dev/reference.py`, then `dev/compare.rb`), with Qwen3-0.6B on lavapipe: the logits at each of 58 tokens of a short chat against the float32 reference's.

| bits, layers / output matrix | same most likely token | mean KL divergence |
|---|---|---|
| 8 / 8 | 56 of 58 | 0.0012 |
| 4 / 8 (default) | 52 of 58 | 0.15 |

## Not there yet

The next steps are in [the handoff](../../docs/notes/citri-nfcxx-handoff.md).

- Not run on a GPU: only on lavapipe, so there are no speed numbers.
- The 4-bit quantization is the plain one (the scale from the largest value), and small models feel it, as the table shows.
- Speed: the products are in 32-bit floats, without cooperative matrices or the integer dot product. The keys and values of a head are read
  once for each query that shares them, which counts in long contexts.
- Speculative decoding, more than one conversation in the cache, saved sessions, images.
