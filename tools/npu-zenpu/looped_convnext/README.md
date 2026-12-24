# Looped ConvNeXt V2 on the Intel NPU

[Looped ConvNeXt](https://arxiv.org/abs/2612.37755) applies each stage's blocks several times with the same weights. This
runs the paper's ImageNet [checkpoints](https://huggingface.co/Looped-ConvNeXt/Recognition) through the NPU driver alone
(`../zenpu.py`, `../ov_ir.py`): `export.py` writes the ONNX graph from a checkpoint, `run.py` builds, times and checks it.

```sh
python run.py build Recog-LC-U4-raw u4.blob --calib ~/imagenette2-320/train
python run.py bench u4.blob
python run.py accuracy ~/imagenette2-320/val u4.blob
```

NPU 5020, driver 1.38, batch 1, 2026-12-24. Latency: medians of alternating runs. Top-1: 600 Imagenette validation images
over all 1000 classes; one image is 0.17 points, so the differences here are within noise.

| form | LC-U4 (4,4,4,4 passes) | top-1 | LC-11.9 (1,1,3,3 passes) | top-1 |
|---|---|---|---|---|
| `plain`: as PyTorch exports it | 36.2 ms | 91.50 | 13.0 ms | 91.50 |
| `fp16`: the same function, rewritten | 14.0 ms | 91.50 | 6.2 ms | 91.50 |
| `int8`: and int8 weights | 13.0 ms | 91.50 | 5.8 ms | 91.67 |
| `best`: and some activations in uint8 | **11.0 ms** | 90.83 | **4.9 ms** | 91.50 |

At 2 operations a MAC, `best` does 1.8 TOPS: 23 % of the fp16 peak (7.8), 11 % of the int8 one. In LC-U4 43 % of the MACs have
uint8 inputs, the rest fp16.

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

- uint8 inputs of all the 1x1 convolutions, with LayerNorm on SHAVE: each conversion costs more than the int8 multiply saves (all of them
  quantized: 12.9 ms, against 12.1 for the depthwise ones alone). GRN's output alone added at most 0.1 ms to `best`.
- GRN's channel scale applied to the second linear layer's weights instead of the activations: 30 ms; the compiler
  expands the weights.
- The norm as a [C, 1, N] x [C, N, 1] MatMul: 1.3-6.4 ms a block, against 0.3-0.5.
- Folding LayerNorm's scale and bias and GRN's beta into the linear layers (before a uint8 input too); tanh GELU; LayerNorm from ReduceMean;
  `optimization-level=2`; turbo: the same time. GELU costs nothing measurable.

**Memory traffic** (task traces of `best` before LayerNorm's outputs were uint8; shares of the trace's span). An image moves about 220 MB between DRAM and the 1.5 MB on
chip, 25 MB of it weights. The largest part is the 4x wide map of stages 1 and 2 (2.4 and 1.2 MB): written once and read twice,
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
