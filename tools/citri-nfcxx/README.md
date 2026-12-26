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

## How it works

- **Weights.** 4 bits for the layers and 8 for the output matrix by default, in groups of 32 columns with one scale (the upper half of a
  float). They are quantized from the checkpoint at each start. The embedding stays in the file: a token needs one row.
- **A matrix product** goes by tiles of 16 rows: 64 threads share the columns, and each uses the inputs it read for all 16 rows. A prompt's
  tokens go four at a time through one kernel, so the codes are unpacked once for the four.
- **Attention** computes the softmax of 128 positions at a time, and keeps each part's largest score and sum, from which the last step makes
  the softmax of all. The keys and values are 16-bit floats.
- **No warp operations.** The kernels work on any subgroup size, so the tests run on Mesa's CPU device.
- **The prompt cache** is the one conversation on the device: a request keeps what it has in common with the one before.

## Tests

`test/run.sh [CITRI_LIB]` makes two small checkpoints with random weights that the quantization keeps exactly, and compares the logits with
the numpy reference (`tools/hexagon-llm/common/llm_reference.py`). The largest error is 2e-5 of the largest logit on lavapipe. The tokenizer
is compared with Hugging Face's `tokenizers` (`test/tokens.json`) and the chat with Qwen3-1.7B's own template (`test/chat.json`).

By hand, with Qwen3-0.6B on lavapipe: the logits at each of 58 tokens of a short chat against the float32 reference's.

| bits, layers / output matrix | same most likely token | mean KL divergence |
|---|---|---|
| 8 / 8 | 56 of 58 | 0.0013 |
| 4 / 8 (default) | 52 of 58 | 0.15 |

## Not there yet

- Not run on a GPU: only on lavapipe, so there are no speed numbers.
- The 4-bit quantization is the plain one (the scale from the largest value), and small models feel it, as the table shows.
- Speed: a layer is about 19 launches with a barrier after each, products are in floats without cooperative matrices, and the logits go to
  the host for sampling.
- Speculative decoding, more than one conversation in the cache, saved sessions, images.
