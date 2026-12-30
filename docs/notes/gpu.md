# GPU: first step (hand-written IR to PTX to cubin to launch)

Status: the first step is verified on an NVIDIA GeForce RTX 2060 (sm_75, driver 595, CUDA 13.2). The device flow now builds `.cu` files end to end (see "CUDA source"): the rewriter (`tools/cuda-rewrite`), the Path B front end, the C++ emitter (`tools/pathb-ptx-emit`, which splits a file's kernels into modules within ptxas limits), ptxas, and the embedded cubins. Coverage of the emitter's constructs is listed in the sections below; llama.cpp's ggml-cuda status is in `llamacpp.md`.

`tests/gpu/` holds one kernel in three forms:

- `mul2.ir`: the kernel as Path B IR (`docs/notes/pathb-stage2.md` form), written by hand. `(gpu T "NAME")` reads a
  special register (`tid.x`, `ctaid.x`, `ntid.x`). That form is new: stage 2 has no GPU operations yet.
- `tools/pathb-ptx-emit` (`build/pathb-ptx-emit --emit`): lowers `mul2.ir` to sm_75 PTX. `run.sh` tests its output, not a hand translation.
- `launch.c`: loads the cubin with the CUDA runtime API (`cudaLibraryLoadData`, `cudaLaunchKernelExC`), launches 8 blocks of 128 threads over 1000 elements, and checks
  `b[i] == 2 * a[i]` and that 64 guard ints past `b` stay zero (a missing bounds check writes there).

`tests/gpu/run.sh` runs `ptxas -arch=sm_75` on the PTX and the launcher against the cubin. It skips (exit 0) when
`ptxas`, `cuda_runtime.h`, `libcudart` or `nvidia-smi` is missing. `CUDA_HOME` is the toolkit root (default
`/usr/local/cuda`). Toolkit: Ubuntu's CUDA 13.1 packages, `sudo apt-get install cuda-nvcc-13-1 cuda-cudart-dev-13-1`
(CUDA 12.8 or later is needed for `cudaLibraryLoadData`). The driver is the system one, 595 here.

Checked by mutation (on the earlier hand-written PTX; the launcher is unchanged since): a wrong multiplier (`*3`) gives 999 mismatches, and a dropped bounds check (`setp` against 2000)
gives 24 guard writes. Both fail `launch`.

## Device code from C++ (`tests/gpu/device/`)

The first kernel from C++ source: `vecadd.cpp`, the `vecAdd` kernel of NVIDIA cuda-samples
`0_Introduction/vectorAdd`, with the thread indices as `extern "C"` intrinsic calls. The Path B front end
(`scripts/pathb-dump --ir`) lowers it to IR (`vecadd.ir`, the golden); `tools/pathb-ptx-emit` lowers the IR to
PTX, with the intrinsics mapped to special registers (`DEVICE_INTRINSICS`); `ptxas` assembles it; `launch.c` runs it
on 50000 elements through the runtime. `tests/gpu/device/run.sh` runs this, a mutant (add -> sub, must fail), and a
call the emitter does not lower (exit 3). Calls of other functions are refused, and every IR function becomes a
`.visible .entry`, so a device helper would need `.func` support first.

The `.cu` driver uses the same flow (see "CUDA source"): the rewriter leaves `threadIdx`/`blockIdx`/`blockDim` as host
placeholders, and each device module is registered with the runtime.

## Launch path (llama.cpp features)

`tests/cuda/launch/run.sh` (run by `tests/cuda/run.sh`) covers the launch-path features of llama.cpp's CUDA backend.

- **`__launch_bounds__`** (18 files): removed with its argument list, in the host and device units (`strip_launch_bounds`
  in `tools/cuda-rewrite`). In the device unit the arguments move to the first statement of the kernel's body,
  `{ enum : unsigned int { __nfcxx_lb_n = __nfcxx_lb_threads(ARGS), __nfcxx_lb_m = __nfcxx_lb_blocks(ARGS) };
  __nfcxx_launch_bounds(__nfcxx_lb_n, __nfcxx_lb_m); }` (the enumerators make the front end fold a constexpr call or a
  template parameter in each instance), and `pathb-ptx-emit` writes the call's constants as the entry's `.maxntid N` and
  `.minnctapersm M`, as nvcc does (a forward declaration or a macro body only loses the text; the AMD emitter drops the
  call). Not a mere hint: without `.maxntid` ptxas allows blocks of 1024 threads and caps the kernel at 64 registers,
  and llama.cpp's `flash_attn_ext_vec` (D=64) then got 60 registers and issued its K and V row loads one or two at a
  time; with `.maxntid 128` it gets 96 and batches them (6.23 -> 4.97 us a call). It is `.minnctapersm 1` that frees the registers (`.maxntid` alone: 56, no
  batching). It also raises mul_mat_vec_q's registers as it does nvcc's (the fused q4_0 kernel 43 -> 96, nvcc 96; the
  q4_0 one without the gate 40 -> 48, nvcc 47), which first cancelled the flash attention gain in decode: the fused
  kernel's tail, one warp reducing four rows, was serial in nfcxx's code and costly at half the blocks an SM. With that
  loop unswitched (`docs/notes/pathb-ir-passes.md`, "Loop unswitching") decode is 422.6 -> 442.6 tok/s against main
  (`docs/notes/llamacpp.md`). A function named in the arguments must
  be callable in device code (`__device__` or `__host__ __device__`), as all of llama.cpp's are. `bounds.cu` runs on the
  GPU; `rewrite/launch_bounds.cu` checks the device unit and the PTX header.
- **Dynamic extern shared memory** (13 files): `extern __shared__ T name[];` is removed and each `name[...]` becomes
  `((T *)__nfcxx_dynshared_addr())[...]` (`dynamic_shared_rewrite`). The launch's third configuration item already
  reaches `cudaLaunchConfig_t::dynamicSmemBytes`. The device side is lowered (`tests/cuda/launch/dynshared.cu` runs on the GPU). The IR
  it needs: `(let %N (ptr void) (call (ptr void) &"__nfcxx_dynshared_addr"))`, which lowers to `cvta.shared.u64` of a
  module-level `.extern .shared .align 16 .b8 <name>[];` (name chosen by the emitter). A pointer subscript has no bounds
  check, which is right: the size is known only at launch.
- **`cudaFuncSetAttribute`, `cudaLaunchKernel` on kernel addresses** (llama.cpp calls them directly): macros in
  `lib/cuda/nfcxx_cuda.h` look the host address up in the registry (`cudaKernelSetAttributeForDevice`,
  `cudaLaunchKernelExC`). `async.cu` covers them with `cudaMallocAsync`, `cudaMemcpyAsync`, `cudaFreeAsync` and a
  kernel address in a variable. Not covered: `cudaLaunchKernelEx` (a template in the CUDA headers, which calls
  `cudaLaunchKernelExC` directly, so the host address is not looked up).
- **Template launch depending on an enclosing template parameter** (reduction, MC_EstimatePiP, and most ggml-cuda
  templated launches): refused with exit 3 (`dependent_on_template`). The device image would need that instance, and the
  rewriter does not know which instances a program uses. Needs the instantiation set from the front end.
- **Instances declared `extern template`** (mmq.cuh's `extern DECL_MMQ_CASE(...)`, fattn-mma-f16.cuh's, and the
  fattn-vec and fattn-tile ones): another unit defines them, so the rewriter does not count them as this unit's
  instances, even where the unit calls them (`template_instances`), and their kernels are not in its device image.
  An explicit instantiation definition (`DECL_MMQ_CASE(GGML_TYPE_Q4_0);` in its instance file) still is.
  Before this change, each of the 22 mmq instance files built the kernels of all 24 types (1536 kernels, about 6.8
  million lines of PTX, about 10 minutes of ptxas each). Now each builds its own 64, in about 30 s. `fattn.cu` drops
  from 1623 kernels to 45, and `mmq.cu` to none. `tests/cuda/extern_inst` links three units and runs both instances.
- **Plain launches in the front end** (on by default for `.cu` inputs; `NFCXX_CUDA_EDG_LAUNCH=0` turns it off): the driver passes `--cuda` to EDG
  (3rd/edg), which parses `kernel<<<grid, block[, shmem[, stream]]>>>(args)` itself, and the rewriter leaves those
  launches (`--edg-launches`). The launch lowers to the same `__nfcxx_cuda_launch` call. Launches with template
  arguments are still rewritten here, and EDG refuses them if one reaches it.
- **A launch of a kernel with no device code** (a host function the kernel table does not have: an instance the
  rewriter left out) returns `cudaErrorInvalidDeviceFunction`, and `cudaGetLastError` / `cudaPeekAtLastError` report it
  (macros in `lib/cuda/nfcxx_cuda.h`; the runtime never saw the launch, so its own last error was success and the
  caller's check passed on garbage). The first failure of each address is printed with its offset in the program, for
  `addr2line -f -C -e`. `tests/cuda/launch/stub_addr.cu` checks it.
- **A dependent launch whose instance's address is taken too** (softmax.cu: `cudaFuncSetAttribute(soft_max_f32<true, 0,
  0, T>, ...)`, then the launch): the launch passes the host stub of the instance's wrapper, the attribute call the
  instance. The address table maps both to the one device entry (`stub_addr.cu`).
- **`half` is a struct** (`__nfcxx_half` in the device prelude, `tools/cuda-rewrite/tables.inc`), as in cuda_fp16.h:
  a cast, an initialization or a return between half and float converts the value. It was an `unsigned short`, so
  `(float)h` gave the integer value of the bits (48128 for -1), and every f16 path of ggml-cuda was wrong. The lanes of
  `half2` are halves. The default constructors of half and bf16 are `= default`, so both stay trivial (in unions, in
  arrays, in `__shared__` memory). `tests/cuda/launch/half_convert.cu`.
- **The toolkit's version macros in the device pass**: the driver reads `CUDART_VERSION` (cuda_runtime_api.h) and
  `CUDA_VERSION` (cuda.h) from the headers the host compile finds and passes them to the device rewrite and the device
  front end (a `-D` on the command line wins). The host had them and the device unit did not, so a `#if CUDART_VERSION`
  decided differently in the two copies (ggml-cuda's `GGML_CUDA_USE_CUB`: the host launched CUB-path kernels whose
  device bodies were the other branch). The CUDA 11.8+ device code ggml-cuda then compiles needs `movmatrix` asm (a
  PTX template the IR passes through, `be/nfcxx_ir.c`), and the prelude has `__nv_fp8_e4m3`, `__nv_cvt_e8m0_to_bf16raw`
  and `__nv_fp4x4_e2m1` (software conversions; the pair functions, `__nv_cvt_float2_to_fp8x2` and `__nv_cvt_fp8x2_to_halfraw2`, are the
  hardware's `cvt` from sm_89 on, but not for Vulkan and AMD; they match cuda_fp8.hpp and cuda_fp4.hpp bit for bit on all 256 e4m3
  values and 2 million random floats).
- **Device-wide CUB** (`cub::DeviceReduce::Sum`, `DeviceScan::InclusiveSum` for float and bf16, and the float/int
  `SortPairs` and `SortPairsDescending` of `DeviceRadixSort`, `DeviceSegmentedRadixSort` and `DeviceSegmentedSort`):
  the host shim `lib/cuda/host/cub/cub.cuh` forwards to `lib/cuda/cub/device.cu`, which `scripts/cuda-cub` builds with
  the driver into `build/cuda-cub/<backend>/libnfcxx_cub.a`; a link that names `-lcudart` takes the archive. The float sum
  and scan are one block; the sorts are a stable bottom-up merge sort on CUB's radix order of the keys. The other
  device-wide algorithms are declared only (a call fails at link time). `tests/cuda/launch/cub_device.cu`.
  `DeviceScan::InclusiveSum` and `ExclusiveSum` of 4- and 8-byte integers, `DeviceSelect::Flagged` and `If` over a
  `CountingInputIterator`, and `DeviceRadixSort::SortPairs` of unsigned keys (any bit range) with 4-byte values split the
  input over up to 1024 blocks: a reduction per block, a scan of the totals, the output pass; the sort takes 4 bits a
  pass. `DeviceSelect::If`'s predicate is the program's type, so its shim (`cub/device/device_select.cuh`) is inlined
  into the unit. `tests/cuda/intrinsics/cub_device_int.cu`.
- **InstantGS's kernels** ([jonggul2/InstantGS](https://github.com/jonggul2/InstantGS), 14 `.cu` files with
  the viewer's): 13 compile, and **training runs with them** on an RTX 5050 (sm_120, `--backend=gcc`), with nvcc's object for
  `radix_sort.cu`, which is refused: it instantiates CUB's internal onesweep agents. The viewer has not been run.

  | scene | kernels | Gaussians | training | PSNR | SSIM |
  | --- | --- | --- | --- | --- | --- |
  | db/playroom | nvcc 12.9 | 677,705 | 1.6 s | 30.93 | 0.913 |
  | db/playroom | nfcxx | 680,586 | 2.0 s (was 42.9 s) | 30.83 | 0.913 |
  | tandt/truck | nvcc 12.9 | 984,876 | 3.4 s | 25.41 | 0.890 |
  | tandt/truck | nfcxx | 982,688 | 4.3 s (was 85.8 s) | 25.39 | 0.889 |

  The first times were 25 times nvcc's because the kernels' structs were in the stack frame, which nvcc has none of:
  `renderCUDA`'s loop read and wrote local memory where nvcc has registers. The passes that keep them in registers are in
  `docs/notes/pathb-ir-passes.md` ("Structs of device kernels in registers"); `tests/cuda/structs` has the forms. Playroom with
  one file from nfcxx and the rest from nvcc (all nvcc: 1.6 s):

  | file | before | now |
  | --- | --- | --- |
  | `forward.cu` | 32.1 s | 1.72 s |
  | `backward.cu` | 7.3 s | 1.75 s |
  | `storage_kernels.cu` | 5.4 s | 1.59 s |
  | `backward_step.cu` | 2.85 s | 1.87 s |

  What is left is mostly `forward.cu`'s `renderCUDA`, 0.42 s of kernel time against nvcc's 0.31 s, with no stack frame.
  InstantGS launches through a header that its host `.cpp` files include too, compiled by another compiler: their
  `cudaLaunchKernel`, `cudaGraphAddKernelNode`, `cudaGraphExecKernelNodeSetParams`, `cudaFuncGetAttributes` and
  `cudaOccupancyMaxActiveBlocksPerMultiprocessor` get a host function's address, which the runtime does not know. The link
  needed `-Wl,--wrap` of the five, with functions that look the kernel up in nfcxx's table; the driver does not do this.
  What it took:
  - A kernel in a namespace, or one that shares its name with another function, is `extern "C" __nfcxx_k_<ns>_<name>` in
    the device unit. An anonymous namespace is an inline one there.
  - A `__constant__` or `__device__` variable that the host writes is a `.visible` symbol, which `cudaMemcpyToSymbol`
    finds (`docs/notes/cuda-lto.md`, "Device variables").
  - Kernel template arguments that need the compiler (a `decltype`, a constant's member) take the two-pass route: the
    host object's symbols name the instances. The host copy has no kernel or device-only bodies, as nvcc's has none.
  - The front end prints every inline asm of a device unit as `ptx-asm`, and a bit-field access as shifts and masks
    (`NFCXX_IR_DEVICE`, set by `scripts/pathb-dump.rb`).
  - The emitter: `bool` results and indexes, `atom.*.u64`, warp masks and widths as given, calls that an inlined callee
    makes, and struct arguments of one call checked each on its own.
- **Arrays of class objects** (`tile a[2];` when the tile's default constructor converts floats to half2): the front
  end lowers them to `__cxa_vec_ctor` and the constructor zeroes with `memset`. The emitter lowers both: one direct call
  of the constructor per element (count and size constants, no destructor) and byte stores (`vec_ctor.cu`).
- **Kernel instances from the host compile** (binbcast.cu): a launch or kernel address in a template that the unit
  calls only with deduced or dependent arguments (`launch_bin_bcast_pack<op, ...>(..., std::index_sequence<I...>)`)
  gives the rewriter no instance. It lists such kernel templates (`<kernels>.unresolved`); after the host compile the
  driver reads the output's symbols (`nm -C`, EDG's `_INTERNAL_` namespace removed), and when they have an instance of
  one of them it builds again with them (`NFCXX_CUDA_HOST_SYMBOLS`, `--host-symbols`): each instance gets its entry
  and a row in the kernel table. A unit whose templates other units instantiate (fattn.cu, mmq.cu) has none in its
  object and builds once. One `.cu` input only. A kernel's function parameter pack is one entry parameter per element
  (`host_instances.cu`).
- **Zero bytes of an initializer** are stored no wider than the object's alignment (`zero_tail.cu`), and the
  runtime's queries on a kernel's host address (`cudaOccupancyMaxActiveBlocksPerMultiprocessor`,
  `cudaFuncGetAttributes`) look the kernel up first (`func_query.cu`).
- **Float to integer** in device code is the GPU's conversion, as nvcc emits it (`pathb-ptx-emit --f2i=convert`, which
  the driver passes): `cvt.rzi` saturates, NaN gives 0 up to 32 bits, and a 1- or 2-byte target converts to 32 bits
  and keeps the low bytes (`intrinsics/cf2i_convert.cu`, its expected values from nvcc). The IR's range check, which
  traps, is the emitter's default. quantize_mmq_q8_1 rounds NaN into a `char4` for a block of zeros (127 / 0), and
  the trap was the mmq path's "unspecified launch failure".
- **ldmatrix** in inline asm (mma.cuh) names no state space, so its address is generic: the pointer operand is passed
  as it is, as nvcc does. Only a template with `.shared` gets the 32-bit shared address (`intrinsics/ldmatrix.cu`;
  converting it always was mmq's illegal memory access).
- **Half bits**: `__half_as_ushort`, `__ushort_as_half`, `__half_as_short` and `__short_as_half` read and write the
  half's bits. A cast between `__half` and an integer converts the value, as in `cuda_fp16.h`.
- **Module-scope arrays** are aligned by their size, up to 16 (`.align` of `.global`, `.const` and `.shared` data).
  llama.cpp reads its int8_t kvalues tables as uint32_t; nvcc declares them `.align 1` too and they happen to land
  aligned, while here a string before one gave mxfp4's mmq a misaligned address (`intrinsics/table_align.cu`).
- **`__byte_perm`** masks its selector with 0x7777, as nvcc does before `prmt`: bit 3 of a nibble would be `prmt`'s
  sign replication, and llama.cpp's q1_0, q2_0 and FP4 lookups pass selectors with it set (`intrinsics/int.cu`).
- **Integer division** by zero, `INT_MIN / -1`, and shift counts of the width or more are what the GPU does with them
  (`pathb-ptx-emit --int=gpu`, which the driver passes): plain `div`/`rem` (an unspecified value) and `shl`/`shr` (the
  count clamped to the width), as nvcc emits them, not the IR's checks that trap. llama.cpp's flash_attn_ext_vec takes
  `sequence % ne33` with ne33 == 0 when there is no mask and does not use the result (`intrinsics/int_gpu.cu`).
- **Frame slots in registers** (`pathb-ptx-emit --promote=slots`, the default; `--promote-slots=off`, or `NFCXX_PROMOTE_SLOTS=0`, turns it off): a
  scalar local whose every use is a whole load or store of its type (a 4- or 8-byte integer, a pointer, a float) is a
  register, not a frame slot. llama.cpp's mul_mat_vec_q goes from 117 to 71 registers per thread and about 45% faster
  per launch, with its local loads and stores down 60-70%. Narrower integers and aggregates stay in the frame.
- **Device helpers inlined** (`pathb-ptx-emit --inline=device`, opt-in: `NFCXX_INLINE_DEVICE=1`): a call of a module
  function with no struct or bool parameter and no printf is compiled at the call, up to four levels deep
  (`intrinsics/inline_device.cu`). On its own it did not speed up llama.cpp's kernels (the local-memory traffic stayed);
  promotion is what makes the difference. Inlined kernels of llama.cpp's flash attention need `NFCXX_CUDA_MAX_PTX_LINES`
  above the 60000 default.
- **Kernels too big for ptxas.** Each inlining level multiplies the copies, and ptxas needs memory and time that grow
  faster than the module: on one kernel of gpucc (a C++ compiler written as CUDA kernels) ptxas took 2 GB for 213k
  lines, 7 GB for 410k, and ran out of 12 GB at 1.3M. Both layers have to be turned down, since the emitter inlines what
  the IR passes leave: `--ir-opt=sroa` (no inlining there) with `NFCXX_INLINE_DEPTH=1` or `0` (the emitter's depth,
  default 4), or `NFCXX_INLINE_DEVICE=0`.
  With the depth below its default, small callees still inline (`pathb-ptx-emit --inline-small=N`, `NFCXX_INLINE_SMALL`,
  default 150 forms for a `__forceinline__` function and 50 for any other, 0 for none): a cut depth otherwise leaves
  every one-line helper (`__ldg`, an accessor) a call, which costs more than its body in time and in PTX lines.
- **gpucc.** It builds unmodified with `--ir-opt=sroa NFCXX_INLINE_DEPTH=0 NFCXX_CUDA_MAX_PTX_LINES=4000000` (5 minutes
  for the slowest of its four units, built side by side; nvcc's build takes 17) and passes its C99, kernel-features
  and inline-asm suites on an RTX 5050; Lua and SQLite compiled with it run as with the nvcc build. GPU time for
  SQLite's two files: 121 ms (107 with `NFCXX_CUDA_CHECKS=0`), nvcc's build 81; before small callees were inlined, 143.
  What differs in its objects from the nvcc build's: floating-point literals (it scales them with device `pow`, which
  here is correctly rounded for whole powers and in nvcc's libdevice is not: `9.0e18` comes out as gcc has it here, one
  unit up there), and `movslq` for `mov` (or the reverse) where a local in a register is stored: gpucc's register
  promotion reads a slot's access kind in every lane while lane 0 overwrites it (`gpu_ir.cuh`), and both instructions are
  correct. The order of string constants changes from run to run with either build.
- **Float contraction and fast math.** The driver passes `--fmad=on`: f32 and f64 `add`, `sub` and `mul` have no
  rounding modifier, so ptxas may fuse a multiply and an add into an `fma`, as nvcc does by default (`-fmad=true`).
  `NFCXX_CUDA_FMAD=0` keeps each operation rounded (`.rn`). `NFCXX_CUDA_FAST_MATH=1` is nvcc's `-use_fast_math`
  (`scripts/nfcxx-cuda` sets it for that flag, and `tests/llamacpp/cuda/build.sh` by default, as llama.cpp's CMake
  passes it): f32 arithmetic flushes subnormals (`.ftz`), division and square root are `div.approx.ftz.f32` and
  `sqrt.approx.ftz.f32`, the device pass defines `__USE_FAST_MATH__`, and with it `sinf` and `cosf` are
  `sin.approx.ftz.f32` and `cos.approx.ftz.f32` (instead of the double-precision series), and `tanhf` is
  `tanh.approx.f32` (nvcc's `MUFU.TANH`; below sm_75, and on the AMD path, `1 - 2 / (exp(2|x|) + 1)` with the sign of
  x) instead of a double-precision `expm1`: llama.cpp's GELU in the fused mul_mat_vec_q tail was 220 `DFMA`s and seven
  calls of the f64 division routine per row, which ptxas allocated registers around; and `powf(x, y)` is nvcc's
  `__powf`: `ex2.approx.ftz(y * lg2.approx.ftz(x))`, without the special cases of x <= 0 or y == 0, so no branches
  (`__nfcxx_exp2_approx`; llama.cpp's ALiBi slope, whose branches kept flash_attn_ext_vec's Q loads behind them). The half conversions are
  `cvt.f32.f16` and `cvt.rn.f16.f32` in every mode (they were bit manipulation in software).
- **Device checks** (`NFCXX_CUDA_CHECKS=0`, `pathb-ptx-emit --checks=off`): no traps for the IR's `nonnull` and `bounds`
  checks in device code, as nvcc has none. On by default. Each check is a compare and a branch, and a load after it cannot
  be moved above it; in llama.cpp's mat-vec kernels they are most of the branches of the inner loop. The address of a
  function or of a module object is never null, and is not checked in either mode. Nor is a pointer the emitter proves
  never null (`Fn::addr_nonnull`, with `--addr-space`): a slot's or a module object's address and the offsets, element
  addresses and casts of one, followed through lets, sets and the slots whose address is not taken as for the address
  spaces, and the arguments of an inlined call. A check that reaches a slot's address through a struct's field
  registers (a lambda's by-reference captures, which the IR checks at each use) is dropped from the function's PTX when
  every definition of its register is a frame or module address, a copy of one or a constant offset of one
  (`Fn::drop_frame_null_checks`). All 72 checks of flash_attn_tile<256,256,2,1,1> were of that kind.
- **Merged check traps** (`NFCXX_CUDA_CHECK_MERGE=0`, `pathb-ptx-emit --check-merge=off` to turn off; on by default):
  the checks of a run of loads and arithmetic share one trap. The first check's predicate starts the run's condition,
  each later one is `or.pred`-ed into it, and a single `@P trap;` comes before the line that ends the run: a store, an
  atomic, a call, a branch, a label, a barrier, a scope brace or any opcode not known to be free of effects
  (`Fn::merge_check_traps`). A failing check still stops the kernel before anything is written, but a load it guards
  may run first: a null pointer can report an illegal address (the load's fault) instead of the trap. With the traps
  out of the way ptxas issues the run's loads together; llama.cpp's fused-gate mmvq went from 9.43 to 7.59 us.
  A vector load (`ld.global.v4.b32 {...}`, a 16-byte row of K or V in flash attention) stays in the run as a scalar
  load does: flash_attn_ext_vec's eight V rows were each behind their own trap (4.76 to 3.17 us per call).
- **Proved checks** (`NFCXX_CUDA_CHECK_PROVE=0`, `pathb-ptx-emit --check-prove=off` to turn off; on by default): a check
  that cannot fail is dropped (`tools/pathb-ptx-emit/check_prove.cpp`). Each 32- and 64-bit register of the function
  gets an interval holding every value any of its definitions can write (the hull over all definitions, iterated to a
  fixpoint; a register that keeps growing, or one written by a form the pass does not model, is unknown), and a check
  `setp.ge.u32 P, I, N; @P trap;` whose `I` stays below `N` loses its trap. The thread indices start bounded by the
  entry's `.maxntid` (`__launch_bounds__`: a larger block does not launch) or the hardware limits. `__builtin_assume(x)`
  in device code is `__nfcxx_assume((bool)(x))` (the rewrite's prelude): with checks on it is a check of its own, so the
  assumption is tested once, not trusted, and the checks its trap dominates may use `x`: a bound on an expression of
  thread indices (`32*threadIdx.y + threadIdx.x < 128`) bounds each index in it (`threadIdx.y <= 3`). The indices are
  constant in a thread, so that bound holds for the thread's whole run once it passed the assume, which every thread
  reaching a dominated check has. Nothing moves: a check is kept or removed, so an access the analysis cannot bound still
  traps where it did. An assume no dropped check needed is only a hint, and its test goes too (flash_attn_combine_results'
  `tid < D`). The assume's trap is a warp vote (`vote.sync.any`, sm_70+): one thread's own trap before a loop made
  ptxas guard every later shuffle with a divergence test (`BRA.DIV` and a `WARPSYNC` copy), the vote's branch is uniform.
  flash_attn_ext_vec (`__builtin_assume(tid < nthreads)`): its KQ tile indexes are proved below 1024, the main loop has no
  trap left, 3.17 to 2.89 us per call (nvcc 2.53; 2.78 with every check off).
  Repeated checks go too: a value computed from immediates, thread and block indices and kernel parameters alone (the
  same pure operation of such values at every definition of its register) is the same wherever the thread reads it, so
  a check of it dominated by a check of the same value against no larger a bound (or a null check by one of the same
  pointer) cannot fail. llama.cpp's mul_mat_vec_q checked `threadIdx.y - 1 < 3` at each of its eight shared stores and
  `threadIdx.x < 32` in each row of its tail (19 traps to 6).
  - **The assume's trap sinks** (`NFCXX_CUDA_ASSUME_SINK=0`, `pathb-ptx-emit --assume-sink=off` to keep it in place; on
    by default, with the check merging): `merge_check_traps` holds the activemask / vote / trap lines and puts them at
    the end of the straight code after the assume, where a merged run's trap goes (before the next store, call, branch,
    label or barrier; it also passes `griddepcontrol.wait`). The loads in between may then issue before it, as a
    merged check's loads do; nothing is written before it. ptxas does not move a load above the branch around a trap:
    flash_attn_ext_vec's assume comes just before its Q loads, which so waited for the whole prologue (its divisions and
    the ALiBi slope) while nvcc's are among its first instructions. `tests/gpu/device/run_memory.sh` 4b checks the
    order, and that a block failing the assume still traps.
  - **Branch facts** (`NFCXX_CUDA_CHECK_BRANCH_FACTS=0`, `pathb-ptx-emit --check-branch-facts=off` to turn off; on by
    default): a block entered from one branch only (its one reachable predecessor ends in `@P bra`) is entered with P
    known, and P's definition bounds the registers it tests (`setp.lt.s32 P, %r, 64`: `%r <= 63`, a signed bound used
    only where the interval analysis knows `%r` is non-negative), passed down copies and adds of constants. Such a fact,
    pinned to the line that read the register, holds at a check where no write of that register lies on any path from
    the line to the check (all writes count: guarded ones, vectors, calls); the facts of a block are those of its entry
    and of its dominators' entries. P's definition is the last write before the branch, else the writes ending the paths
    into the block: the source's `a && b` is `setp.ne P, 0, 0; @!a bra; ...; mov.pred P, b`, and a constant P that
    contradicts the branch is no path taken, so with one write left the execution passed it and its block's facts hold
    too. flash_attn_ext_vec: the dst loop's three `KQ[... + tid]` checks under `if (tid < D)`, the sinks' `KQ_max[j]`
    after `if (j >= ncols) break;`, dst_meta's `KQ_max[tid]` under `gridDim.y != 1 && tid < ncols` (6 traps to 3).
    `run_memory.sh` 7: the five checks of `branch_facts.cpp` go, and mutants (a bound one larger, a write of the
    register between the test and the access) keep theirs and trap.
  - **Warp traps for checks** (`NFCXX_CUDA_CHECK_VOTE=0`, `pathb-ptx-emit --check-vote=off`; on by default, sm_70+, in
    kernels): a check that stays becomes `activemask; vote.sync.any W, P, M; @W trap;` where ptxas knows the warp is
    converged (straight code back to a barrier or the kernel's entry, through blocks entered from one predecessor
    whose branch's other way only returns, `if (threadIdx.y > 0) return;`, or whose predicate is the block's own,
    `if (use_gate)`), outside any loop, with a shuffle or vote after it. The failing thread is in the vote, so the warp
    traps exactly where that thread would have (the grid stops either way). A thread's own trap there made ptxas wrap
    each later shuffle in `BRA.DIV` / `WARPSYNC` copies: flash_attn_ext_vec's `KQ_max_shared[j][threadIdx.x]` after the
    barrier (no bound on blockDim.x in the source: a 64 x 2 block reads past the row and must trap) 1096 -> 992 SASS
    instructions; the fused-gate mul_mat_vec_q's tail `threadIdx.x < 32` 1456 -> 992 instructions, `BRA.DIV` 5 -> 0.
    Inside a loop or divergent code the vote cost more than it saved (the assume's earlier measurements), so those keep
    the thread's trap (`if (threadIdx.y == 0) KQ_max_shared[j][threadIdx.x] = ...`).
- **Range folding** (`NFCXX_CUDA_RANGE_FOLD=0`, `pathb-ptx-emit --range-fold=off`; on by default, checks or not): an
  integer instruction whose register the interval analysis above shows only ever holds one value becomes a `mov` of it
  (`fold_ranges`). A signed `tid / 2` (the emitter's `shr.s32 t, x, 31; shr.u32; add; shr.s32`) of a non-negative
  thread index loses its sign fixup, as nvcc's unsigned division has none (mul_mat_vec_q's `kbx` and `kqs`).
  The pass also knows the low bits of a register (its value modulo a power of two, `eval_low`), where the interval is unknown: a
  loop's counter that starts at 0 and goes by 16 is 0 modulo 16, so `(j >> 1) & 1` is 0. Between two labels it goes in the order of
  the text, as the copies of an unrolled body write the same registers (`j + 2`, then `j + 4`).
  In the same walk two sequences of shifts become one instruction (`combine`): `(e + 127) << 23`, the power of two that scales a block
  floating-point value, is a `mad.lo` that ptxas makes a LEA, and `(signed char)(word >> 8)` a `bfe.s32`.
- **Choices** (`pathb-ptx-emit --select=off` to turn off; on by default): `c ? a : b` whose arms only read registers and do at most two
  operations that cannot trap is a `selp` and not a branch (`Fn::choice`), and `min` or `max` when it chooses between the two integers
  that `c` compares. ptxas made two predicated moves of the branches, with a compare for each integer min and max. With these two and the
  conversions above InstantGS's optimizer step has 8,400 instructions, not 10,384 (nvcc: 6,456), and takes 253 ms, not 342 (nvcc: 211).
- **Checks beside warp operations** (`pathb-ptx-emit --check-stop=trap` for the old form; `Fn::stop_threads`): ptxas guards every shuffle
  and vote after a `trap` that single threads may reach with `BRA.DIV` and `WARPSYNC`. In a function with warp-wide operations (sm_70 on) a
  check that is not voted is therefore a predicated store to address 0 and an `exit`. The launch still ends with an error, but
  `cudaErrorIllegalAddress`, not the trap's.
- **half2 compares** are one `set.<op>.u32.f16x2` that gives the mask, not a `setp` and two `selp`.
- **Last passes over the PTX text** (`tools/pathb-ptx-emit/mem_opt.cpp`, `--mem-opt=off` to turn off). They follow registers with one definition, or
  within straight code, and leave anything else alone:
  - a load through `cvta.const` is an `ld.const`, and atomics name their state space;
  - an atomic whose result nobody reads is a `red`;
  - 64-bit integers of which only the low half is read are 32-bit; a 64-bit product of widened values is a `mul.wide`, or a shift;
  - `(j + 6) >> 1`, where j is a multiple of 8, is `(j >> 1) + 3`, and the constant leaves a 32-bit product behind it (`shifts`): the elements
    of an unrolled loop's chunk are at constant distances from one base. A data-flow analysis over the blocks says what each register is a
    constant distance from;
  - a signed byte of a word to float is `cvt.rn.f32.s8`;
  - the members of a `float4` or `float2` are one `.v4` or `.v2` access when the pointer's type gives the alignment. Three of the four
    members are enough for a load. A base computed twice counts as one (`value()` numbers the computations).
- `min` and `max` of two floats are `fminf` and `fmaxf`, as in CUDA: a NaN loses. A float divided by a power of two is a product.
- **Hoisted null checks** (`NFCXX_CUDA_CHECKS` governs them; `pathb-ptx-emit --check-hoist=off` keeps each in its loop;
  on by default): a null check in a loop's body of a pointer whose null root (a kernel pointer parameter, or a pointer
  field of a byval parameter read at the function's top level) cannot change, reached on every trip before the body can
  leave its straight code, is tested once before the loop under the loop's entry test (`Fn::hoist_loop_checks`): the
  first trip would take the same trap, only later. A body with a label (a goto may enter it) is left alone. A trap
  anywhere inside llama.cpp's fused-gate mul_mat_vec_q loop cost ptxas 8 to 16 registers. The roots follow a pointer
  slot that a later store overwrites before any read (`vgate = nullptr; vgate = fusion.gate;`).
- **Occupancy steps** (`NFCXX_CUDA_OCCUPANCY=0` to turn off; on by default): ptxas runs through
  `scripts/ptxas-occupancy.rb`, which gives a kernel with `__launch_bounds__` whose register count misses one more block
  per SM by at most 8 registers a thread (or a quarter more blocks by at most a fifth of its registers), and which keeps fewer than half the SM's warps resident, a `.maxnreg` of the step
  and compiles again, keeping the cap only where nothing spills and the stack frame does not grow (a kernel at half
  the warps or more hides its latency already: the q4_0 mul_mat_vec_q without the gate went from 9.69 to 9.93 us at 12
  blocks, and the fused-gate one at 80 registers, 24 of 48 warps, from 18.8 to 20.5 us for 1216 blocks capped to 72). With `.maxntid` ptxas may use up to 255 registers and lands where its schedule
  takes it: the fused-gate mul_mat_vec_q took 88 (five blocks of 128 threads an SM) and fits in 80 (six).
- **Dead frames** (`NFCXX_CUDA_DEAD_FRAME=0`, `pathb-ptx-emit --dead-frame=off` to keep them; on by default): a function
  whose frame pointer only feeds address computations nothing reads (unguarded adds of constants and copies, in the
  prologue and the body: the slots of an inlined helper whose accesses all became registers, as flash_attn_ext_vec's
  `dequantize_V` tmp and `Q_reg`) loses those lines and its `.local` depot (`Fn::drop_dead_frame`). ptxas drops the dead
  adds itself but keeps the stack: flash_attn_ext_vec had 48 bytes of stack (`STACK:48`, nvcc 0) and an `IADD R1` in
  its prologue, about 25 ns a call in the microbenchmark below. `tests/cuda/nsw/frame.cu`.
- **Loads of a kernel's byval parameters** (`uint3`, a struct of fusion pointers) read the parameter space in place
  (`ld.param` at the field's offset) when every use of the object's address is a load, instead of a frame copy.
- **Element addresses as sums** (`pathb-ptx-emit --index-fold=on`, the default; `NFCXX_CUDA_NSW=0` takes away the
  marks it needs): an element address whose index the emitter knows as an exact sum is computed in 64 bits from the
  sum's parts, the constant last, where it is the load's immediate offset, as nvcc's code does. The emitter keeps, for a
  register, its value as `W + M1*S1 + ... + K` (`Lin` in `tools/pathb-ptx-emit/lower_arith.hpp`, built by
  `Fn::value_facts`): `x + c` (`x16[2*i + 1]`, `iqs + i` in an unrolled copy), `c * x`, the sum of two registers
  (`kbx_offset + kbx`), and `(r + c) * n` as the 64-bit `r * n` (`mul.wide`) plus `c * n`. lower_mem's `index` adds the
  parts as `mul.wide.s32` and `add.s64` (one `IMAD.WIDE` each: ptxas splits a `mad.wide.s32` by a power of two into
  three instructions), shares the parts the unrolled copies have in common (`wide_memo`), and makes a part that
  varies between the copies (`c * n`, the next row) the previous copy's address plus `n` sign-extended (`row_steps`).
  flash_attn_ext_vec (head size 64, f16): its K rows `K + i_KQ*nb11` are one `IADD.64` each off a shared base, as
  nvcc's, the mask and V rows load offsets; the main loop goes from 492 to 450 SASS instructions (nvcc 444), 110 to 92
  registers, and the kernel from 2.89 to 2.75 us per call in Qwen2.5-0.5B Q4_0 decode (nvcc 2.53 with PDL off; RTX 5050,
  every ggml-cuda unit rebuilt, 2026-12-10). Decode is unchanged within noise (456-458 tok/s both; nvcc 480 with PDL off).
  - **Soundness.** A sum is exact only for arithmetic the IR marks as not overflowing (`nadd nsub nmul`,
    `docs/notes/pathb-stage2.md` 4e): signed `int`-or-wider `+ - *` of the source, whose overflow C++ leaves undefined and
    nvcc assumes away too; the front end marks them only for the CUDA device pass (`pathb-dump --nsw`, set by
    `scripts/nfcxx-cuda-device.rb` unless `NFCXX_CUDA_NSW=0`, which is in the device cache key when set; nvcc has no
    `-fwrapv` for device code, and host code always wraps). Not marked: unsigned arithmetic, `short` and `char`
    arithmetic converted back, an operand converted from an unsigned type as wide (`(int)u + 1`), pointer arithmetic,
    shifts (C++20 defines their overflow). The other sums the emitter takes are unsigned or wrapping ones that a range
    shows cannot wrap: `threadIdx.y * 32 + (threadIdx.x & ~7) + c` is below 2^31 (a block has at most 1024 threads, a grid
    2^31 - 1 blocks in x and 65535 in y and z; `ub_regs`), and so is its conversion to `int`. Every 64-bit part is
    computed modulo 2^64; the exact value fits 32 bits, so the sum is that value sign-extended (the address the source
    names).
  - **Checks.** Only addresses change. The `int` register keeps its 32-bit value for every other use, so a bounds check
    tests the index the source computes; an index that does overflow is the program's undefined behavior, and its check
    sees the wrapped value (a trap, or a load of an address as wild as the wrapped one would be: no new failure mode).
    `tests/cuda/nsw` runs an out-of-range `a[(t + 2) * n]` that still traps.
  - **Unrolled copies.** The emitter's unrolled copies give an IR register's PTX register a new value in each copy, so a
    fact and a shared part hold only while their registers keep the values they were made from: each PTX register has a
    generation (`reg_gen`), the next one at a let whose value may differ (not the same pure operation on the same
    operands again, `Fn::value_key`: a load of a promoted slot no store or label came between, with the constant an
    unrolled copy gives its counter) and at a set. A fact a
    promoted slot carries is forgotten at a label (a merge of paths), except at an if's else and join, which keep the
    slots neither branch stored (and the parts computed before the if).
  - **Parts made in an if move up** (opt-in: `NFCXX_CUDA_HOIST_PARTS=1`, `pathb-ptx-emit --hoist-parts=on`): a part
    wide_memo makes inside an if (`mul.wide.s32`, `add.s64`, `cvt`) moves up before the outermost enclosing if whose code
    so far writes none of its operands (`FnCtx::hoist_part`; not out of a loop or a switch, and not when a branch defines
    a label), and the ifs' else and join keep it, as a part made before them. A pointer read from a slot in registers is
    that register while no store changes it (a store gives the register its next generation), so the part does not
    depend on the branch's copy. flash_attn_ext_vec reads its mask row `maskh[i_KQ]` behind `if (mask)` in each of its 8
    unrolled copies: each copy made `maskh + i_KQ * 2` again (an IMAD.WIDE and a register each); with the hoist, one base
    and the loads' offsets `+0x2` ... `+0xe`, as nvcc's, and the main loop goes from 450 to 443 SASS instructions (nvcc
    444), its IMADs from 25 to 18. It is off because the kernel got slower all the same: 2.35 -> 2.46 us in a warm-L2
    microbenchmark (the pointer facts alone, 2.38), 2.71 -> 2.74 us in decode; the schedules differ only in the order of
    the prologue's divisions, and the time moves with it. `tests/cuda/nsw/masked.cu`.
  - **Not covered.** mul_mat_vec_q indexes with unsigned arithmetic (`kbx_offset + i*stride_row_x + kbx`, `stride_row_x`
    a `uint32_t`), which wraps by definition and has no range: its loop is unchanged (nvcc's pointer induction
    variables, `y += 0x1200`, are still open). `--runtime-unroll` counts a loop's trips from its bound only when the
    signed counter's step is `nadd`.
- **Division by a power of two** (4- and 8-byte integers, a constant divisor) is shifts, with the rounding toward zero
  of a signed dividend: ptxas leaves a 64-bit `div` or `rem` by an immediate a call of its division routine.
- **Unrolling** (`#pragma unroll`): a loop of constant trip count is unrolled when its counter indexes a per-thread
  array (a bounds check of the counter, or an element address into a slot of the function whose index is computed from
  the counter: llama.cpp's mmq vec_dot adds to `sum[(j0/8 + n)*4 + l]` of its caller's accumulator, which the IR
  inliner has made a slot of the kernel, `docs/notes/pathb-ir-passes.md` "Caps"; its `j0` loop was 47K IR nodes a copy,
  over the budget below, and only q4_0's and q8_0's vec_dot fitted: `mul_mat_q<IQ1_S,128>` had a 608-byte frame and
  128 registers, 144 and 255 now, as most types; MUL_MAT m=4096 n=512 k=14336 on an RTX 5050, us: iq1_s 8313 -> 2778,
  q4_K 8548 -> 3390, q2_K 10471 -> 3498, q6_K 7454 -> 4417, nvcc 1850, 1790, 2660, 2310), when it is short (8 iterations or fewer) with no loop inside, or when its copies stay within 262144
  IR nodes, counting the body with its own marked loops unrolled (flash attention's tile kernel for a head size of 512
  inlines a helper with unrolled loops into its `k_KQ_0` loop: counting the body as written gave 6M PTX lines); the counter may count down or shift (`for (offset = 16; offset > 0; offset >>= 1)`), and a body with a
  `switch` (its labels) is unrolled with labels of its own per copy. A body that breaks out of the loop or continues it
  (flash attention's `for (jc0 ...) { ... if (j >= ne01) break; ... }`) is unrolled too: a break branches to the end, a
  continue to the next copy, and each copy first stores its counter value (what the slot holds where a break leaves).
  The bound may be a load of a slot whose constant is known where the loop starts (and that the loop does not store):
  flash attention's mma kernel runs `for (k_KQ_0 = k0_start; k_KQ_0 < k0_stop; ...)` and
  `for (i_VKQ_0 = ...; i_VKQ_0 < i0_stop; ...)` with `const int k0_stop = a < b ? a : b`, whose `?:` the front end
  lowers to an `if` that sets a register; the `if` folds, and the constant the set gives in its region is the slot's.
  Without the unroll `Q_B[k_KQ_0/16]` and `VKQ_C[i_VKQ_0/8]` were dynamically indexed, in local memory.
  An `int` counter that the test converts to an 8-byte integer (`for (int ksc = 0; ksc < sizeof(int); ++ksc)`, a `let`
  of an `iconv` between the counter's load and the comparison) is taken too, the test run in 64 bits on the
  sign-extended value: llama.cpp's q6_K mmq vec_dot fills `scA[n][l][k01/4 + ksc]` that way, and q4_K's load_tiles
  reads the bytes of a local `int` (`sc8[l]`); left loops, both arrays were in local memory (q6_K's kernel: a 640-byte
  frame, 200 now).
  `NFCXX_UNROLL_LOG=1` prints why a loop stays a loop.
- **Per-thread arrays in registers** (`--struct-slots`): an index that is an integer operation on constants
  (`i0/nthreads + i1` in an unrolled copy) is a constant, an index checked against one element is 0, and the zero fill of
  an aggregate initializer (8-byte integer stores) sets the fields it covers. A copy between such an array and memory
  moves 4-byte words four or two at a time (`ld.v4.b32`, `st.v2.b32`) when the memory side's alignment allows it, and
  a copy of a 16-byte aligned type (`int4`) between memory is `ld.v2.u64`. Frame slots of 16 bytes or more are 16-byte
  aligned for it: `ggml_cuda_memcpy_1<16>` copies a local `half2[4]` as an `int4`, which nvcc keeps in registers.
  A copy of an object of 2-byte alignment (a `half`, or the temporaries of the device prelude's half arithmetic) moves
  16-bit words through its field registers. A 2-byte integer field (a half's bits) is a 16-bit register, and a 4-byte
  integer field over two of them (a `half2` that a copy or `ggml_cuda_mad`'s `u32` load reads whole and its operators
  read by halves) is the pair `{%hLO, %hHI}`, packed and unpacked by `mov.b32` as nvcc's `half2` (ptxas then makes
  `F2FP` of two conversions). A slot that only copies move (the `half2` temporaries between an element of `K_k` and a
  by-value argument) has registers for the words they move, and a struct passed by value to an inlined callee that only
  reads it is read in the caller's registers. An `if` on a comparison of constants (`if constexpr` that the front end
  left as a branch, or a template's `add ? x : y`) compiles the branch it takes, and a `set` of a register to a struct
  slot under it (the merge of a `?:` of two struct lvalues) makes the register that slot's alias, when the set and the
  register's `let` are in one straight-line region (not across a branch, a loop body, a switch arm or a label). A copy
  between field registers and memory is `.local` or `.shared` when the address is one. `NFCXX_SRA_LOG=1` prints why a
  slot stays in memory. A slot of up to 256 bytes is a candidate (`NFCXX_SRA_MAX` changes the limit; it was 32): flash
  attention's mma kernel keeps its per-thread tiles `Q_B`, `KQ_C` and `VKQ_C` (64 bytes each for a head size of 64,
  256 for 256) in registers, as nvcc does. Three forms that kernel uses are taken: the `__cxa_vec_ctor` of an array of
  tiles (their member initializers give them a constructor) is one inlined call of the constructor per element; the
  `memset` that zeroes an object before its constructor sets its fields to zero; and an inline asm output (`"+r"(Dxi[0])`
  of the mma accumulator, an `int` view of a tile's floats) is the 4-byte field register of the word, moved in and out
  as bits. For `flash_attn_ext_f16<64,64,4,8>` (sm_120a) the stack frame went from 1904 to 544 bytes and the
  `nb=4` case of test-backend-ops from about 650 to 116 us (nvcc: 56 us, the GPU shared).
- **Constants through local scalars**: the integer constant a store puts in a slot whose address is never taken (the
  slot is only loaded and stored) is what a load of the same size reads, up to the next store, on a straight-line path:
  at an `if`'s join only what both branches agree on is kept, a loop's head, step and end keep the entry's constants of
  the slots the loop does not store (a switch's arms the same), a label (a goto's target) forgets them all, and an
  inlined body has its own. The loaded register is a constant for the folds above, so flash attention's
  `jc = jc0 + jc1` (the counters of unrolled loops, stored in slots by the front end) indexes `VKQ`, `KQ_max`, `KQ_sum`
  and `KQ_acc` at constants and they live in registers. The struct-slot analysis forwards the same way, with the same
  joins, so the two agree on which index is a constant.
- **Frame accesses are `.local`**: the frame pointer is generic (`cvta.local` of `__local_depot`, for the addresses that
  are passed on), and beside each register that holds a slot's address (and its offsets, casts and elements) the emitter
  computes the same address from the local-space frame pointer: a load or store through it is `ld.local`/`st.local`, as
  nvcc's accesses of a local array, so ptxas emits `LDL`/`STL` with an immediate offset rather than generic `LD`/`ST`.
  A slot takes frame bytes only when its address is first computed (`Fn::alloc_slot`): one that lives in registers
  (promoted, or its fields scalarized) has none, and an inlined callee's slots are placed one by one in the caller's
  frame (the callee's later calls reuse them). ptxas reports the whole `__local_depot` as the kernel's stack, so the
  frame of flash_attn_tile<256,256,2,1,1> was 8944 bytes for about 200 that it uses. (With the small frame ptxas may keep
  a dynamically indexed local array in registers behind compare-and-select chains: mul_mat_vec_f's half kernels with
  6 to 8 columns lose all their `LDL`/`STL` but grow from 760 to 1464 SASS instructions.)
- **Shared and global accesses name their space** (`pathb-ptx-emit --addr-space=off` turns it off): before a body is
  compiled, `Fn::addr_space` follows its pointers through lets, sets, offsets, element addresses, casts and the pointer
  slots whose address is not taken (an inlined callee's by-value pointer parameters, its locals), optimistically, so a
  loop-carried pointer or an if's merge keeps a space when every definition has it (a null agrees with any). A pointer
  made from a `__shared__` object or the dynamic shared memory is shared; one made from a kernel's pointer parameter
  (global memory, as nvcc assumes) or a `__device__` global is global. A callee the emitter inlines gets the spaces of
  the call's arguments. Beside each shared register the emitter computes its 32-bit shared-state address (`mov.u32` of
  the symbol, `add.s32` of an offset, `mad.lo.s32` of an index; a set target or slot has one register its sets and
  stores write), and a load or store through it is `ld.shared`/`st.shared` of that address: `LDS`/`STS`, as nvcc's, and
  the generic chain (`IMAD.WIDE`, 64-bit adds) is dead. A global pointer's access is `ld.global`/`st.global`, and a load
  through a `const T *__restrict__` kernel parameter is `ld.global.nc` (below). A pointer that may be either stays generic
  (`tests/cuda/launch/shared_ptr_arg.cu`). flash_attn_tile's `Q_tmp`, `KV_tmp` and `KQ` reads were all generic `LD.E`.
  A 1- or 2-byte integer's register holds its value extended to 32 bits (`FnCtx::canon`); right after an `ld.s16` (or
  `.u16`, `.s8`, `.u8`) of the same signedness into it, the extension is already done and is not repeated: the
  repeated `shl`/`shr` kept ptxas from merging `KQ`'s 2-byte `LDS.S16` reads into the `LDS.64` beside them.
- **Read-only loads** (`pathb-ptx-emit --nc=on`, the default; `NFCXX_CUDA_NC=0` or `--nc=off` turns it off): a kernel
  parameter of type `const T *__restrict__` is read with `ld.global.nc` (ptxas's `LDG.E.CONSTANT`, the read-only data
  cache), as nvcc reads it. Both qualifiers together promise that nothing writes the object during the launch. The front end
  marks such a parameter `(param %N "x" (ptr T) (noalias-ro))` in a CUDA device unit (`pathb-dump --cuda-device` sets
  `NFCXX_IR_RESTRICT=1`, `be/nfcxx_ir.c`). The launch wrapper of a template kernel spells the instance's parameters with their
  qualifiers, so its parameters carry the mark too. `Fn::addr_space` gives these parameters the space 'R' (global, read-only).
  It follows them as it follows 'G', into the parameters of an inlined callee too. A pointer that may also hold another
  global address (an `if`'s merge with a written pointer) is plain 'G'. A store through an 'R' pointer stays `st.global`,
  though the source's promise makes such a store undefined. `tests/cuda/launch/restrict_nc.cu`.
- **A scalar `half` operation is one f16 instruction**: `__hadd`, `__hsub`, `__hmul` (and the operators), `__hmax`,
  `__hmin` and the compares `__hgt`, `__hlt`, `__hge`, `__hle`, `__heq`, `__hne` are `add.f16`, `setp.gt.f16` and so on
  (`HALF_BUILTINS`), not a conversion to float and back. The results are the same bits (a NaN's payload aside); min and
  max go through float before sm_80. Three things kept halves in integer code: a half's 32-bit register was masked again
  at each copy (`FnCtx::canonical_`), a widened f16 result was narrowed again by its reader (`Fn::forward_halves`), and
  stores of single lanes split a half2 into two fields (`merge_lane_stores` in pathb-ir-opt.rb for EDG's zeroing of a
  member; `__half2_raw` now converts as a word). InstantGS's forward `renderCUDA`: 853 to 421 ms.
  `tests/cuda/intrinsics/half_native.cu`.
- **`half2` is one 32-bit word** (x in the low half). The prelude's half2 operations read and write the word
  (`__nfcxx_h2_bits`, `__nfcxx_h2_from_bits`: a 4-byte load and store of the object), never a lane: `__hadd2`,
  `__hsub2` and `__hmul2` (and the operators) are `__nfcxx_h2add`, `__nfcxx_h2sub` and `__nfcxx_h2mul`, which the
  emitter makes `add.f16x2`, `sub.f16x2` and `mul.f16x2` on the b32 register (`.rn` unless `--fmad=on`, so ptxas
  contracts `acc += v*u` into `HFMA2` as with nvcc's), `__hfma2` is `fma.rn.f16x2`, and `make_half2` and
  `__float22half2_rn` are `cvt.rn.f16x2.f32` (two `cvt.rn.f16.f32` and a `mov.b32` before sm_80). `__half2half2`
  and `__half22float2` shift the word; `__low2half`, `__high2half` and `__halves2half2` are `__nfcxx_h2lane0`,
  `__nfcxx_h2lane1` and `__nfcxx_h2pack`, moves between the b32 register and two b16 ones, which ptxas reads as the half
  selectors (`.H0_H0`) of the f16 instructions. Every lane is rounded once, as the conversion to float, the
  float operation and the conversion back gave (exact for add, sub and mul); the AMD emitter makes them `<2 x half>`
  operations. The IR passes' scalar replacement then keeps each half2 as one `unsigned_int` field: with the lanes as
  two `unsigned_short` fields (the earlier prelude converted each lane to float and back) every operation was a pack
  and an unpack, and native scalar half operations on the lanes were slower than the emulation (29.7K SASS against
  27.2K). llama.cpp's `flash_attn_tile` for a head size of 256 (2 columns): 23.8K SASS instructions to 10.4K (nvcc:
  5.1K; the f16 arithmetic now matches nvcc's count, the rest is memory). A lane written in place after a packed
  operation (`p.y = h` on a half2 that `__hmul2` made) gives the object an `unsigned_int` field and an `unsigned_short`
  one that overlap, and the scalar replacement leaves it in memory (`tests/cuda/launch/half2_packed.cu`).
- **Compile time.** The driver passes the kernel list to the IR passes (`pathb-ir-opt.rb --kernel-roots=<dev>.kernels`):
  the functions the kernels do not reach are dropped before the inliner and again after it, with every global and data
  object kept. Most of a llama.cpp mmq instance's device unit is other types' template instances that only a dispatch
  table named, which the inliner folds away: the IR pass of `mmq-instance-q4_0.cu` went from 985 s (5 GB, 334 MB of IR
  out) to 104 s (768 MB, 24 MB), with the same SASS. The groups' ptxas runs are parallel again (`NFCXX_PTXAS_JOBS`,
  default the processors up to 16): the runner (`scripts/nfcxx-run.rb`) had taken the bash's `JOBS N` for a no-op and ran them one by one. The
  whole compile of `mmq-instance-q4_0.cu` is 4m54s, from 35 minutes; ptxas is most of what is left. The driver
  runs `scripts/pathb-ir-opt-par.rb`, which loads `pathb-ir-opt.rb` and shares its scalar replacement out among forked
  workers (`NFCXX_IR_OPT_JOBS`, default the processors up to 16), with the serial pass's output byte for byte; `pathb-ir-opt.rb` itself stays
  serial, since the script-world builds (bc2cpp, mrbbc) compile it and have no fork: the IR pass of
  `fattn-tile-instance-dkq256-dv256.cu` (86 kernels, all reachable) is 240 s, from 871 s. The PTX emitter compiles the
  functions on threads (`pathb-ptx-emit --jobs=N`, `NFCXX_EMIT_JOBS`, default the processors up to 16; `NFCXX_NPROC` sets the count
  these defaults follow), the same text for any count: each
  function is set up first and a copy of it is compiled, so what a caller inlines from a callee (its parameters, slots
  and frame as setup left them) does not depend on which compiled first. The forms stay parsed until the last compile
  (a caller inlined from a fresh parse of a callee that had been compiled and released). Its emit of that file is 105 s
  serial, from 182 s, and 26 s on 8 threads (2.2 GB peak, now 2.7 GB serial and 3.6 GB on 8).
- **IR passes** (`scripts/pathb-ir-opt.rb --sroa`): a reference to a local (`const int64_t &i00 = i0;`) is forwarded, so
  the local is a register, and a copy of a part of a struct into another (`h2.x` of a half2 into a half) is moved field
  by field instead of keeping both in memory. With `--device-module`, an object filled by a 16-byte copy of alignment 16
  (`ggml_cuda_memcpy_1<16>` of a K row into flash attention's `half2 tmp[4]`) stays whole, so the emitter moves it with
  one `ld.v4`. Another copy into a scalar-replaced object loads each aligned word of its integer fields once and shifts
  the fields out of it, where each field was a load of its own (flash_attn_ext_vec, head size 64: 216 two-byte loads to
  27 `LD.E.128`, 7.12 to 5.77 us per launch on an RTX 5050).
  A pointer local stored at several places with the same scalar local's address (`get_int_b4(x, k0 + 0)` in each copy of
  an unrolled loop: the argument's temporary is the same slot each time) is read as that address too
  (`promote_same_address_slots`, which took only struct targets). With `--device-module`, a call that passes the address
  of one of the caller's slots may inline a callee of up to 4x `--max-callee` (`LOCAL_ARG_CALLEE_FACTOR`), past
  `--max-growth` too (mmvq.cu's 455 kernel instances use the budget up before the last ones): mmvq's
  `vec_dot_*_q8_1(..., const int &kbx, const int &iqs)` cost more than 150 after their helpers are inlined, so the
  emitter inlined them after the scalar replacement, and `kbx`, `iqs` and the helpers' `const int &` temporaries stayed in
  the frame, read with generic `LD` from the local window. Such a kernel's speed swung with ptxas's schedule: the
  address-space change (generic loads of x and y became `LDG`, the frame reads stayed `LD`) took
  `mul_mat_vec_q<IQ2_XXS, 3>` (m=4096, k=14336) from 527 to 966 us with nearly the same SASS, and moving `iq2xxs_grid`
  from `.const` to `.global` alone moved the old build from 528 to 1047 us. Inlined here, with the word-wide `__vsub4`
  and `__vcmpne4` of the prelude, the kernel is 1464 SASS instructions (3752) with no frame reads left but the bytes of
  `q2` (`aux8[k0/2]`), and runs in 183 us. In the whole unit, 52 `mul_mat_vec_q` instances (13 types, 2 to 8 columns)
  take 24.7 ms together, from 52.0 ms; its SASS is 3.62M instructions, from 5.04M; its IR pass is 316 s, from 158 s,
  and its ptxas 181 s, from 285 s.
- **Partial aggregate initialization** of a local with constructors (`half2 s[8] = {{0.0f, 0.0f}}`): IL lowering
  makes only the constructor calls of the first element, and Path B zeroes the variable at its declaration first, as
  EDG's C back end does (`tests/pathb-qbe/cases/partial_init_ctor.cpp`).

## CUDA source (`.cu`)

`nfcxx` takes `.cu` inputs. The driver makes two things from each file:

- **Host copy.** `tools/cuda-rewrite` rewrites each launch `k<<<g, b[, shmem[, stream]]>>>(args)` into
  `__nfcxx_cuda_launch(k, g, b, shmem, stream, args)`. The helper (`lib/cuda/nfcxx_cuda.h`, included before every
  `.cu`) finds the kernel's device code in a registry and calls `cudaLaunchKernelExC`. The qualifiers are empty macros,
  and the device built-ins (`threadIdx`, ...) are zero placeholders for the host compile of a kernel body.
- **Device image.** `cuda-rewrite --device` extracts the file's `__global__` and `__device__` functions into a
  device-only translation unit, with `threadIdx.x`, `blockIdx.x`, `blockDim.x`, `gridDim.x` (and y, z) rewritten to the
  intrinsic calls `__nfcxx_tid_x()` and the rest. `scripts/pathb-dump --ir` lowers it, `tools/pathb-ptx-emit`
  lowers the IR to PTX, and `ptxas -arch=sm_$NFCXX_SM` assembles it. With
  `NFCXX_SM` unset the driver uses the machine's GPU (`nvidia-smi --query-gpu=compute_cap`, or else the CUDA driver's
  `cuDeviceGetAttribute` through Fiddle, since nvidia-smi alone fails when NVML and the kernel module differ in version
  after a driver update; a GPU neither answers for gets a warning; as nvcc's `-arch=native`;
  9.0 and later get the arch-specific target, 12.0 is `120a`), and 75 when there is no GPU or `NFCXX_SM_DETECT=0`: a
  cubin runs only on its own architecture family, so an sm_75 image did not load on newer GPUs ("no device kernel ...
  in the device image"). `pathb-ptx-emit --embed` then appends
  a registration tail to the host copy: the cubin (an assembler `.incbin` of the file), the table of host function to entry name (the
  kernel's IR function, the name itself or `_Z<len><name>`), and a static object whose constructor calls
  `cudaLibraryLoadData` and `cudaLibraryGetKernel` before `main`.
- **Modules.** One PTX module cannot hold a large kernel set: ptxas caps the constant data of a module at 64 KB, and a
  module of every kernel of a large file takes too long to assemble. So the emitter runs in grouping mode
  (`pathb-ptx-emit --emit --groups-dir=DIR --max-const-bytes=N --max-ptx-lines=N --kernel=...`): the kernels are
  partitioned greedily, in order, into groups whose union closure (the functions the kernels reach, each function
  once per module that needs it) stays within both budgets. DIR gets `gNNNN.ptx` per group and `groups.txt` (the group's
  file, then its kernels' IR names). Each module references only its own data (string and constant declarations are
  emitted when a function uses them), and the helper functions are `.func`s, not `.visible`, so a helper in two
  modules is allowed. A kernel over the budget on its own is refused (exit 3). A `.global` that two modules would both
  need cannot be split, and is refused. The driver budgets are `NFCXX_CUDA_MAX_CONST_BYTES` (default 65536) and
  `NFCXX_CUDA_MAX_PTX_LINES` (default 60000). Under that cap a module takes no more kernels once it has 250000 lines
  (`pathb-ptx-emit --group-lines=N`), so a large file is several ptxas runs in parallel; a kernel over 250000 lines on
  its own is a module of its own. llama.cpp's mmvq.cu (104 kernels, about 8M PTX lines) went from 5 groups of 2M lines
  (ptxas 62 s, the largest group's) to 36 (19 s), and with 16 jobs instead of 4 its cold compile from 392 to 228 s on 32
  processors. Each group is one cubin, and `pathb-ptx-emit --embed --groups=DIR` embeds
  them with a kernel table per module; the runtime registry maps each host address to its kernel in whichever module
  holds it. A file that fits one module has one group. `tests/cuda/groups/run.sh` forces a split and checks the results.
  A function's closure is what its PTX still calls: a static or weak helper whose every call the emitter inlined is not
  emitted (a helper of external linkage is, as nvcc keeps it), and a static helper of more than 32768 IR forms that a
  function calls at two places or more stays a call there (a call in the branch an `if` on a comparison of two literals
  never takes does not count: the emitter does not compile it). Flash attention's tile kernel for a head size of 256
  calls `flash_attn_tile_iter` in both branches of `if (ncols2 == 1)`, which the front end leaves as `(ne int 1 0)`, so
  the one live call is inlined and the per-thread arrays it is handed (`VKQ`, `KQ_max`, `KQ_sum`) can
  be the kernel's registers. Flash attention's tile kernel for a head size of 256 was 2.66M
  PTX lines, over the 2M budget the llama.cpp build uses: `flash_attn_tile_iter` (658K lines once unrolled) inlined twice
  beside its unused `.func`. It is 1.34M lines now (ptxas: 24 s, 3.4 GB).

Layout: one object per `.cu` file holds the host code and its device image (the cubin is a data array in it). The
host copy of a `-c` compile goes to a per-user cache, `${NFCXX_CU_CACHE:-$XDG_CACHE_HOME/nfcxx or ~/.cache/nfcxx}/cu/<key>/<name>.cpp`,
keyed by the absolute object path, and the `.ti` file records that absolute path. The EDG prelinker re-reads the
copy when it needs a template instance at link time, and a failed link deletes its input objects (so a missing copy
also costs the object). A link without `-c` uses a temp directory. Nothing is left under the source tree. A file with no
`__global__` gets no device image. The device compile needs the Path B harness (`scripts/setup-pathb.sh`) and ptxas;
`NFCXX_PTXAS` and `NFCXX_SM` override the tool and the architecture.

`tests/cuda/run.sh` checks the host rewrite against golden files, refuses unsupported launch forms (exit 3), and
builds, links and runs `mul2.cu`: the kernels run on the GPU and the program checks 1000 results.

NVIDIA `cuda-samples` `0_Introduction/vectorAdd`, unmodified, builds with `-I/usr/local/cuda/include/cccl` (for
`<cuda/cmath>`) on the default qbe backend and on `--backend=gcc`, links with `-lcudart`, and prints "CPU and GPU answers
match". On qbe, `scripts/qbe-prep` maps `__builtin_fabsf` and `__builtin_fabs` (used by libcu++) to libm. Note that the
sample exits 0 even when its check fails: the check is its output line.

Device unit (`tools/cuda-rewrite --device`): the top-level pieces of the source (preprocessor lines, declarations,
definitions) are classified. The unit has the `__global__` kernels, and the `__device__` functions, classes and enums
that the kept pieces name, transitively: a function is kept when its name (any overload) appears in a kept piece, so an
address, a template argument, a function pointer or a member call keeps it. The host declarations those reference are
kept the same way: typedefs, using, struct/class/union/enum, `const`/`constexpr` variables and #define/#undef (a #define
inside a piece names the piece). Host functions, host variables and `#include` lines are left out; quoted includes of
files that exist are inlined first, so a kernel in a `.cu` or `.cuh` of the same program is in the unit. A device
function no kernel reaches is not in the unit (llama.cpp's mmq.cu: 2.5 MB to 2.2 MB, most of what is left is the kernel
wrappers). A short prelude gives `uint`, `NULL`, `__shared__`
(a static object, refused by the emitter until static data is lowered) and `__syncthreads` (lowered to `bar.sync 0`).

Template kernel launches: `k<T...><<<...>>>(args)` is a call of `__nfcxx_k_<name>_<args>`, a C-linkage wrapper. The
device unit defines it as a call of the instance (which lowers as a helper); the host declares it at the launch and
defines a stub at the end of the file, so the embedded table finds it by name. The parameter list is the template's
with the explicit arguments substituted. Launches whose arguments depend on an enclosing template parameter fail to
compile (the stub refers to the parameter).

Recursion (self and mutual) is lowered: a function in a call cycle is never inlined by `--inline=device`, and has a
`.func` declaration ahead of the module's functions. ptxas cannot bound such a kernel's stack, so a deep recursion needs
`cudaLimitStackSize`. The Vulkan emitter refuses recursion (GLSL has none). `tests/gpu/run_recursion.sh`.

The CPU interpreter (`tests/gpu/ptx-interp`) runs `.func` and `call`, so `helper_kernel` runs in
`tests/gpu/run_interp.sh` with the same check as the GPU run. A struct passed by value follows nvcc's PTX convention
(`.param .align A .b8 NAME_param_k[S]`), so the interpreter's byte-array parameters carry it; `tests/gpu/device/run_struct_abi.sh`
checks it against an nvcc build on the GPU.

The interpreter schedules threads (`tests/gpu/ptx-interp/ptxi.c`, header comment). Each thread is a resumable state
machine, and the instructions that touch shared state (global memory, `atom`, `red`, `bar.sync`) are the scheduling points.
The default run is the old order (each thread to its barrier or exit). `--random N` runs N seeded schedules, and
`--explore` runs every schedule by depth-first search with replay, printing each distinct outcome of the `--dump` buffers.
`tests/gpu/ptx-interp/run_sched.sh` checks the megakernel of arXiv:2611.04447 section 4.2 over all its schedules (only
(x, y, counter) = (1, 2, 2)), its non-atomic mutant (which reaches `1 | 1 | 0`), a barrier exchange with and without
`bar.sync`, an exit before a barrier, a deadlock, and the schedule and step caps. The schedules are sequentially consistent,
which is stronger than the PTX memory model: an outcome missing here is not proof that the PTX model forbids it, and the
search does not cover the weak outcomes the paper's model admits. The paper's oracle semantics for loads are not implemented.

Not done: scalar returns still use `.func (.reg .bNN %rv)` where nvcc uses `.param func_retval0`, so calls across nvcc-compiled
PTX do not match at the ABI level (struct returns follow nvcc). The emitter still refuses the constructs named above (exit 3),
and the interpreter has no floating point. Plain `<<<>>>` launches are parsed by EDG (`--cuda`; see "Launch path").

Device code that spans several `.cu` files (`-flto`): `docs/notes/cuda-lto.md`.

## Kernel name obfuscation

`--obfuscate-kernels` on the nfcxx driver, or `NFCXX_OBFUSCATE_KERNELS=1` in the environment, renames every kernel of
each `.cu` input to `__nfcxx_kn_<hash>` (the hash is FNV-1a 64 of a per-file seed and the kernel's name). It applies to
existing sources unchanged: a CMake build such as llama.cpp's (`CMAKE_CUDA_COMPILER=nfcxx-cuda`) takes the environment
variable, with no change to its command line. `NFCXX_OBFUSCATE_SEED` sets the seed (for reproducible objects; by default
each `.cu` gets a random one, so two builds of the same source differ).

The rename is on the expanded source in `tools/cuda-rewrite --obfuscate=SEED`, before the host copy and the
device unit are made. So the new name is in the static kernel, its launch, the kernel table, the device IR and PTX
entries and the cubin. Template kernels take it through their wrappers (`__nfcxx_k__nfcxx_kn_<hash>_<types>`). String
and character literals are not changed (a string that names a kernel is program data); comments are, so the cached
copy keeps no old name. A kernel in a `.cuh` that several `.cu` files include gets its name per file: with the
default random seed each unit has its own names, which is fine because each unit's host copy and its device image
are self-contained. With `NFCXX_OBFUSCATE_SEED` set, the same kernel gets the same name in every unit.

What it does not do: it hides the names, not the code. The cubin still holds the kernel's SASS and parameter layout, and
`cuobjdump` or a profiler shows the code. Nsight and `cudaFuncGetName` show the new names. The hash is not
cryptographic: with the default random seed the names do not reveal the kernels to anyone without the seed, but a
known seed (`NFCXX_OBFUSCATE_SEED`) and a list of candidate names give the originals back.
`tests/cuda/obfuscate/run.sh` checks the rewrite (no old name in the host copy or the device unit, the launches and
the list use the new names, same seed gives the same output), and the IR, PTX and embedded table when the Path B front
end is built. The host compile and the run need the CUDA toolkit and a GPU, and were not run for this change.

## Math and dp4a intrinsics (ggml-cuda)

Lowered by the emitter (`FLOAT_BUILTINS`, `SCALAR_U32`) and wrapped in the device prelude (`BUILTIN_DEFS`):
`fmaxf`, `fminf` (`max.f32` / `min.f32`: a NaN operand is ignored when the other is a number, as CUDA),
`fabsf` (`abs.f32`), `sqrtf` (`sqrt.rn.f32`, correctly rounded), `__saturatef` (`cvt.sat.f32.f32`), `__dp4a`
(`dp4a.s32.s32`, sm_61 and later), `__ldg` (a plain load of the pointee), and the shuffle `__shfl_up_sync`.
Approximate, with their PTX instructions:

| Function | Lowering | Max observed error (test inputs) |
| --- | --- | --- |
| `rsqrtf` | `rsqrt.approx.f32` | 7.1e-8 |
| `__fdividef` | `div.approx.f32` | 9.7e-8 |
| `expf`, `__expf` | `mul.rn` by log2(e), then `ex2.approx.f32` | 1.4e-7 |
| `logf`, `__logf` | `lg2.approx.f32`, then `mul.rn` by ln(2) | 1.4e-7 |

The error is `|got - ref| / (1 + |ref|)` against a double-precision reference, over 4096 inputs in [-8, 8) with
the special values (a NaN operand, a zero divisor). The approximate instructions are not correctly rounded, so
the bounds hold for the tested range only; the PTX ISA is the reference for the general case.

The rounding functions are exact: `floorf` (`cvt.rmi.f32.f32`), `trunc` and `truncf` (`cvt.rzi.f32.f32`), `rintf` and `nearbyintf`
(`cvt.rni.f32.f32`) are one instruction each, as is `sqrt` of a double (`sqrt.rn.f64`),
and `roundf` (halfway away from zero) is `trunc` plus one when the fraction is at least one half. `sinf`, `cosf`,
`tanhf` and `expm1f` are computed in double and rounded once: `sinf` and `cosf` reduce by the nearest multiple of
pi/2 (fdlibm's two-part constant) and take the quadrant's Taylor series; `expm1f` is a Taylor series for |x| < 1/32 and
otherwise exp(x) - 1 with exp(x) = 2^k exp(r); `tanhf(x) = e / (e + 2)` with e = expm1(2|x|), and 1 for |x| >= 10. On
2^20 arguments in [-20000, 20000] and 2^18 up to 1e6 (plus the edge values) the error is 0 ulp against the double
reference, so the bound checked is 1 ulp (CUDA's own `sinf` is within 2 ulp). The argument of `sinf` and `cosf` is
limited to |x| < 2^31 * pi / 2 (about 3.4e9): the nearest multiple is an `int`. `INFINITY` and `FLT_MAX` are the
`<math.h>` and `<float.h>` values. The double arithmetic costs throughput on the device (FP64 is slow on consumer
GPUs); a float-only form would need a Payne-Hanek reduction for large arguments.

`tests/cuda/intrinsics/math.cu` checks these on the GPU against the host: exact functions bit for bit, the
approximate ones within the tolerance above. It is in `tests/cuda/intrinsics/run.sh` and passes on the GPU (57,344 checks,
0 mismatches). Its host copy uses the placeholders of `lib/cuda/nfcxx_cuda.h`: `__fdividef` (0 for a divisor in
(2^126, 2^128), as CUDA), `__saturatef` (clamps to [0, 1], NaN to 0), `__ldg` (a plain load) and `__dp4a` (the signed dot
product of the four int8 lanes plus the third argument). The host copy never runs them, so the test does not check them on the host.

## SPIR-V kernel emitter for OpenCL (Intel XPU)

The "Level Zero / OpenCL" item of `docs/notes/sycl-vulkan.md` (a Kernel-capability variant of the SPIR-V module): `scripts/pathb-spirv-kernel-emit.rb`
lowers the Path B IR to SPIR-V assembly text (the input of `spirv-as`), the counterpart of `pathb-ptx-emit.rb` for the Intel
XPU. Kernels are `OpEntryPoint Kernel` with `Physical64` and the OpenCL memory model; pointers are typed CrossWorkgroup
pointers; slots and `set` registers are Function variables; `if` and `loop` are structured (`OpSelectionMerge`, `OpLoopMerge`).
The work-item indices are Input builtins as `size_t` vectors: Intel's IGC segfaults on a `uint` vector for `LocalInvocationId`.
It is separate from the Vulkan emitter (`pathb-spirv-emit.rb`): different memory model and built-ins.

Lowered beyond the first kernels: `switch` (an `OpSwitch` on a 32- or 64-bit integer, with C fallthrough; a `goto` from the
switch to the label after it is the merge block), calls between module functions (`OpFunctionCall`; a function that another
calls is not an entry point, and a recursive call is refused), and static objects (`global`: a zero-initialized `static` is a
Workgroup variable, uninitialized as in the PTX and AMD emitters; any other is a CrossWorkgroup variable with a null
initializer; `bitcast` of `@"name"` and the loads, stores and indexing through it). `helper.ir` and `switch.ir` validate.

Refused (exit 3): trap, the checks that trap (`nonnull`, `bounds`: a SPIR-V kernel has no abort, and the launchers expect a
trap), checked division and shifts, cf2i, bool in memory, 1- and 2-byte integers, a `goto` other than to the label after its
switch, calls of intrinsics other than the GPU indices (atomics, warp shuffles and votes, barriers), initialized static data,
and aggregates. The barrier (`__nfcxx_syncthreads`) is not lowered yet either; `shared.ir` and `memory2.ir` stop on
`bounds` and on bool slots, so static data alone unlocks no device test.

`tests/gpu/spirv/run.sh` lowers `tests/gpu/device/vecadd.ir`, checks the golden, assembles and validates it (`spirv-as`,
`spirv-val`; nixpkgs: `nix-build '<nixpkgs>' -A spirv-tools`), and runs it on the Arc B60 through OpenCL (`launch.c`,
`clCreateProgramWithIL`): 0 mismatches over 50000 elements, 0 guard writes. A mutant (`OpFAdd` -> `OpFSub`) is caught, and
`trap` is refused. The loop kernel (`loop.ir`: `break`, a `set` accumulator) sums 0..9 to 45 on the GPU, and its bound-test mutant is caught.

The same SPIR-V runs through the SYCL runtime (`lib/sycl`, `rt_opencl.hpp` and `rt_level_zero.hpp`): `tests/sycl/run.sh` builds
the SYCL programs for `--backend=opencl` and `--backend=level-zero`. A dispatch whose stacks exceed the heap is split into
slabs on both (#342). The ggml-sycl rung tests (`tests/gpu/ggml/`, fill, diag, unary) use this path; their status is in
`docs/notes/ggml-sycl.md`. The runners need `spirv-as`/`spirv-val` (`SPIRV_TOOLS_BIN` or `PATH`) and the oneAPI runtime, which
`scripts/oneapi-env.sh` sets up (#358).

Not done: the checked operations (they need an abort SPIR-V kernels do not have), the intrinsics, and running through SYCL's own
kernel bundles (OpenCL is used).

## AMD GPUs (ROCm): `tools/pathb-amdgpu-emit`

The AMD counterpart of `tools/pathb-ptx-emit`: it lowers the same Path B IR to LLVM IR for `amdgcn-amd-amdhsa`, and ROCm's
clang makes the code object (`clang -target amdgcn-amd-amdhsa -mcpu=gfxNNNN -O2 -nogpulib x.ll -o x.hsaco`), which the HIP
runtime loads with `hipModuleLoadData`. LLVM IR is a target-independent input there, so the emitter does no instruction
selection or register allocation: it writes plain IR and leaves the optimization to clang `-O2`.

```
build/pathb-amdgpu-emit [--f2i=convert] [--kernel=NAME]... FILE.ir > FILE.ll    # exit 0, 1 bad IR, 3 refused
```

- Each IR register is an alloca (a `let` or `set` stores it, a use loads it); mem2reg makes the SSA form. Slots are private
  allocas used through their flat address, as the PTX emitter uses `.local` through `cvta`. Every IR pointer is a flat pointer.
- Data: string constants and initialized statics are constant memory (`addrspace(4)`), zero-initialized statics (`__shared__`)
  are LDS (`addrspace(3)`), other objects are global memory, by the PTX emitter's classification. The dynamic shared memory is
  the external zero-sized LDS array, as clang does for HIP's `extern __shared__`.
- Kernels are `amdgpu_kernel` functions; a struct by value is a `byref` kernel argument copied into the frame. Device functions
  are internal; a struct by value is passed by the caller's copy's address (the callee copies it), a struct result through the
  sret address. The HIP runtime packs the launch's arguments by the code object's metadata.
- `blockDim` and `gridDim` are the code-object-v5 implicit arguments (the group sizes at 12, 14, 16 and the block counts at 0, 4, 8).
- The warp is the wave: gfx10 and later run 32 lanes (wave32), the CUDA warp size. The shuffles are `ds_bpermute` with the
  lane PTX's `shfl.sync` takes (and the own value where PTX gives it: `down` past lane 31, `up` below 0); the votes are
  `llvm.amdgcn.ballot`; `__syncthreads` is the workgroup barrier between release and acquire fences; `__syncthreads_or` ORs
  through one LDS word. Atomics are agent-scope monotonic `atomicrmw` and `cmpxchg`.
- The checked operations trap as in PTX (`llvm.trap`): division by zero and `MIN / -1`, shift counts out of range, `bounds`,
  `nonnull`, and `cf2i` out of range (or, with `--f2i=convert`, the saturating conversion of the `.cu` path).
- Refused: inline PTX (`ptx-asm`), `printf`, extern globals, indirect calls. A wave64-only GPU (gfx9: MI100, MI200, MI300) is not a
  target: the code assumes the 32-lane warp.

`tests/gpu/amd/run.sh` lowers the golden IR of the device tests (`tests/gpu/mul2.ir`, `tests/gpu/device/*.ir`), builds each
code object, and runs it with the CUDA launchers of those tests, unchanged: `tests/gpu/amd/cuda_runtime.h` maps their CUDA
runtime calls onto HIP (a library is a module, `cudaLaunchKernelExC` is `hipModuleLaunchKernel`). On a Radeon 8060S (gfx1151,
Strix Halo, ROCm 7.14) all 11 kernels give the launchers' expected results (vecadd, helper calls, bool and local memory,
nonnull, shared memory, the struct ABI, switch, atomics, warp shuffles and votes), and the mutants (vecadd add -> sub, the
xor shuffle as an up shuffle, any as all) are caught.

The `.cu` path is the same driver with `NFCXX_CUDA_TARGET=amdgpu` (and `NFCXX_AMDGPU_ARCH=gfx1151`, `NFCXX_AMDGPU_CLANG`,
`ROCM`): the device pass is `amd_build` in `scripts/nfcxx-cuda-device.rb` (the bash `cu_amd_build` before the port), the IR goes to `pathb-amdgpu-emit`, ROCm's clang makes the code object, and the
registration tail of `pathb-ptx-emit --embed` embeds it as a cubin is. The host copy's CUDA runtime is `lib/hip/cuda_runtime.h`, a
shim of the calls `lib/cuda/nfcxx_cuda.h` makes (a library is a HIP module, `cudaLaunchKernelExC` is `hipModuleLaunchKernel`); the
driver puts it, and ROCm's include directory, on the rewriter's system paths. The occupancy, host-address launch and cooperative
calls are declared and fail with `cudaErrorNotSupported` (not silently). `tests/cuda/amdgpu/run.sh` compiles `tests/cuda/mul2.cu`
for gfx1151 and checks its 1000 results, and a mutant (the kernel times 3) must fail: both pass on the Radeon 8060S. The AMD
device image is one module (no grouping yet), so a file whose kernels exceed one module is not split.

The host compile needs EDG to accept HIP's headers: `hip/hip_runtime_api.h` has `using N = alignas(8) T[2];`, which GCC takes
with a warning and EDG in g++ mode rejected. The fix (decl_spec.c: an attribute before any type specifier is a warning in GNU mode)
is commit ddcc8a236 on a branch in the 3rd/edg repository, not yet pushed to take-cheeze/edg-compiler. Until the submodule
records it, `tests/cuda/amdgpu/run.sh` fails to build with the default `build/edg` (EDG_BUILD=<a build of that commit> runs it).

Not done: llama.cpp's HIP backend (ggml-cuda with `GGML_USE_HIP`). Its host code also needs clang-only features EDG's g++ mode
lacks (`ext_vector_type` element access, a `vector_size` of 12 or 24 bytes in `amd_hip_ocp_types.h`, `half`/`bf16` overloads),
and its device code wants wave64 on CDNA (the wave32 model here is RDNA's).

### Toolchain and coverage

The AMD path needs no ROCm tool to build: `scripts/amdgpu-env.rb` finds the GPU's architecture from the kernel driver's topology
(KFD: `gfx_target_version` 110501 is gfx1151), and the compiler is any clang with the amdgcn target. Upstream LLVM has it (Ubuntu's
clang 21 compiles and links the device kernels of `tests/gpu/amd` unchanged), and ROCm's clang is the fallback. `rocminfo` and
`hipcc` are not used. The HIP runtime (`libamdhip64`) and its headers are still needed to run a program. NFCXX_AMDGPU_ARCH and
NFCXX_AMDGPU_CLANG override the choice.

`lib/hip/cuda_fp16.h` and `lib/hip/cuda_bf16.h` give the CUDA half-precision headers on HIP's, with the CUDA names of the bfloat16
types. `__align__` is in the runtime shim.

`tests/cuda/amdgpu/sweep.sh` compiles every `.cu` file of the repository for the AMD target. Of 214 files, 155 build (the device
code included), 23 are refused by design (inline PTX, indirect calls, device-wide CUB, ...), and 36 fail. The failures are
mostly device-side: the rewriter's device prelude (shared with the NVIDIA path) lacks `__ushort_as_half` and `make_half2`, which
the device unit needs and the host headers provide. The rest need CUB, cooperative groups or cuBLAS, which the AMD path does not
have yet. A file that builds is not run: `tests/cuda/amdgpu/run.sh` runs `mul2.cu`, and the sweep only checks that the rest compile.

## CUDA source to HIP (`nfcxx --emit-hip`)

`nfcxx --emit-hip FILE.cu > FILE.hip.cpp` writes the `.cu` file as HIP source for AMD's `hipcc`, and builds nothing. The
driver passes the `-I`, `-D` and `-U` options to `tools/cuda-rewrite --hip`, which does the work. The output is one
`.cpp`: the file's local quoted includes are inlined, the CUDA runtime names become HIP's (`cudaMalloc` -> `hipMalloc`,
`cudaError_t` -> `hipError_t`, `cudaMemcpyHostToDevice` -> `hipMemcpyHostToDevice`, ...), and the CUDA headers become
`hip/hip_runtime.h`, `hip/hip_fp16.h` or `hip/hip_bf16.h` (`device_launch_parameters.h` is dropped). The kernels,
`__device__` functions, `threadIdx` and the `<<<grid, block>>>` launches are kept: hipcc takes them as they are. Strings
and comments are not changed. The name rule is "`cuda` + an uppercase letter" -> "`hip`" + the rest, with the exceptions
`cudaDeviceProp`, `cudaDeviceAttr`, `cudaPointerAttributes` and `cudaFuncCache`. Two more changes: the output starts with
`#include <hip/hip_runtime.h>` (nvcc includes the runtime for every `.cu`, hipcc needs it), and when the source calls
`cudaLaunchKernel` with a typed kernel pointer, a template overload of `hipLaunchKernel` converts it to `const void *`
(HIP has no typed overload).

Refused (exit 3, no output): `__CUDA_ARCH__` (hipcc does not define it, so the device branch would silently change),
`__cuda*` internal names, `cuda::` (libcu++), and the NVIDIA-only headers (`cub/`, `cooperative_groups`, `mma.h`,
`thrust/`, `cublas`, `cufft`, `curand`, `cudnn`, `cusparse`, `cusolver`, `nv*`, other `cuda*` headers). The host copy and the
device unit of the default path are not used, and the default driver and rewriter output are unchanged.

Checked on the Radeon 8060S (gfx1151, ROCm 7.14): `tests/cuda/mul2.cu` emits, builds with
`hipcc --offload-arch=gfx1151 -O2 FILE.hip.cpp -o out`, and prints "mul2: 1000 elements, 0 mismatches". So do
`launch/addr_taken.cu` (typed kernel pointers through `cudaLaunchKernel`, "addr taken: 0 mismatches"), `launch/dynshared.cu`
and `intrinsics/atomics.cu`. The sweep: for each `.cu` under `tests/cuda`, `nfcxx --emit-hip`, then `hipcc --offload-arch=gfx1151 -O2 -c`.
Of the 214 `.cu` files (the count of the tree at this commit), 163 emitted and built
before the HIP shims, and 181 after; 15 are refused by the rewriter, and 18 emit but do not build. Nine of those 18 are
`refuse_*` fixtures (meant to be refused), and the other nine are rewriter fixtures that are not standalone programs
(`rewrite/cases.cu`, `constexpr_guard.cu`, `const_host_ref.cu`, `device_lambda.cu`, `extern_instances.cu`, `template.cu`),
or need a header that is not in the tree (`devunit/src/macro.cu`), or are C++ that clang rejects and nvcc accepts
(`devunit/keep.cu`: a forward `enum` reference; `launch/deduce_ambiguous.cu`).

The shims are `lib/hip/nfcxx_hip_shims.h`. The rewriter copies this header into its `--hip` output after the HIP include,
because the emitted file is standalone (`hip_shims_text` in `tools/cuda-rewrite/cuda_rewrite.cpp` finds it from the
rewriter's location, `build/` under the repository root). They cover `__dp4a`, `__vsub4`, `__vcmpne4`, `__nanosleep`,
`__trap`, `__double2half`, `__hmax2` on `__half2`, `__nv_bfloat16`/`__nv_bfloat162`/`nv_bfloat162` (typedefs of HIP's bfloat16
types), the warp functions and `__reduce_*` for a 32-bit mask (HIP asserts a 64-bit mask), the `cudaFuncGetAttributes`/
`cudaFuncSetAttribute` forms taking the typed kernel pointer, `cudaGraphInstantiate` with flags, and the
`cudaDevAttr*` names. Not done: `__cvta_generic_to_*` (no failing file needs it, and the AMD address space has no LDS offset
to return, so a shim would be wrong), and the runtime behaviour of these shims is not checked (the sweep compiles only).

The emitted file is not the nfcxx build of the program: its device code is compiled by hipcc, not by the Path B pipeline,
and no registration tail is needed. The device pass to `tools/pathb-amdgpu-emit` is still not wired into the `.cu` driver
(see "AMD GPUs (ROCm)").

## WebGPU (Dawn) vs OpenCL on the Arc B60

`tests/gpu/webgpu/` runs the same vector add through WebGPU and checks it. `vecadd.cpp` picks the Intel Vulkan adapter
(the B60 under ANV; the NVIDIA card enumerates first and is skipped), dispatches 50000 elements, and compares the readback
with `a + b`. `run.sh` also builds the mutant (`a - b`), which must fail. `bench.cpp` and `opencl_bench.c` time the three
measurements below. Each is the median of 5 runs after one warm-up run. The OpenCL kernels are the same shapes as the WGSL
ones: one 64-thread workgroup that touches one word, and the 50000-element add.

| measurement | Dawn (Vulkan, ANV) | OpenCL (NEO) |
|---|---|---|
| (a) vecadd 50000, end to end (encode/enqueue, execute, read back) | 0.321 ms | 0.072 ms |
| (b) 10000 one-workgroup dispatches, one command buffer / one clFinish, per dispatch | 1.30 us | 2.88 us |
| (c) 10000 dispatches, each submitted on its own (Dawn: N submits; OpenCL: clFlush after each enqueue), per dispatch | 30.8 us | 2.90 us |

Environment: Dawn at commit 2193f65 (the build in `/home/takecheeze/dev/third/dawn/build`), Mesa ANV 26.0.8 for Vulkan
(Arc Pro B60, BMG G21), Intel NEO 26.31 for OpenCL (the same B60). Both runs were on the same machine, one after the other.
Every run of the vector add checked out (0 mismatches over 50000 elements), and the mutant was caught.

What the numbers show: the cost of one small dispatch depends heavily on how it is submitted. Inside one batch Dawn costs
about 1.3 us per dispatch, below OpenCL's 2.9 us, but a submit per dispatch costs Dawn about 31 us, about ten times OpenCL's
flushed enqueue. For the one-shot 50000-element add, OpenCL's blocking enqueue and read is about four times faster than Dawn's
map-and-readback path.

What they do not show: these are per-dispatch launch overhead and throughput for a kernel that does almost nothing (one
workgroup, one thread writes one word), and for one vector add of fixed size. They are not a claim about real workloads,
which have more work per dispatch, other buffer traffic, and their own submit patterns. The Dawn (b) and (c) runs also
do not check the sink value the kernel writes, so the numbers say the dispatches were submitted and completed, not
that each one ran the body. The vector add is verified; the small kernel is not.

## Timing model (`ptxi --timing`)

The interpreter also estimates how many cycles a kernel takes, in the style of the Theoric note on virtual hardware
(a deterministic model that ranks kernels; it is not a clock-by-clock simulator). Each instruction costs the latency of
its class: `alu`, `branch`, `local`, `global`, `atomic`, `barrier`, `l1`, `l2` (defaults 2, 4, 40, 320, 31, 24, 30, 120; the
first six measured on an RTX 5050, sm_120, and branch, l1 and l2 not measured;
`--lat CLASS=CYCLES` changes one). A predicated-off instruction costs an ALU issue.

A warp is 32 consecutive threads of a block, and it issues each instruction once for all its lanes. With `--timing`,
each lane counts its steps through each instruction, the steps where its predicate was true, the true global loads that
missed the L1, and those that also missed the L2. The warp issues the instruction as often as its busiest lane steps through it: the issues where some lane
ran it cost the class latency (the busiest lane's true-predicate count), and the rest cost an ALU issue. So both sides of
a divergent branch are paid, each once per issue. A global load waits for its slowest lane: the busiest lane's L2 misses
cost the `global` latency, the busiest lane's other L1 misses cost `l2`, and the other issues cost `l1`. A `bar.sync` generation completes at the latest arrival among
the warps with live threads, and each of those warps leaves at that time. A block takes the largest of three bounds: the
largest warp time; its issue slots, the sum over its warps of the busiest lane's step count, at `--issue N` warp
instructions per cycle (default 4); and its global bytes at `--bw BYTES` per cycle (default 16), each warp issue
counting the 32-byte sectors its active lanes touch (a sector once per issue), except that an L1 or L2 hit moves no bytes. The blocks of an SM run in waves of `--resident N` blocks
(default 1, one block at a time; `--warps-per-sm N` derives the number from the SM's warp slots instead, N / warps per block): a wave takes the largest of its blocks' times, or the summed issue slots or bytes of
its blocks if that is more, since co-resident blocks share the SM. The kernel takes the slowest SM (`--sms N`, default 1).
The per-SM bytes bound stays, since `--bw` is one SM's load/store path. Two options extend the model, both off by default:
`--gpu-bw BYTES` (default 0) shares one memory system across the GPU: the kernel also takes at least the total bytes of all
its blocks at that rate, so the kernel takes `max(slowest SM, ceil(total bytes / BYTES))`. The bounds combine by `max`, not
`sum`, because both are lower bounds on the same bytes. `--blocks-per-sm N` (default 0, no cap) caps the residency: a wave
has `R = min(W, N)` blocks, where `W` is `--resident N` or, with `--warps-per-sm N`, the warp slots N / (warps per block), at
least 1. So `--warps-per-sm` replaces `--resident` when both are given, and the cap can only lower `R`; `--resident 8
--blocks-per-sm 2` is two-block waves. The counts take four 4-byte counters per thread and instruction, so
`nthreads x ninst x 16` bytes (about 540 MB for 4096 threads and 8192 instructions, a few MB for a typical kernel); they
are kept only with `--timing`.

Caches: `--l1 BYTES` (a multiple of 128; default 0, no cache) gives each SM a direct-mapped L1 of 128-byte lines,
empty at the start of each schedule. A global load whose line is present costs `l1`; a miss fills the line and goes to
the L2. Stores and atomics write through without allocating, so they cost what they did and neither hit nor fill.
An SM's cache is shared by the blocks that run on it (block index mod `--sms`), in the order the schedule executes
their loads. Two limits: a fill is immediate, so a load of a line still in flight counts as a hit, and when the hits
depend on the order of the loads, `--explore` and `--random` report a range. The header of `ptxi.c` has the details.

`--l2 BYTES` (a multiple of 128; default 0, no cache) adds one direct-mapped cache of 128-byte lines for the whole
device, shared by every SM and empty at the start of each schedule. It is consulted only by a global load that missed
its SM's L1: a hit costs `l2` (default 120) and moves no DRAM bytes; a miss costs `global`, moves its sectors and fills
the L2 line (the L1 line was filled on the L1 miss). An L1 hit does not touch the L2, and an L2 line evicted by another line
is not restored into an L1 that still holds it, so inclusion is not enforced. Stores and atomics write through without
allocating: they cost `global` and move bytes as before, and neither look up nor fill the L2. Hit or miss is decided
as the load executes, as for the L1, so a line loaded by one SM is an L2 hit on every other SM. Per lane, the decision
is simplest and matches the L1, with one consequence: when one lane of a warp fills a cold line, the lanes of that warp
that read the same line hit it and add no sectors, so a coalesced cold load counts one sector, not four. The L1 has the
same undercount. The critical-path bound is unaffected, but the bytes of coalesced cold loads are low when a cache is on.

`--timing` prints the estimate to stderr at exit. With `--explore` or `--random` it gives one estimate when every
schedule agrees, and the range otherwise: the megakernel's atomic version agrees, the version without its atomic does
not (its loop runs a different number of times in different schedules, 2472 to 2476 cycles over 20 schedules with the former defaults; run_timing.sh pins those values, since at the calibrated alu the two paths tie).
`tests/gpu/ptx-interp/timing/run_timing.sh` checks the per-instruction charges, the barrier wait (1000 cycles with the
barrier, 976 without: the warp pays for both sides of the predicated loads), the warp cost of a divergent
if/else (`timing/divergent.ptx`: 976 cycles), the scaling with `--sms`, the
issue-width and bandwidth bounds (exact values: 4096 cycles at 1 byte per cycle for 4096 bytes, 2048 at 2, and halving
`--issue` doubles an ALU-bound block), the L1 (`l1line.ptx`: 32 threads reading one 128-byte line; one block gives 656
cycles, two blocks on one SM 1022 (one miss, then a block of hits) against 1312 without the cache; the per-SM keying is
exact over every schedule of three blocks on two SMs, 1022; and `evict.ptx`: a one-line cache evicts, 966 against 676
for two lines), and the ranges above. The GPU-wide options (`timing/store_all.ptx`, 8 blocks of 1024 threads, 32768
bytes in all, 4096 per block): with `--sms 8 --bw 1` the answer is 4096; `--gpu-bw 1` gives 32768, `--gpu-bw 2` 16384,
`--gpu-bw 3` 10923 (rounded up), and a large `--gpu-bw` leaves 4096. The residency cap uses `exchange.ptx` (1008 cycles a
block, critical-path bound): 8 blocks on one SM are 8064 cycles with `--blocks-per-sm 1`, and `--resident 8
--blocks-per-sm 2` gives four waves, 4032.

Hopper presets (`--preset hopper-medium` and `--preset hopper-large`, from the Theoric note's Y2-Hopper-Medium and
Y2-Hopper-Large). They set the SM count (8 or 132), 64 warp slots per SM, a 256 KB L1 per SM, a 50 MB device-wide L2 at 283
cycles, the global latency at 662 cycles, and the HBM bandwidth: 2048 bytes per cycle for the medium configuration (64
sectors of 32 bytes), and for the large one 2222 bytes per cycle, from the note's "about 4 TB/s" at an assumed 1.8 GHz
clock (the note gives no clock). Options after a preset still apply. The note's small configuration has four lanes per
warp, which this model does not have, so it is not a preset. Checks: one block per SM gives 2034 cycles (exchange.ptx with
one warp per block), and 132 blocks on one SM with 64 warp slots take three waves, 6102. These are model values; the note's
runs were not reproduced here, since this machine has no GPU.

Energy (`--epj CLASS=PJ`, `--epj issue=PJ`, `--epj dram=PJ`, `--timing` only). A thread pays the energy of each step it takes
with its predicate true, by the class the step ends in; a warp issue pays `issue`; each DRAM byte (the sectors of
`--timing`'s byte count) pays `dram`. The values are the user's: none is calibrated, every one defaults to 0, and the
output says so. The checks use exchange.ptx: two lanes on one path pay twice one lane's ALU energy, its DRAM bytes are 96,
and its path has 15 warp issues. Thermal modeling is not included: a heat model needs calibrated power and a thermal
network, neither of which this model has.

Multi-device (`--devices N`, `--xfer BYTES --link-bw B --link-lat C`). N devices are N sets of `--sms` SMs, and the blocks go
round all of them. Each device has its own memory system, so `--gpu-bw` bounds each device by its own bytes. A transfer
between devices is paid after the kernel, at `--link-bw` bytes per cycle plus `--link-lat` cycles. The transfer is serial,
with no overlap with the kernel, and the link's topology and contention are not modelled. The checks use `store_all.ptx`:
two devices of one SM equal two SMs (16384); eight devices give 4096 under `--gpu-bw 1`, and one device gives 32768; a 1000-byte
transfer at 10 bytes per cycle with 50 cycles of latency adds 150 (4246 in all).

Still not modelled: thermal behaviour, link topology and contention, caches beyond the L2, miss merging, DRAM row buffers and banks, blocks that start at different times within a wave, and the queueing of memory traffic: `--gpu-bw` is a lower bound on the kernel's time (the total bytes at the GPU's rate), not a schedule of the bytes, so an imbalanced GPU can take longer than the bound. The L2 counts bytes per lane for loads that reach DRAM, so a coalesced cold load that one lane fills counts one sector, not four: the bandwidth bound is low for such loads when a cache is on.

Not measured against hardware yet: this machine has no GPU (`nvidia-smi` is missing), so the latencies are the defaults above, not calibrated values. Ranking real kernels is the check that matters, and it needs the RTX 2060 run of the same kernels.
defaults above, not calibrated values. Ranking real kernels is the check that matters, and it needs the RTX 2060 run
of the same kernels.
