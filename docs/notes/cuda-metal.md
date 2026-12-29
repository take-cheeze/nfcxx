# CUDA source on Metal

`NFCXX_CUDA_TARGET=metal` builds the kernels of a `.cu` file as Metal compute shaders, and `lib/metal` has the CUDA runtime API
that launches them on the Mac's GPU. It needs no CUDA toolkit, and not Xcode's separate Metal toolchain: the runtime compiles
the shaders' source when a kernel is first launched. Checked on an Apple M4, with the programs of `tests/cuda/vulkan`.

    NFCXX_CUDA_TARGET=metal NFCXX_BACKEND=gcc nfcxx -Ilib/vulkan prog.cu -Lbuild -lnfcxx_cudart_mtl -Wl,-rpath,$PWD/build -o prog
    ./prog

The header is the Vulkan runtime's (`lib/vulkan/cuda_runtime.h`), so the host side of a program is the same as for that target.

## The path

1. `tools/cuda-rewrite`, `pathb-dump --cuda-device --ir` and `pathb-ir-opt`: the same device IR as for the other targets.
2. `tools/pathb-metal-emit`: the IR to MSL, one source per kernel. The lowering is that of `tools/pathb-vulkan-emit`; a kernel's
   functions are members of a struct that holds what GLSL has as globals. The image (`NFCXXMT1`, a text header, then the
   sources) is embedded in the object file.
3. `lib/metal/runtime.mm` (`build/libnfcxx_cudart_mtl.dylib`).

How the model of CUDA maps:

- A block is a threadgroup, a warp a SIMD group. Metal cannot be told the SIMD group's size: the runtime refuses a kernel that
  uses the warp unless its pipeline's size is 32.
- A device pointer is a buffer's GPU address. Buffers are shared memory, so a copy is a `memmove` after the GPU is done.
- Each launch is a command buffer of its own, committed at once, on one queue.
- Products and sums are not contracted.
- `sinf` and `cosf` are Metal's (`__NFCXX_METAL__` is defined in device code). On other targets they are a function in
  `double` with nvcc's bits; here the last bits can differ.

## Limits

- **`double` is refused**: Metal has none. A file with one kernel that uses it does not build.
- 64-bit atomic operations are refused, except an and, or or xor whose old value is not read: those are two 32-bit ones,
  so another thread can see one half changed before the other.
- A float atomic add on shared memory is a loop of compare and swap.
- A threadgroup has at most 1024 threads and 32 KB of shared memory.
- Not supported: cooperative launches, `printf` in a kernel, function pointers, and inline PTX beyond what the Vulkan target takes.
- An event's time is taken by waiting for the GPU when the event is recorded.
- One launch per command buffer is simple and not fast; nothing has been measured.
- InstantGS does not work yet (below).

## Tests

`tests/cuda/metal/run.sh` builds `tests/cuda/vulkan`'s programs with `-DNFCXX_NO_DOUBLE` and `vec.cu`, and runs them.

## InstantGS

Upstream InstantGS (jonggul2/InstantGS at e2a14b9) was compiled file by file, and its kernels' shaders compiled on an M4,
without running anything (`tests/cuda/metal/instantgs.sh`, which CI runs). 11 of the 13 device files of the trainer build (the viewer's was not tried). The others:

- `rasterizer/binning.cu`: a lookback over blocks in 64-bit words (`atomicExch`), and `double` in `imageTileSplitPlan`
  (`rasterizer/kernels.h`). Apple's GPUs also promise no forward progress between threadgroups, which a lookback's wait needs.
- `common/radix_sort.cu`: CUB's onesweep agents, refused on every target. `tests/cuda/metal/instantgs/radix_sort.cu` replaces
  it, behind the same header: a stable sort without a lookback, three launches a pass, checked against `std::stable_sort` on an
  M4. Its speed has not been measured, and the trainer has not been run with it.

The Vulkan port of InstantGS has its own sort without lookback and its own host side (PyTorch on a `PrivateUse1` device); it has not
been tried here.
