# Looped ConvNeXt V2 on a Hexagon cDSP

[Looped ConvNeXt V2](https://arxiv.org/abs/2612.37755) (checkpoints: https://huggingface.co/Looped-ConvNeXt/Recognition) as one
hand-scheduled fp16 program for V68, measured on a Radxa Dragon Q8B. All activations stay in VTCM.

| checkpoint | passes by stage | DSP call (median) | whole request, client on the board | top-1, DSP | top-1, fp32 |
|---|---|---|---|---|---|
| Recog-LC-U4-raw | 4, 4, 4, 4 | **10.27 ms** | 12.2 ms | 90.0 % | 90.0 % |
| Recog-LC-11.9-Recovery-raw | 1, 1, 3, 3 | **4.87 ms** | 6.8 ms | 89.5 % | 89.5 % |

Top-1 is over all 1000 classes on 600 Imagenette validation images; fp32 is onnxruntime on the same images. Both programs choose
the same class as fp32 on every image. The logits differ by at most 0.13 (0.011 for the median image).

```sh
python export.py CHECKPOINT weights/                      # numpy only
ruby build.rb weights/ u4.tghx                            # HEXAGON_SDK_ROOT, HEXAGON_TOOLCHAIN
python run.py images IMAGENETTE.parquet images.npz        # pyarrow, Pillow
python run.py bench u4.tghx --host BOARD                  # the board runs onnx-remote-hexagon-worker
python run.py accuracy images.npz u4.tghx --host BOARD
```

`build.rb --stop N` writes a feature map out instead of the logits, for comparison with `reference.py`; `--trace` adds the time of
every task and matrix job, which `trace.py` sums up. The tests (`tests/uop/hexagon_convnext`) need no board.

## How it runs

`scripts/uopgen/targets/hexagon_convnext.rb` plans a run as static tables of vector tasks, matrix jobs and weight loads with their
dependencies. The matrix jobs run in order on the HMX; the pool's threads, and the matrix thread while it waits, take the vector
tasks. What each step gained, LC-U4:

| step | ms |
|---|---|
| linear layers on the HMX in fp16, everything else on HVX | 15.3 |
| biases added by the HMX (its bias table), GELU two vectors at a time, waiting threads pause | 13.0 |
| depthwise convolutions of stages 1 and 2 on the HMX | 12.4 |
| reshaping loops without branches, matrix thread helps, streamed weights spread evenly, GRN's roots in parallel | 10.3 |

- **Depthwise convolution as a matrix product.** With 32 lanes as 32 channels, each of the 49 taps would be its own (diagonal)
  tile product. With 32 lanes as 8 channels x 4 horizontal pixels, 7 rows x 3 blocks = 21 products do. A tile's rows are pixels 7
  rows apart, so that a shifted tile is another tile and nothing is copied per tap.
- **GRN** scales the second linear layer's weights instead of the activations where the map has more pixels than the layer has
  outputs. Its beta, and LayerNorm's gain and bias, are folded into weights and biases by `export.py`.
- **Loops help.** Stages 3 and 4 have more weights than fit; what fits stays in VTCM for all passes, the rest is streamed by the
  DMA engine.
- **HMX fp16 on V68:** 12.1 ns for a 32 x 32 x 32 tile product with the weights in VTCM (2.7 T multiply-adds a second), the same for
  scattered single tiles. A read that crosses a 1 MB boundary can kill the process; the kernel splits it there.

The HMX is busy for 5.1 of LC-U4's 10.3 ms; the vector work sets the time (GELU with GRN's sums is the largest part).
