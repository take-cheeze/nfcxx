# CUDA source on processors that are not GPUs

`NFCXX_CUDA_TARGET=cpu` builds the kernels of a `.cu` file for the processor the program runs on, and `NFCXX_CUDA_TARGET=hexagon` for a
Hexagon DSP. Both need no GPU and no CUDA toolkit. The runtime is `build/libnfcxx_cudart_cpu.so`; its interface is the Vulkan
runtime's (`lib/vulkan/cuda_runtime.h`, docs/notes/cuda-vulkan.md), so the host side of a program is the same for the three.

    NFCXX_CUDA_TARGET=cpu nfcxx -Ilib/vulkan prog.cu -Lbuild -lnfcxx_cudart_cpu -Wl,-rpath,$PWD/build -o prog
    ./prog

    scripts/setup-cuda-hexagon.sh                        # once: the DSP's side, with HEXAGON_SDK_ROOT and HEXAGON_TOOLCHAIN
    NFCXX_CUDA_TARGET=hexagon nfcxx -Ilib/vulkan prog.cu -Lbuild -lnfcxx_cudart_cpu -Wl,-rpath,$PWD/build -o prog
    NFCXX_HEXAGON_WORKER=board:39520 ./prog              # the Hexagon worker of tools/onnx-remote-workers

`std::execution::par_unseq` loops are built for the two targets as well (`scripts/stdpar-build.rb --target=cpu` or `hexagon`, [stdpar.md](stdpar.md)).

## The path

1. `tools/cuda-rewrite`, `pathb-dump --cuda-device --ir` and `pathb-ir-opt`: the same device IR as for PTX, amdgcn and Vulkan.
2. `tools/pathb-c-emit`: the IR to C. A function takes the thread (`nfc_thr *T`) as its first parameter; a register is a variable, a slot
   an array of bytes, a pointer a C pointer. A device function `__nfcxx_NAME` is `nfc_NAME` of `lib/cuda/cpu/nfcxx_kernel.h`, and the
   inline PTX that the Vulkan emitter knows has the same meanings here.
3. A C compiler (`NFCXX_CPU_CC`, default `cc`; `NFCXX_HEXAGON_CC`, default `hexagon-clang` of `HEXAGON_TOOLCHAIN`). For the host the
   result is a shared object with the scheduler in it, for a DSP an object. It is embedded as a cubin is.
4. `lib/cuda/cpu/runtime.cpp`: memory, copies, launches, graphs.

How the model of CUDA maps:

- **A thread is a fiber.** `lib/cuda/cpu/kernel_rt.c` runs the blocks of a launch one after another on each worker. A kernel that never
  waits runs its threads as plain calls. One that does gets a fiber for each thread of the block: a thread runs until a barrier
  (`__syncthreads`) or an operation of its warp (a shuffle, a vote, a reduction, a tensor-core product), gives its words to the scheduler
  and waits; when all lanes that the operation names are there, each takes what it needs from the others' words and goes on.
- **An operation of a warp is one fiber switch for each lane.** A thread that stops hands on to the next lane of its warp that can
  run, and the scheduler comes back only when none can; the warp keeps its lanes as masks (ready, waiting, ended), so nothing
  scans them. A reduction (`__reduce_max_sync` and the like) is the same value for every lane of its group: the first lane to go
  on works it out and the others take it (each lane looking at all 32 was half of the time of InstantGS's optimizer step). What a
  switch touches is one line of the cache for the thread and one for the warp's first words; the fibers' stacks start at spread
  places of a page and an odd count of pages apart, because stacks that are a round distance apart share the sets of a cache
  (512 KB apart, a kernel took twice the time of 508 KB on the DSP). On the V68 an operation of a warp costs about 50 ns of a
  thread, and code that is mostly loads and stores gains a factor of two from four threads, not four.
- **Pointers have 8 bytes in memory** on a 32-bit DSP too, so the layouts are the host's. The high word is zero there.
- **Device code's addresses are aligned on a DSP.** The emitted C loads any type at any address; where a load must be aligned
  (Hexagon) the compiler reads such a value a byte at a time, four loads for a float. A GPU faults on a misaligned address, so
  device code has none, and on Hexagon the loads say so (`NFC_MEM_ALIGNED` of `nfcxx_kernel.h`; `-DNFC_MEM_ALIGNED=0` has the
  bytes). A slot has the alignment of what it holds.
- **Halves** are their bits in the IR, computed in floats (a DSP's doubles are slow). A half is a float exactly, and so is a product
  of two; a sum is too unless the exponents are far apart, and then the float's rounding does not change which half is nearest. So
  each is rounded once.
- **A half keeps its float beside its bits.** Bits alone make every operation float → half → float in software between two of them:
  that was 72 % of InstantGS's backward render kernel. So a value that an operation on halves made is two C variables, the bits and
  the float of each half; the next operation takes the floats, and the bits are made of the floats only where something reads them
  (a store to memory, a shuffle, a mask), which the C compiler finds out. The IR sends values through slots, so a 4-byte cell of a
  slot keeps the floats too when it is the function's own: every use of the slot's address is a load, a store, a copy or a
  zero-fill of whole cells at constant offsets. A masked value (`bits & mask`) keeps its float where the mask is all ones. The
  rounding to a half is a few integer operations on the float's bits (`nfc_hr`, `nfc_hpk` of `nfcxx_kernel.h`; zeros and the halves
  below 2^-14 by a sum with 0.5), and the results are the bits-only ones for every float. `NFCXX_CPU_HALF_FLOATS=0` gives bits only
  (`pathb-c-emit --half-bits`).
- **Where the processor converts halves, it does**: x86 with F16C (`-mf16c`, when the processor that builds has it) and AArch64.
  `NFCXX_CPU_NATIVE_HALF=0` keeps the conversion in software, `1` asks for F16C. A module built with F16C says so and ends the
  program where a processor without it loads it. The processor's conversion makes a signaling NaN quiet; nothing else differs.
- **A tensor-core product** (`mma.sync` m16n8k8 and m16n8k16 of halves) sums the products of pairs of halves in floats, in the order of
  the Vulkan target's shader. A lane gives its halves to the others as floats, so each is converted once and not by every lane that
  reads it.
- **The sign of a NaN is not fixed.** Of two NaN operands an operation gives one, and which one is the C compiler's choice of
  instruction (the forms of x86's fused product and sum differ), so two builds may differ in a NaN's sign and nothing else.
- **A product and a sum may be fused**, as nvcc does it; `NFCXX_CUDA_FMAD=0` rounds each (`-ffp-contract=off`). `-fno-math-errno` makes
  `fmaf` the processor's instruction: on Hexagon it was a call of the library, and a tenth of a kernel's time.
- **Rounding without the library or doubles.** `floorf`, `ceilf`, `truncf` and `rintf` are a conversion to an integer and back
  (below 2^23; from there a float is an integer): on a Hexagon V68 `floorf` was a call of 56 ns. A fused product and sum rounded
  down (`__fmaf_rd`, which InstantGS's stochastic rounding uses) is the DSP's fused instruction with the status register's
  rounding set to down for it, 10 ns; with doubles it was 28 ns. Elsewhere it is doubles. `cuda_fp8.h`'s e4m3 pair to halves is
  a function of the header (`nfc_e4m3x2_h2`, which the device prelude calls on these targets) and not a packed product of
  halves: 14 ns a pair on the DSP, 34 ns before. The results are the same bits (InstantGS's Gaussians after 8 steps on one
  thread, both ways).
- **A module is compiled a kernel a file** (`pathb-c-emit --parts`), `NFCXX_CPU_CC_JOBS` at a time (default 8): one file of a module
  with twelve large kernels took the Hexagon compiler more than 40 minutes.
- **The checks of the IR** emit nothing. A division by zero and a shift by the width or more give a value and go on, as on a GPU; a
  trap ends the launch with `cudaErrorLaunchFailure`.
- **Threads that wait for each other without end** (a shuffle whose mask names a lane that is at a barrier) would hang on a GPU. The
  scheduler takes the lanes at the barrier for absent and goes on.

## On a Hexagon DSP

The host's part of the program runs where it is built; the kernels run on the DSP of a board that the program reaches over TCP.

- At the first call that needs the device, the runtime links the objects of all images with the DSP's side (`lib/cuda/cpu/hexagon/skel.c`,
  built by `scripts/setup-cuda-hexagon.sh` into `build/cuda-hexagon`) into one program, and loads it on the worker. It needs
  `hexagon-link` then. An image that is loaded later is refused.
- The program has the worker's interface (`tg_graph`): one run takes a list of commands of 64 KB and gives their answers. The commands
  are allocations, copies, fills and launches. A graph of launches is one list.
- Device memory is the DSP's heap and a device pointer is an address there, of 32 bits. Only copies read it.
- Memory of `cudaHostAlloc` is the host's, with a copy on the DSP that `cudaHostGetDevicePointer` names. A launch sends it when the
  host changed it and reads it back afterwards, up to 4 KB each: the counts that a program watches.
- The fibers' stacks are inside the stack of the worker thread that runs them. QuRT traps a frame below a thread's stack limit.
- Everything of the program but the skel's entry is hidden, and it is linked with `-Bsymbolic`: the DSP's loader binds a program's
  symbols to those of programs that were loaded before it. A second program found the first one's kernels, and called the first
  one's `sqrtf`, which was gone when that one was unloaded.
- A process that is killed does not unload its program, and the worker keeps it with its device memory. The runtime writes its
  program and its process to a file for the worker (`nfcxx/hexagon-HOST-PORT` in `XDG_STATE_HOME` or `~/.local/state`) and unloads
  the programs of processes that are gone before it loads its own. The DSP's side gives all device memory back when its program is
  closed, and when the next client of the same program starts. So one process at a time uses a program.

Variables: `NFCXX_HEXAGON_WORKER` (HOST:PORT), `NFCXX_CUDA_HEXAGON_SKEL` (the directory of the DSP's side; default `cuda-hexagon` next to
the runtime), `NFCXX_HEXAGON_ARCH` (default v68), `NFCXX_HEXAGON_MEMORY` (megabytes that `cudaMemGetInfo` reports, default 1536),
`NFCXX_HEXAGON_THREADS` (the DSP's threads for the blocks of a launch, 1 to 4, default 4), `NFCXX_CPU_THREADS` (the host's
workers), `NFCXX_CPU_TRACE` (1: the time of each kernel at the end, measured on the DSP for that
target; 2: each launch and each error as it happens).

## Kernels written by hand

Compiled code runs a block one thread after another. Where a kernel takes most of a program's time, it can be written by hand for the
processor, with the threads of a block as the lanes of vectors, and run in place of the compiled kernel:

    scripts/nfcxx-cuda-native.sh hexagon render.o lib/cuda/cpu/native/instantgs_forward.c    # (cpu: a shared object)
    NFCXX_CUDA_NATIVE=render.o NFCXX_HEXAGON_WORKER=board:39520 ./prog

- `NFCXX_CUDA_NATIVE` names the files, with colons between them: shared objects for the cpu target, objects for the hexagon target,
  which become part of the DSP's program. `scripts/nfcxx-cuda-native.sh` builds them with the flags of the compiled kernels.
- A file names its kernels with `NFC_NATIVES({"kernel", block}, ...)` (`lib/cuda/cpu/nfcxx_kernel.h`); the name is the one that
  `NFCXX_CPU_TRACE=2` prints. `block(launch, block)` does all threads of one block: the arguments are at `NFC_ARG(launch, i)`, as
  the host passed them (a pointer takes 8 bytes). When it returns 0, the compiled kernel runs that block, so a kernel written by
  hand needs only the common case. It has no shared memory and no barriers: it is one function.
- On the DSP the threads that run blocks have the vector unit (HVX, 128 bytes) for such a launch; a thread that gets none runs the
  compiled kernel. A kernel may ask for memory for the time of a launch (`vtcm` in its entry; `begin` fills it once before the blocks):
  on the DSP it is VTCM, the only memory the vector unit gathers from and into. Without it the launch runs the compiled kernel.
- `NFCXX_CPU_TRACE=1` says how many blocks of a kernel's launches its hand-written form did.
- What the runtime gives a module for a launch (`nfc_launch`) only grew: a module of the cpu target that was built before this still
  runs, without hand-written kernels.

`lib/cuda/cpu/native/lanes.h` has the lanes: an `hv` is a half (`__half`) or a mask for each of 128 threads, an `fv` a float. On the
DSP they are HVX vectors and the operations are the vector unit's IEEE ones; elsewhere they are arrays and loops. The operations
round as the compiled kernel's do: a product of halves is exact as a float, a sum is rounded to a float and then to a half. On a V68
that is what HVX gives (`Wsf = vmpy(Vhf, Vhf)`, `Vsf = vadd(Vsf, Vsf)`, `Vhf = vcvt(Vsf, Vsf)`, `Vhf = vsub(Vhf, Vhf)` and the
comparisons: no difference from `nfcxx_kernel.h` in 65,536 cases each), so a kernel written with them gives the compiled kernel's
bits. `2^x` of a half (`ex2.approx.f16x2`) is a table of the 18,433 halves from 0 down to -8, made with the compiled kernel's own
function and gathered from VTCM; other arguments are done one by one. `1 / x` of a half (`h2rcp`: a float's division, then the
nearest half) is a second table, of the 9,217 halves from 2^-9 to 1, which is where 1 - a is for an opacity a; both tables and the
threads' places for their gathers fit in 64 KB of VTCM. A quarter of the lanes as 32 floats (`qv`: sums, products, rotations, the
nearest half) is for sums across the lanes, such as the ones a warp makes with shuffles and tensor-core products.
`tests/cuda/native/lanes.cu` checks every operation on the device against the host.

Costs on the V68, for 128 lanes: a fused product and sum of halves 9 ns, a product 6 ns, a difference or a comparison 3 ns, a select
1.5 ns, `2^x` 190 ns (two gathers).

## InstantGS

InstantGS (3D Gaussian splatting, docs/notes/cuda-vulkan.md) trains through both targets, with the Vulkan port's host side unchanged:
its 14 device files give 152 kernels, and none is refused.

| playroom | steps | SSIM | PSNR | training |
|---|---|---|---|---|
| RTX 5050, CUDA (nfcxx) | 999 | 0.9129 | 30.80 | 2.0 s |
| this processor, 16 threads of a machine that was busy | 999 | 0.9128 | 30.73 | 88 min |
| this processor, 4 threads, images an eighth as wide | 30 | 0.5639 | 15.51 | 4.7 s |
| V68 cDSP of a Radxa Dragon Q8B, the same | 30 | 0.5639 | 15.51 | 85 s |
| the same, with the two render kernels written by hand | 30 | 0.5639 | 15.51 | 40 s |
| the same, with the scheduler and the loads as they are now, and the sorts, sums and tile ranges by hand as well | 30 | 0.5639 | 15.51 | 19.4 s |

- With halves as bits only, the two render kernels were 85 % of the time on a processor, and 72 % of the backward one was the
  conversion of halves in software (36 % each way); the fibers' scheduler was 10 % beside it, the tensor-core products 5 %. With
  the floats kept (above), the 30 steps went from 9.7 s to 4.7 s on this processor (F16C) and from 133 s to 85 s on the DSP, and
  the Gaussians after 8 steps on one thread are the same bit for bit, with the conversion in software and with the processor's.
  The Hexagon compiler needs more for the larger C: the largest kernel took it 318 s and 5 GB, and 232 s and 3.4 GB before.
- `lib/cuda/cpu/native/instantgs_forward.c` is the forward render kernel (`renderCUDA<Variant>` of `rasterizer/forward.cu`) written
  by hand with `lanes.h`: a tile's 128 pixels are the lanes, and a splat is blended for all of them at a time, in the kernel's order
  and with its stops, checkpoints and counts. Tiles that are split among blocks stay with the compiled kernel. With one thread the
  Gaussians after the training steps are the compiled kernel's bit for bit, on this processor (8 steps, and the test renders'
  SSIM and PSNR to every digit) and on the DSP (3 steps).

- `lib/cuda/cpu/native/instantgs_backward.c` is the backward render kernel (`renderCUDA<RenderVariant::kPlain>` of
  `rasterizer/backward.cu`). That kernel is built around a warp: each half of it takes buckets of up to 64 splats of a tile from a
  queue, a lane has a column of the tile's pixels in pairs, and for every splat the warp sums the pixels' parts of the splat's
  gradients with three tensor-core products and two shuffles and adds nine sums to global memory. By hand the 128 pixels of a
  half-warp's tile are the lanes, the two halves go on in step as in the warp (the order in which they take buckets and add their
  sums is the kernel's, and so is the end, where a half without work takes four rows of the other's bucket), and a tensor-core
  product is what it is here: sums over the columns of a group of four with weights 1, s and s * s, in the order of the lanes. The
  exponents of a column's pixels need fused products of floats, which the vector unit does not have; they are scalar code. With
  one thread the Gaussians are the compiled kernel's bit for bit: on this processor after 8 steps and after 27 (which has the
  kernel without a batch of cameras and the steps where the last bucket's lower rows have pixels), on the DSP after 22 steps.
  With more threads the buckets go to the threads as they come, compiled or by hand, and the sums of floats differ in their last
  bits.

| V68 cDSP, the 30 steps above, 4 threads | compiled, halves as bits | compiled | both renders by hand |
|---|---|---|---|
| forward render of the training steps (29 launches) | 17.3 s | 9.7 s | 2.1 s |
| forward render of the test images (29 launches) | 5.7 s | 3.5 s | 0.27 s |
| backward render (29 launches) | 74.9 s | 37.5 s | 0.75 s |
| all kernels | 144.3 s | 91.4 s | 44.0 s |
| the 30 training steps | 133 s | 85 s | 40 s |
| SSIM, PSNR | 0.5638, 15.51 | 0.5639, 15.51 | 0.5639, 15.51 |

- The backward render is fifty times faster by hand than compiled: the compiled kernel rounds every half in scalar code and waits
  eight times a splat with its 32 fibers, and the vector unit does 128 pixels an instruction. What is left of the forward render is
  mostly the split tiles, which are the deep ones. The DSP's time is now the kernels that are not renders: the optimizer's step
  (`preprocessAndStepCUDA`, 34 %), the radix sort's scatter (12 %) and the projection (`preprocessCUDA`, 9 %).
- `lib/cuda/cpu/native/instantgs_sort.c` is the count and the scatter of the key sort (`common/radix_sort.cu`). The compiled
  scatter finds a key's place among the keys of its digit with ten votes of the warp for each key; by hand a tile of 4096 keys
  is a counting sort, a key after the other, with the same result (integers: the Gaussians after 8 steps are the same bits).

- `lib/cuda/cpu/native/instantgs_binning.c` is `identifyTileRangesAndRankTies` (`rasterizer/binning.cu`): where a tile's pairs
  begin and end, and the pairs with equal sorted bits in the order of their depth bits and splats. The kernel ranks them with
  votes, matches and shuffles, 80 operations of the warp for a thread; by hand the 32 pairs of a warp are arrays and a vote is a
  loop, step for step the kernel's (the same bits after 8 steps, where 11,416 pairs change places; a wrong order shows at once).
- `lib/cuda/cpu/native/cub.c` is not InstantGS's: the integer kernels of `lib/cuda/cub/device.cu` (the sums and scans of
  `cub::DeviceScan`, `DeviceSelect::Flagged`, the passes of `DeviceRadixSort` on 4-byte keys, ascending or descending, with or without values) as loops over a tile. `tests/cuda/native/cub.cu`
  runs them compiled and by hand against the host.

- `lib/cuda/cpu/native/instantgs_step.c` is the optimizer's step (`preprocessAndStepCUDA` of `rasterizer/backward_step.cu` with
  `training/adam.cuh`, one to four views). A thread has a Gaussian: the gradients of its mean, scale, rotation, opacity and
  colours from those of its projections, and an Adam step for each, with the moments kept in 8 bits and an exponent for every 32
  Gaussians. The 32 are a warp and an exponent is a maximum over it, so a thread waits for its warp 72 times at the third
  degree of the colours. By hand a warp's 32 Gaussians are arrays, a maximum is a loop, and every float operation is one of the
  kernel's in the kernel's order. So the results are the compiled kernel's where products and sums are not fused
  (`NFCXX_CUDA_FMAD=0` for both: the same bits after 27 steps on this processor, with the steps of two views, the third degree
  and the pruning, and after 12 steps on one thread of the DSP); where they are fused, the two compilations fuse different pairs
  and the results differ in the last place. The kernel tests its module's flag of too many pairs first: a kernel by hand finds a
  module's variable by the end of its name (`nfc_launch_var`). The DSP runs the step 2.5 times as fast (4 threads: 4.9 s to
  1.9 s for the 24 launches with four views), this processor too (one thread: 1.85 s to 0.74 s). On the DSP the sums of a
  colour coefficient's gradient over the views are in the vector unit, 32 Gaussians a vector (products, sums and differences of
  floats, which round as the processor's: the same bits again): 1.9 s to 1.77 s. The rest of the step does not go there with the
  same results: fused products, square roots, reciprocals and the rounding down of the stochastic rounding have no vector form.

- `lib/cuda/cpu/native/instantgs_project.c` is the projection (`preprocessCUDA` of `rasterizer/forward.cu` with
  `rasterizer/tile_walk.cuh`, its four variants: with and without the keys of the tiles, for a batch of views and for one). A
  thread projects a Gaussian for a view; most are off the image after a few operations, but every thread votes and shuffles a
  dozen times with its warp for the words of the visible ones and for the places of the keys. By hand a block is three loops over
  its 64 threads. The same bits as the compiled kernel with `NFCXX_CUDA_FMAD=0` (27 steps and the test renders' SSIM and PSNR to
  every digit on this processor, 12 steps on one thread of the DSP), and 2.4 times as fast on the DSP (2.9 s to 1.2 s). The
  kernel's argument is a struct that the host fills: in it a `float2` is aligned to 8 bytes and a `float4` to 16, as CUDA has them.
- `lib/cuda/cpu/native/instantgs_ssim.c` is the loss (`fusedssimCUDA` of `training/loss.cu`): a warp takes a strip of 28 columns
  and filters along a row by taking its neighbours' values, ten shuffles for each pixel and row. By hand a warp's 32 threads are
  arrays and a neighbour's value is an index. The same bits as the compiled kernel with `NFCXX_CUDA_FMAD=0` (29 steps on this
  processor, 12 steps on one thread of the DSP), and 6.9 times as fast on the DSP (1.10 s to 0.16 s; on this processor, one
  thread, 0.37 s to 0.03 s).

What the DSP's time was after the renders, and what became of it (the 30 steps, 4 threads, kernels by hand as named):

| V68 cDSP | both renders by hand | + a reduction once for a group | + aligned loads | + lanes hand on, stacks spread | + the key sort by hand | + a thread's words together |
|---|---|---|---|---|---|---|
| optimizer step (`preprocessAndStepCUDA`, 29 launches) | 14.9 s | 9.1 s | 9.0 s | 7.3 s | 7.3 s | 6.6 s |
| key sort, scatter (198 launches) | 5.2 s | 5.3 s | 5.2 s | 3.3 s | 0.36 s | 0.35 s |
| projection (`preprocessCUDA`, 54 launches) | 6.2 s | 6.2 s | 5.8 s | 3.2 s | 3.2 s | 3.0 s |
| SSIM loss (`fusedssimCUDA`, 29 launches) | 2.2 s | 2.2 s | 2.2 s | 1.4 s | 1.4 s | 1.1 s |
| all kernels | 44.0 s | 38.6 s | 35.8 s | 25.0 s | 22.1 s | 20.2 s |
| the 30 training steps | 40.3 s | 35.0 s | 32.4 s | 24.7 s | 22.3 s | 20.7 s |

- With the tile ranges and CUB's integer kernels by hand as well (1.5 s of kernels that were mostly operations of a warp): 18.2 s
  in kernels and 19.4 s for the 30 steps.
- With the rounding without the library (above) the optimizer's step went from 5.7 s to 4.9 s, and by hand to 1.9 s: 13.9 s in
  kernels and 15.0 s for the 30 steps (SSIM 0.5639, PSNR 15.51). With the projection by hand too: 12.0 s in kernels and 13.4 s
  for the 30 steps. With the loss by hand too: 11.1 s in kernels and 12.4 s for the 30 steps. What is left: the forward render
  (1.9 s, all of it the kernel by hand: this run has no tile that is split, and the blocks for those do nothing), the
  optimizer's step (2.0 s, mostly scalar code), the nearest neighbours of the first step (`boxMeanDist`, 1.5 s, one launch a
  run), the gathers of a densification (1.2 s, three launches).
- The run had 210 million operations of a warp (72 for each thread of the optimizer's step, 700 for each of the SSIM loss's).
  Those that are left are still about a quarter of the DSP's time; the rest of the optimizer's step is its own code, a thread after the other.
  On this processor, one thread, compiled kernels only: 19.0 s in kernels became 13.0 s, and the Gaussians after 8 steps are the
  same bits as before, with and without the three files of kernels by hand.
- On the DSP the program is one shared object of all modules; device memory is its heap, so a scene has to fit beside it in the
  DSP's 32 bits of addresses. The run above keeps 200,000 Gaussians at most.

## Limits

- The blocks of a launch do not run at the same time on one worker, so an algorithm that waits for another block hangs, and
  `cudaLaunchCooperativeKernel` returns `cudaErrorNotSupported`, as on Vulkan.
- A thread that waits for another one without a barrier or an operation of the warp (a loop on a word in shared memory) never ends.
- Beyond a GPU's device code: `printf` in a kernel (the C library's; a DSP keeps the text in a ring of 64 KiB, and the host
  prints a launch's part when its answer comes; the format is a string constant, and each conversion takes the length of its
  argument's type), calls through pointers to functions of the module (no struct arguments), variable-length arrays (on the
  thread's stack until the function returns, 32 KiB a function, a trap beyond), bit-fields, virtual calls, and constant
  tables with addresses (a class's virtual table, `__device__ const` arrays of pointers to functions or of structs with them):
  such a table is a struct of its words in the generated C, which the C compiler fills in, and a call through one counts as a
  call of every function it names. A virtual table's word for the type information is null (no `typeid`, no `dynamic_cast`).
- The C library in kernels (`cuda-rewrite`'s builtins under `__NFCXX_CPU__`, which the driver defines for these two targets;
  `tests/cuda/cpu/library.cu`): its math in both precisions (`exp`, `log`, `sin`, `atan2`, `lgamma`, `fmod`, `frexp`,
  `lround` and the rest, with the float overloads of the double names), which the header's `nfc_` functions pass to the
  compiler's builtins; CUDA's own (`rsqrt`, `sinpi`, `cospi`, `exp10`, `sincos`, `normcdf`, `__dmul_rn` and its kin) from
  those; `malloc`, `free`, `new` and `delete` (the C library's heap, on a DSP the DSP's). A DSP's C library gave the host's
  results within the test's bounds (1e-13 relative in double, 2e-6 in float). For every target: `memcmp`, `memmove`,
  `strlen`, `strcmp`, `strncmp`, `labs`, `llabs`, `atomicXor`, `atomicInc`, `atomicDec`, `atomicAdd` of doubles,
  `atomicMin` and `atomicMax` of `long long`, `atomicExch` of floats, `__brev`, `__mulhi`, `__mul64hi`, `__umul64hi`, the
  halved sums, `__sad`, `__usad`, `__umul24`, `umin` and its kin, `__activemask`, and the conversions between doubles,
  floats and integers (`__double2int_rz`, `__hiloint2double`, ...). Those are C++ in the device unit, so a GPU has them too
  (not run on one here).
- More of the language in kernels: structs passed and returned through a pointer to a function, `alloca` (the stack and
  the bound of variable-length arrays), a class template whose parameters are written `class` (the rewriter took the
  parameter for the class's name). More of CUDA's math: `erfinv`, `erfcinv`, `normcdfinv` (Halley's steps on the C library's
  `erf` and `erfc`), `erfcx`, and the Bessel functions `j0`, `j1`, `jn`, `y0`, `y1`, `yn`.
- The standard library in device code (every target; `tests/cuda/cpu/stdlib.cu`). The device unit has no host headers, so
  the names a kernel may use are builtins of `cuda-rewrite` under their qualified names (`std::min`): `min`, `max`, `clamp`,
  `swap`, `move`, `forward`, `exchange`, `abs`, `isnan`, `isinf`, `isfinite`, `signbit`, the math's float overloads (and the
  double ones a target has), `numeric_limits`, `pair`, `make_pair`, `array`, and the traits `is_integral`,
  `is_floating_point`, `is_arithmetic`, `is_signed`, `is_unsigned`, `enable_if`, `remove_const`, `remove_reference`,
  `remove_cv`, `decay` (besides `is_same` and `conditional`), `tuple` (`make_tuple`, `get`, `tie`, structured bindings),
  `complex`, `optional`, the function objects (`less`, `plus`, ...), `begin`, `end`, `size`, `distance`, `next`, the
  sequential algorithms on a kernel's own arrays (`fill`, `copy`, `transform`, `find`, `count`, `all_of`, `min_element`,
  `lower_bound`, `upper_bound`, `sort` as a heap sort, `stable_sort` by insertion, `accumulate`, `inner_product`,
  `partial_sum`, `iota`, `reverse`, ...), `gcd`, `lcm`, and `<bit>` (`popcount`, `countl_zero`, `rotl`, `bit_ceil`, ...).
  Not the containers, strings or streams. The rewriter also keeps a constant object initialized in braces without `=`
  (`static constexpr Pt origin{3, 4};`), a class template with default parameters written `class`, and gives the unit
  placement `new`.
- `__int128` and `long double` in kernels (`tests/cuda/cpu/wide.cu`). The front end makes every operation on them a call
  with pointers to 16-byte objects (`be/nfcxx_ldrt.c` on the host); `nfcxx_kernel.h` has those functions. A 128-bit integer
  is two words, since a DSP's compiler has no 128-bit type: division is a bit of the quotient a step, and a zero divisor, a
  shift count outside 0 .. 127 or a conversion that does not fit traps. A `long double` is x87's 80 bits in memory (the
  front end's constants are those bits); an x86 processor computes in it, and a DSP converts to a double, computes and
  converts back, so there it has a double's precision. Bit-fields of 128 bits and the long double math are not there.
- Containers on the C library's heap, for these two targets only: `std::vector` (elements are constructed, moved and
  destroyed; no exceptions, `at` does not check), `std::string` with `std::to_string` of integers, `std::unique_ptr` and
  `std::make_unique`. For every target: `std::bitset` and `std::span`. A string literal of an inline function, which the
  front end makes a global initialized from the string's bytes, is a constant table now.
- Not supported: addresses in a table that is not constant, inline PTX other than the Vulkan target's, variadic calls through
  a pointer, `typeid` and `dynamic_cast` (a class's type information names the C++ runtime's own tables), `std::map` and
  the other node containers, streams.
- An `hfma` of three halves is rounded twice where its exact value needs more than a float's 24 bits.

## Tests

`tests/cuda/cpu/run.sh` and `tests/cuda/hexagon/run.sh` build the programs of `tests/cuda/vulkan` for the two targets and run them; the
second one needs the Hexagon SDK to build and a worker to run. Both also run `tests/cuda/native`: a kernel that is replaced by one
written by hand for half of its blocks, the vector operations of `lanes.h` against the host's, and the integer kernels of device-wide
CUB compiled and by hand (`cub.cu`). `tests/cuda/cpu/halves.cu` runs
the operations on halves over values of every kind, built with the floats kept, with bits only and (on a host) with the conversion
in software: the three print the same hash. `tests/cuda/cpu/warp.cu` checks the operations of a warp against the host's values for
every thread: reductions over the warp, the same one again with other values, two groups of lanes at once, votes, lanes that
leave while the rest go on, and a last warp of 16 lanes, on one thread and on four. `tests/cuda/cpu/half_round.c` checks `nfc_hr` and `nfc_hpk` against the conversions
(every 251st float in the suite; `half_round 1` does all 2^32). `tests/cuda/cpu/rounding.c` does the same for `floorf`, `ceilf`,
`truncf` and `rintf` against the library (`rounding all`: every float), and `tests/cuda/cpu/rounding.cu` runs them, `__fmaf_rd`
and the e4m3 pairs in a kernel against the host's (its `fmaf` in the mode that rounds down), on the DSP too.
`tests/cuda/cpu/language.cu` has a kernel for each of `printf`, calls through pointers, variable-length arrays (with a barrier,
so on the threads' own stacks), bit-fields, virtual calls and constant tables of pointers to functions (three kinds of
declaration); the suites compare the printed text.
