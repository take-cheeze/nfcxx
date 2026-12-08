# Overlapping data transfer with compute: a survey, and a plan for nfcuop on Hexagon

Survey written 2026-12-06 for nfcuop's Hexagon back end (`docs/notes/uop-hexagon.md`). Where a claim comes from a paper, a design
document or source code, it is linked. Nothing in this note was measured here, except the qemu facts in section 3.

## 1. The model

Each tile of a loop nest is load → compute → store. On a machine with a DMA engine beside the compute units, this is a two- or
three-machine **flow shop**. For two stages, Johnson's rule gives the order of tiles with the shortest makespan. With identical tiles,
the steady state costs `max(T_load, T_compute[, T_store])` per tile, plus one fill and one drain. A scheduler that overlaps transfer
with compute chooses:

- the **tile size**: large enough to amortize each transfer's start-up cost, small enough that `stages × tile` fits in fast memory;
- the **number of stages**: two is double buffering; more absorbs variance in transfer time;
- **where to wait**: as late as possible, but before the first use.

Software pipelining (modulo scheduling, Rau's iterative modulo scheduling) is the same idea at the level of instructions, and
decoupled access/execute (Smith, 1982) is the same idea in hardware.

## 2. How systems do it

There are three mechanisms.

**Software pipelining in the compiler, with asynchronous copies.**

- **TVM TIR.** Loops carry `software_pipeline_stage` / `software_pipeline_order` annotations, and
  [RFC 0077](https://apache.googlesource.com/tvm-rfcs/+/HEAD/rfcs/0077-async-pipeline.md) adds `software_pipeline_async_stages`, so a
  stage can be asynchronous (`sch.annotate(i, "software_pipeline_async_stages", [0])`).
  - The RFC states that on an in-order core like Hexagon, reordering alone does not help: only hardware asynchrony does.
  - [`lower_async_dma.cc`](https://apache.googlesource.com/tvm/+/HEAD/src/tir/transforms/lower_async_dma.cc) lowers an asynchronous
    stage to Hexagon DMA start, end and wait calls.
  - The [Hexagon user-DMA runtime](https://apache.googlesource.com/tvm/+/bdcfa01eae3ffe8c6d39aa26d0d1e5b311d47efb/src/runtime/hexagon/hexagon_user_dma.cc)
    requires v68 or later, and its own copies are synchronous (`dmstart`, then `dmwait`).
  - An open question from the community: when the read, compute and write stages are all asynchronous, compute waits on both DMAs of
    the previous iteration ([thread](https://discuss.tvm.apache.org/t/a-question-about-asynchronous-stage-in-software-pipeline/13238)).
  - Users report that placing buffers in VTCM without overlap gained little
    ([thread](https://discuss.tvm.apache.org/t/hexagon-vtcm-not-functional/14597)).
- **GPUs.**
  - Triton's `num_stages` and CUTLASS's multistage main loop are multi-stage pipelines of asynchronous copies (`cp.async`).
  - On Hopper, CUTLASS specializes warps: producer warps issue TMA copies, consumer warps compute, and they synchronize through barriers.
  - FlashAttention-3 overlaps one block's softmax with the next block's GEMM.
- **MLIR** has `scf` loop pipelining, and copy generation for explicitly managed memories (`affine-data-copy-generate`).
- **Polyhedral compilers.** Baskaran et al. (PPoPP 2008) and PPCG compute the footprint of each tile and generate its copies into a
  scratchpad.

**Producer/consumer tasks.**

- **Halide.** `producer.async().compute_at(consumer, c)`, with `store_at` and `fold_storage` / `ring_buffer`, lets the producer run
  ahead into a ring buffer ([lesson 24](https://halide-lang.org/docs/tutorial/lesson_24_async.html)).
  - On Hexagon, Qualcomm's Halide has a `hexagon_user_dma` directive (with the `hvx_v68` feature) and documents computing on one fold of
    storage while DMA fills another ([Halide for HVX](https://docs.qualcomm.com/bundle/publicresource/80-PD002-1/topics/halide_for_hvx.md),
    [UBWCDMA](https://docs.qualcomm.com/bundle/publicresource/80-PD002-1/topics/ubwcdma.md)).
  - This is the closest existing design to nfcuop's "graph to HVX" generator.
- **VTA (TVM's accelerator).** Load, compute and store modules communicate through dependency-token queues: decoupled access/execute,
  exposed to the compiler, which interleaves "virtual threads".
- **Earlier explicit memory hierarchies.** Cell SPE programs double-buffered their DMA by hand, and Sequoia (2006) made the memory
  hierarchy an explicit tree of tasks.
- **Runtimes** (Legion/Realm, StarPU, CUDA streams) treat a copy as a task with event dependencies. That level fits host↔DSP
  transfers (FastRPC), not inner loops.

**Latency hiding at the graph level.**

- XLA's latency hiding scheduler runs after a schedule chosen for low peak memory, and moves async-start ops early and async-done ops
  late, to overlap communication with compute ([OpenXLA](https://openxla.org/xla/hlo_to_thunks)).
  - A collective with nothing to overlap it runs on the compute stream ([issue](https://github.com/openxla/xla/issues/14397)).
  - Overlap trades against peak memory.
  - The cost model can come from profiles ([PGLE](https://docs.nvidia.com/jax-toolbox/performance-profiling/pgle-profile-guided-latency-estimation)).
  - "Collective matmul" splits a GEMM so that communication pipelines between its parts
    ([discussion](https://www.github.com/openxla/xla/discussions/8865)).
- For nfcuop, this level matters once a model has several kernels (fetching the next layer's weights during the current layer).

**Other DSPs** put overlap in hardware or in a library: TI C7x streaming engines (an always-on prefetch), and Cadence Xtensa iDMA
with a tile-manager library for double buffering.

## 3. Hexagon

| Mechanism | What it is | Under qemu-hexagon 8.2.2 (Ubuntu 24.04) |
|---|---|---|
| `l2fetch(Rs, Rtt)` | Software prefetch of a 2-D block into L2; does not block | Decoded (the instruction's text is in the binary). Its effect cannot be seen: qemu has no caches |
| User DMA: `dmstart`, `dmlink`, `dmwait` (v68+) | Asynchronous chains of descriptors between DDR and VTCM | clang-18 and clang-19 assemble them (v68+). qemu-hexagon 8.2.2 cannot decode them: it aborts in `decode_packet` (an assertion, not SIGILL). Device only |
| VTCM | Scratchpad that HVX accesses at full speed (Qualcomm cites 8 MB on a v73 compute DSP) | Allocated through QuRT/HAP on a device; not under Linux user-mode qemu |

There is an open-source ring of linked DMA descriptors with a DDR→VTCM helper in llama.cpp's Hexagon back end
([`hex-dma.h`](https://git.mitjafelicijan.com/llmnpc/tree/llama.cpp/ggml/src/ggml-hexagon/htp/hex-dma.h)). The descriptor format is
in the [v68 Programmer's Reference Manual](https://docs.qualcomm.com/doc/80-N2040-46/80-N2040-46_REV_B_Hexagon_V68_Programmers_Reference_Manual.pdf).

## 4. Plan for nfcuop

Build it in the script generator first (`scripts/uopgen/render.rb`, `docs/notes/uop-kernel-script.md`), behind an option.

1. **`--overlap=l2fetch`.** Before computing row block *i* of a vector loop nest, `l2fetch` block *i+1* of each operand it streams
   (the generator already classifies every load). It cannot change a value, so the bit-exact tests and qemu still check it. Its gain can
   only be measured on a device. **Done** as `--prefetch` (`docs/notes/uop-kernel-script.md`, "Prefetch"): the range each buffer is read
   at per outer iteration comes from evaluating the recorded load indices at the corners of the loop ranges. Its cost in packets is in
   `docs/notes/uop-hexagon-measure.md`.
2. **`--overlap=dma`.** Two VTCM buffers per streamed operand. The steady state is: `dmstart` tile *k+1*, compute tile *k*, `dmwait`,
   with the output written back by DMA as a third stage (RFC 0077's shape).
   - The tile size comes from `max(T_dma, T_compute)` and the VTCM budget. The static arena planner can place the buffers, since their
     lifetimes are known.
   - A shim `nfc_dma_start` / `nfc_dma_wait` is a `memcpy` on the host and under qemu, and `dmstart` / `dmlink` / `dmwait` on a device.
     The schedule is then checked bit for bit everywhere, and only the DMA itself needs a device.
   - **Done** as `--overlap=dma`, with the copy shim: two copies per streamed buffer, the copy of iteration `i + 1` started right after
     the wait for `i` (`docs/notes/uop-kernel-script.md`, "Transfer/compute overlap"). The tile is one outer iteration (at most 64 KB),
     not chosen by a cost model. The device side (descriptors, `dmstart`/`dmwait`, VTCM) is not written.
   - **Descriptors written** as `--dma=udma`: the same call sites, on linear descriptors with `dmstart`/`dmlink`/`dmwait`
     (`docs/notes/uop-kernel-script.md`, "The user DMA engine"). It is compiled, assembled and linked. Its schedule and descriptors
     are checked under qemu against a model of the engine that copies at the wait. **Run on a V68 device**: correct, and the fastest
     variant for matmuls that miss in L2 (`docs/notes/uop-hexagon-measure.md`, "On a device"). The copies are still static arrays,
     not VTCM: the copy it makes today is read by scalar loads, which are slow from VTCM.
   - **`--vtcm`**: the operand every row reads whole (`B`) is copied into the caller's VTCM once per kernel; 3× on a matmul whose `B`
     misses in L2 (`docs/notes/uop-kernel-script.md`, "Operands staged in VTCM").
   - **`--auto`**: copies for a reduction, `l2fetch` for the other kernels, chosen per kernel by its kind, not by a cost model; as
     fast as the best single option in each measured case (`docs/notes/uop-kernel-script.md`, "Per kernel").
   - **`B` in chunks**: two chunks of `B` in VTCM, the next copied while the loops compute on this one; only the first chunk's copy
     is exposed, and a `B` larger than the VTCM is staged too. On the device the matmuls are then within 3% of their loops alone:
     compute-bound (`docs/notes/uop-hexagon-measure.md`, "How much is left to hide").
3. **Prefetch across kernels**, XLA-style, once a model has several kernels and device timings give a cost model.

The measurements in `docs/notes/uop-hexagon-measure.md` show which of these is worth doing first. The int32 matmul is bound by the
32-bit multiply, not by loads, so overlapping transfer pays off only once the arithmetic is cheap (int8 `vrmpy`) and the data no longer
fits in cache.
