# PowerVR: 8-bit dot throughput and hiding transfer latency, findings and a board test plan

Status: a study from source code, written 2026-12-08. **No PowerVR board has run any of this yet.** The
probes in `tools/pvr-probe` were built and run only on Mesa's software drivers (llvmpipe, lavapipe) to
check that they work. Their timings there say nothing about a GPU.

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
| `Makefile` | `make` builds both into `build/pvr-probe/`; `make spv` regenerates the SPIR-V |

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
| 2 closed GLES | | | | | | | — |
| 3 Mesa Vulkan | — | — | — | — | — | — | |
| 4 closed Vulkan | — | — | — | — | — | — | |

## Caveats

- **Version mismatch:** Mesa 25.2.8 is older than the 26.2.1 that yakogl ports. A3's "no `iadd`/`imul`"
  and B2's submit wait should be checked against current Mesa before they're reported upstream.
- **What the `dot` loop measures:** one step and one dot per iteration. The packed uint8 step is one
  32-bit add for four bytes, while the vector step is four adds. The per-element "dot" column subtracts
  the step, so compare that column across variants, not the iteration column.
- **Clock and kick size:** the probes time with the CPU clock. A run with draws shorter than a kick's
  fixed cost (B1, 0.25–0.9 ms) measures the kick, not the shader.
