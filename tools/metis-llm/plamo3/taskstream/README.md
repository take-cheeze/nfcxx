# Patching the Metis below AxScript

What we learned from changing the card's programs at the levels under the SDK's compiler, while making PLaMo 3
run on the Metis 113m (Voyager SDK 1.9.0). Each level has its own section below, from least to most invasive:

1. **Patching the constant pool of a compiled model.** This is what the served model uses.
2. **AxScript kernels compiled by alto.** These are the repo's `metis_gemm.py` and `swiglu_kernel.py`.
3. **Our own task stream, packed by the SDK.** This is the code in this folder.
4. **A hand-written C kernel.**
5. **Our own task stream, packed by us.** `fused_build.rb` builds the whole served model in Ruby; of the SDK it runs only the C
   compiler (`axkernelcc`, a native program).

Short verdict: levels 1 and 2 carry the model. Level 3 works, matches AxScript digit for digit and builds 20x
faster, but it is not faster for per-matrix graphs: with 4 cores busy every kernel is bound by card DDR (~21–24 GB/s)
and most of a call is PCIe and fixed cost. Keep it for fused graphs or shapes AxScript can't express. Level 4 is
only good for glue.

## 1. Patching a compiled model's constant pool

An .axm is a zip of `model.json`, the kernels' `model.elf` and the memory pool blobs. The weights of an
`A.alloc_constant` live in the `ddr_constant` pool. That pool is plain bytes in a known layout, so a kernel can
be compiled once and reused for every layer by swapping the pool:

- **One kernel per shape** (`metis_gemm.core_blobs`, `axm_graph.merge_sharded`):
  - Compile one AxScript kernel for random weights of the shape.
  - Write a "graph"-type .axm: every graph calls that kernel once per core, with its own constant pool.
  - The weights come first in the pool, blocked `[N/64][K][64]`. The kernel's other constants (the DPU literals)
    come after them; `merge_sharded` keeps that tail.
  - 24 layers × 4 matrices plus the head become 97 graphs over 5 kernels. They fit in the 64 KB code memory,
    which holds the one `model.elf`. 4 unrolled kernels did not fit.
- **Constants other than weights** (`swiglu_kernel.template`):
  - Compile with a marker value (`SC_MARK = 1234.5678`) in place of the per-layer column scales.
  - Find the marker's bytes in the compiled pool, and assert that they occur exactly once and that the weights
    come first.
  - `core_blob` then writes each layer's weights and scales into a copy of that pool.
- **Pools in DDR:** a constant pool over ~8 MB does not load from L2 ("Failed to create executor"). There are
  two ways to put it in card DDR:
  - Compile with `AltoConfig(enable_llm_support=True)`.
  - Relabel the pool's `"memory"` to `"ddr"` in `model.json`. A 40-op compile hung with `enable_llm_support`,
    and relabelling loads and runs exact.
- **Instances:** switching between model instances costs ~3 ms a call, and a graph switch within one instance
  costs nothing. That is why everything goes into one model.

## 2. AxScript traps (alto compiler)

These are documented next to the code that hits them (the main README, `metis_gemm.py`, `swiglu_kernel.py`).
Collected here:

- **Datapath order:** the units of a datapath must go IFD 0, MVM, IFD 1, DPU, ODR.
- **IFD loop stride:** an IFD loop stride must stay under 128 rows. That is why a row's hi and lo int8 parts are
  adjacent input rows, and why AxScript GEMMs cap at 64 split rows (128 input rows).
- **IFD 1 from several buffers** misaligns. Feed it from one buffer.
- **The DPU reading an L1 buffer directly:**
  - The buffer must be 1-D and indexed by a loop inside the DPU block.
  - A few such values are enough to fail register allocation.
- **DPU literal constants:**
  - They are staged by the compiler at L1 offset 0. For a later datapath this overwrote a buffer an earlier
    datapath still read, and some lanes came out inf.
  - Fix: stream constants through IFD 1 from a buffer of ours, or load them into registers once with
    `A.init()`.
  - To see where things land, compile with `AltoConfig(emit_atex_artifacts=True, unpack_axm_archive=True)` and
    read the memory pools and tasks in `model.atex.json`.
- **float18 arithmetic:**
  - The mantissa is 10 bits, so round with `v + 1536 - 1536`.
  - The int8 cast saturates.
  - `cast(cast(v, int8), f18)` does not compile.
  - There is no integer shift.
- **Pipelined weight copies:**
  - Use two separate L1 slot buffers (slices of one buffer give "Variable mismatch").
  - Use DMA `channel=1` (channel 0 fails with "no matching pending START").
  - Use no `where` predicates.
  - Put a trailing slot axis of 2 on the output buffer.
- **Harmless messages:** "Failed to apply tiling path" is only a warning, and so is "manifest.json not found".

## 3. Our own task stream (this folder)

The compiler is pyarmor-obfuscated, so grepping it finds nothing, but its modules import and introspect fine.
The pieces under alto are usable from Python:

- **Task model ("ATEX"):** `axelera.aipu.atex.omega` (pydantic). An `AICoreKernel{name, target: "aicore_N",
  memory_pools, tasks}`.
- **Task types:**
  - `start_dma{ch_idx, transfers[{src, dst, size}]}` and `poll_dma{ch_idx}`.
  - `command{target, payload}` and `instruction{target, offset, payload[]}`.
  - `token{mode: produce|consume, targets}`.
  - `polling`, `c2c_sync`, `timestamp`.
  - `function`, which calls a C function from inside the stream.
- **Command payloads:**
  - `IfdOdrLinear` and `IfdOdrDefBased` (dim_def/loop_def).
  - `MvmprgStandard`, `MvmexeStandard` and `MvmexeInstruction`.
  - `IauStandard`.
  - `DpuStandard`, `DpuLoopOnly` and `DpuBypass`, plus the 1/2/3-input DPU instructions.
  - Every command carries `tokens{produce, consume}`.
- **Packer:** `axelera.aipu.aingine._tasks.pack.pack_aicore_kernel(k, mode=PackingMode.SOFTWARE,
  chunk_size_limit=16384, mempool_indices=...)`.
- **C renderer:** `axelera.aipu.aingine._aicore_kernel.render.render_aicore_kernel(k, AICoreKernelRenderConfig(...))`.
  - For streams over 32 KB, set `packed_tasks_external_section=".dea_memory"` and use the `.dea_memory_cpu` data
    attribute.
  - Put all streams in DDR with `packed_tasks_local_size_limit=0`. Otherwise small streams land in code memory,
    and merging 5 kernels overflowed it by 2.9 KB.
- **alto's own task list:** `emit_atex_artifacts=True` writes it. Re-rendering it gives a byte-identical packed
  array, so you can start from alto's schedule and change it.
- **Binary layout** (`dump_enc.py` prints each task next to its 64-bit words):
  - **Header word:** the type in byte 0 (0 command, 1 instruction, 2 token, 3 polling, 4 start_dma, 5 poll_dma,
    6 c2c, 7 timestamp, 8 function), the task size in bytes in bits 16–31.
  - **start_dma:** `ch | count << 32`, then `src, dst, size` per transfer. An address is either
    `offset:40 | pool_idx << 48 | enabled << 56` or a raw physical address.
  - **command:** the target module id, then `module_command_header_t` (triggers:8, id:8, produce:16,
    consume:16, format:8, config:8), then the payload. For example, an IFD linear payload is
    `addr:40 | length << 48`.
  - **token:** a mode byte, then one count byte per module.

Files:

- **`gen_card.py`:**
  - What it is: one core's GEMM kernel as ATEX dicts, then the SDK pack/render, `axkernelcc`, and a zipped .axm.
  - Contract: the same as `metis_gemm.build(cores=1, split=True, pipe=True, psum=True)`. The input is
    interleaved hi/lo rows, the output is fp16, and the weights are blocked, with the DPU constants as the pool's
    tail.
  - down: its 4 K parts are summed on the card. Parts 1–3 run an "add previous" DPU program whose microcode was
    copied from alto's psum build.
  - The head: its output goes out in passes through two L1 buffers.
- **`card_build_c.py`:** `card_build.py` with these kernels, sharing `merge_sharded` and the `.axm.json` metadata,
  so `plamo3_hybrid.CardGemm` loads its output as is. A full model builds in ~30 s plus weight loading; alto takes
  ~24 s a kernel.
  `python taskstream/card_build_c.py PACKED_GPTQ cardc64.axm --rows 64`.
- **`card_prof_c.py`:** times `_run_graph` for each shape, reads core 0's kernel cycles from the device log, and
  checks one graph of each shape against numpy.
- **`run_axm.py`:** runs a default-type .axm on one input and prints the aicore0 log and the median wall time.

### The schedule we wrote

alto's GEMM schedule waits for the ODR token after every 64-column block. That serialises IMC programming,
execution and the next block. It also DMAs the 512-byte DPU constants again every block (~40 µs a call).

`gen_card` chains the blocks with hardware tokens instead:

- **MVMEXE → MVMPRG:** the IMC is reprogrammed as soon as the previous block's execution is done.
- **IFDW → software:** the task handler waits only for a weight slot to free up before the next prefetch DMA.
- **Last ODR → software:** only the last ODR produces a token to software.

Kernel time on core 0, K=2560 N=5120 M=64:

| schedule | 1 core | 4 cores |
|---|---|---|
| AxScript (`metis_gemm`) | 1106 µs | 697 µs |
| ours, alto's schedule | 1060 µs | 626 µs |
| ours, token chain | **842 µs** | 625 µs |
| DMA only (no compute) | 594 µs | 614 µs |
| compute only (no weight DMA) | 830 µs | – |

- **One core:** the token chain is 24–27% faster than AxScript. IMC programming is ~160 µs of the 842 µs at
  K=2560: with the IMC programmed once, the kernel takes 683 µs.
- **IMC ping-pong** (two weight sets in the IMC) gains nothing: programming and execution do not overlap in
  hardware.
- **Four cores:** the DMA-only time is the kernel time, so it is all card DDR.
- **M=128** runs in our stream (alto rejects it): 4 cores 737 µs against 625 µs at M=64, so twice the rows for
  +18% kernel time.

### In the full model

`_run_graph` ms per call, with core 0's kernel µs in brackets. Both models were built from the same weights and
run back to back:

| graph | ours, 64 rows | AxScript, 64 rows | ours, 128 rows | AxScript, 128 rows |
|---|---|---|---|---|
| qkv | 1.83 [410] | 1.83 [407] | 2.85 [459] | 2.71 [466] |
| o | 1.92 [322] | 2.03 [330] | 2.83 [389] | 2.88* [384] |
| gate_up | 5.26 [2111] | 6.61 [2137] | 7.86 [2182] | 8.20 [2225] |
| down | 3.21 [1214] | 3.29 [1256] | 4.93 [1440] | 5.14 [1487] |
| head | 23.19 [11670] | 23.32 [11647] | 35.17 [12473] | 34.81 [12341] |
| a pass | 316–327 ms | 350–353 ms | 477–503 ms | 522 ms |

\* One run read 4.25 ms and another 2.88 ms; that is the h8 noise.

- **Correctness:** every shape matches numpy. The errors (max rel 4.6–8.8e-4) are identical to the AxScript
  models' digit for digit.
- **Kernel time** does not change: on 4 cores qkv takes 410 µs against 199 µs alone, 10.5 MB at ~21 GB/s. The
  head moves 275 MB in 11.6 ms, ~24 GB/s.
- **Wall time:**
  - At 64 rows the kernels add up to ~109 ms of a ~320 ms pass.
  - The rest is ~0.45 ms fixed per call plus the I/O over PCIe at under 1 GB/s.
  - Wall times swing ±1 ms a call on the shared h8; kernel cycles are stable, so compare those.

That is why the gains since then came from fewer calls and less PCIe traffic (SwiGLU, then the whole MLP, in
one graph a layer), not from kernel schedules.

## 4. A hand-written C kernel

- **Build:** compile with `axkernelcc -o ai_core_kernel_0.elf -t omega-aicore ai_core_kernel_0.c`, then zip
  `model.json` with the `.c` and `.elf`, stored (`zip -0`).
  - `model.json` is default-type. The kernel `arguments: ["ddr_input", "ddr_output"]` map to `args[0]` and
    `args[1]`.
  - No constant pool or `manifest.json` is needed.
- **Addresses:** the core sees its own L1 at virtual `0x0301000000` (`__l1_base`). `va2pa()` of that is
  `0x18000000 + off`, which is what DMA and the datapath use; every core uses the same `0x18…` L1 addresses.
- **DMA:** `dma_start`/`dma_poll` from C works. A DMA copy plus a per-row absmax on the RISC-V core was
  bit-exact, and the kernel's `[M] ... cycles` line shows up in `device_peek_log`.
- **Scalar work on L1 is slow:** 34 cycles/byte uncached, 11 with the dcache on, 9 with 64-bit loads, all at
  -O3. An argmax over the vocabulary or an absmax over big activations on the core costs more than sending them
  to the host. Use C for glue only, or as a `function` task inside a stream.

## 5. The fused model in Ruby (`fused_build.rb`)

    ruby taskstream/fused_build.rb PACKED_GPTQ fused240.axm --act ACT_SCALES.json --axkernelcc VENV/bin/axkernelcc

makes what `fused_build.py --rows 240 --groups 3 --host-io --band` makes, without Python, alto or the SDK's packer:

The parts that know nothing of the model are shared with the CNN generator, in `scripts/uopgen/targets/` (its own task streams are in
`docs/notes/uop-metis-gen.md`):

- **`metis_tasks.rb`:** tasks <-> the 64-bit words of the stream (the layout is in section 3).
- **`metis_dpu.rb`:** DPU programs over virtual registers, scheduled and allocated. nq's 750 and 910 instructions a row are written
  with it. They compute the same expressions as alto's (`test/taskstream.rb` compares them symbolically), in another order.
- **`metis_kernel_c.rb`:** the C around a stream, and its compilation. **`stored_zip.rb`:** the container's zip.

The model's own, here:

- **`metis_kernels.rb`:** the seven kernels as task lists: `gemm` (o, qkv, head), `mlp`, `nq` (nqc, nqs), `gmax`. The schedule is
  alto's; o, qkv, head, mlp and gmax come out as the very same words.
- **`constants.rb`:** the constant pools: weights in the IMC's order, scales, the lookup tables.
- **`fused_build.rb`:** the graphs, `model.json` and the container.

At 240 rows every constant pool, graph and memory pool equals the Python build's. The build takes ~10 s of CPU; the rest is writing
2.6 GB. On h8 (`plamo3_serve run`, the two models in turns) all 512 and all 1024 answers are the same, token for token, at the same
speed:

| tok/s | 512 requests | 1024 requests |
|---|---|---|
| `fused_build.py` (alto) | 440.2 | 511.6, 508.8 |
| `fused_build.rb` | 438.2, 440.6 | 510.3, 509.5 |

`../test/taskstream.rb` checks all of this without the SDK, against digests of alto's words.

### The DPU's rules

Read off alto's programs and tested on the card one at a time. Breaking one gives wrong numbers, not an error.

- **Two register files.** 32..39 can be read freely. 64..127 has one read port: an instruction may read only one register of it
  (the same one twice is fine). There is nothing at 40..63.
- **A lookup's table counts:** it is a register of 64..127, so the lookup's argument has to be in 32..39. Otherwise the result is 0.
- **Coefficient pairs** (opcode 1 loads one from two rows, opcode 3 computes `a * pair[0] + pair[1]`) are in a third file.
- **Operands are interlocked:** any order that keeps the dependences and each stream's order is right. Twenty schedules of nq gave the
  same bits.
- **The order still costs time:** nqc on one core took 283k cycles in source order, 237k in alto's and 230k in ours.
- **A stream's last write in a loop body** has 16 added to its port.

## Host runtime (axruntime)

- **Fixed cost:** an empty kernel with 64-byte I/O costs 0.43 ms median per `run()`. Calling the C API through
  ctypes is the same 0.45 ms, so the Python wrapper adds nothing.
- **No async:** `axr_run_async_model_instance` returns `AXR_ERROR_NOT_IMPLEMENTED`, and there is no batched
  or queued graph API. Overlap comes from threads instead: a second thread does its host work while the card
  runs the first thread's graph.
- **`double_buffer=1`:** this instance property cuts the fixed cost to ~0.19 ms, but sync `run()` then returns
  wrong outputs: 5 of 5 calls with changing inputs were wrong, and not simply the previous call's result (the SDK
  documents a depth-2 pipeline: a call returns the result of the call two before). On the fused graph-type model it
  saved nothing and failed a DMA transfer. Do not use it.
- **dmabuf I/O:** the `input_dmabuf`/`output_dmabuf` properties gave nothing on ResNet50 (1155 against 1181
  img/s). They are untested here.

## Device traps

- **Code memory full gives wrong results, not an error.** A core's 64 KB holds the one `model.elf` of every
  kernel: `.text`, `.rodata` (alto puts task streams under 32 KB there), `.data`, `.bss`, and the stack. Adding a
  sixth kernel took the image to ~63.6 KB. It still loaded and ran, but every qkv graph then returned the result of
  whichever qkv graph ran first (its patched pool addresses apparently overwritten, as if the stack ran into
  `.bss`). `axm_graph.streams_to_ddr` moves every stream to `.dea_memory` (DDR) and runs it with
  `task_handler_run_stream`; the image is then ~33 KB. Check the section sizes (`readelf -S model.elf`) after a
  merge.
- **Cross-core sync inside a graph works:** a core's call list can hold several kernels, and `c2c_init()` plus
  `c2c_barrier(cores)` at the top of a kernel (the SDK's multicore wrapper does the same) makes all cores finish
  their earlier calls first. `post_kernels.py` uses that to sum the cores' partial MLP outputs on the card.

- **More than 16 transfers in one `start_dma`** gave `ZE_RESULT_ERROR_DEVICE_LOST` in `gen_card`, which groups them by 16. alto
  itself puts up to 32 small ones (1280 bytes) in a task, and those run. The card recovered for later runs; if it doesn't, use `axdevice --reload-firmware`.
- **Tokens:** don't leave produced tokens unconsumed; only the last ODR of a kernel produces to software.
- **DEVICE_LOST** (dmesg "IRQ MSI timeout") also came from an unused L1 buffer and from `A.barrier` inside
  `A.AICore`.
- **Shared card:** h8 is shared with other NPU jobs. Run under `flock ~/cache/npu.lock`.
