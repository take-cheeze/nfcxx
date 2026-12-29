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

## Memory of another API

`nfcxxMetalImportBuffer` (`lib/metal/nfcxx_metal.h`) makes an `MTLBuffer` one that kernels may use, so a kernel works on a
PyTorch MPS tensor where it is (`tests/cuda/metal/torch/run.sh`, with `PYTHON` set to the full path of a Python that has
torch; CI does not run it). From Python, the buffer is `t.untyped_storage().data_ptr()` and the tensor starts
`t.storage_offset()` elements into it.

## Tests

`tests/cuda/metal/run.sh` builds `tests/cuda/vulkan`'s programs with `-DNFCXX_NO_DOUBLE` and `vec.cu`, and runs them.

## InstantGS

Upstream InstantGS (jonggul2/InstantGS at e2a14b9) with `tests/cuda/metal/instantgs/port.patch` has all 13 device files of
the trainer building for Metal, and their kernels' shaders compiling on an M4 (the viewer's file was not tried).
`tests/cuda/metal/instantgs.sh` checks this, and CI runs it.

What the port changes:

- `common/radix_sort.cu` is replaced by `tests/cuda/metal/instantgs/radix_sort.cu`: upstream's uses CUB's onesweep agents,
  which no target lowers. A stable sort without a lookback, three launches a pass.
- `rasterizer/binning.cu`: the lookback that gives each block the buckets before it is a launch of each block's total and a
  sum of them. Apple's GPUs promise no forward progress between threadgroups, which a lookback's wait needs.
- `ImageTileSplitRule::depth_factor` is a `float`.

The sort and the bucket offsets are run and checked against the CPU; nothing else of InstantGS has been run. Their speed has
not been measured. Training needs InstantGS's host side on PyTorch's MPS device, which is not done: it uses the CUDA
driver's virtual memory for its growing buffers, PyTorch's CUDA allocator and streams, and CUDA tensors throughout.
