# Qwen3 for citri on Vulkan: handoff

`tools/citri-nfcxx` runs the dense Qwen3 models under [citri](https://github.com/kazuho/citri)'s server and chat UI, with kernels that
nfcxx compiles from CUDA source to SPIR-V. How it works and how to run it is in [its README](../../tools/citri-nfcxx/README.md), the Vulkan
path in [cuda-vulkan.md](cuda-vulkan.md). This note is the state on 2026-12-27 and what to do next.

**It runs on the RTX 5050** (2026-12-27, driver 620.70): the tests pass there. It has not run on the Radeon 8060S yet; all other results are from
Mesa's CPU device (lavapipe) in a container.

## On the RTX 5050

`bench.rb`, 4 / 8 bits, a prompt of 512 tokens and 64 decoded, tokens/s, the lowest and the highest of three runs:

| Model | prefill, batch 32 | prefill, batch 128 | decode |
| --- | --- | --- | --- |
| Qwen3-0.6B | 690-724 | 761-764 | 155-156 |
| Qwen3-1.7B | 296-297 | 303-304 | 82-84 |

- **Decoding leaves memory speed unused.** 1.7B's gate and what it gates (`matmul_4_1`, kGated) are some 14 MB and take 107 us: 130 GB/s, where
  the card has 320 (20 Gbit/s, 128 bits). `nvidia-smi` shows its memory half busy.
- **Prefill is short of arithmetic.** For 1.7B, 45% of the time of all kernels in the benchmark is the gated product of 4 tokens. This driver has
  no `VK_VALVE_shader_mixed_float_dot_product`; cooperative matrices are what is left to try.
- A batch of 128 is 2 to 11% faster than one of 32.
- Loading takes 1 s, and 30 s when the files are not in the page cache yet.
- A program could crash while it ended (NVIDIA's driver still compiled). #3147 fixes it in the runtime.

## What is known

| What | Result | How to repeat it |
| --- | --- | --- |
| Logits, two small random checkpoints whose weights 4 bits keep exactly | largest error 2e-5 of the largest logit | `tools/citri-nfcxx/test/run.sh` |
| Tokenizer, chat template | equal to Hugging Face's `tokenizers` and to Qwen3-1.7B's template on the fixtures | the same |
| Qwen3-0.6B, 58 tokens of a chat, 8 / 8 bits (layers / output matrix) | same most likely token as float32 at 56, mean KL divergence 0.0012 | `dev/reference.py`, `dev/compare.rb` |
| The same, 4 / 8 bits (default) | 52, 0.15 | the same |
| Choosing a token | 0.1 ms, 10 ms before it was native | `bench.rb` |
| Instructions for 32 columns and 16 rows of 4 bits on gfx1151, 1 token / 4 tokens | 1301 / 2150 (2700 / 5902 before) | `dev/isa.sh`: counted in the driver's code, not measured |

Not run: citri's download of a model (the container's proxy is in its way; `-m DIR` avoids it), the CUDA
target of the same source, more than 730 tokens of context with a real model. A function call was tested with scripted tokens, not with
what a model wrote.

## First on a GPU

1. (Done on 2026-12-27: it passes on both.) `tests/cuda/vulkan/run.sh`, on both devices. `lib/vulkan/runtime.cpp` changed (`NFCXX_VK_ANY_SUBGROUP`), and the warp kernels could not
   run in the container. On a device with subgroups of 32 nothing should differ.
2. `NFCXX_VK_DEVICE=RADV tools/citri-nfcxx/test/run.sh`: the kernels' results. The script sets `NFCXX_VK_ANY_SUBGROUP=1`, so without
   `NFCXX_VK_DEVICE` check that it did not take lavapipe.
3. The speed, with the time of each kernel. `DIR` is a checkpoint of Qwen3-1.7B:

```sh
tools/citri-nfcxx/build.sh
NFCXX_VK_DEVICE=RADV NFCXX_VK_PROFILE=1 ruby -I tools/citri-nfcxx/lib tools/citri-nfcxx/bench.rb DIR
```

A bound to compare with, estimated: a decoded token reads all weights once, about 1 GB for 1.7B at 4 bits, so 256 GB/s allow at most some
200 tokens/s on the 8060S.

## Then, by what the profile says

- **The kernels' times add up to much less than a token takes**: the launches cost. A layer has 7, each with a barrier after it. `gather`
  is not needed while the context fits one chunk of 128, and could be a part of the output product otherwise.
- **`matmul_4_1` is slow though it is not short of arithmetic** (the 8060S has some 0.2 ms of it a token): look at how the weights are read.
  A thread reads 256 bytes in a row for 16 rows.
- **`matmul_4_4` (prefill) is slow**: try `--prefill-batch 128` first. The products are in 32-bit floats. The emitter uses
  `VK_VALVE_shader_mixed_float_dot_product` (two products of halves in one instruction on AMD) for `mma.sync`; the same instruction would fit
  here. Cooperative matrices need a new operation in the emitter. The kernel uses all 256 registers, so a wider one than 4 tokens spills.
- **`attend` grows with the context**: it reads a head's keys and values once for each query that shares them, twice for 1.7B. At 4096
  tokens that is about as much memory as the weights. One block for all queries of a key would read them once.
- **Quality at 4 bits**: the scale of a group comes from its largest value, as in ggml's Q4_0. A search for the scale with the least
  error changes only `pack_group` in `src/weights.cpp`.

Later: speculative decoding, more than one conversation in the cache, models with experts.

## Traps

- **The CPU device does not show bad GPU code.** An array indexed by a loop's variable, when the loop stays a loop, became 448 selects in one
  kernel and 8704 bytes of scratch memory in another, with right results. Run `dev/isa.sh` after each change of a kernel: no scratch
  memory, few selects.
- **RADV's "Inverse Throughput" misleads.** It preferred the old products, as it guesses the trips of loops and discounts nested branches.
- **lavapipe reads past the end of a buffer** after a loop over all of it ([cuda-vulkan.md](cuda-vulkan.md)). It crashed 4 of 25 runs of the
  tests until the runtime padded the buffers. After a change of the runtime run the tests some 25 times.
- **Old packages.** Ubuntu 24.04's Vulkan headers (1.3.275) and glslc (2023.8) are too old for the runtime. conda-forge's 1.4 headers and
  shaderc work: put the headers on `CPLUS_INCLUDE_PATH` and name the compiler in `NFCXX_GLSLC`.
- **`tests/cuda/vulkan/run.sh` fails with status 134 without a usable GPU**, where its header promises to skip: the image loads before `main`.
  It did so before this work.
- `test/tokens.json` and `test/chat.json` came from `tokenizers` 0.22.1 and from the template in Qwen3-1.7B's `tokenizer_config.json`. The
  scripts that wrote them are not in the repository.
