# Layout survey for tiled NPU convolution chains

The scheduler currently changes spatial tile size while retaining CHW host tensors and OIHW
weights. XDNA packs contiguous FP32 CHW tiles and uses a scalar kernel. Metis converts CHW to
quantized NHWC at its runtime boundary. OpenVINO and QNN receive NCHW graphs and choose internal
formats. A layout change therefore needs to identify the boundary it affects. A faster host pack,
a better device DMA pattern, and a faster vector kernel are separate hypotheses.

## What to borrow

| Source | Relevant result | Application here |
| --- | --- | --- |
| [Timeloop](https://timeloop.csail.mit.edu/v4/output-formats/mapping) and [ZigZag](https://arxiv.org/abs/2007.11360) | Represent the mapping as loop tiles and operand residency across memory levels. ZigZag permits different tiling choices for different operands. | Track input, output, weights, and live intermediates separately by memory level. A buffered activation does not imply a second resident copy of the weights. Use physical bytes after padding and alignment for capacity and traffic. |
| [AccelForge](https://accelergy-project.github.io/accelforge/guide/timeloop_compare.html) | Extends mapping analysis with data layout and the costs of placement. | Record contiguous spans, DMA descriptor count, and layout conversion cost beside payload bytes. Two geometrically equivalent tiles can pack differently and drive different DMA patterns. |
| [DeFiNES](https://arxiv.org/abs/2212.05344) and [Fused-Layer CNN Accelerators](https://www.petermilder.com/assets/pdf/papers/16micro.pdf) | Explore cross-layer tiles, including the trade between retaining boundary values and recomputing them. | Compare the current independent halo tiles with stripe traversal and a rolling boundary buffer. A retained halo consumes live local storage and constrains traversal. Count avoided input bytes and avoided intermediate computation separately. |
| [Halide’s multi-stage scheduling tutorial](https://halide-lang.org/docs/tutorial/lesson_08_scheduling_2.html) | Separates where a stage is computed from where storage is allocated, including rolling storage for overlapping windows. | Model producer placement and intermediate lifetime independently. Start with one-axis stripes before attempting a two-axis reuse buffer. |

## Layouts to test on each target

| Target | Candidate and control | What to check |
| --- | --- | --- |
| XDNA | Compare current CHW with HWC or channel-blocked packing on the same tile. First preserve scalar FP32 arithmetic, then test a vector kernel separately. Compare explicit host packing with an ObjectFifo DMA layout transform. | Host pack and stitch time, DMA spans, SRAM placement, and cycles on the AIE. The AIE dialect documents that a layout transform can force DMA where shared memory was otherwise available and uses 32-bit granularity. Inspect lowered IR and confirm support in the pinned toolchain. [AIE layout transforms](https://xilinx.github.io/mlir-aie/dev/AIEDialect/#data-layout-transformations-on-aie-ml-devices) |
| Metis | Compare current per-tile CHW→quantized NHWC packing with prequantized or pretransposed staging. Keep calibration and quantization metadata fixed; when tile signatures have different scales or zero points, reuse transposed FP32 input or quantize separately for each quantizer. For explicit on-device placement, compare against the repo's AxScript path and retain its 64-lane channel blocks. | Read actual runtime padding and count packed bytes. Sweep around channel boundaries to measure the cost of padding. Track L1 and L2 capacity, weight staging, and layout conversions separately from host–device double buffering. AxScript's 64-lane internal blocks do not establish the Voyager graph's external tensor padding. [AxRuntime tensor metadata](https://docs.axelera.ai/sdk/reference/apis/axruntime-py/) [AxScript language guide](https://docs.axelera.ai/sdk/reference/axscript/axelerascript_guide/) [Existing AxScript generator](uop-metis-gen.md) |
| Intel | Keep the graph and precision fixed and sweep tile width and channel count. Inspect compiler layouts before inserting explicit transposes. | Diff compiler schedule statistics for reorder tasks, CMX usage, spills, and DMA. Record device and compiler version with the trace. [Intel NPU compiler debugging](https://github.com/openvinotoolkit/npu_compiler/blob/develop/src/vpux_compiler/docs/guides/how_to_debug.md) |
| Qualcomm | Compare equivalent layouts only where the installed QNN version assigns the entire graph to HTP. Keep graph compilation and profiling settings fixed. | Check for extra transpose or copy stages and record HTP timing. Runtime traces can show device behavior where host request timing alone cannot attribute it. [Qualcomm HTP profiling](https://docs.qualcomm.com/bundle/publicresource/topics/80-63442-10/htp_backend.html) |

## Local layout experiment

The [handoff fixture](npu-device-handoff.md) has eight input and output channels and two valid
3×3 layers. Its final spatial shape is 8×32. The table uses tinygrad 0.14.0 operation counts and
the scheduler's actual tile signatures. Input bytes use one byte per activation, before physical
padding. Metis submit counts include dummy inputs for buffered groups.

| Output tile | Real tiles | Metis submits | Input payload, bytes | tinygrad ops | Logical FP16 tile footprint, bytes |
| --- | ---: | ---: | ---: | ---: | ---: |
| 8×4 | 8 | 10 | 6,144 | 857,600 | 5,344 |
| 4×8 | 8 | 10 | 6,144 | 857,600 | 5,344 |
| 8×8 | 4 | 6 | 4,608 | 764,160 | 7,264 |
| 8×16 | 2 | 2 | 3,840 | 717,440 | 11,104 |
| 8×32 | 1 | 1 | 3,456 | 694,080 | 18,784 |

The equal-area 8×4 and 4×8 tiles tie in this count model. For a direct crop from a contiguous
CHW tensor, their input crops have respectively 96 and 64 contiguous per-row spans per tile.
A preexisting contiguous HWC source reduces those counts to 12 and 8. These are logical source
spans before the current host pack. The runtime submits packed buffers, so this is a hypothesis
for host pack cost or a future strided DMA path. A CHW→HWC conversion of the whole image also
has a cost and may only pay off when reused.

The larger tiles reduce recomputation and input halo bytes, but also reduce the number of
same-signature tiles available to overlap. At depth two, the XDNA scheduler's current conservative
capacity check multiplies the logical FP16 footprint by four. It accepts 8×4 and 4×8 under
28 KiB and resizes 8×8 and larger. This is a planner limit. A per-buffer physical footprint
may admit other shapes because parameters and core-local intermediate buffers are held once.

## Experiment order

1. **Measure existing layouts.** Run the matched-depth sweep and capture pack, compute, and
   transfer intervals. Vary aspect ratio at fixed area first. Record layout, row pitch, padded
   channel count, physical bytes, and submission count per signature.
2. **Add operand-specific capacity accounting.** Charge parameters once per resident group,
   count the actual live intermediate scratch, and multiply only FIFO buffers by their own
   depths. Keep the current conservative check as the comparison until allocations are
   verified in compiler artifacts. Then compare CHW and HWC or blocked variants at a fixed
   arithmetic precision and spatial tile shape.
3. **Try halo reuse after layout attribution.** Compare recomputation with a single-axis
   rolling stripe buffer. Include strided or asymmetric padding cases in correctness tests.
   Use held-out shapes to check that the model ranks layout changes as hardware does.
