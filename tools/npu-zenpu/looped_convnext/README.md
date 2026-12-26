# Looped ConvNeXt V2 on the Intel NPU

[Looped ConvNeXt](https://arxiv.org/abs/2612.37755) applies each stage's blocks several times with the same weights. This
runs the paper's ImageNet [checkpoints](https://huggingface.co/Looped-ConvNeXt/Recognition) through the NPU driver alone
(`../zenpu.py`, `../ov_ir.py`): `export.py` writes the ONNX graph from a checkpoint, `run.py` builds, times and checks it.

```sh
python run.py build Recog-LC-U4-raw u4.blob --calib DATA/calib                            # the same function
python run.py build Recog-LC-U4-raw u4f.blob --calib DATA/calib --freeze --keep 0.0@3     # GRN scales frozen
python run.py bench u4.blob u4f.blob
python run.py accuracy DATA/val u4.blob u4f.blob --per-class 4
```

DATA/x/LABEL/*.jpg: here ImageNetV2 (matched frequency), image 10 of every class to calibrate and images 1-4 for top-1.
NPU 5020, driver 1.38, batch 1, 2026-12-25. Latency: medians of alternating runs, a session's own (they move by up to 5 %
between sessions; `plain` and `int8` are from an earlier one). Top-1: 4000 images, standard error 0.7 points, less between
two forms on the same images. ImageNetV2 is harder than ImageNet's validation set.

| form | LC-U4 (4,4,4,4 passes) | top-1 | LC-11.9 (1,1,3,3 passes) | top-1 |
|---|---|---|---|---|
| `plain`: as PyTorch exports it | 36.2 ms | | 13.0 ms | |
| `fp16`: the same function, rewritten | 13.5 ms | 70.25 | 5.7 ms | 69.38 |
| `int8`: and int8 weights | 13.0 ms | | 5.8 ms | |
| `best`: and some activations in uint8 | **10.5 ms** | 70.08 | **4.6 ms** | 69.05 |
| `best --freeze --keep 0.0@3` | **7.1 ms** | 69.80 | | |
| `best --freeze` | **6.9 ms** | 69.25 | **3.6 ms** | 68.03 |

At 2 operations a MAC, LC-U4 does 1.9 TOPS as `best` and 2.8 frozen (LC-11.9: 2.0 and 2.5), of a peak of 7.8 in fp16 and 15.6
in int8.

**Frozen GRN** (`--freeze`) changes the function: in stages 1 and 2, GRN's response Nx becomes its mean over the calibration
images, a constant for each block and pass. The norm goes away, the scale moves into the second linear layer's weights (a copy
a pass), and GELU's output can be uint8, so that layer runs in int8. LC-U4, 2000 images, `best` 71.00 % and 10.6 ms:

- Stages 1 and 2 frozen, 7.6 ms; and uint8 GELU outputs, 6.9 ms, 69.6 %. GELU's input in uint8 too: slower (7.75).
- One GRN kept, stage 1's first block in its last pass (0.0@3): 7.2 ms, 70.7 %. It was chosen on these images; on 2000 others it
  had 69.45 % against 69.25 for `best`. Keeping that block's four passes, or all blocks' last passes: slower, no better.
- In stage 3 or 4 the response depends on the image too much: frozen alone (fp16), 71.2 -> 66.9 and 61.9 % on 1000 images.
- The first pass's response for the later passes, corrected by the mean drift: worse than constants, and slower.

**Distilled, with constant norms** (`distil.py`, `run.py build --distilled`). A constant 1 / sigma for LayerNorm moves all of it
into the first linear layer; with GRN constant too, a block is a depthwise convolution, two 1x1 ones and GELU, and nothing else
needs fp16. Without training that breaks the model (constants in LC-11.9's stage 1 alone: its own class on 48 % of the images).
The copy learns from the original's logits, without labels, on 15683 ImageNetV2 images (all three variants, less the 4000 of
the test by content, and 1000 held out); an RTX 5050 took 15-70 minutes.

| int8 and uint8 (a session's times move by up to 5 %) | constant | ms | top-1 |
|---|---|---|---|
| LC-11.9 `best` | | 4.5-4.8 | 69.05 |
| LC-11.9 distilled | GRN in stages 1-2 | 3.76 | 68.85 |
| LC-11.9 distilled | GRN in stages 1-3 | **3.14** | 68.80 |
| LC-11.9 distilled | GRN in all stages | 2.73 | 67.58 |
| LC-11.9 distilled | GRN and LayerNorm in all stages | **1.93** | 66.50 |
| LC-U4 `best` | | 11.0 | 70.08 |
| LC-U4 distilled | GRN and LayerNorm in all stages | 4.40 | 67.12 |

LC-11.9 does 4.6 TOPS then, 59 % of the fp16 peak and 30 % of the int8 one. LC-U4's copy is no better than LC-11.9 as it is
(the same time, 2 points less). GRN in stages 1-3 is nearly free once trained. Quantization costs 0.2-0.8 points of
these, the constants the rest; the training loss went on falling when the held-out one did not, so more images should help.

```sh
python distil.py Recog-LC-11.9-Recovery-raw TRAIN lc.npz --grn 123 --ln '' --rate 1e-4 --minutes 18
# all norms: --rate 2e-4 --minutes 40; LC-U4: also --batch 24 --remat 2 --minutes 70
python run.py build Recog-LC-11.9-Recovery-raw lc.blob --calib DATA/calib --distilled lc.npz
```

An earlier fp16 build of LC-U4, with the same operators up to where the norms' constants sit, picked onnxruntime's float32
class on all 200 images compared.

- **NCHW with 1x1 convolutions**, not MatMul on channels-last maps: 36 -> 14 ms, most of the gain.
- **GRN's norm as depthwise averages** of y * y (8x8 then 7x7 for a 56x56 map) instead of ReduceL2: -0.6 ms. ReduceL2 was
  4.1 of LC-U4's 14.4 ms. The mean in place of the sum changes nothing: GRN divides by the norms' average.
- **int8 weights**, one scale an output channel: -0.4 ms and 14 MB less.
- **uint8 inputs of the 7x7 depthwise convolutions**, a range for every pass of every block: -1.5 ms.
- **LayerNorm on the DPU** at 96 and 192 channels: centering as a 1x1 convolution, the variance as another, and only 1 / sqrt
  of a one-channel map on SHAVE: -0.4 ms with int8. At 384 and 768 channels too, a logit is off by 1.9 (of 9) in fp16.
- **uint8 inputs of three 1x1 convolutions**: the second of stage 3's blocks (GRN's output, -0.3 ms) and the first of stage 2's
  and 3's (LayerNorm's output, -0.35 ms). A 1x1 convolution runs twice as fast on uint8 as on fp16 (2900 against 1470 MACs a
  trace unit), but the values come from fp16 operators and the conversion costs about as much elsewhere: in stage 1 the first
  one loses 0.35 ms and the second gains nothing beside stage 3's, in stage 2 the second loses, in stage 4 neither matters.

**The loop.** The graph is unrolled. One blob a stage pass, run r times in one submit (`zenpu.Sequence`), gives bit-equal
outputs and takes 15 MB instead of 23, but 14.9 ms instead of 13.4 (int8 weights): worth it only if blob size matters.

**Tried, no gain** (LC-U4):

- uint8 inputs of all the 1x1 convolutions, with LayerNorm on SHAVE: each conversion costs more than the int8 multiply saves
  (all of them quantized: 12.9 ms, against 12.1 for the depthwise ones alone).
- GRN's channel scale applied to the second linear layer's weights instead of the activations: 30 ms; the compiler
  expands the weights.
- The norm as a [C, 1, N] x [C, N, 1] MatMul: 1.3-6.4 ms a block, against 0.3-0.5.
- Folding LayerNorm's scale and bias and GRN's beta into the linear layers (before a uint8 input too); tanh GELU; LayerNorm
  from ReduceMean; `optimization-level=2`; turbo: the same time. GELU costs nothing measurable.

**Memory traffic** (task traces of `best` before LayerNorm's outputs were uint8, no GRN frozen; shares of the trace's
span). An image moves about 220 MB between DRAM and the 1.5 MB on chip, 25 MB of it weights. The largest part is the 4x wide
map of stages 1 and 2 (2.4 and 1.2 MB): written once and read twice,
for GRN's norm and for its scaling. But transfers hold the DPU up for only 16 % of the time, and cutting them does not pay:

| LC-U4 | DRAM traffic | DPU busy | DPU waiting for a transfer | DPU and DMA idle | ms |
|---|---|---|---|---|---|
| LayerNorm on SHAVE, no uint8 1x1 inputs | 220 MB | 66 % | 16 % | 18 % | 12.1 |
| that, stage 1's norm in 4 strips, the map recomputed | 145 MB | 72 % | 11 % | 17 % | 12.6 |
| LayerNorm on the DPU, uint8 GRN outputs | 222 MB | 75 % | 16 % | 10 % | 11.35 |

The strips read and store less but add more DPU work than the stalls they save; storing the strips instead of recomputing
them is slower still (12.8), and other pool orders or a dense convolution over the pixels are no faster. The 1x1 convolutions
run at about 70 % of the peak; what keeps the average low is the DPU time of operators with next to no MACs (depthwise 7x7,
GRN's squares, averages and scaling, the additions): 36 % of the span in the first row.

Where 14.4 ms went (operators left out): convolutions 7.7, GRN 4.9, the norms 2.0. A timing taken right after a compile can
be off by up to 2x: build first, then alternate the runs.
