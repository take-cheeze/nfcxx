# Intel NPU 5020: DPU descriptor notes

Research notes from compile-only probes (OpenVINO 2026.4, `compile_tool -d NPU`) and, where marked *device-confirmed*,
from edits to compiled blobs run on takecheeze-h8.

`gen_conv.py` uses the decoded weight and bias layout to generate conv blobs. OpenVINO still compiles a template per
chunk shape, which fixes the descriptors, tiling and schedule. The tool writes every weight and bias value itself.
`resnet50_generated.py` runs ResNet50 that way (see "Generating convs from the decoded layout").

Scope: convs with 1x1, 3x3 and 5x5 kernels, cin and cout 4 to 64, input 16x16 (plus a few 28x28 and 56x56 for the
earlier template work). Each field below is marked with the evidence behind it.

## Relocations

ELF `rela.*` sections name the words that the loader patches. These are the only words whose values are known
without decoding:

- DMA weight transfer: source is `buffer.Constant.0.constant`, with the weight offset as the addend.
- DMA input reads `io.NetworkInput.0`; the output DMA writes `io.NetworkOutput.0`.
- DMA records chain to the next record in their queue (addend = record start).
- DPU invariant and variant sections are referenced by the DMA records.
- `buffer.DDR.0` is referenced twice per queue but has size 0 in every single-conv and chained blob we compiled.

An intermediate activation in a chained graph is not a relocation. Its on-chip address is therefore a literal word.

## Decoded (checked on several configurations)

Invariant = `task.dpu.invariant.0.0`, variant = `task.dpu.variant.0.0`. Word indices are 32-bit words within the section.

| Field | Law | Evidence |
|---|---|---|
| inv 10 / var 1 | cin / 4 in bits 16+; input height in the low byte | cin sweep |
| inv 116 / var 99 | ((cout - 1) << 13) \| (hout - 1) | cout sweep (5 points); pad sweep (6 points) |
| var 45 | 256 * cin | cin sweep (4 points) |
| inv 28 / var 43 | cin - 1 (low bits) | cin sweep (4 points) |
| inv 47, inv 105 to 108 | 0x18000 + 0x200 * cin (1x1, cout 16) | cin sweep (4 points) |
| var 103 | 0x18000 + 0x400 * cin (1x1, cout 16) | cin sweep (4 points); changes at 3x3 pad 2 |
| var 101 | 16 * k^2 | kernel sweep (k = 1, 3, 5) |
| inv 97 (low 12 bits) | 0x220 * k | kernel sweep (k = 1, 3, 5) |
| var 102 | max(16, cout) | cout sweep (5 points); hypothesis for cout below 16 |
| var 58 | pad mask: 0x924 << (min(pad, k // 2) - 1) for pad >= 1; 0x10 for pad 0 | pad sweep (6 points) |

DMA size fields, from a separate check on 4 to 6 configurations: DMA 0.0 word 286 holds the input bytes; DMA 0.1 word
6 the output bytes; DMA 1.0 word 6 the weight bytes, equal to 2 * cout * R + 256 * ceil(cout / 16) with
R = roundup(cin * k^2, 16).

## Weight and bias layout (device-confirmed)

In `buffer.Constant.0.constant`, counting fp16 slots from the start of the section, with `tap = kh * k + kw`:

    weight slot(o, i, tap) = 160 + 128 * ceil(cout / 16) + o * R + tap * cin + i,   R = roundup(cin * k * k, 16)
    bias: fp32 at byte 332 + 16 * o

- The weight block starts after one 128-slot table per group of 16 output channels. Each output channel has a 16-byte
  record in that table; the bias is its fp32 at offset 12. The other values in the record (fp16 2.0, -0.0 and -2.0 were
  seen) are not identified.
- The rule was first fitted by unique-value probes on six configurations: cout 8 to 40, cin 4 to 16, k 1, 3 and 5. The
  base `B = 288 + 128 * floor((cout - 1) / 16)` fit exactly at cout 8, 12, 16, 24, 32 and 40.
- `gen_conv.py` checks the rule on the device: it writes random weights and bias into a template compiled with 0.01
  weights, and compares the result with a float64 numpy conv. It pads input channels to a multiple of 16.
- Results (2026-12-08): ten shapes pass, with relative error at most 4.2e-4. They cover odd cin (3, 20, 24, 40),
  1x1 and 3x3, stride 2, cout up to 512, and chunked layers up to 64 launches.
- Negative control: the same tool with a channel-major slot order (`i * k * k + tap`) fails every 3x3 shape (relative
  error above 1), and still passes 1x1, where the two orders are the same.
- A template must be compiled with a non-zero bias. With zero bias, the probe wrote to a slot the device did not read.

Launch limits used by the chunking: at most 147,456 weights (128 x 128 x 3 x 3), and at most 200,704 input or output
elements (256 x 28 x 28). 3x3 layers at 14x14 and 7x7 give wrong values with 256-channel chunks, so they use 64 x 64.

## Generating convs from the decoded layout

`gen_conv.py` and `resnet50_generated.py` run on takecheeze-h8 with the environment of
`tools/npu-linux-runner/README.md`:

- `OPENVINO_COMPILE_TOOL`, `LD_LIBRARY_PATH` for the level-zero loader, and optionally `NPU_BLOB_CACHE`.
- Python with numpy, onnx, onnxruntime and OpenVINO; on h8, `~/venv-tinygrad`.

In `resnet50_generated.py`, all 53 convs and the classifier Gemm (as a 1x1 conv) run as generated blobs: 546 NPU
launches. Relu, Add, MaxPool, GlobalAveragePool and Flatten run on the host.

Results on two random inputs: top-1 agrees with onnxruntime both times, and the max logit difference is 0.0085 and
0.0093 (logits up to 8.6). A warm pass takes 4.5 to 8 s. That is because `gen_conv.py` keeps at most 48 imported
models: holding all 546 made the driver refuse new command queues ("driver is not initialized"). So most launches
re-import their blob. For speed, compare with OpenVINO's own whole-graph blob, about 4 ms.

## Device-confirmed descriptor fields

Each of these was found by editing one word of a compiled blob and running it, with the outcome predicted first.

- `task.dma.0.1` word 10 is the output read address. Moving it shifts the output exactly as predicted.
- `task.dma.0.0` word 292 is the input DMA destination. The prediction held exactly at four offsets.
- `task.dma.1.0` word 12 is the weight DMA destination. Moving it changes the output, so it has to agree with where the
  device reads the weights.
- In the compiled blobs, these three words read `0x40200000 | offset`. The offsets are invariant word 18, invariant
  word 135 and variant word 103, exact on four configurations. This was found by compile-only comparison.
- Activation: invariant words 128 and 129 are the clamp bounds, word 133 is the negative-side slope, and word 132 is an
  output post-scale. They match the compiler's PPE clamp, pReLU and scale ops.
- Placement: 32 of 32 compiled grid configurations run correctly, including the five whose placement we could not
  predict.
- Lane mask: invariant bit 20 removes exactly one input channel. The lower bits do not act one bit per channel.
- Rejected by the device: variant word 58 as the stride field, variant word 48 as a pooling address (one
  configuration), and invariant word 126 as a bias enable. Compile-only diffs had suggested each of these.
- Not found: where the device itself reads the weights and the input. Editing the DMA destination together with each
  candidate word did not restore the output. The candidates that reject a single edit also reject the co-edit.

## Compiler allocation dump

`compiler-alloc-dump.diff` patches OpenVINO's NPU compiler (`openvinotoolkit/npu_compiler` at commit `56e4d446`,
built RelWithDebInfo into the OpenVINO 2026.5.0 tree on h8). When `IE_NPU_ALLOC_DUMP=<file>` is set, the patched compiler appends a line per buffer:

- `addr <offset> size <bytes> <memref type>` for each linear-scan allocation (`linear_scan_handler.cpp`);
- `offset <offset> <memref type>` for each static allocation (`static_allocation.cpp`).

This is the per-tensor CMX placement that no `compile_tool` option prints ("Options checked" in
`tools/npu-linux-runner/models/README.md`).

One run: a residual block (Conv 1x1 16->8, Relu, Conv 3x3, Relu, Conv 1x1 8->16, Add with the input, at 16x14x14)
gave 33 allocations, all in `CMX_NN`. Every allocation starts at 98,304 (0x18000) or above. 0x18000 is the value of
invariant word 18 for the base conv, the offset in the input DMA destination above. Which allocation each descriptor
word points at was not established.

## Post-ops

- Activation clamp, fp32 in the invariant section: word 128 is the upper bound and word 129 the lower bound. Relu,
  Clip(0, 6) and Clip(-1, 2) were checked (3 configurations). Without a clip, word 128 is +FLT_MAX and word 129 is
  -FLT_MAX.
- Invariant word 133 changes with the clip: -0.0 for Relu, 1.0 for both Clip variants. On the device it is the
  negative-side slope (see "Device-confirmed descriptor fields").
- A Relu placed on the input changes invariant word 9 by 0x400000 and several post-op constants. Not decoded.

## Multi-op structure

- Single conv: 2 DPU entries (the 704-byte invariant section is two 352-byte entries) and 8 DMA descriptors.
- Conv, Relu, Conv: 3 DPU entries, 9 DMA descriptors. The intermediate stays in CMX; no DMA moves it.
- Conv with a residual Add: 5 DPU entries, 11 DMA descriptors. The block input is read from the network input twice.
- Full ResNet50 (compiler stats): 660 tasks, 219 NCE, 392 NNDMA, 8 spills from CMX to DDR and 6 reads back.

## Address words: compile-only probes

Rejected hypotheses, all tested with compile-only probes (see "Device-confirmed descriptor fields" for what was
settled later on the device):

- Linear dependence of a literal word on the size of a side output that is a network output: the held-out check failed.
- Linear dependence on the size of an internal side branch that is added into the main output (sweep C in
  {8, 16, 32, 64}, held out at C = 40): most words that fit a line on the sweep miss the held-out point by thousands of
  bytes. The two words that passed were a float constant and a zero.
- Node order: listing the side branch before the main chain gives identical descriptors. The compiler normalizes order.

Literal words in the 0x4020xxxx range do change between graphs, but not in any predictable way we have found.

## Method notes

- Single-word edits to a compiled blob, each with a prediction written first, answered more than anything else. They
  are cheap and falsifiable.
- Statistical sweeps over shapes could not separate address words from size or mode fields. A linear fit on four
  points looked right, and the held-out point showed it was wrong.
- Changing node order does not change the descriptors: the compiler normalizes it.
- Patching one shape's template with chunks of another shape worked only for some shapes, because the layout depends
  on the template's own shape. Compile a template per chunk shape.
- Run device checks one after another. The NPU on h8 is shared, and parallel runs cause transient faults.

## Open items

- Where the device reads weights and input (the partners of DMA words 12 and 292), and which allocation in the
  compiler dump each address word points at.
- Writing descriptors ourselves: `gen_conv.py` still takes them from an OpenVINO template.
- Invariant words 96 and 97 outside the lane-mask bits, and the cin 32 modes.
- Allocation of activations across a multi-op blob, barrier placement, and when the compiler folds an op into a conv.
- Anomalies at 3x3 with pad 2: variant 103, invariant 135, variant 45 and invariant 112 change there and nowhere else
  we tested.
- Variant 61 and invariant 112 change only at cout 64.

## Probe scripts

The scripts in this directory are compile-only. They expect the following on the test machine: OpenVINO's `compile_tool`
at `~/openvino_git/bin/intel64/Release/compile_tool`, the level-zero loader at `~/ze-loader/lib`, and the helper modules
`reloc.py` and `litdiff.py` in the home directory. Output goes under `~/npu-dpu/roadmap/`. `reloc.py` lists relocations;
`litdiff.py` diffs literal words between two blobs. The sweeps (`cin_sweep.py`, `cout_sweep.py`, `k_sweep.py`,
`pad_sweep.py`) each print the words that change along one parameter.
