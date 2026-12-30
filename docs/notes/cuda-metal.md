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
- A threadgroup has at most 1024 threads and 32 KB of shared memory. A launch that asks for more is refused with a message.
- **Mapped memory is the kernel's once its launch is over.** A host that polls a word of `cudaHostAlloc` memory can see a
  kernel's later store before its earlier ones (seen on an M4: a "ready" word up to half a millisecond ahead of the counts
  stored before it, `__threadfence_system` between them). After `cudaStreamSynchronize`, or once `cudaStreamQuery` no
  longer says `cudaErrorNotReady`, the memory is as the kernel left it.
- A buffer has no reserved address range to grow into (`cuMemAddressReserve`): a shared `MTLBuffer` costs its whole length
  once a kernel uses any of it.
- Not supported: cooperative launches, `printf` in a kernel, function pointers, and inline PTX beyond what the Vulkan target takes.
- An event's time is taken by waiting for the GPU when the event is recorded.
- One launch per command buffer; the host's part of a launch is about 12 microseconds with 66 buffers declared.
- `cudaDevAttrMultiProcessorCount` is 32 and the occupancy of a kernel is 1024 threads' worth of blocks: Metal says
  neither ("InstantGS end to end").

## Memory of another API

`nfcxxMetalImportBuffer` (`lib/metal/nfcxx_metal.h`) makes an `MTLBuffer` one that kernels may use, so a kernel works on a
PyTorch MPS tensor where it is (`tests/cuda/metal/torch/run.sh`, with `PYTHON` set to the full path of a Python that has
torch; CI does not run it). From Python, the buffer is `t.untyped_storage().data_ptr()` and the tensor starts
`t.storage_offset()` elements into it.

## Tests

`tests/cuda/metal/run.sh` builds `tests/cuda/vulkan`'s programs with `-DNFCXX_NO_DOUBLE` and `vec.cu`, `match.cu`
(`__match_any_sync`), `warp.cu` (warp operations after the lanes went different ways) and `order.cu` (launches that depend on
the one before), and runs them.

`NFCXX_METAL_DUMP=DIR` writes each kernel's Metal source as `DIR/<kernel>.metal` when it is compiled,
`NFCXX_METAL_SOURCE=DIR` compiles `DIR/<kernel>.metal` in its place if there is one (an edited dump; Metal takes about a
minute for a kernel of 60,000 lines, and that time is in the kernel's first launch), and
`NFCXX_METAL_BENCH=KERNEL:N:DIR` measures the Nth launch of KERNEL and ends the program: the launch as it is and with each
`DIR/KERNEL*.metal` as its source, 7 times each from the same contents of all buffers (least and median GPU time). An
identical copy is within 1 %, also while another program has the GPU. What it showed of InstantGS's backward render kernel,
by sources that do a thing twice and keep the results: the warp's shuffles are half its time (twice the shuffles, 51 % more;
twice the `mma.sync` of halves, which is shuffles and products, 27 % more), atomic adds of floats 1 %. Metal's
`simd_shuffle_xor` in place of `simd_shuffle` for the shuffles by xor is 11 % less (0.84 to 0.75 ms and 9.4 to 8.4 ms a
launch), so the emitter writes it when the mask is a literal (it has to be the same in every lane). The matrix product from
shuffles by xor and selects, `simd_broadcast`, and shuffles of whole vectors were no faster.
Both changes together, a whole training of playroom (23,958 launches), three runs of each kind in turn while another program
had the GPU: 78.1, 78.8 and 73.1 s before, 67.8, 67.2 and 62.5 s after (14 % less; GPU time 71.3 to 60.2 s). In one pair of
runs the sort's three kernels were 24.7 and 15.4 s and the two backward render kernels 13.4 and 11.5 s. Alone on the GPU the
training before was 11.6 s; after has not been measured alone.
`NFCXX_METAL_SYNC=1` waits for each launch, which tells a fault of timing from one within a kernel.
`NFCXX_METAL_PROFILE=1` writes, at the end or at `nfcxxMetalProfile()` (`lib/metal/nfcxx_metal.h`), each kernel's launches
and the GPU's time in them, and the host's time in launches and waits.

## A program of two compilers

A Python extension has host files that include PyTorch's headers, which the system's compiler builds, and `.cu` files, which
nfcxx builds. nfcxx's objects use its own C++ runtime (exceptions and type information) and the system's use libc++abi;
linked into one image, libc++abi's unwinder reads the other's type information and the process dies. So the `.cu` objects
are linked by nfcxx into a library of their own, and the host objects by the system's compiler with `-lc++ -lc++abi` named
first (`tests/cuda/metal/instantgs/train.sh`).

An exception that nfcxx's code throws reaches a handler of the system's compiler: when nfcxx's runtime has no handler of
its own for it, it asks the frames' personalities and hands the object to libc++abi (`tests/cuda/metal/throw.cpp`). One
that the system's code throws is not seen by a handler of nfcxx's.

## InstantGS

Upstream InstantGS (jonggul2/InstantGS at e2a14b9) with `tests/cuda/metal/instantgs/port.patch` has all 13 device files of
the trainer building for Metal, and their kernels' shaders compiling on an M4 (the viewer's file was not tried).
`tests/cuda/metal/instantgs.sh` checks this, and CI runs it.

What the port changes:

- `common/radix_sort.cu` is replaced by `tests/cuda/metal/instantgs/radix_sort.cu`: upstream's uses CUB's onesweep agents,
  which no target lowers. A stable sort without a lookback, three launches a pass: a count for each tile of 4,096 keys, a scan
  of the counts, and a scatter in which a warp ranks 32 keys at a time among themselves (as `lib/cuda/cub/device.cu` does).
  The scatter first sorted each tile by its digit, a split for each of the 8 bits; ranking is about half its time, measured
  back to back while another program had the GPU (15.9 s to 8.2 s of 3,149 launches; alone the old one was 0.93 s).
- `rasterizer/binning.cu`: the lookback that gives each block the buckets before it is a launch of each block's total and a
  sum of them. Apple's GPUs promise no forward progress between threadgroups, which a lookback's wait needs.
- `ImageTileSplitRule::depth_factor` is a `float`.

- `training/densification/structure_tensor_kernels.cu`: a tile of 8 rows in place of 16, for 28.7 KB of shared memory in
  place of 47.3.
- `tensors.cpp`: a buffer grows by a new allocation and a copy, so its address changes (upstream reserves an address range
  with the CUDA driver).
- `common/cuda.h` and `rasterizer/pairs.h`: a count that a kernel publishes to mapped memory is read once the launches are
  over ("Limits").
- Tensors are on a PyTorch device of this port, `nfcxx` (`torch_device.cpp`, `nfcxx_torch_device.py`): PyTorch's
  `PrivateUse1` backend with an allocator over `cudaMalloc`, so a tensor's `data_ptr()` is what a kernel takes. The few
  operations InstantGS needs of PyTorch itself (views, copies, a convolution) are there; any other runs on the CPU on a
  copy. `shim/c10/cuda` stands in for PyTorch's CUDA headers.
- `interface/image_loader.cpp` has no AVX2; the Python side has no `/proc`, `/dev/shm`, `prctl` or `torch.cuda`; LPIPS runs
  on the CPU.

## InstantGS end to end

`tests/cuda/metal/instantgs/train.sh` builds the port, trains a synthetic scene (`synthetic_scene.py`: striped spheres,
32 cameras of 400x300) for 999 steps and renders its test views; it needs a Python with torch and is not run by CI
(`INSTANTGS_SCENE` and `INSTANTGS_ARGS` name another scene). On an
M4 (10 GPU cores, 16 GB), the same 999 steps as `docs/notes/gpu.md`:

| scene | Gaussians | training | PSNR | SSIM |
|---|---|---|---|---|
| synthetic | about 10,700 | 1.7 s | 34.7 | 0.969 |
| playroom (`--compact_box_mult 0.25 --lambda_dssim 0.65`) | about 680,000 | 11.7 s | 30.8 | 0.913 |

nvcc's playroom is 677,705 Gaussians at 30.93 dB and 0.913, in 1.6 s on its GPU, and nfcxx's CUDA target 30.83 dB in 2.0 s:
the result is the same and this is 6 to 7 times slower, on another machine. The test views render at 270 frames a second.

Of the 11.7 s, the GPU has 11.1 (`NFCXX_METAL_PROFILE=1`): the backward render 4.7, the forward 1.3, the projection with
the optimizer's step 1.6, the sort 1.7; the host's part of a launch is 12 microseconds. The backward render launches as many
blocks as the device holds at once, which it asks the runtime: with one "multiprocessor" it had 32 blocks and the same
training took 66 s. `cudaDevAttrMultiProcessorCount` is 32 now (`NFCXX_METAL_SMS` is another); 8 gave 15.7 s, and 64, 256
and 1024 the same as 32.

`tests/cuda/metal/instantgs/viewer.sh` builds the viewer's kernel file and its loader beside that build, without its window
(`viewer_headless.cpp`): each test view it draws is, byte for byte, render.py's image of it, and a frame of playroom
(1264x832, 680,000 Gaussians) takes 3 ms.
The viewer's own window is Vulkan with CUDA's external memory, which Metal has not.
`tests/cuda/metal/instantgs/viewer_window.mm` is a window in its place: GLFW with a `CAMetalLayer`, the renderer drawing
into an `MTLBuffer` that `nfcxxMetalImportBuffer` gives it, and upstream's cameras and key and mouse bindings
(`viewer_window -m MODEL`). `viewer_window.sh` builds it and compares what it presents for a test view with render.py's
image (the same bytes); playroom at 1264x832 is 115 frames a second. It has no panel (ImGui), draws splats only and waits
for each frame; its input, resizing and a display of scale 2 have not been tried.
