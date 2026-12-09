# PowerVR: 8-bit dot throughput and hiding transfer latency, findings and a board test plan

Status: a study from source code, written 2026-12-08. Sections A to C come from reading the sources.
Section D is the first run on a PowerVR board: an Allwinner A733 tablet (BXM-4-64, Imagination's closed
driver on Android), where `vk_peak` and `gles_peak` also measured the GPU's peak throughput. yakogl
(configuration 1) and Mesa (configuration 3) have not run on a board yet.

Sources read:

| What | Version | Where it came from |
|---|---|---|
| yakogl | `5944b57d` | github.com/signal-slot/yakogl (shallow clone) |
| Mesa | 25.2.8 | Ubuntu 24.04 source package `mesa 25.2.8-0ubuntu0.24.04.5`. yakogl ports from 26.2.1, so line numbers and some details differ (see A3) |
| Linux | 6.17 | Ubuntu source package `linux-hwe-6.17 6.17.0-42.42`, `drivers/gpu/drm/imagination` |

Paths below are relative to each tree's root. "Kick" means one submission of recorded work to the GPU.

## The questions

1. Why is the per-element throughput of a `dot` the same for fp32 and uint8 on yakogl's PowerVR path,
   when the GPU's specification says 8-bit integer work runs 4 times faster?
2. Where do the CPU and the GPU wait for each other, in yakogl, in Mesa and in Linux? How could a driver
   hide the latency of moving data to the GPU and of the computation?
3. The same two questions for compute shaders.

## A. The 8-bit dot product

**Summary.** Nothing between the GLSL and the hardware uses 8-bit arithmetic. Inputs are widened to
32 bits before the shader computes, and `dot` becomes one 32-bit float multiply-add per element. Every
element type therefore costs the same per element. A packed uint8 dot written by hand with integer
operations costs more than fp32, not less (B, the instruction counts).

### A1. yakogl

- **`dot` becomes `fmul` then `fmad`.** `src/shaderc/online/powervr/select.rs:2425` (`fn dot`) expands
  `Fdot2/3/4` into one `fmul` and one `fmad` per remaining element, all `OpType::F32`.
  - The internal format keeps `dot` as a single operation only for the GC7000, which has `DP2/3/4`
    (`src/shaderc/online/ir.rs:219`).
- **No 8-bit types are selected.** `op_type()` (`select.rs:155`) returns only F32, S32 or U32. `OpType`
  has `U8`, `S8`, `U16` and `S16` (`sel.rs:180`), but nothing selects them.
- **The packed 8/16-bit instruction is decode-only.** The USC's `int8_16` instruction is in the
  encoding tables generated from Mesa: `main_op` 5, ops `add / mul / mad_0_1 / mad_2_3`, formats
  `8bit / 16bit` (`powervr/isa_tables.rs:46-47, 60, 309-311`). No code outside that file uses it; it is
  there to decode and re-encode existing binaries.
- **Precision qualifiers have no effect on PowerVR.** `lowp`/`mediump` are recorded
  (`src/shaderc/online/precision.rs`), but only the Mali back end acts on them.
- **8-bit data is 32 bits by the time the shader reads it.**
  - Vertex attributes: "the vertex fetch reads float32 only: the GL core converts the rest"
    (`src/pvr/backend.rs:11966`, `native_attrib_formats: 0`). `GL_UNSIGNED_BYTE` is converted on the
    CPU at every draw (`src/gl/draw.rs:1056-1085`, `convert_attrib` at `:1262-1270`).
  - Textures: `smp` returns 32-bit floats for `sampler*` and 32-bit integers for `usampler*`
    (`select.rs:148-151`).
- **The language has no 8-bit type.** GLSL ES has none, and `dot()` takes floats only. A "uint8 dot" is
  therefore a float `dot` on converted bytes, or a hand-written integer sequence.

### A2. Static instruction counts from yakogl's PowerVR compiler

The probe's fragment shaders (`tools/pvr-probe/gles_probe.c`) were compiled with yakogl's own PowerVR
compiler at `5944b57d`, through a throwaway test in a local clone. The test called `compile_targets` in
`src/shaderc/online/powervr/chain.rs`, built with `cargo test --lib --features
gpu-powervr,host-test,shaderc-online`, and was not committed.

All seven builds compile, loops with a uniform bound included. The table counts static operations in
the whole program, so the loop body is counted once. Columns are the DOT=1 build minus the DOT=0 build,
i.e. what one dot product adds to the loop body.

| Variant | What one dot adds |
|---|---|
| fp32 (`vec4` from RGBA32F) | `fmul` 1, `fmad` 3, `fadd` 1, `mbyp` 11 |
| unorm8 (`vec4` from RGBA8) | the same shader as fp32: the texel is already floats |
| uint32 (`uvec4`, `a.x*b.x + ...`) | `imadd32` 8, `mbyp` 11 |
| packed uint8 (four bytes in a `uint`) | `imadd32` 8, `logical` 6, `shift` 6, `bbyp0bm` 12, `mbyp` 11 |

Raw output, programs of 121 to 169 operations:

```
fs_fp32 DOT=0: 148 ops  fadd 10 fmad 1 imadd32 2 mbyp 71 ...
fs_fp32 DOT=1: 168 ops  fadd 11 fmad 4 fmul 1 imadd32 2 mbyp 82 ...
fs_u8packed DOT=0: 121 ops  imadd32 4 logical 2 mbyp 56 shift 1 bbyp0bm 3 ...
fs_u8packed DOT=1: 169 ops  imadd32 12 logical 8 mbyp 67 shift 7 bbyp0bm 15 ...
fs_u32 DOT=0: 145 ops  imadd32 10 mbyp 68 ...
fs_u32 DOT=1: 168 ops  imadd32 18 mbyp 79 ...
```

**Prediction for the board:**
- fp32 and unorm8 cost the same per element.
- uint32 costs about twice as much: two `imadd32` against one float multiply-add.
- Packed uint8 costs several times more than fp32: about 32 ALU operations against 4. It does not run
  4 times faster.

The many `mbyp` operations (register moves) on every variant are a separate cost worth a look in the
compiler.

### A3. Mesa, the code yakogl's compiler was ported from

Paths are relative to `src/` in Mesa 25.2.8.

- **`dot` is split by Mesa's generic code.** pco runs `nir_lower_alu_to_scalar` (`imagination/pco/pco_nir.c:271`).
  That pass sends `fdot2/3/4` (`compiler/nir/nir_lower_alu_width.c:378-383`) to `lower_fdot`
  (`:177-214`), which emits `fmul` followed by one `ffma` per remaining element.
- **`int8_16` has no compiler op.** It appears only in the encoding description
  `imagination/pco/pco_isa.py` (`:924`, enums `:1010-1024`, bit structs `:1472` onward). The op list
  `pco_ops.py` and the op-to-encoding map `pco_map.py` never mention it.
- **pco's compiler options ask for nothing 8- or 16-bit** (`pco_nir.c:30-41`).
  - `has_udot_4x8` and `has_sdot_4x8` are not set. Mesa's optimiser therefore expands a packed byte dot
    into byte extracts, `imul` and `iadd` (`compiler/nir/nir_opt_algebraic.py:374-389`).
  - There's no 16-bit float option either.
- **No integer multiply or add in 25.2.8.** This version's `pco_trans_nir.c` translates neither `iadd`
  nor `imul`. yakogl's integer support follows the newer 26.x.
- **8-bit data is unpacked to floats.** `nir_op_unpack_unorm_4x8` becomes a single `unpck` to four
  32-bit floats (`pco_trans_nir.c:941-948`, `PCO_PCK_FMT_U8888`, `.scale = true`).

### A4. What it would take to get the 8-bit rate

1. Add `int8_16` (`mad_0_1` / `mad_2_3`) as a compiler op in yakogl's selector (or in pco), and set
   `has_udot_4x8`.
2. Find a way to express it from GLSL ES. ES 3.0 has no `dot` on packed bytes, so the compiler would
   have to recognise the byte-extract pattern of the packed variant above.
3. Stop the CPU from widening 8-bit vertex attributes (B1, item 4).

Imagination's closed-source driver lists OpenCL as a client API
(`third_party/ti-img-rogue-ddk-25.2/include/rgx_common.h:163` in yakogl), so its OpenCL compiler may
use the instruction through `cl_khr_integer_dot_product`. This is unverified.

## B. Where the CPU and the GPU wait

### B1. yakogl (PowerVR back end)

Uploads into **buffers** already avoid waits: a buffer the GPU still reads is moved to other pages
first, copy-on-write (`detach_from_pending_kick`, `src/gl/buffer.rs:169`; `glBufferData` `:441`). The
waits that stop the CPU and GPU overlapping:

| # | Wait | Code | Fix |
|---|---|---|---|
| 1 | **Updating a texture a pending kick reads** submits the frame and waits for the GPU to go idle (`flush()`, `finish()`). V3D avoids it by sampling copies of the texels; PowerVR has `samples_texel_copies: false`. A texture used by the frame still being recorded counts as pending. | `src/gl/texture.rs:1013-1015`, `src/pvr/backend.rs:12028` | Fresh storage per update while the old one is busy, as buffers do |
| 2 | **`glReadPixels`, pixel-pack buffer or not**, waits for every kick (`gpu_idle_for_cpu`), not the one that drew the target, then copies on the CPU | `src/gl/framebuffer.rs:3515`, `:3411` | With a pack buffer: record the copy, return, and wait at map or use for that kick only |
| 3 | **`GL_MAP_UNSYNCHRONIZED_BIT` is accepted but ignored for writes**: a busy buffer is still copied | `src/gl/buffer.rs:1192` | Write in place when the flag is set. Fences are per kick (`src/gl/egl.rs:671`), so a ring buffer with fences then works |
| 4 | **Vertex attributes that aren't float32 are converted on the CPU at every draw**, even when the buffer hasn't changed | `src/gl/draw.rs:1262-1270`, `src/pvr/backend.rs:11966` | Cache the converted copy per buffer version and format; better, fetch raw bytes and unpack in the shader (`unpck` U8888) |
| 5 | **Fence waits poll**: every 1 ms by default, every 20 µs with `CONFIG_YAKOGL_DRV_GPU_PVR_FINE_WAIT` (default on the AM62P). The GPU interrupt (GIC SPI 241) has no handler. | `driver/docs/pvr-render.md:77-82` | Connect the interrupt |
| 6 | **At most 4 kicks in flight**: kick N waits for kick N−4 (frame sets) | `src/pvr/backend.rs:284`, `docs/notes/pvr-frameset-wait.md` (yakogl) | A memory budget, not a dependency. The study found terrain GPU-bound with it |

The cost of each kick (0.25–0.9 ms of firmware start-up measured) is studied in yakogl's
`docs/notes/am62p-slow-terrain.md` and `pvr-chain-one-submit.md`.

**What an application can do today, without driver changes:**
- Rotate through ≥ 5 input textures and call `glFlush` after each batch, so no upload writes a texture
  that a pending kick reads.
- Or put the inputs in buffers.
- Upload attributes as float32.
- Read back rarely: render several batches into one target and call `glReadPixels` once.
- Poll fences with `glClientWaitSync(..., 0)` rather than blocking.

### B2. Mesa's PowerVR Vulkan driver (`src/imagination/vulkan`)

- **Every `vkQueueSubmit` waits on the CPU for the previous submit to finish.**
  - `pvr_driver_queue_submit` (`pvr_queue.c:941`) first calls `pvr_clear_last_submits_syncs`
    (`:787-833`). That does `vk_sync_wait_many(..., UINT64_MAX)` on the previous submit's job fences.
  - This applies to graphics, compute and transfer.
  - A submission thread would move the block off the application thread (`pvr_device.c:1918-1922`,
    `pvr_queue.c:78`). Neither kernel interface enables it: the proprietary one sets
    `supports_threaded_submit = false` (`winsys/pvrsrvkm/pvr_srv.c:733`), and the upstream one
    (`winsys/powervr`) never sets it.
- **Vertex input:** one DMA per attribute, with a TODO to merge them (`pvr_pipeline.c:1359-1364`). The
  shader side accepts float32 input only (`pco_trans_nir.c:190`, "TODO: f16 support").
- **The device is Vulkan 1.0 and not conformant.** It needs `PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1`
  (`docs/drivers/powervr.rst`), and offers `shaderInt16 = false` (`pvr_device.c:248`).
- **No OpenCL.** rusticl, Mesa's OpenCL, runs only on Gallium drivers, and Mesa has none for PowerVR.

### B3. Linux (`drivers/gpu/drm/imagination`): the reference for B1 items 5 and 6

- **Completion is interrupt-driven.** `pvr_device_irq_handler` (`pvr_device.c:269`) processes the
  firmware's messages and wakes waiters and queues at once (`:226-233`).
- **Ordering between jobs stays on the GPU.** Dependencies on fences the firmware can wait on are
  written as firmware commands, so the CPU doesn't wait (`pvr_queue.c:352-413`).
- **Geometry and fragment jobs go in as a pair** (`pvr_job.c:671-672`).
- **When the client command buffer is full, the job waits on a fence**, not a spin
  (`pvr_queue.c:937-1003`).
- **Latency to watch:** the GPU powers off after 50 ms idle (`pvr_drv.c:1430`,
  `pm_runtime_set_autosuspend_delay`). Work with gaps longer than that pays power-up first.

### B4. Compute shaders

- **yakogl:** ES 2.0 and 3.0 only. `glDispatchCompute` exists only in the bundled `gl31.h`/`gl32.h`, so
  compute-style work goes through draws and everything in B1 applies.
- **Mesa:** `pvr_process_compute_cmd` (`pvr_queue.c:318`) runs inside the submit that first waits for
  the previous one. The same pco compiler builds compute shaders with the same options, so A3 applies.
  Mesa 25.2.8 exposes none of `VK_KHR_shader_float16_int8`, `VK_KHR_8bit_storage` or
  `VK_KHR_shader_integer_dot_product`.
- **Linux:** compute jobs (`DRM_PVR_JOB_TYPE_COMPUTE`, `pvr_job.c:286`) use the same queue machinery as
  B3.

## C. The probes (`tools/pvr-probe`)

| File | What |
|---|---|
| `gles_probe.c` | OpenGL ES 3.0 + EGL; six tests (below) |
| `vk_probe.c`, `shaders/*.comp`, `shaders/*.spv.h` | Vulkan 1.0 compute: device features, submit blocking, compute dot. The SPIR-V headers are generated and committed, so a board needs no shader compiler |
| `vk_peak.c`, `shaders/peak.comp`, `gen_peak.sh` | Vulkan peak ALU (fp32, mediump, fp16, int32/16/8, packed 8-bit dot) and memory bandwidth (D). `gen_peak.sh` builds its SPIR-V at build time, so it needs `glslangValidator` on the build host |
| `cl_peak.c` | OpenCL peak ALU with the 8-bit dot built-ins, loading the driver with `dlopen` (D7). `-dump` saves the program binaries, `-bin` runs one |
| `cl_gemm.c`, `gemm_splice.py`, `gemm_fuse64.py` | OpenCL int8 GEMM with CPU checking (D10, D11); `gemm_splice.py` runs Mesa-compiled code inside its closed-driver kernel (D10); `gemm_fuse64.py` fuses its u64 loop's 64-bit multiply-adds (D11) |
| `cl_sem.c`, `usc_patch.py` | Learn what a patched USC instruction computes: `cl_sem` runs `a*b + c` on fixed inputs, `usc_patch.py` writes `int8_16` into its binary and into `cl_peak`'s (D8) |
| `gles_peak.c` | GLES 3.2 fragment-shader peak ALU, highp against mediump, with `-c` chains and `-u` unroll (D) |
| `Makefile` | `make` builds `gles_probe` and `vk_probe` into `build/pvr-probe/`; `make peak` builds the two peak probes; `make spv` regenerates the committed SPIR-V |

### Building

Native build on a Linux board with GLES and Vulkan development files:

```bash
make -C tools/pvr-probe
```

Cross build against the board's root filesystem:

```bash
make -C tools/pvr-probe CC=aarch64-linux-gnu-gcc SYSROOT=/path/to/rootfs
```

Only one of the two:

```bash
make -C tools/pvr-probe gles
```

### Configurations to run

| # | Board software | Probe | What it shows |
|---|---|---|---|
| 1 | yakogl on the AM62P (Zephyr) | `gles_probe` built into the image (below) | A1, A2, B1 |
| 2 | Linux with Imagination's closed driver (TI SDK) | `gles_probe` | The closed driver as a baseline: does its compiler or upload path do better? |
| 3 | Linux 6.8+ with the upstream `powervr` kernel driver and Mesa's Vulkan driver | `PVR_I_WANT_A_BROKEN_VULKAN_DRIVER=1 vk_probe` | B2, B3, B4 |
| 4 | Linux with Imagination's closed Vulkan driver | `vk_probe` | The closed driver's submit path, and whether it offers the 8-bit extensions |

**yakogl (configuration 1).** yakogl runs as a Zephyr image with no Linux underneath, so `gles_probe`
goes into the image instead of being run as a program:

- Build the image for ES 3.0. The C builds report ES 2.0 by default (CMake `YAKOGL_REPORT_ES2`,
  Kconfig `YAKOGL_REPORT_ES2`, make `REPORT_ES2`), and in that mode the compiler refuses
  `#version 300 es`.
- Keep the in-process compiler (`shaderc-online`, the default). The probe's shaders aren't in any
  offline table.
- Compile `gles_probe.c` with `-DPROBE_NO_EGL` and a clock, for example:

  ```c
  #include <zephyr/kernel.h>
  #define PROBE_NO_EGL
  #define PROBE_NOW_US() ((double)k_cyc_to_ns_floor64(k_cycle_get_64()) / 1e3)
  #include "gles_probe.c"
  ```

- Call `probe_main(argc, argv)` once an ES 3.0 context is current on a pbuffer. gl_test's bring-up
  does the same (`driver/tools/pvrlab/gl_test.c`, `eglCreatePbufferSurface` at `:3219`).
- Record the yakogl commit and whether `CONFIG_YAKOGL_DRV_GPU_PVR_FINE_WAIT` was on; the fence test
  depends on it.

### Parameters

Defaults: 256×256 pixels, k = 64 loop iterations, n = 20 iterations of each timed loop, a ring of 5
textures.

- **Raise `-k` until one draw takes 2–10 ms** (the `draw(k)` and `draw ... us` figures). Shorter draws
  measure the kick's fixed cost, not the work.
- `-w`/`-h` change the pixel count; `-n` trades run time for stability.
- `-t dot,texsub` runs a subset.

`vk_probe` takes:
- `-n` invocations (default 65536);
- `-k` loop iterations (default 256);
- `-m` number of submits (default 8);
- `-d` device index, listed first in the output.

### What each test checks and what to expect

Every figure is a median over repeated runs, measured on the CPU clock: the probes use no timer
queries, which the drivers here may not have.

| Test | Prints | Expected on yakogl (from B1) | Expected elsewhere | How to read it |
|---|---|---|---|---|
| `dot` | ns per pixel per loop iteration, with and without the dot, and the dot's share per element. The slope between k and 2k cancels raster, fetch and write | fp32 ≈ unorm8 < uint32 < packed uint8, by about the ratios of A2 | Configuration 2 may differ if its compiler uses `int8_16` | packed uint8 below fp32 means the 8-bit rate is in use |
| `texsub` | `glTexSubImage2D` time with one texture and with a ring; time per iteration | **single**: median `glTexSubImage2D` ≈ draw time, per iteration ≈ draw + upload. **ring**: median ≈ upload alone, per iteration ≈ draw | An asynchronous driver: both like the ring | single minus ring per iteration is the latency hidden by overlap |
| `readback` | (a) `glReadPixels` to memory; (b) into a pack buffer, then the map; (c) two batches deep | (b) the call ≈ draw time and the map ≈ 0; (c) ≈ draw + copy | Asynchronous: (b) call ≈ 0 and the wait moves to the map; (c) ≈ max(draw, copy) | (b) call ≈ 0 shows asynchronous readback |
| `unsync` | map time of 4 KiB in a busy 4 MiB buffer, with and without the flag | both the same (the copy) | Honoured: UNSYNCHRONIZED a few µs | |
| `attrib` | `glDrawArrays` CPU time for 1 M vertices, float32 against unorm8, unchanged buffer | unorm8 CPU time ≫ float32 (a conversion per draw) | Hardware fetch: both small | |
| `fence` | draw + `glClientWaitSync` time, light and heavy draws, and how many waits land on a whole millisecond | 1 ms poll: light ≈ 1000 µs, most on whole ms. 20 µs poll: no clustering | Interrupt: light well under 1 ms | |
| vk `info` | `shaderInt16`, the 8-bit and dot-product extensions | — | Mesa 25.2.8: none | Any `=1` on PowerVR is worth noting |
| vk `submit` | time of each `vkQueueSubmit` back to back; one submit carrying all the command buffers | — | Mesa (B2): each call after the first ≈ the one-dispatch time; the single submit returns quickly | lavapipe here: about 1 µs per call after the first |
| vk `dot` | ns per invocation per loop iteration, fp32 against packed uint8 | — | Mesa: packed uint8 slower (A3) | |

### Reference output (llvmpipe/lavapipe on this machine; checks that the probes work, not timings)

`gles_probe -w 128 -h 128 -k 64 -n 10`: all six tests ran with 0 GL errors. llvmpipe is a CPU JIT, and
its `dot` subtraction comes out negative: it doesn't model a GPU's ALU cost.

`vk_probe -n 16384 -k 256 -m 6`: lavapipe offers all three 8-bit extensions, and its `vkQueueSubmit`
doesn't block (10.0 µs, then 0.3–1.4 µs, while one dispatch takes 3.6 ms). That is the non-blocking
pattern to compare a PowerVR run against.

### Results to record from a board

For each configuration: the board, the GPU (BVNC), the driver and its version or commit, the kernel,
the parameters, and every `result:` line. Then fill in:

| Configuration | dot ns/element fp32 / unorm8 / u32 / u8packed | texsub single / ring per iteration (µs) | readback (b) call / map (µs) | unsync plain / UNSYNC (µs) | attrib CPU float32 / unorm8 (µs) | fence light median (µs) | vk submit 2nd..mth call (µs) |
|---|---|---|---|---|---|---|---|
| 1 yakogl | | | | | | | — |
| 2 closed GLES (A733, Android, D) | not measurable: the closed compiler folds the loop (D3) | 1246 / 868 | 349 / 2073 | 357 / 356 | 10.9 / 25.7 | 372 | — |
| 3 Mesa Vulkan | — | — | — | — | — | — | |
| 4 closed Vulkan (A733, Android, D) | — | — | — | — | — | — | 11.5–14.3 (does not block) |

## D. On a board: Allwinner A733, PowerVR BXM-4-64, closed driver

Run 2026-12-08 on an Allwinner A733 tablet (ALLDOCUBE iPlay 70 S, `ro.board.platform=sun60iw2p1`) on
Android 15. The GPU is `PowerVR B-Series BXM-4-64 MC1`, with Imagination's closed driver: GLES
`OpenGL ES 3.2 build 24.2@6643903`, Vulkan driver version `0x6560bf`, API 1.3. Everything ran as the adb
shell user, so the GPU clock could not be read or pinned (D1). Built with NDK r28
(`aarch64-linux-android34-clang`); Android's GLES 3 library is `-lGLESv3`:

```bash
make -C tools/pvr-probe all peak CC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/aarch64-linux-android34-clang \
    GLES_LIBS="-lEGL -lGLESv3" OUT=$PWD/build/pvr-probe-android
adb push build/pvr-probe-android/{gles_probe,vk_probe,vk_peak,gles_peak} /data/local/tmp/
```

This is configurations 2 and 4 of C, on Android rather than the TI SDK's Linux.

### D1. Clock, and the peak to compare against

- **The GPU ran at 1008 MHz.** The device tree's `gpu-opp-table` lists 400, 600, 800 and 1008 MHz. Its
  values aren't readable as the shell user, but the node names give the frequencies.
- **Vulkan timestamps are mis-scaled.** `timestampPeriod` says 512 ns. Under load, GPU timestamp deltas
  are 2.016 × the CPU clock's. 2.016 = 1008 / 500: the counter ticks at the GPU clock / 256, and the
  driver assumes a 500 MHz clock. While the clock was still ramping, the ratio read 1.59 (≈ 800 MHz).
  `vk_peak` therefore times on the CPU clock, and prints the ratio, which shows the GPU clock.
- **DVFS:** the first dispatches run at a lower clock. Every probe in D keeps the GPU busy for about a
  second before it measures, and compares k with 2k iterations.
- **Peak at 1008 MHz:** BXM-4-64 is rated at 64 FP32 FLOPs a clock, i.e. 32 FMA/clock =
  **32.3 G FMA/s fp32**. The measured fp16 path runs at twice that, **64.5 G FMA/s**.

### D2. Peak ALU throughput (`vk_peak`, `gles_peak`)

The kernels run independent dependency chains, so nothing folds and there is ILP. "c4u8" means 4 chains
of a vec4, written out 8 times per loop iteration. Medians; runs repeated within about 2%.

| Operation | Vulkan compute (`vk_peak`) | GLES fragment (`gles_peak`) | Share of peak |
|---|---|---|---|
| fp32 FMA, 8 chains, no unroll | 24.2 G/s (`f32`) | 25.7 G/s (`-c 8 -u 1`) | 75–80% of 32.3 |
| fp32 FMA, unrolled | **29.8 G/s** (`f32_c2u8`) | **29.5 G/s** (`-c 4 -u 8`) | 92% |
| mediump / RelaxedPrecision, no unroll | 29.0 G/s (`f32mp`) | 25.2 G/s | — |
| mediump / RelaxedPrecision, unrolled | **54.0 G/s** (`f32mp_c4u8`) | **48.0 G/s** | 84% / 74% of 64.5 |
| explicit `float16_t` (`f16vec4`), no unroll | 7.5 G/s (`f16`) | — | 12% |
| explicit `float16_t`, unrolled, `a*m+c` | 38.2 G/s (`f16_c4u8`) | — | 59% |
| int32 / int16 / int8 multiply-add | 15.6–16.0 G/s, all three | 16.0 G/s (int32, mediump int) | 16 a clock: half the fp32 rate |
| `dotPacked4x8EXT` + add | 8.0 G MAC/s (`dot8`) | — | — |
| `dotPacked4x8AccSatEXT` | 6.4 G MAC/s (`dot8sat`) | — | — |
| byte dot written out by hand (shifts, masks, `imul`) | 8.0 G MAC/s (`emu8`): the same as `dot8` | — | — |
| `unpackUnorm4x8` then fp32 `dot` | 11.9 G MAC/s (`u8f`) | — | — |

What this shows:

1. **fp32 is close to peak** (92%) once the shader has enough independent work. Unrolling with 2–4
   chains does better than 8 or 16 chains without unrolling. Local sizes from 32 to 512 made no
   difference.
2. **The fp16 rate is real, but only through precision qualifiers and pairable operations.** mediump
   (SPIR-V `RelaxedPrecision`) with unrolled independent FMAs reaches 54 G/s, 1.8× fp32. With dependent
   chains and no unroll, mediump gains only 1.2× in Vulkan and nothing in GLES. The compiler seems to
   pair two independent fp16 ops into one issue slot.
3. **Explicit 16-bit types are slow on this driver.** `f16vec4` with `fma` runs at 7.5 G/s, ¼ of fp32,
   even though `shaderFloat16` is offered. Unrolled `a*m+c` recovers 38 G/s, still below mediump.
   Use `mediump`/`RelaxedPrecision` on 32-bit types, not `float16_t`.
4. **No 8-bit rate.** `VK_KHR_shader_integer_dot_product`, `shaderInt8` and 8/16-bit storage are all
   offered, but every `integerDotProduct*Accelerated` property is 0. `dotPacked4x8EXT` runs at exactly the
   speed of the hand-written byte extraction, and `i8vec4`/`i16vec4` arithmetic runs at the int32 rate.
   This answers A's question for the closed driver as well: its compiler doesn't use `int8_16` either,
   at least not from Vulkan.
5. **The fastest way to use 8-bit data is to convert it to floats.** Unpacking with
   `unpackUnorm4x8` and doing a float dot (11.9 G MAC/s) beats the "native" packed dot (8.0). In a
   real kernel, unpack each loaded byte once and reuse it in mediump FMAs: the bound then approaches the
   54 G/s mediump rate, against 8 for the packed dot.
6. **Integer multiply-add is half rate** (16/clock), whatever the width.

### D3. The `gles_probe` `dot` test does not survive an optimising compiler

At k = 2048 (2.6 ms a draw, so the kick's cost is gone), `dot fp32` reports 0.0187 ns per pixel per
iteration. That is 0.6 lane-instructions per iteration at 32 lanes and 1008 MHz, for a body of 4 adds and
4 FMAs. The closed compiler rewrites `a += u_step; acc += dot(a, b)` in closed form (the dot of a linear
sequence is linear in the loop counter), so the timing measures the loop counter, not the dot. Its
`dot` figures are therefore no ALU cost on this driver, and could mislead on any compiler that does
strength reduction. `vk_peak`/`gles_peak` don't have this problem: each step depends non-linearly on the
previous one (`x = x*m + c` repeated, or a dot of the previous result). On yakogl the test stays useful,
because yakogl's compiler doesn't do this rewrite (A2).

### D4. Memory bandwidth (`vk_peak -t mem`)

| | GB/s |
|---|---|
| GPU copy, 64 MiB → 64 MiB (counted as read + write) | 6.5 |
| GPU read of 64 MiB | 5.6 |
| CPU read, 1 / 2 / 4 / 8 threads (a throwaway benchmark) | 5.0 / 7.9 / 9.6 / 10.0 |

The four Vulkan memory types (device-local alone, lazily allocated, host-coherent, host-cached) give the
same GPU bandwidth within 2% (`-M`). The GPU gets about 55–65% of what the CPU cores get from the same
DRAM (`ro.boot.dramfreq` 1800). A kernel that does fewer than about 10 fp32 FMA per byte loaded (54
G/s mediump ÷ 5.6 GB/s) is memory-bound on this board.

### D5. Transfer and latency (`gles_probe`, `vk_probe`, defaults: 256×256, k = 64)

The draws here are short (about 0.1 ms), so these are the latencies of small kicks.

- **texsub:** one texture, 1246 µs per iteration; a ring of 5, 868 µs. The upload alone takes
  562 µs. The closed driver also waits, or copies, when the texture is still in use, and the ring hides
  about 380 µs. Rotating textures (B1's advice) helps here too.
- **readback:** `glReadPixels` into a pack buffer returns after 349 µs, and the map waits 2073 µs.
  Client-memory `glReadPixels` takes 2892 µs. So the readback is asynchronous: the wait moves to the map.
- **unsync:** mapping 4 KiB of a busy 4 MiB buffer takes 357 µs with `GL_MAP_UNSYNCHRONIZED_BIT` and
  356 µs without. The flag saves nothing on this driver either.
- **attrib:** `glDrawArrays` of 1 M vertices costs 10.9 µs of CPU with float32 and 25.7 µs with unorm8.
  The vertices aren't converted on the CPU per draw (that would cost milliseconds).
- **fence:** a light draw plus `glClientWaitSync` has a median of 372 µs, with no clustering on whole
  milliseconds. Completion is interrupt-driven.
- **vk submit:** each `vkQueueSubmit` takes 11.5–17.5 µs back to back while a dispatch runs 3.4 ms.
  Unlike Mesa (B2), the closed Vulkan driver doesn't wait for the previous submit.

### D6. How to get peak throughput from this GPU (closed driver)

- Write float kernels with **`mediump` (GLES) or `RelaxedPrecision` (Vulkan GLSL `mediump`)** on 32-bit
  types, and give each invocation **several independent FMAs per step** (unroll by 4–8, 2–4
  accumulators): 48–54 G FMA/s. Highp fp32 tops out at about 30.
- **Avoid `float16_t`/`f16vec*` and `dotPacked4x8EXT`.** Both are offered but slow on this driver.
- **8-bit data:** load packed, `unpackUnorm4x8`/`unpackSnorm4x8` once, compute in mediump.
- **Keep about 10 FMA per byte loaded**, or the 5.6 GB/s memory bound dominates.
- **Warm up before you time anything, and time on the CPU clock:** DVFS starts low, and Vulkan
  timestamps are off by 1008/500 here.

### D7. OpenCL (`cl_peak`): the closed driver's third compiler

Imagination's OpenCL is at `/vendor/lib64/libPVROCL.so`, and the adb shell user can load it with
`dlopen` (Android has no ICD loader). It reports OpenCL 3.0, the driver `24.2@6643903`, a 1008 MHz
maximum clock (matching D1), and `cl_khr_integer_dot_product`. Built with `make cl
CL_INC=-I/path/to/OpenCL-Headers`; it needs no OpenCL library at link time.

- **The capabilities are 0x3** (packed and unpacked 4×8 inputs), but **every `*_accelerated`
  property, 8-bit and 4×8-bit packed, is 0**: the same answer as Vulkan.

| Kernel (4 chains × 8 unrolled, 262144 work-items) | G MAC/s |
|---|---|
| `dot_4x8packed_uu_uint` + add | 9.5 |
| `dot_acc_sat_4x8packed_uu_uint` | 9.5 |
| `dot(uchar4, uchar4)` + add | 9.5 |
| byte dot written out by hand | 9.5 |
| `uchar16` / `ushort8` / `uint4` multiply-add (`x*x + c`) | 16.1 / 16.1 / 16.0 |
| `mad_sat` on `uchar16` | 16.1 |
| fp32 `fma` (`float4`) | 28.3 |
| `half8` multiply-add | 33.6 |

- **All four dot forms run at the same speed**, so they compile to the same emulation. `libusc.so`, the
  compiler back end shared by the three APIs, has `imad8`/`umad8` opcodes (its strings), but nothing
  measured here selects them.
- **No 8- or 16-bit SIMD for integers either:** byte and short vectors run at 16 lanes a clock, the
  int32 rate.
- **Measuring integer throughput in OpenCL needs non-affine chains.** With `x = x*m + c` and a uniform
  `m`, the LLVM front end composes the unrolled steps into one multiply-add, since wrap-around integer
  arithmetic is affine. The first run reported 118–127 G MAC/s that way. `cl_peak` therefore squares
  (`x*x + c`). Vulkan's compiler doesn't do this composition, so `vk_peak`'s figures stand.
- `half8` in OpenCL reaches 33.6 G/s against 54 for Vulkan `mediump`: the OpenCL compiler pairs fewer
  fp16 operations.

A program binary (`cl_peak -dump DIR`) holds the LLVM bitcode, then a `usc64` build group with the
compiled code. D8 patches that code.

### D8. The `int8_16` instruction, run by patching closed-driver binaries

No compiler on the device selects `int8_16`, so it was written into the driver's own OpenCL binaries
by hand (`tools/pvr-probe/usc_patch.py`, which checks every byte it changes).

**Method:**
- `clCreateProgramWithBinary` accepts a modified binary. There's no checksum over the code, and it runs
  the USC code in the binary rather than recompiling the bitcode.
- yakogl's USC decoder (`src/shaderc/online/powervr/decode.rs` and `listing.rs`, through a throwaway
  test) finds and lists the code: 0x1945 bytes into `cl_sem`'s binary, and 0x1fa5 into `cl_peak`'s
  i32 binary. That decoder has no op entry for `int8_16` and can't list the patched groups.
- **The 1-byte form** (`int8_16`, Mesa `I_INT8_16`) is the size of the 1-byte `imadd32`
  (`int32_64`), so it replaces it in place: `0xea` (`imadd32`) becomes `0xa8` (`mad_0_1`, unsigned,
  8-bit), and the sources, destination and group stay as they are.
- **The 3-byte `ext_sel` form** grows the group by 2 bytes. The patch:
  - sets the header's length to 7 words;
  - adds 2 to the forward branch that crosses the group (230 → 232);
  - shortens the end-of-program alignment block from 4 bytes to 2, so the code keeps its size.
- **The 2-byte `ext` form gives garbage** (the constant `0x80`), even though it fits the group's pad
  byte. The same reshuffle with `int32_64_ext` gives the right result, so the layout is fine: the
  hardware seems to read any extended `int8_16` as the 3-byte form.

**Semantics** (`cl_sem`: `o = a*b + c` on 4096 pseudo-random inputs; each model below matches every
output checked):

| Encoding | Result |
|---|---|
| `add` / `mul` / `mad_0_1`, 8-bit, 1-byte form | `a.b0 + b.b0` / `a.b0 * b.b0` / `a.b0 * b.b0 + c.b0`, low 8 bits, **replicated to all four bytes** |
| `mad_2_3` | the addend is `c.b2` |
| the same, 16-bit format | on 16-bit elements: `a.h0 * b.h0 + c.h0`, low 16 bits, replicated to both halves |
| `ext_sel` byte 2 `[3:2]` and `[1:0]` | select which byte (16-bit: half) of each multiplicand. Mesa names them `s1ch`/`s0ch`; which register is `a` can't be told from a commutative multiply |
| `ext_sel` `s2ch = ehi` | the addend element moves up one (`c.b1` for `mad_0_1`) |
| `ext_sel` `sat` | unsigned saturation with `s = 0` (`0xff*0xff` → `0xff`), signed saturation with `s = 1` |
| signed bit, no `sat` | the same low bits as unsigned |

**Throughput:** `cl_peak`'s i32 loop with all 128 `imadd32` swapped for `int8_16` runs at 15.98 G
instructions/s, against 15.96 for `imadd32`: 16 a clock, like every integer op. Swapping in `mul8` and
`add8` changes the output, which confirms the patched code is what runs.

**What it means:**
- `int8_16` is a **scalar** 8- or 16-bit add, multiply or multiply-add, with element selects and
  saturation. It is not a 4-way dot product, and not 4-wide SIMD. A 4×8 dot would need 4 of them and
  would accumulate in 8 bits, which overflows.
- Its "ideal" int8 rate is therefore one byte-MAC per instruction at the integer rate:
  **16 G MAC/s with an 8-bit accumulator**. The emulated packed dot gets 8–9.5 G MAC/s with a 32-bit
  accumulator, and fp16 `mediump` gets 54 G FMA/s.
- The fastest int8 dot on this GPU converts to fp16/fp32 (D6). `int8_16` suits saturating 8- or
  16-bit pixel arithmetic, where it replaces an `imadd32` plus clamping.
- Not measured: whether `int8_16` co-issues with a float op in the other main-ALU phase. The
  closed compiler co-issues `unpck` with `fmad` in one group.

**yakogl.** Lowering the packed dot to `int8_16` would therefore gain nothing. The patch in
[yakogl-upstream/](yakogl-upstream/README.md) makes its integer lowering cheaper instead: one dot adds 41
operations instead of 48 (A2's table). It also lists `int8_16` with the semantics above, but nothing
selects it. That patch hasn't run on a board.

### D9. Compute shaders from Mesa's compiler (`tools/pvr-probe/pco-cs`)

yakogl's compiler has no compute stage. Mesa's has one since 26.2 (25.2's driver stopped at
`unreachable("finishme: compute support")`), and Mesa 26.2 lists the A733's core: `bxm-4-64.h`, BVNC
36.56.104.183. `pco_cs` runs pco on a SPIR-V compute shader, the way `pvr_compute_pipeline_compile()` in
`pvr_arch_pipeline.c` does, and prints the USC code and where it expects its inputs. It was built against
Mesa 26.2.4 (Ubuntu 26.04's source package) and run on the host. D10 runs its code on the A733, spliced
into a closed-driver kernel.

Where a compute program's inputs are (`pvr_alloc_cs_sysvals`, `pvr_alloc_cs_shmem`,
`pvr_setup_descriptors`):

- `gl_LocalInvocationIndex`: a vertex-input register (`vi0`), written by the PDS compute program.
- `gl_WorkGroupID` and `gl_NumWorkGroups`: coefficient registers (`cf0..2`, then the next three).
  `gl_GlobalInvocationID` is computed from these and the workgroup size.
- Shared memory: coefficient registers after those, or memory (its address in two shared registers) when
  it would take more than a threshold of the coefficient store.
- Descriptors: shared registers from `sh0`, 4 dwords per buffer (address, size, offset). Push constants
  follow them, and then 3 registers of spill information, which the driver always reserves.

Results for the three examples in `tools/pvr-probe/pco-cs/examples`:

| Shader | USC bytes | temps | coefficient registers | shared registers |
| --- | --- | --- | --- | --- |
| `saxpy.comp` | 376 | 6 | 3 | 13 |
| `u8dot.comp` | 608 | 7 | 3 | 15 |
| `reduce.comp` (64 floats of shared memory) | 3528 | 6 | 287 | 11 |

- **BXM and BXS give the same bytes.** All three come out byte for byte the same for the BXS-4-64. For
  these shaders, the two cores' differences in the device info don't reach the code.
- **yakogl's decoder reads all of it.** It reads every group of all three programs. So the A733 runs the
  instruction set yakogl encodes, and Mesa's compute code can be listed and spliced with the same tools
  as the closed driver's.
- **The packed byte dot is no better in Mesa.** `u8dot.comp`'s dot (`unpack8` and four products) has 8
  `imadd32` groups (one of them computes the global invocation ID, as the only one in `saxpy.comp`
  does), 8 `msk_bbyp0s1`/`logical`/`shift` groups (byte extracts) and 2 `bbyp0bm`/`shift` groups. Like yakogl
  before the `yakogl-upstream` patch, nothing is `int8_16`.
- **`reduce.comp` reserves 4× the shared memory it needs.** Its shared memory is 71 dwords at `cf3`
  (the 64-float array and 7 dwords pco adds; one is the barrier's counter, `pco_nir_sync.c`), but its coefficient count is 3 + 284, not
  3 + 71. `pvr_alloc_cs_shmem` adds `shared_size`, which is in bytes, to `common.coeffs`, which counts
  registers, and only then shifts the size down to dwords. The program uses 71; the other 213 are
  reserved for nothing. That limits how many workgroups fit in the coefficient store at once. It is
  read from Mesa 26.2.4's source and this output, not measured.

### D10. An int8 GEMM, and Mesa-compiled code run inside a closed-driver kernel

`cl_gemm` (OpenCL) multiplies int8 matrices: C[M][N] (int32) = A[M][K] · B[K][N], with B stored
transposed so both operands are read along K, 16 bytes at a time. Each work-item computes a TM × TN block
of C. The variants differ only in how 4 bytes of A meet 4 bytes of B: `f32` converts both to float and
takes `dot` (exact: |C| < 2^24), `dot` uses `dot_4x8packed_ss_int`, `i32` converts to int and multiplies,
`h16` is `f32` in half precision (speed only; the products round), and `u64` multiplies host-packed pairs
with 64-bit integer multiply-adds (D11). Every run checks 4096 sampled
elements of C against the CPU. M = N = K = 1024, local size 16 × 4, closed driver 24.2@6643903:

| Variant | TM × TN = 4 × 4 | 2 × 2 | 2 × 4 | 4 × 8 | 8 × 4 |
| --- | --- | --- | --- | --- | --- |
| `f32` | **10.4 G MAC/s** | 7.8 | 8.4 | 10.2 | 9.1 |
| `dot` | 8.8 | 6.5 | 7.2 | 5.5 | 5.7 |
| `i32` | 8.6 | | | | |
| `h16` | 6.9 (inexact) | | | | |
| `u64` (D11) | 7.2 | | | 6.3 | 6.2 |

- **A real kernel gets 87% of the 8-bit ceiling.** `f32` at 10.4 G MAC/s is 87% of the unpack-to-float
  peak of D2 (11.9) and 32% of the fp32 FMA peak (32.3). The packed dot stays below it, as D2 predicts,
  and gets worse with larger tiles. Other shapes (512 × 512 × 2048, 2048 × 1024 × 512,
  256 × 2048 × 4096) give 10.2 to 10.9.
- **What the closed compiler makes of the 4 × 4 kernel** (its program, listed with `usc-splice scan` and
  `list`): one loop iteration (16 bytes of K for the 16 outputs, 256 MACs) is 241 instruction groups.
  Each byte is converted with one `unpck` (format `s8888`, one element), and most groups pair two
  float operations or an `unpck` with one: 58 `unpck|fmad`, 46 `fmad|fmad`, 40 `unpck|fmul` or
  `unpck|fadd`, 57 other pairs of float operations.

**The closed kernel, as a container for other code.** The dumped binary holds LLVM bitcode, metadata
and four USC programs: a one-group shared-register setup, the kernel's main program, an 11-group
per-workgroup program that writes the workgroup ID into `cf8..10` and the local size into `cf3..5`, and
a one-group program at the end. The main program is a preamble, the body and a closing `cndend`:

- The preamble takes the local invocation index from `vi0`, checks it against the local size
  (`cndst`, its counter in a temporary or in `intl0`; out-of-range instances branch to the closing
  `cndend`), splits it into x and y with a float reciprocal, adds the workgroup offset and the global
  offset (shared registers), and leaves `n0 = 4 · get_global_id(0)` and `m0 = 4 · get_global_id(1)` in
  temporaries. Those last two groups are bitwise-ALU shifts with bit 7 of their phase-2 byte set, which
  Mesa's `pco_isa.py` (and so yakogl's decoder) has no field for; with the bit cleared they decode as
  `cbs|logical|shift` by `sp2`. yakogl's decoder can't read some of the integer groups of `-pad`
  (below) either. So the splice walks groups by their header length and only decodes what it needs.
- The kernel's arguments arrive in shared registers, in an order the compiler picks per kernel: in the
  4 × 4 kernel `sh0:1` = C, `sh2` = K/16, `sh3` = N, `sh4:5` = A, `sh6:7` = B; in the `-pad 6` kernel
  K/16 is `sh0`, C is `sh1:2`, N is `sh3`, and `n0`, `m0` are `r60`, `r67`.
- The header holds the number of temporaries twice, as two u32s 2179 and 2175 bytes before the
  coefficient-index table (`08 09 0a` as u32s) that precedes the code. Comparing six tile sizes found
  them: both equal the highest temporary used + 1 (23, 30, 33, 57, 82, 140).
- `clCreateProgramWithBinary` runs the patched code (D8): nothing checks it, and the bitcode isn't
  recompiled.

**Mesa's code for the same GEMM.** `pco-cs/examples/gemm_i8.comp` is the `f32` variant in GLSL, with
`n0` and `m0` taken from push constants so that pco reads them from shared registers a splice can
rename. Mesa 26.3.1's pco makes 1039 groups (12,936 bytes, 89 temporaries), 753 of them in the loop;
the closed compiler's loop is 241 groups (its whole body 283, 3824 bytes):

- No group pairs two `fmad`s: 256 single `fmad`s, 80 `fadd`s.
- Each byte costs three groups, not one: `bitfieldExtract` becomes a mask (`msk_bbyp0s1|logical|shift`),
  a select for a zero width (`mbyp|mbyp|tst|movc`) and an `unpck` from s32. Written as shifts
  (`(w << 24) >> 24`) it compiles to the same code; `unpack8` on an int8 vector stops pco at an assertion
  (`trans_alu`, `pco_trans_nir.c:4160`); `unpackSnorm4x8(w) * 127.0` uses `unpck` but reloads 127.0
  before each use (943 groups) and isn't exact for -128.

**The splice.** `cl_gemm -pad 6` adds six integer copies of the loop behind an `if (N == 0xffffffff)`
that never runs, which makes the main program's body 15,052 bytes: enough room for Mesa's code. (The
closed compiler re-rolls an unrolled K loop, so unrolling doesn't make room.) `gemm_splice.py` finds the
body and the closing `cndend`, renames Mesa's inputs to the donor's (buffer addresses, push constants,
`vi0` to the constant 0 so pco's own bounds check passes; the donor's preamble has done the real one),
writes the code over the start of the body with a branch to the `cndend` after it, and raises the
temporary count from 84 to 89:

| Code in the closed driver's kernel | G MAC/s (1024³) | Other shapes | Check |
| --- | --- | --- | --- |
| Closed compiler (the donor as dumped) | 10.4 | 10.2–10.9 | ok |
| Mesa 26.3.1 pco, spliced | **3.5** | 3.4 | ok |

- **We can generate the GPU's code ourselves and run it on this tablet.** The spliced program is Mesa's
  code, run through Imagination's closed driver; the results are exact on every shape.
- **Mesa's code is 3 times slower**, its loop's size ratio (753 groups against 241). The gap is the
  compiler's code quality: pairing operations in a group, and converting a byte in one group.
- Not tried: code written by hand, or yakogl's compiler (it has no compute stage). A body that pairs
  every `fmad` and hides every `unpck` would bound what this kernel can reach.

To reproduce: build `pco_cs` (pco-cs/README.md; Mesa 26.3.1 with nixpkgs' prebuilt `mesa_clc`) and
`usc-splice`, then

```bash
glslangValidator -V --target-env vulkan1.2 -o gemm_i8.spv tools/pvr-probe/pco-cs/examples/gemm_i8.comp
pco_cs gemm_i8.spv -o gemm_i8.bin
adb shell 'cd /data/local/tmp && mkdir -p gp6 && ./cl_gemm -t f32 -pad 6 -dump gp6'   # then adb pull gp6/f32.bin
tools/pvr-probe/gemm_splice.py f32.bin gemm_i8.bin mesa.bin \
  --map sh0:sh4,sh1:sh5,sh4:sh6,sh5:sh7,sh8:sh1,sh9:sh2,sh3:sp0,sh7:sp0,sh11:sp0,sh12:sh0,sh13:sh3,sh14:r60,sh15:r67,vi0:sp0
adb shell 'cd /data/local/tmp && ./cl_gemm -t f32 -pad 6 -bin mesa.bin'
```

The map is the `-pad 6` kernel's: another donor (another tile size, `-pad` or driver) puts its inputs
elsewhere, and its map has to be read from its listing as above.

### D11. An int8 GEMM in integer arithmetic only: two multiply-adds per 64-bit instruction

The question: can an int8 GEMM skip the conversion to float and use the integer units natively? The
USC has no int8 dot instruction. `int8_16` (D8) is a scalar multiply-add with an 8- or 16-bit
accumulator, so it can't accumulate an exact int32 sum. The closed compiler builds
`dot_4x8packed_ss_int` from shifts and multiply-adds: its 4 × 4 GEMM loop has 128 bitwise groups among
440. What it has is a full-rate 64-bit integer multiply-add.

**SWAR on the 64-bit multiply.** `cl_gemm -t u64` puts two products in one 32 × 32 → 64-bit multiply:
- The host offsets every value by 128 (to 0..255). It packs each pair of K values into one uint, A as
  `a0 + a1·2^24` and B as `b1 + b0·2^24`. The product is `a0·b1 + (a0·b0 + a1·b1)·2^24 + a1·b0·2^48`,
  so bits 24..47 hold a two-term dot product.
- A 64-bit accumulator sums 128 pairs, at most 128 · 2 · 255² < 2^24, while the low lane stays below
  2^24, so no lane spills into the next.
- Then bits 24..47 go into a uint. At the end the offsets come back out with the row sums of A and B
  (`- 128·(ΣA + ΣB) - 128²·K`).
- Signed packing (`a0 + a1·2^23` with signed values, tried as `s64`) is exact too, but the compiler
  builds each signed 64-bit product from three `imadd32` and sign corrections: 4.6 G MAC/s.

**What it measures** (M = N = K = 1024, local 16 × 4 or 8 × 4, every result exact unless noted):

| Kernel | G MAC/s | Loop groups per 128 MACs |
| --- | --- | --- |
| `f32` (D10, for comparison) | 10.5 | 121 |
| `dot` | 9.1 | |
| `i32` | 8.7–8.9 | |
| `u64`, closed compiler | 6.9–7.4 | 147 |
| `u64`, fused to `madd64` (`gemm_fuse64.py`) | 7.0–7.2 | 83 |
| `u64`, multiply-adds removed (`--nomac`, wrong result) | 7.3–7.7 | 19 |

- **The compiler doesn't fuse it.** For `s += (ulong)a * b` it emits an unsigned `imadd32` with two
  destinations (the 64-bit product), then an `add64`: two groups for two MACs.
- **The fused instruction works, and runs at full rate.** `madd64` (int32_64 op 3) computes
  `s0 · s1 + {s2, s3}`, and `add64` (op 1) computes `{s0 hi, s1 lo} + {s2 hi, s3 lo}`. With every `imadd32` of `cl_peak`'s i32
  loop changed to `madd64`, `add64` or `add6432`, the loop runs at 16.0 G instructions/s, the same as
  `imadd32`. `gemm_fuse64.py` rewrites the u64 loop with one `madd64` per pair. All 64 pairs are
  fused: 147 groups become 83, and the result is exact.
- **The loop is bound by its loads, not by the ALU.** Fusing removes 44% of the groups and changes
  nothing. With the multiply-adds removed altogether, the loop still takes 87–98% of the time (by size).
  - The packed operands double the bytes per MAC: 1 byte, against `f32`'s 0.5. At 7 G MAC/s that is
    7 GB/s, close to what this load pattern delivers.
  - Larger tiles read fewer bytes per MAC but run slower (4 × 8: 6.3, 8 × 4: 6.2, 8 × 8: 2.4 G MAC/s),
    because the 64-bit accumulators take twice the registers.
  - Packing in the shader instead of on the host would save the bandwidth but needs about as many
    bitwise groups as the `unpck` it replaces.
- **So the conversion to float stays the fastest exact int8 GEMM on this GPU:** 10.5 G MAC/s,
  issue-bound with a byte per `unpck`, against 9.1 for the emulated packed dot and 7.2 for integer SWAR.

**USC encoding facts found on the way:**
- `ld_immbl` writes its data to the register in source slot `s3` and the `burstlen − 1` after it.
- A group that computes an address with `madd64` and loads from it in the same group reads the new address.
- yakogl has no table entry for `add64`, so `usc-splice` reads those groups as `madd64`, which has the
  same layout.
- `usc-splice`'s `.hex … smap=` renames sources only. When a renamed register doesn't fit a group's
  source form, both `map=` and `smap=` now move it to a wider one.

To reproduce:

```bash
adb shell 'cd /data/local/tmp && mkdir -p gs && ./cl_gemm -t u64 -dump gs'   # then adb pull gs/u64.bin
tools/pvr-probe/gemm_fuse64.py u64.bin u64_fused.bin            # and --nomac for the load-only loop
adb shell 'cd /data/local/tmp && ./cl_gemm -t u64 -bin u64_fused.bin'
```

## Caveats

- **Version mismatch:** Mesa 25.2.8 is older than the 26.2.1 that yakogl ports. A3's "no `iadd`/`imul`"
  and B2's submit wait should be checked against current Mesa before they're reported upstream.
- **What the `dot` loop measures:** one step and one dot per iteration. The packed uint8 step is one
  32-bit add for four bytes, while the vector step is four adds. The per-element "dot" column subtracts
  the step, so compare that column across variants, not the iteration column.
- **Clock and kick size:** the probes time with the CPU clock. A run with draws shorter than a kick's
  fixed cost (B1, 0.25–0.9 ms) measures the kick, not the shader.
