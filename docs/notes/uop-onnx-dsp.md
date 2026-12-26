# ONNX to a Hexagon graph program in nfcxx (`scripts/uopgen/targets/onnx_dsp.rb`)

`tools/hexagon-llm` builds its cDSP programs with the tinygrad fork (`onnxsim/tinygrad`). The fork matches ONNX patterns
in its importer (`nn/onnx.py`), schedules and renders the kernels, and emits the program. The work is being split between
the two repositories that should own it:

- **onnxsim** rewrites the patterns into explicit ops. For example, an int4 `DequantizeLinear` + `MatMul` becomes
  `com.microsoft::MatMulNBits` (`onnxsim.fuse_dequantize_matmul_nbits`, onnxsim/onnxsim#2395). The codes are repacked, not
  re-quantized.
- **nfcxx** generates the code from those ops. `UopGen::OnnxDSP` reads the model (`onnx_model.rb`, a ModelProto reader in
  Ruby) and builds the kernel calls as a `DSPGraph::Capture`. `dsp_graph.rb` then emits, builds and packs the program
  (`docs/notes/uop-dsp-graph.md`).

```
onnxsim.fuse_dequantize_matmul_nbits(model)                                     # Python, onnxsim
tools/hexagon-llm/common/compile_nfcxx.rb model.onnx model.tghx [manifest.json]   # HEXAGON_SDK_ROOT, HEXAGON_TOOLCHAIN
```

`compile_nfcxx.rb` takes the same arguments as `compile_v69.sh`, so `onnx-remote-compiler --command` can call either one.

## What it supports so far

- **Graph inputs and outputs:** static shapes; float32 inputs and outputs, int64 inputs (position ids). The outputs sit back to
  back in one output region. An output named `next_X` for an input `X` (a KV cache) is recurrent state: the kernel that
  computes it writes it into `X`'s region (in place) when every other reader of `X` comes before it, so nothing is looped
  back after a run.
- **`com.microsoft::MatMulNBits`:** `bits` 4, `block_size` 128, no zero points (or all of them 8), `K % 128 == 0`,
  `N % 32 == 0`, at most 64 rows. 33 to 64 rows run as two sets of 32 over the same expanded weight tiles (`emit_hmx_q4_rows2_h`,
  3.5 MB of VTCM): PLaMo 3's five GEMMs of a layer take 3.03 ms at 32 rows, 3.77 at 48, 4.23 at 64.
  - It runs as the HMX int4 GEMM (`hmx_q4.rb`).
  - `pack_matmul_nbits` repacks the weight straight from `MatMulNBits`' bytes into the kernel's tile-major codes and fp16
    scale lanes. The result is `pack_int4_hmx`'s layout, computed a 32-column block at a time from byte strings. A
    2560 x 20480 weight takes about 20 s in Ruby.
  - The repack runs when `DSPGraph.emit` writes `blob.bin` (a region's data may be a lambda), and an initializer of 1 MB or
    more in an external data file is read from it each time it is used (`OnnxModel::Tensor#data`), so a model's weights are
    never all in memory: PLaMo 3's 1.39 GB program compiles in 0.36 GB (was 6.9 GB). `blob.bin` and the `tghx` are written
    region by region and file by file.
  - Its input and output are fp16 on the device (the fork's `GEMM_FP16`), with HVX conversions to and from the float32
    values around it. A conversion runs on the thread pool when each of the 4, 3 or 2 threads gets at least 16K elements
    and the threads divide its rows; this is the fork's `apply_threads` with its v68+ `thread_min_elems`.
- **The rest of a decoder layer** (`onnx_dsp_ops.rb`, float32 HVX kernels):
  - `Add Sub Mul Div Neg Sigmoid` with numpy broadcasting. A chain of them is one kernel: an op's result whose only reader
    is another of these ops is spliced into that op's expression, and an expression over a `MatMul`'s result becomes that
    matmul's epilogue (the KV cache update `past * keep + new @ wsel`, the scores' `* scale + mask`). A value is computed
    when anything else reads it.
  - `MatMul` (both operands computed, batch axes broadcast; `N % 32 == 0`): register tiles of up to 4 rows x 4 vectors with
    qf32 accumulators. Trailing batch axes along which the second operand is broadcast fold into the rows (the query heads
    that share a key head).
  - `RMSNormalization` and `Softmax` over the last axis, `RotaryEmbedding` (opset 23, `interleaved` 0, the whole head, `[B,
    H, S, D]`), `ArgMax` over the last axis, `Cast` of int64 to float.
  - Attention: `Softmax(q @ k * scale + mask) @ v`, where the scores' only reader is the softmax and the softmax's only
    reader is a `MatMul` with a key / value head's values (`[g, 1, n, d]`), is one kernel. Each tile of 4 query rows reads
    its mask rows and computes only the 32-key blocks any of them leaves open (a mask value above -1e6), with an `l2fetch`
    of those blocks' keys and values. The skipped keys' softmax weights would be exp(-87) (the exp's clamp), below float
    resolution beside the row's largest weight, 1. A row masked entirely takes every block, as the three kernels do. On the
    Q8B, PLaMo 3's layer (4 key heads of 6 query heads, 8 rows, 256 slots): 425 us as three kernels; fused 112 us over a
    28-key prefix, 324 us with every key open. Values per query head fall back to the three kernels.
    With 512 keys or more (a cache several sequences share), neighbouring query rows leave different blocks open, so a tile
    is one mask row's query heads over a list of that row's open blocks. PLaMo 3, 32 rows of 32 sequences over 2048 slots:
    3.95 -> 1.45 ms a layer, the same bits. The mask scan reads its result back once per 32 blocks: a scalar read of a
    vector just stored stalls, and one per block cost 0.9 ms. How the keys and values are prefetched matters as much: a mask row
    is scanned once for all its key heads, a head's keys are fetched just before they are used, its values once the scores are
    done, and no fetch is started while another still runs (one head ahead: 1.21 ms; this way 0.75, at 1920 slots). A cache
    length that is a power of two puts every key row in the same few L2 sets: 1.45 ms at 2048 slots, 1.05 at 1920 with the
    same kernel. So use another multiple of 32.
    `--kv16` (`compile(..., kv16: true)`): the caches are states only the fused attention reads and only slot scatters write, so
    they can take the kernel's own layout: keys `[g, n / 32, k / 2, 32, 2]` and values `[g, n / 2, d, 2]` in fp16, whose pairs
    `Q6_Vsf_vdmpyacc_VsfVhfVhf` multiplies and adds straight into IEEE float32. 64 rows over 4224 slots: attention 1.93 -> 0.71 ms,
    the cache writes 0.55 -> 0.15 ms. That instruction needs `hvx-ieee-fp`, which gives the qf32 kernels wrong results when it is
    set for the whole file: a `#pragma clang attribute` turns it on around this kernel and its helpers only (helpers outside it
    are not inlined). The compile refuses caches with other readers, fewer than 512 slots, or a host that would have to know the layout.
  - `ScatterElements` (reduction none) and `Expand`, element by element. A scatter that makes a state's next value writes
    only the updated elements into the state's region (the node itself may read the state): a KV cache's new rows instead of
    `past * keep + new @ wsel` over the whole cache (89 us a layer's write for PLaMo 3's 256 slots, 30 us as a scatter).
    When the indices are an `Expand` of a 1-D list of slots along the scatter's axis, the kernel reads the list itself and
    copies whole runs; other indices are expanded and take the element loop.
  - `Split` of an int4 GEMM's fp16 product along its rows, when only elementwise ops read the parts and only int4 GEMMs read
    the result: one fp16 -> fp16 kernel reads the parts in place (PLaMo 3's `gate | up`). Any other reader gets float32 copies.
  - `TopK` over the last axis, the indices only: float bits compared as integers, k max / min pairs a lane, then a second pass
    for the elements at or above the k-th largest (24 x 107520, k = 4: 0.46 ms). `ArgMax` of an fp16 product is its k = 1. `Concat` along the leading axis.
  - The elementwise vector loop unrolls by 4: an exp or reciprocal is a long chain of dependent qf32 ops, and four
    independent vectors interleave (PLaMo 3's SiLU * up over 8 x 10240: 179 -> 95 us).
  - Norms and elementwise kernels over more than 256 KB fetch their next row (short rows: 8 KB of them) into the L2 while they
    compute this one. 64 x 2560: rms 270 -> 146 us, residual add 261 -> 136 us, the same bits.
  - `Transpose` and `Split` as copies; `Reshape Unsqueeze Squeeze Flatten Identity` as views.
  - A kernel whose work is at least 8K elements splits its rows over the program's 4-thread pool.
  - HVX has no float division, square root or exp: a reciprocal is a bit estimate and three Newton steps, 1/sqrt the same
    with four, exp is 2^n times a degree-7 polynomial. These run in qf32 with IEEE operands at every multiply: v68's qf32
    `vmpy` loses precision on the unnormalized result of a qf32 add or subtract (a sigmoid came out 0.81 for 0.74 before).
    The relative error is about 3e-6 against float32.
  - A qf32 add or subtract is not exact even on integers: `x + 0 * 1` comes back -0.9999999 for -1 and 1.0000001 for 1
    (measured on the Q8B). `Cast` float -> int64 therefore takes a value within 8 units in the last place of an integer as
    that integer and truncates the rest; plain truncation turned the `--loop` graph's padding position -1 into 0 (its rows
    then wrote cache slot 0) and could turn a token id into its neighbour.

Any other op stops the compile with the op's name.

### PLaMo 3 with nfcxx alone

`tools/hexagon-llm/plamo3/export_q8b.py --std` writes the decoder in standard ops: int4 `DequantizeLinear` (block 128, axis
0) + `MatMul`, `RMSNormalization`, `RotaryEmbedding`, `Softmax` and one `ArgMax` for the head (opset 23), with the cache
written first (the default form). `onnxsim.fuse_dequantize_matmul_nbits` makes the `MatMulNBits`, and `compile_nfcxx.rb`
builds each chunk; the tinygrad fork is not involved. The inputs and outputs are the same as the fork's programs, so
`run_q8b.py` runs either.

One layer (8 rows, 256 slots) on the Q8B against onnxruntime with its graph optimizations off (its own
`DequantizeLinear` + `MatMul` fusion runs with lower precision): relative error 3.3e-4 for the hidden state and 4.6e-4 / 5.5e-4
for the caches, the fork's level (fp16 GEMM inputs). Kernel time per layer (2026-12-10):

| | int4 GEMMs | the rest |
|---|---:|---:|
| the fork (write-first form, #2409) | ~2.4 ms | 0.74 ms |
| nfcxx: one kernel per op | 2.6 ms | 5.26 ms |
| + fused expressions and epilogues, pool threads | 2.6 | 1.28 |
| + qf32 accumulation in the matmuls | 2.4 | 0.89 |

What is left in the rest: the attention products (QK 0.12 ms, PV 0.16 ms; the fork uses HMX fp16), SiLU (0.18 ms, float32
exp and reciprocal on 81920 elements), the two cache writes (0.15 ms: the whole 2 x 512 KB cache is rewritten to place 8
rows; a scatter would write only those).

`tests/uop/hexagon_graph/test_onnx_dsp_layer.rb` checks the lowering of a tiny layer and head (fixture from
`mk_layer_fixture.py`): the kernels it picks, the dataflow, the in-place caches, the output layout and program lines, and
with `CLANG` set that every kernel compiles for v68 HVX. The values are checked on the board: qemu does not run HVX qf32.

## Convolutional models

`scripts/uopgen/targets/onnx_dsp_conv.rb` (2026-12-25). Models from onnxmodelzoo, simplified by onnxsim and compiled by
`compile_nfcxx.rb` with nothing written for them, on a Q8B (V68), float32 input, against onnxruntime in float32 on 200 or 300 Imagenette images.
"First version" is the same path before the work under "What made them faster":

| | first version | time on the DSP | same class as float32 | top-1 of 1000, DSP / float32 |
|---|---:|---:|---:|---:|
| ResNet-18 | 4.1 ms | 2.0 ms | 300 of 300 | 235 / 235 |
| ResNet-18, a batch of 4 | 12.2 ms | 6.9 ms | 300 of 300 | 235 / 235 |
| MobileNetV2 1.0 | 4.6 ms | 1.4 ms | 300 of 300 | 240 / 240 |
| ResNet-50 | 7.2 ms | 3.9 ms | 300 of 300 | 261 / 261 |
| ResNet-50-D (average pools) | 8.2 ms | 4.3 ms | 200 of 200 | 174 / 174 |
| ResNeXt-50-D 32x4d (32 groups) | 9.3 ms | 5.2 ms | 200 of 200 | 180 / 180 |
| ShuffleNetV2 1.0 | 2.6 ms | 1.1 ms | 299 of 300 | 241 / 241 |
| MobileNetV3-Large 1.0 | 5.2 ms | 1.8 ms | 300 of 300 | 254 / 254 |
| EfficientNet-B0 | 9.9 ms | 2.4 ms | 300 of 300 | 256 / 256 |
| DenseNet-121 | 11.2 ms | 4.0 ms | 200 of 200 | 161 / 161 |
| DeiT-Tiny | 7.7 ms | 2.2 ms | 300 of 300 | 230 / 230 |

- **Feature maps** are fp16, a pixel's channels side by side in blocks of 32. Two pixels are a vector, and an HMX tile's rows are one
  shuffle away.
- **A convolution is a matrix product**: 32 output pixels a tile, the kernel's taps times the input's channel blocks as its inputs. It
  runs in steps: while the HMX does one, the other threads bring in the operands of the next and write out the last one's result.
  A Relu, a Clip from 0 and the Add of a residual are part of the writing.
- **The first layer** has 3 channels, so its kernel's columns become channels too (7 x 3 = 21): 4.4 -> 1.2 ms for ResNet-18's.
- **Depthwise convolutions and pools** run on the HVX threads.
- **Groups**: an output block (32 channels) reads the input blocks its groups span: one for ResNeXt's.
- **A batch** is more pixels: a plane holds one image after another, so a tile may span two.
- **Views** (`onnx_dsp_views.rb`): Reshape, Transpose, Slice, Split, Squeeze, Gather by constants and Concat along the channels only note where
  a tensor's elements lie in the maps. A channel shuffle is then one selection of channels, and a DenseNet's Concat is read block by block by
  the kernel that follows it. Only a shape that mixes channels and pixels in one axis goes through float32.
- **Elementwise ops** (`onnx_dsp_maps.rb`) are joined into one expression and computed when something else reads it: Concat,
  BatchNormalization and Relu are one kernel. Operands may be maps, a value a channel, or one pixel an image (squeeze and excite).
- **A transformer's [N, tokens, C]** is a map whose pixels are the tokens. An attention's heads are ranges of its channels, and each head's
  products run on the HMX with one computed matrix as the weights. LayerNormalization and Softmax run over a pixel's channels.
- **Patches** (a stride equal to the kernel, a transformer's first layer): a patch's numbers become one pixel's channels, then a 1x1 product.

### What made them faster

- **Maps in the VTCM between kernels.** `dsp_graph.rb` places regions there by their lifetimes if every kernel that touches one allows it
  (`/* vtcm-access: .. */`). The HMX's own pool is 3 MB of the 8; 2 to 3.5 MB measure the same.
- **Results over operands** (`OnnxDSP.in_place`): an elementwise kernel, or a convolution's residual, writes into an operand nothing reads again.
- **Functions by vgather.** sigmoid, exp, Gelu and expressions with them are a table of all 65536 fp16 values, made once a program and loaded
  into the VTCM once a run. A table must not cross a 128 KB page (`/* vtcm-page: .. */`). Lanes past a map's last channel all hold the same
  number, and 64 reads of one bank take as many turns: they get other indices (144 channels: 123 -> 57 us; 33 since a thread starts 16 gathers before it reads the first). Without VTCM the kernel computes.
- **Operands of a product.** Preparing them was index arithmetic, not copying: about 480 cycles a tile. The runs of pixels are now found once
  a job. Weights come by user DMA (DDR to VTCM 23 GB/s; l2fetch and three threads 14), so the threads have the maps to themselves.
- **Tiles of whole rows** (`OnnxDSPConv::Slide`). A tile of 32 pixels in raster order needs its operands made for every tap. A tile that holds
  whole output rows (56 pixels: two tiles a row; 14: rows r and r + 7 in one) has the operands of the tile a row lower but for one input
  row, so a 3x3 kernel's operands lie once in the VTCM, `[tile column][input row][dx][block]`, and an output's 36 tiles are a window that slides down. The
  weights are `[tap][block]` then. It costs the lanes past a row's end; the planner takes the cheaper way (one image, no dilation, one group).
  DenseNet's 128 x 56 x 56 -> 32: 153 -> 89 us.
- **Rows side by side.** A depthwise convolution interleaves two rows of its window (8 bits: four) and multiplies pairs (quadruples) of taps at
  once, a pixel a vector. A max pool takes the rows' maximum first.
- **16-bit arithmetic** in Softmax, LayerNormalization and `x * k + b` within bounds (`Maps.linear`: BatchNormalization with its Relu).
- **Shuffles in registers.** A transpose's five shuffle steps over an array of vectors, stored and loaded again each step, took 20 cycles a shuffle.
  Three steps of 8 vectors and two of 4 with everything in registers (`OnnxDSPConv.turn`): the first layer's input 250 -> 100 us, a
  197 x 197 matrix's transpose 50 -> 4 us.
- **The thread pool polls** for about 50 us before it sleeps on a futex; two qurt barriers cost 4 us a call. Language models and Looped ConvNeXt
  give the same bits in the same time as before.

Traps: `Q6_Vhf_vcvt_VsfVsf(a, b)` puts a in the even lanes, the opposite of `Q6_Vhf_equals_Wqf32(Q6_W_vcombine_VV(hi, lo))`. An emulator
written from the wrong assumption agreed with the wrong kernel; only the board showed it.

What did not help: rows of a depthwise kernel in the VTCM instead of the stack (6 %; a branch a pixel in the loop that made them was the cost,
packets and not memory being what the threads run out of), small products on one thread (slower).

What is left (us a run): convolutions whose time is reading their weights from the DDR (512 x 7 x 7 -> 512: 210 for 4.6 MB), EfficientNet's
depthwise 730 and maps 560, DeiT's softmax 390 (36 calls, one a head) and norms 275, DenseNet's maps 1100.

### Quantized to 8 bits

A model with QuantizeLinear / DequantizeLinear pairs (onnxruntime's `quantize_static` with `QuantFormat.QDQ`; uint8 or int8 maps, int8
weights with one scale or one an output) runs in uint8 (`onnx_dsp_conv8.rb`). Against onnxruntime with the same quantized model, 100 to 300 images:

| | first version | time on the DSP | in fp16 | same class | top-1 of 1000, DSP / onnxruntime |
|---|---:|---:|---:|---:|---:|
| ResNet-18 | 2.9 ms | 1.1 ms | 2.0 ms | 296 of 300 | 236 / 238 |
| MobileNetV2 1.0 (onnxmodelzoo's) | 4.0 ms | 1.0 ms | 1.4 ms | 273 of 300 | 235 / 233 |
| ResNet-50 | 5.6 ms | 2.2 ms | 3.9 ms | 295 of 300 | 260 / 258 |
| ShuffleNetV2 1.0 | 2.2 ms | 0.83 ms | 1.1 ms | 287 of 300 | 238 / 242 |
| MobileNetV3-Large 1.0 | 4.9 ms | 1.7 ms | 1.8 ms | 179 of 200 | 163 / 161 |
| DeiT-Tiny | 6.1 ms | 2.8 ms | 2.2 ms | 179 of 200 | 148 / 149 |
| EfficientNet-B0 | 8.6 ms | 3.5 ms | 2.4 ms | 98 of 150 | 53 / 49 |
| DenseNet-121 | 9.3 ms | 4.8 ms | 4.0 ms | 53 of 100 | 15 / 14 |

The last three are now faster in fp16: their softmax, products of maps and Concats of other scales go through fp16 and back.

onnxruntime with and without its graph optimizations gives this MobileNetV2 the same class for 139 of 150 images (141 for MobileNetV3, 139 for DeiT,
130 for EfficientNet, 131 for DenseNet): their layers amplify a difference of one step. This quantization also ruins the last two (they are
right for about 5 of 6 images in float32), so their rows say nothing about use. Each layer alone, from onnxruntime's inputs, is exact or within
1 step for the first 22 of both.

- **The HMX** multiplies 64 pixels x 32 uint8 inputs by 32 int8 weights for each of 32 outputs in 8.0 ns (fp16: 32 pixels in 12.1 ns).
  It scales the sums to 8 bits by a table; the scale has 11 bits, so 2 % of the results are off by 1 and none by more.
- **On the HVX**: depthwise convolutions, Add and MaxPool. An expression of one map (sigmoid, hard swish, Gelu) is a table of 256 bytes, a Concat of
  parts with other scales a table a part; products of maps are computed in float and rounded once. The rest (means, softmax, products of two
  computed matrices, average pools, a Relu alone, an Add that something reads
  before it is quantized) is done in fp16 between two conversions.
- **Traps**: a qf32 sum loses the last bit of a float, so rounding to an integer needs fraction bits to spare; the difference of two close
  fp16 values in qf16 loses its low bits. 1 / (1 + exp(-x)) was garbage below x = -87, where the reciprocal's first estimate is negative.

`tests/uop/hexagon_graph/test_onnx_dsp_conv.rb` and `test_onnx_dsp_maps.rb` compile whole programs for the host, with the HVX intrinsics and the HMX written in C, and
compare them with the ops done plainly.

## Checked against the fork

The kernels and their sources are written the way the fork's renderer writes them for these ops. For the same model, nfcxx
gives the same capture as the fork's `examples/dsp_graph_onnx.py` with `ONNX_Q4_HMX=1 GEMM_FP16=1 HMX=1 HMX_VTCM_KB=3072`:
the same calls, kernel sources, arguments, thread counts, weight bytes and program lines. nfcxx reads the `MatMulNBits`
form and the fork reads its own pattern.

The one difference is between two chained GEMMs. The fork's fp32 round trip of the product becomes an fp16 copy kernel,
while nfcxx passes the product on directly.

- **`tests/uop/hexagon_graph/test_onnx_dsp.rb`** (122 checks) covers four models. Its fixture,
  `fixtures/onnx_dsp.json.gz`, is made by `mk_onnx_fixture.py` with the fork and onnxsim:
  - 8 x 256 x 512;
  - 8 x 10240 x 64, whose input conversion is threaded;
  - a [1, 4, 256] input;
  - a chain of two GEMMs, with the fork's copy taken out before comparing.

  The test also checks the repack against `hmx_q4.rb`'s `pack_int4_hmx`, the reader, and the refusals.
- **On the Q8B (2026-12-09):** for 8 x 256 x 512, 8 x 2560 x 2560, 8 x 10240 x 2560 and 8 x 2560 x 20480, the emitted
  `graph.h`, `k<n>.c`, `blob.bin` and the kernel objects are identical to the fork's. The 8 x 256 x 512 artifact is identical
  byte for byte. For the others, only the linked `tg_graph.so` differs: `hexagon-link` doesn't reproduce its own output
  (relinking the same objects twice gives different bytes). On the board both programs give bit-identical outputs. Their
  kernel times are the same within noise: 1.42 and 1.43 ms for 8 x 2560 x 20480, 0.61 ms for 8 x 10240 x 2560.

## Next

- Qwen3 and Llama compile through `tools/hexagon-llm/common/decoder_onnx.py` (2026-12-25); drop the fork path (`compile_v69.sh`)
  from `tools/hexagon-llm`.
- Matrices whose inputs are not a multiple of 128 (pad the codes and the operand) or are more than 10240 (split the product).
- Make the rest of the layer faster than the fork's: the attention products on the HMX, a KV cache scatter in place of the
  one-hot write, fp16 values between the GEMMs and the elementwise code.
- The heads of an attention as one call each for scores, softmax and values, instead of one a head.
