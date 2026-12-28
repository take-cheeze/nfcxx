# CUDA source on processors that are not GPUs

`NFCXX_CUDA_TARGET=cpu` builds the kernels of a `.cu` file for the processor the program runs on, and `NFCXX_CUDA_TARGET=hexagon` for a
Hexagon DSP. Both need no GPU and no CUDA toolkit. The runtime is `build/libnfcxx_cudart_cpu.so`; its interface is the Vulkan
runtime's (`lib/vulkan/cuda_runtime.h`, docs/notes/cuda-vulkan.md), so the host side of a program is the same for the three.

    NFCXX_CUDA_TARGET=cpu nfcxx -Ilib/vulkan prog.cu -Lbuild -lnfcxx_cudart_cpu -Wl,-rpath,$PWD/build -o prog
    ./prog

    scripts/setup-cuda-hexagon.sh                        # once: the DSP's side, with HEXAGON_SDK_ROOT and HEXAGON_TOOLCHAIN
    NFCXX_CUDA_TARGET=hexagon nfcxx -Ilib/vulkan prog.cu -Lbuild -lnfcxx_cudart_cpu -Wl,-rpath,$PWD/build -o prog
    NFCXX_HEXAGON_WORKER=board:39520 ./prog              # the Hexagon worker of tools/onnx-remote-workers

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
- **Pointers have 8 bytes in memory** on a 32-bit DSP too, so the layouts are the host's. The high word is zero there.
- **Halves** are their bits, computed in floats (a DSP's doubles are slow). A half is a float exactly, and so is a product of two; a
  sum is too unless the exponents are far apart, and then the float's rounding does not change which half is nearest. So each is rounded once.
- **A tensor-core product** (`mma.sync` m16n8k8 and m16n8k16 of halves) sums the products of pairs of halves in floats, in the order of
  the Vulkan target's shader.
- **A product and a sum may be fused**, as nvcc does it; `NFCXX_CUDA_FMAD=0` rounds each (`-ffp-contract=off`). `-fno-math-errno` makes
  `fmaf` the processor's instruction: on Hexagon it was a call of the library, and a tenth of a kernel's time.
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
- Everything of the program but the skel's entry is hidden: the DSP's loader binds a program's symbols to those of programs that were
  loaded before it, and a second program found the first one's kernels.

Variables: `NFCXX_HEXAGON_WORKER` (HOST:PORT), `NFCXX_CUDA_HEXAGON_SKEL` (the directory of the DSP's side; default `cuda-hexagon` next to
the runtime), `NFCXX_HEXAGON_ARCH` (default v68), `NFCXX_HEXAGON_MEMORY` (megabytes that `cudaMemGetInfo` reports, default 1536),
`NFCXX_CPU_THREADS` (the host's workers), `NFCXX_CPU_TRACE` (1: the time of each kernel at the end, measured on the DSP for that
target; 2: each launch and each error as it happens).

## InstantGS

InstantGS (3D Gaussian splatting, docs/notes/cuda-vulkan.md) trains through both targets, with the Vulkan port's host side unchanged:
its 14 device files give 152 kernels, and none is refused.

| playroom | steps | SSIM | PSNR | training |
|---|---|---|---|---|
| RTX 5050, CUDA (nfcxx) | 999 | 0.9129 | 30.80 | 2.0 s |
| this processor, 16 threads of a machine that was busy | 999 | 0.9128 | 30.73 | 88 min |
| this processor, 4 threads, images an eighth as wide | 30 | 0.5639 | 15.51 | 23 s |
| V68 cDSP of a Radxa Dragon Q8B, the same | 30 | 0.5638 | 15.51 | 133 s |

- The two render kernels are 85 % of the time on a processor. A profile of them is flat: the fibers' scheduler is 5 %, the rest is
  the lanes' own arithmetic, one lane after another. The way on is a kernel's lanes as vectors (x86), and kernels written for the DSP in
  place of the two (HVX has no IEEE floats, so a compiler cannot make them).
- On the DSP the program is one shared object of all modules; device memory is its heap, so a scene has to fit beside it in the
  DSP's 32 bits of addresses. The run above keeps 200,000 Gaussians at most.

## Limits

- The blocks of a launch do not run at the same time on one worker, so an algorithm that waits for another block hangs, and
  `cudaLaunchCooperativeKernel` returns `cudaErrorNotSupported`, as on Vulkan.
- A thread that waits for another one without a barrier or an operation of the warp (a loop on a word in shared memory) never ends.
- Not supported: `printf` in a kernel, function pointers, bit-fields, variable-length arrays, and inline PTX other than the Vulkan target's.
- An `hfma` of three halves is rounded twice where its exact value needs more than a float's 24 bits.

## Tests

`tests/cuda/cpu/run.sh` and `tests/cuda/hexagon/run.sh` build the programs of `tests/cuda/vulkan` for the two targets and run them; the
second one needs the Hexagon SDK to build and a worker to run.
