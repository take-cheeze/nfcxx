# Looped ConvNeXt V2 on a Hexagon cDSP

[Looped ConvNeXt V2](https://arxiv.org/abs/2612.37755) (checkpoints: https://huggingface.co/Looped-ConvNeXt/Recognition) as one
hand-scheduled fp16 program for V68, measured on a Radxa Dragon Q8B. All activations stay in VTCM.

| checkpoint | passes by stage | input | DSP call (median) | whole request, client on the board | top-1, DSP | top-1, fp32 |
|---|---|---|---|---|---|---|
| Recog-LC-U4-raw | 4, 4, 4, 4 | uint8 | **9.57 ms** | 11.1 ms | 91.67 % | 91.64 % |
| | | fp32 | 10.12 ms | 12.2 ms | | |
| Recog-LC-11.9-Recovery-raw | 1, 1, 3, 3 | uint8 | **4.63 ms** | 6.1 ms | 90.34 % | 90.29 % |
| | | fp32 | 4.69 ms | 6.8 ms | | |

The times are from one session. A program's median moves by about 5 % between runs (LC-U4 with fp32 input: 9.65 to 10.12 ms), so compare
builds in one `run.py bench` call, which takes turns. Top-1 is over all 1000 classes on the 3925 Imagenette validation images (ten
ImageNet classes; the full ImageNet validation set was not run); fp32 is onnxruntime on the same images. The DSP chooses another class
on 1 image (LC-U4) and 4 images (LC-11.9), where fp32's two best logits are within 0.012. The logits differ by at most 0.10 (0.010 for
the median image).

```sh
python export.py CHECKPOINT weights/                      # numpy only
ruby build.rb weights/ u4.tghx --pixels                   # HEXAGON_SDK_ROOT, HEXAGON_TOOLCHAIN; without --pixels: normalized fp32 input
python run.py images IMAGENETTE.parquet images.npz        # pyarrow, Pillow; 60 images a class (--per-class 500: all)
python run.py bench u4.tghx --host BOARD                  # the board runs onnx-remote-hexagon-worker
python run.py accuracy images.npz u4.tghx --host BOARD
```

`build.rb --stop N` writes a feature map out instead of the logits, for comparison with `reference.py`; `--trace` adds the time of
every task and matrix job, which `trace.py` sums up. The tests (`tests/uop/hexagon_convnext`) need no board.

## How it runs

`scripts/uopgen/targets/hexagon_convnext.rb` plans a run as static tables of vector tasks, matrix jobs and weight loads with their
dependencies. The matrix jobs run in order on the HMX; the pool's threads, and the matrix thread while it waits, take the vector
tasks. Addresses in VTCM come from
`scripts/uopgen/targets/vtcm_plan.rb`: which buffers can be in use at once follows from those dependencies, the others may share
memory, and the streamed stages keep as many weights as then fit (5312 and 5888 KB; a layout by hand kept 4644 and 5808, at the same
speed). What each step gained, LC-U4:

| step | ms |
|---|---|
| linear layers on the HMX in fp16, everything else on HVX | 15.3 |
| biases added by the HMX (its bias table), GELU two vectors at a time, waiting threads pause | 13.0 |
| depthwise convolutions of stages 1 and 2 on the HMX | 12.4 |
| reshaping loops without branches, matrix thread helps, streamed weights spread evenly, GRN's roots in parallel | 10.3 |
| stages 3 and 4: residual and next depthwise convolution column by column behind the second linear layer, tighter VTCM layout | 10.0 |
| IEEE half-float instructions instead of qf16 and a conversion | 9.6 |

- **Depthwise convolution as a matrix product.** With 32 lanes as 32 channels, each of the 49 taps would be its own (diagonal)
  tile product. With 32 lanes as 8 channels x 4 horizontal pixels, 7 rows x 3 blocks = 21 products do. A tile's rows are pixels 7
  rows apart, so that a shifted tile is another tile and nothing is copied per tap.
- **GRN** scales the second linear layer's weights instead of the activations where the map has more pixels than the layer has
  outputs. Its beta, LayerNorm's gain and bias, and (`--pixels`) the image's normalization are folded into weights and biases by
  `export.py`.
- **Loops help.** Stages 3 and 4 have more weights than fit; what fits stays in VTCM for all passes, the rest is streamed by the
  DMA engine.
- **HMX fp16 on V68:** 12.1 ns for a 32 x 32 x 32 tile product with the weights in VTCM (2.7 T multiply-adds a second), the same for
  scattered single tiles. A read that crosses a page of VTCM's mapping kills the process, and
  the pages are not all alike: a grant of 7936 KB is mapped as 4 MB, 3 x 1 MB and 3 x 256 KB. The kernel splits its reads at every
  256 KB.

- **VTCM beside a busy HMX.** A thread that turns to VTCM after computing waits some 60 cycles there, for one vector or for a hundred.
  GELU therefore copies a column of tiles to cached memory, works there, and copies it back.

Tried without a gain: a fourth helper on the matrix thread's vector context (every task slows down by 7 %); one-tile HMX reads; the
first linear layer's jobs between the depthwise jobs; LayerNorm, the residual or the depthwise input staged through cached memory; GELU as
two loops.

The HMX is busy for 5.2 of LC-U4's 9.6 ms; the vector work sets the time (GELU with GRN's sums is the largest part).
