# llama.cpp: ggml through nfcxx (CPU and CUDA backends)

`tests/llamacpp/run.sh` compiles llama.cpp's host-side ggml (ggml/src/*.c, *.cpp, and ggml-cpu/ with its tiled
sources) through the nfcxx driver on the gcc backend, and links `tests/llamacpp/ggml_cpu_check.c` (a small
`ggml_mul_mat` + `ggml_add` graph on the CPU backend, checked against a hand-computed result) against them. The clone
is `build/targets/llama.cpp` (`git clone --depth 1 https://github.com/ggml-org/llama.cpp.git`); the test skips without it.

## Result

- All 11 core files (`ggml.c`, `ggml-alloc.c`, `ggml-quants.c`, `ggml.cpp`, `ggml-backend*.cpp`, `gguf.cpp`,
  `ggml-opt.cpp`, `ggml-threading.cpp`) compile with the driver's C and C++ paths.
- The CPU backend (`ggml-cpu/*.c`, `*.cpp`, `tiled/*.cpp`) compiles with `-DGGML_CPU_GENERIC` and without the SSE
  predefines (see below): 23 objects in all.
- The check program links and runs (`ggml cpu check: ok`). The CUDA backend is in "CUDA backend" below.

## CUDA backend

`tests/llamacpp/cuda/build.sh` builds ggml with the CUDA backend (every `ggml-cuda/*.cu`, the template instances
included, with the default FlashAttention types of llama.cpp's CMake: f16-f16 only) and links llama.cpp's
`tests/test-backend-ops.cpp` against it, `-lcuda -lcublas -lcudart`: 214 objects, about 25 minutes at JOBS=2 under the
8 GB cap (objects are kept in `build/llcu`, so a second run only links). `tests/llamacpp/cuda/run.sh` runs each op of
`test-backend-ops test -b CUDA0` in its own process (a device fault aborts it) and checks it against its record. On the
RTX 2060 (sm_75, CUDA 13.1): 110 ops pass every case, none fails, 19 have no cases.

What it took (docs/notes/gpu.md, "Launch path", has the details):

- f16 conversions: the device `half` was an `unsigned short`, so `(float)h` was the integer value of the bits. Every
  f16 case of every op failed, and the quantized types too (their scales are f16). It is a struct now, as in cuda_fp16.h.
- Device-wide CUB (`sum`, `mean`, `argsort`, `top_k`, `cumsum`): `lib/cuda/cub/device.cu`, linked with `-lcudart`.
- `CUDART_VERSION` in the device pass: without it the host took CUB paths whose device code was the other branch
  (`cumsum_cub_kernel` trapped with `NO_DEVICE_CODE`). With it, the device pass also needs what CUDA 11.8+ code uses on
  sm_75: `movmatrix` asm (mma.cuh), `__nv_fp8_e4m3`, `__nv_cvt_e8m0_to_bf16raw` and `__nv_fp4x4_e2m1` (MXFP4).
- A kernel launched through a dispatch stub and also passed to `cudaFuncSetAttribute` (softmax, mmid) had only one of
  its two host addresses in the kernel table.
- The emitter lowers `__cxa_vec_ctor` and `memset` (arrays of mma tiles, whose half2 members are now constructed).
- A launch of a kernel with no device code was silent: the op left garbage and passed its CUDA_CHECK. It is reported
  through `cudaGetLastError` now, with the kernel's address in the program.
- binbcast.cu (ADD, SUB, MUL, DIV, REPEAT): `k_bin_bcast` is reached through `bin_bcast_cuda<op>::operator()` and
  `launch_bin_bcast_pack<op, ...>(..., std::make_index_sequence<n_fuse>{})`, whose calls give the rewriter no instance.
  The driver now builds such a unit twice: the host compile instantiates the kernels, and the second device rewrite
  takes their instances from the object's symbols (`nm -C`: 228 of them). binbcast.cu takes about 19 minutes instead
  of 6. The kernel's function parameter pack (`const src1_ptrs... src1s`) gives one entry parameter per element.
- The zero bytes of an aggregate initializer were stored as if the object were 8-byte aligned: mmvq's
  `float tmp[2][2] = {{0.0f}}` got an 8-byte store at 4 mod 8 (misaligned address, q4_0 MUL_MAT).
- The lanes of `nv_bfloat162` are bf16 values (they converted as integers), and `half2`/`nv_bfloat162` are 4-byte
  aligned (bf16 MUL_MAT, LIGHTNING_INDEXER).
- `cudaOccupancyMaxActiveBlocksPerMultiprocessor` and `cudaFuncGetAttributes` on a kernel's host address look the
  kernel up first, as `cudaFuncSetAttribute` does (FLASH_ATTN_EXT's launch_fattn: invalid resource handle).

- MUL_MAT and MUL_MAT_ID: the mmq kernels' "unspecified launch failure" was quantize_mmq_q8_1's float-to-integer
  trap, their illegal memory access the `ldmatrix` address (which also fixed CONV_2D and CONV_3D), mxfp4's
  misaligned address its kvalues table (an int8_t array read as uint32_t), the q1_0, q2_0 and FP4 values
  `__byte_perm`'s selector, and f16 with 8 columns mmvf's `half2 sumh2[8] = {{0.0f, 0.0f}}`, whose other elements
  were not zeroed (docs/notes/gpu.md).

- FLASH_ATTN_EXT: its "unspecified launch failure" was the emitter's divide-by-zero trap in flash_attn_ext_vec, which
  computes `sequence % ne33` with ne33 == 0 when there is no mask (docs/notes/gpu.md, "Integer division"). All 4004
  cases pass; the op takes about 20 minutes, so run.sh gives each op 40.

The KNOWN list of `run.sh` is empty.

End to end: `tests/llamacpp/cuda/e2e.sh MODEL.gguf [PROMPT]` links llama.cpp's examples/simple against these objects
(libllama and simple.cpp by the host g++, which is not what is tested here; the link is nfcxx's) and runs it with every
layer on the GPU (NGL, default 99). With Qwen2.5-0.5B-Instruct Q4_0 and "The capital of France is", greedy:

| build | output | eval |
| --- | --- | --- |
| llama.cpp's CMake, gcc, CPU | Paris, and it is the capital of Europe. It is also the capital of the world. ... | 75 tok/s |
| nfcxx, CPU (`-ngl 0`) | Paris, and it is the capital of Europe. It is the largest city in Europe, ... | 40 tok/s |
| nfcxx, CUDA (`-ngl 99`) | Paris, and it is the largest city in Europe. It is located in the center of ... | 4.4 tok/s |

The text is right and the runs part where the next token is a close call (different arithmetic on each path). Open:
the CUDA path is slow (227 ms a token for a 0.5B model; an nvcc build is far faster), and the CPU run crashes at exit
(EDG's exception-handling state, `__curr_eh_stack_entry`, is a plain global, and ggml's CPU worker threads run
EDG-compiled code with destructors; libstdc++'s exit-time flush then calls EDG's `std::uncaught_exceptions` on a dead
entry).

## Vulkan backend

`tests/llamacpp/vulkan/build.sh` builds ggml with the Vulkan backend (`ggml-vulkan*.cpp` and the core and CPU backend through
the nfcxx driver, gcc backend). The shaders are GLSL, which glslc compiles to SPIR-V as in llama.cpp's own build. The shader
generator `vulkan-shaders-gen` is built by nfcxx too, and the 155 generated sources (`mul_mm.comp.cpp` alone is 77 MB of SPIR-V
byte arrays) compile as C++. The glslc extension probes are the ones of ggml-vulkan/CMakeLists.txt, judged by the message
("extension not supported"), not the exit status. 182 objects, no driver change was needed.

`tests/llamacpp/vulkan/run.sh` runs each op of `test-backend-ops` on Vulkan0 in its own process and checks it against the CPU.
On the Radeon 8060S (RADV, gfx1151), 109 ops with cases pass every case: 12578 of 12578. 19 ops have no Vulkan cases (`0/0`).
FLASH_ATTN_EXT (the largest) passes every case: 5332 of 5332. With that, every op with Vulkan cases passes all of them: 110 ops, 17910 cases.

## Flags

llama.cpp's CMake gives `_GNU_SOURCE` on Linux (`ggml-cpu.c` needs it for `CPU_ZERO`). The test passes it, plus
`-DGGML_CPU_GENERIC` for `ggml-cpu/` (the portable code in `arch-fallback.h`). For the C++ files it also removes
`__SSE__`, `__SSE2__`, `__SSE3__` and `__SSSE3__`: gcc defines them on every x86-64 host, and `ggml-cpu-impl.h` then
includes `immintrin.h`, which needs AVX10.2 builtins EDG does not know (below). The x86 SIMD paths are not exercised.

## Driver changes this needed

- `--emit-c` takes the first source from `srcs`, not `files[0]` (which can be an `-I` option).
- `-m*` (ISA and target options) are no longer passed to EDG as files (eccp rejects `-mavx2`). They go to the C
  compile (`--c_to_obj_option`), and the macros gcc predefines for them (`gcc -mavx2 -dM`, the difference from plain
  gcc) go to the front end as `-D` options.
- `-c` with only C sources stops at the object (it used to link). `-o` names the object; otherwise `<source>.o`.
- The gcc backend's C compiler is `scripts/gcc-cc`, which removes `#pragma GCC unroll` lines from EDG's generated C.
  libstdc++ 15's `__find_if` has the pragma, and EDG passes it through in front of a declaration, which gcc rejects
  ("for, while or do statement expected before 'auto'").

## Blockers (next list)

1. **EDG does not know GCC 15's AVX10.2 builtins.** Any C++ file that includes `<immintrin.h>` fails:
   `error: identifier "__builtin_ia32_vcvt2ps2phx256_mask" is undefined` (also `__builtin_ia32_vcvt2ph2bf8512_mask`).
   GCC 15's `immintrin.h` includes `avx10_2*intrin.h` unconditionally, and the `-512` variants share `immintrin.h`'s own
   include guard, so the driver cannot skip them. The fix is in EDG's builtin table, not the driver. Until then the
   x86 SIMD code of ggml-cpu (and any program using `immintrin.h`) does not compile.
2. **`C++ prelinker: warning: an error occurred during name decoding`** for `std::__cxx11::basic_string` symbols (about
   20 in the link). Harmless here, but it is a sign of a name-decoding gap.
3. **`--emit-c` takes no `-I`** (known, `docs/notes/realworld.md`): it cannot preprocess ggml's headers.

## Environment

The qbe backend fails the same way on `origin/main` in this checkout (`tests/cases/eh_exception_ptr.cpp`,
`eh_libstdcxx_throw.cpp`, `eval_order_calls.cpp`, `qbe_gnu_forms.cpp`, and five `tests/c` float128/float16/long double
cases: cproc rejects the qbe-prep output). These are not caused by the driver changes above; the gcc backend passes.

## Per-op performance against llama.cpp's nvcc build (RTX 5050, sm_120, 2026-11-07)

Both binaries are `test-backend-ops` from the same llama.cpp tree (`~/dev/llama.cpp`, d59d455fd): nvcc (the CMake
build, CUDA 13.4, sm_120) and nfcxx (`tests/llamacpp/cuda/build.sh` with `LLAMA=~/dev/llama.cpp NFCXX_SM=120`). The per-case
times are the `us/run` of `test-backend-ops perf -o OP -p <case>`, one process per case.

| op | cases | nfcxx ok | nfcxx / nvcc, geometric mean | median | worst |
| --- | --- | --- | --- | --- | --- |
| SOFT_MAX | 29 | 29 | 3.76x | 2.51x | 31.4x |
| MUL_MAT | 184 | 169 | 12.6x | 12.0x | 72.2x |

MUL_MAT by type (geometric mean): f32 1.6x, bf16 1.7x, f16 7.5x, q4_1 30x, q5_1 27x, q6_K 19x, iq4_xs 18x. The best cases are
the f32 and bf16 ones, the worst the quantized mat-vec.

Not run on nfcxx (process abort): the k-quant cases (q2_K to q6_K), and some f32, bf16, mxfp4 and nvfp4 cases. The k-quant
aborts are the `unspecified launch failure` of the MMVQ table mismatch: the device pass takes `__CUDA_ARCH__` as 750
(`tools/cuda-rewrite/cuda_rewrite.cpp`, DEVICE_PASS_MACROS), so ggml's device side selects the Turing MMVQ table while the
host selects the generic one. Setting it from `NFCXX_SM` fixes the k-quant case, but then ggml's sm_120 code paths compile
(inline PTX `asm`, `cvta.shared`, FP4) and 25 objects fail. Those paths are the open work.

These numbers are not an emitter comparison alone: nfcxx builds with `__CUDA_ARCH__` = 750 and nvcc with sm_120, so the
code paths differ (see above). FLASH_ATTN_EXT aborts on nfcxx after 4 cases (the same class of launch failure). RMS_NORM
has no cases on either binary.

### Update: sm_120a build (2026-11-07)

The nfcxx build now targets `NFCXX_SM=120a` and compiles all 208 objects (the flash-attention MMA instances use
cp.async and cvta.shared; the FP4 MMQ instances need the block-scale MMA of sm_120a). The k-quant MUL_MAT results were
wrong before a struct-field fix in the emitter (commit a78c8e11), and they are correct now.

Correctness against the CPU backend (`test-backend-ops test -b CUDA0`): SOFT_MAX 212/212, MUL_MAT 1187/1187.

Per-case time, nfcxx / nvcc (geometric mean): SOFT_MAX 3.8x (29 cases), MUL_MAT 11.6x (184 cases, all run). Worst MUL_MAT
case 72x. Quantized mat-vec remains the largest gap: q4_1 29x, q5_1 26x, q3_K 20x, q2_K 20x, iq4_xs 18x.

Not run: the other test suites (tests/cuda, tests/pathb-ir), and the non-MUL_MAT ops. The struct-field change makes SRA
more conservative, so generated PTX changes for other kernels.

## Decode against nvcc (RTX 5050, sm_120a, 2026-12-05)

llama.cpp d59d455fd, Qwen2.5-0.5B-Instruct Q4_0, `llama-simple -n 128 -ngl 99` (a one-token prompt, CUDA graphs on). nvcc
is llama.cpp's CMake build (CUDA 13.5, `-use_fast_math`); nfcxx is `tests/llamacpp/cuda/build.sh` with `NFCXX_SM=120a` and
the defines of that CMake build (`EXTRA_DEFS="-DNDEBUG -DGGML_CUDA_USE_GRAPHS -DGGML_CUDA_PEER_MAX_BATCH_SIZE=128
-DGGML_SCHED_MAX_COPIES=4"`; the script now passes `NFCXX_CUDA_FAST_MATH=1` by default, as CMake passes `-use_fast_math`).

| build | eval |
| --- | --- |
| nvcc | 474 tok/s (2.11 ms a token) |
| nfcxx before (9dc7b367d) | 85 tok/s (11.73 ms) |
| nfcxx now | 362 tok/s (2.76 ms) |

Kernel time per run (nsys, `--cuda-graph-trace=node`), nfcxx / nvcc: mul_mat_vec_q q4_0 with the fused gate 1.6x, the
q8_0 output projection 1.15x, flash_attn_ext_vec 2.8x; rms_norm, rope, set_rows, quantize_q8_1 and the combine kernel are
at parity or faster. What made the difference (`docs/notes/gpu.md` lists the options):

- Kernel prologues copied the byval parameters (mul_mat_vec_q's fusion struct and `uint3`s) through the frame about a
  hundred times per thread: the template kernel's launch wrapper called the instance, which the IR inliner refused for its
  size. `pathb-ir-opt.rb --device-module` (the driver passes it) inlines a function called once whatever its size or
  linkage, without counting it against the growth budget, and drops the dead copy. This alone took decode from 143 to 316
  tok/s.
- Half conversions were software (`cvt` now), references to locals and partial struct copies kept locals in memory,
  per-thread arrays (`tmp[j][i]` accumulators, flash attention's `Q_reg`, `VKQ`) stayed in the frame, `#pragma unroll`
  loops that count down or shift or contain a `switch` were not unrolled, 64-bit divisions by a power of two were calls.

Correctness: `test-backend-ops test -b CUDA0` over every op passes 11959 of 12011 cases (FLASH_ATTN_EXT 2798/2798,
head sizes 40 to 576 but 256). The 52 failures are all nvfp4 MUL_MAT (15) and MUL_MAT_ID (37) through the mmq kernels,
the same cases that fail at 9dc7b367d. `fattn-tile-instance-dkq256-dv256.cu` is still over the 2M-line PTX budget, as it
was before; its head size is left out of the run. `llama-simple` on "The capital of France is" writes the same first
sentence as nvcc's build ("Paris, and it is the largest city in Europe. It is located in the center of the
French-speaking world"); later tokens differ in wording, as float contraction and fast math round differently.
`NFCXX_CUDA_CHECKS=0` (no device null and bounds checks) gained 3% at the stage it was measured; the checks stay on by default.

Open: mul_mat_vec_q's inner loop still has more address arithmetic than nvcc's (signed overflow wraps in nfcxx, so `i + 1`
does not fold into an offset; closed since, see "The dot-product loop" below), generic loads where nvcc has `ld.global.nc`
and `ld.shared`, and flash_attn_ext_vec's
half2 K reads are 2-byte loads (the IR's scalar replacement splits the 16-byte copy into half fields).

### Remeasured (2026-12-08)

Same model and `llama-simple -n 128 -ngl 99`, three runs each (steady to 1 tok/s); llama.cpp d59d455fd, nvcc 13.5 built in a
fresh CMake tree (Release, arch 120); nfcxx from main at bc32525fb.

| build | eval |
| --- | --- |
| nvcc | 500 tok/s (498 with PDL, 484 with `GGML_CUDA_PDL=0`) |
| nfcxx main | 379 tok/s |
| + loop unswitching (`pathb-ir-opt.rb --unswitch`) | 383 tok/s |
| `NFCXX_CUDA_CHECKS=0` (mmvq.cu only) | 401 tok/s |
| `NFCXX_CUDA_CHECKS=0` + unswitching (mmvq.cu only) | 419 tok/s |
| + merged check traps (checks on; mmvq.cu and fattn-vec f16 rebuilt) | 424 tok/s |

Reading nsys right: with PDL (on by default for sm_90 and up) nvcc's kernels start early and wait in `griddepcontrol.wait`, so
their durations include the wait and sum to more than the GPU's busy span; compare kernel times with `GGML_CUDA_PDL=0` on the
nvcc side. nfcxx's kernels do not overlap (PDL on or off gives the same speed). Per token, nvcc's kernels take 1736 us of GPU
time and nfcxx's 2314 us; the gap is kernel time, not host time (both about 320 us between graph launches).

Kernel time per call, nfcxx main / nvcc (PDL off): mul_mat_vec_q q4_0 with the fused gate 9.57 / 6.03 us (72% of the gap;
by launch: the FFN gate and up, 1216 blocks, 31.5 / 21.1 us, streaming 4.9 MB at 155 against 233 GB/s), flash_attn_ext_vec
6.26 / 2.53 us, q4_0 without the gate 10.46 / 9.47 us, the q8_0 output projection at parity; quantize_q8_1 and
flash_attn_combine_results are faster than nvcc's.

Why the fused mmvq is slower: with K = 896 (28 q4_0 blocks per row) each thread runs the dot-product loop about once, so the
time is the loads' latency. nvcc unswitches the loop on `use_gate` and issues the gate loop's 25 loads before its 16 dp4a;
nfcxx's loop had `if (use_gate)` between the rows' dot products and the device checks' branches before the loads, so ptxas
issued the loads in batches. Unswitching removes the first split; the checks still split the loop (7.69 us with both off,
8.52 with the checks alone off). Next: checks that do not split the block (one combined test per straight-line run of
accesses, before them), and `__launch_bounds__`, which nfcxx drops (nvcc gives this kernel 96 registers, ptxas 48 without
`.maxntid`). A pointer read from a kernel's byval struct (the fusion args' gate and biases) is now global in the emitter's
address-space facts, so the gate loads are `LDG` as nvcc's; that alone did not change the time.

Merged check traps (`pathb-ptx-emit --check-merge`, on by default): the checks of a run of loads share one trap before
the run's next store or branch, so the loads are no longer split. With the checks on, decode is 382 -> 424 tok/s (faster
than the checks-off build above), the fused mmvq 9.43 -> 7.59 us and flash_attn_ext_vec 6.26 -> 5.21 us. Shuffle lanes
that are constants are now immediates as nvcc's, but flash_attn_ext_vec keeps its 45 `WARPSYNC` and 41 `ENDCOLLECTIVE`:
they are in ptxas's divergent-warp copy behind `BRA.DIV`, not the converged path.

`__launch_bounds__` (2026-12-09, every ggml-cuda unit rebuilt, main 4946537a1 against it): with `.maxntid 128
.minnctapersm 1` on the entry ptxas gives the fused mmvq 96 registers instead of 43 (nvcc's PTX: 96 and 64), so five blocks
an SM instead of ten; that alone made decode slower (412 against 424 tok/s), because the kernel's tail (one warp summing the
four rows across the warp, after the others return) ran the rows one after the other, about 1850 cycles against nvcc's 540,
with the block's registers held. Unswitching the rows' loop (its `switch (glu_op)` breaks are gotos, which `--unswitch`
now renames in the copy) makes the tail as nvcc's. Decode 422.6 -> 442.6 tok/s (nvcc 502); per call, main / now / nvcc
with PDL off: fused mmvq by launch 2.22 / 1.27 / 1.14 us (32 blocks), 4.55 / 3.55 / 3.28 (224), 23.99 / 23.07 / 21.13
(1216); flash_attn_ext_vec 5.21 / 4.76 / 2.53. The q4_0 mmvq without the gate (K = 4864) goes 9.77 -> 10.38 us (40 -> 48
registers, 12 -> 10 blocks; nvcc 9.47 with 47): its loop takes about 5100 cycles a block against nvcc's 4500, and the extra
latency needs the occupancy.

Correctness with unswitching: `test-backend-ops test -b CUDA0 -o MUL_MAT` 1187/1187 and `-o MUL_MAT_ID` 869/869 (the nvfp4
failures above no longer occur at this llama.cpp and main), `tests/cuda/run.sh` passes, the generated text is unchanged.

### The dot-product loop (2026-12-09)

The q4_0 mmvq without the gate (`mul_mat_vec_q<Q4_0, 1, true>`, K = 4864, 896 blocks of 4 warps, two or three trips of
the `kbx` loop per thread) against nvcc's code for the same instance, SASS from `cuobjdump -sass`:

- nvcc unrolls the loop by two at run time: the odd trip first, then 69 instructions for two trips, whose 20 loads issue
  together (one round of DRAM latency for two trips). Per trip one `IMAD.WIDE` for x's block and one 64-bit add of a
  loop-invariant offset; the fields (`qs` at +2 and +4), `get_int_b2`'s second pair and the second trip's block are load
  immediates (`[R14.64+0x482]`); y's pointer is an induction variable (+0x1200 a round).
- nfcxx ran one trip a round (43 instructions, 10 loads), with 8 address instructions a trip: a 64-bit add of the field
  offset before each `IMAD.WIDE` of an index, a second `IMAD.WIDE` for `2*(iqs + 1)` (a constant times a value plus a
  constant did not fold), and `ISETP.EQ.U64` null checks of the element addresses, merged but keeping them live.

Measured with a driver-API harness (best of 8 graphs of 1000 launches, weights rotated through 256 MB): nvcc 9.62 us,
nvcc with `#pragma unroll 1` on the loop 10.21, nfcxx 10.28. The unrolling is most of it, but unrolled as it was, the
nfcxx loop needed 56 registers (9 blocks an SM; the RTX 5050 has 20 SMs, so the 896 blocks run in waves) and took 10.34.

- `pathb-ptx-emit`: a pointer plus a constant (a field's `offset`) is an `add_regs` fact, and an element address through
  it adds the constant last, where it is the load's offset; `wmul`/`cshl` of a value plus a constant folds the same way;
  a null check of a pointer computed (offsets, element addresses, casts, through slots) from a kernel pointer parameter
  or a pointer field of a byval parameter tests that root, which is loop-invariant (hoisted by ptxas) and does not keep
  the element addresses live: 48 registers with the unrolled loop.
- `pathb-ir-opt.rb --runtime-unroll` (driver default; `NFCXX_CUDA_RUNTIME_UNROLL=0` turns it off): an innermost loop of at
  most 2000 IR nodes with a counter stepped by a constant, its test made of the counter and slots it does not store, and
  no call but pure intrinsics, runs two trips a round. A signed counter counting up by a power of two runs the odd trip
  first, as nvcc's code does (10.06 us with the odd trip last; nvcc's own code written that way: 9.81); other loops test
  the next trip before each body. The fused gate loop (about 2700 nodes) stays rolled, as nvcc's does, and so does the
  loop of a `#pragma unroll`, which the emitter unrolls whole: runtime-unrolled, the 5-column mmvq's `tmp[j][i]` went to
  the frame (15.3 -> 25.1 us a call) and the mma flash-attention kernel took 16.6 us instead of 11.0.

Per call, the harness: 10.28 -> 9.64 us (nvcc 9.62); in decode (nsys, nvcc with PDL off): 10.38 -> 9.50 (nvcc 9.47). The
fused small-K kernel's loops (one trip, not unrolled) lose their checks and field adds: 1216 blocks 23.09 -> 22.34 (nvcc
21.08), 224 blocks 3.55 -> 3.53 (3.27), 32 blocks 1.27 -> 1.30 (1.14); what is left of its gap is outside the loop.

Decode (every ggml-cuda unit rebuilt, the three builds interleaved, six runs each, machine idle): cuda/lb-mmvq 443.2,
this 453.9, nvcc 502.0 tok/s. GPU kernel time per 128-token run 246.7 -> 240.5 ms (rms_norm and
flash_attn_combine_results, whose loops are runtime-unrolled too, 2.18 -> 1.95 and 1.06 -> 0.90 us). test-backend-ops
MUL_MAT 1187/1187, MUL_MAT_ID 869/869, FLASH_ATTN_EXT 2924/2924; the generated text is unchanged.

### The fused small-K kernel (2026-12-10)

`mul_mat_vec_q<Q4_0, 1, true, true>` (the FFN gate and up with the GLU fused, and the projections with a bias; K = 896,
4 rows a block, 128 threads, each thread's `kbx` loop runs once) against nvcc's code for the same instance, with the
driver-API harness (best of 8 graphs of 1000 launches, weights rotated through 256 MB; RTX 5050):

| us per call | 32 blocks (k, v) | 224 blocks (q) | 1216 blocks (gate, up) | registers |
| --- | --- | --- | --- | --- |
| main | 1.39 | 3.58 | 22.45 | 96 (5 blocks/SM) |
| checks off (main) | 1.33 | 3.05 | 19.01 | 80 (6) |
| this | 1.36 | 3.13 | 19.25 | 80 (6) |
| nvcc | 1.29 | 3.45 | 21.20 | 96 (5) |

With nvcc's register count the kernel runs five blocks per SM at a time, and with K = 896 a block is the latency of its
one round of loads; at the same occupancy nfcxx's blocks took longer (clock stamps, 224 blocks: about 3000 cycles from
the start to the barrier against 2450), but the gap that counted was the registers:

- A trap inside the loop cost ptxas 16 registers (96 -> 80 with the loop's trap edited out of the PTX, wherever in the
  body it stood). The loop's checks are now one test before the loop (`pathb-ptx-emit --check-hoist`, docs/notes/gpu.md
  "Hoisted null checks"): x's, y's and the gate's roots are kernel parameters (the gate's after `vgate = nullptr` became
  a dead store to the analysis). 96 -> 88 registers.
- At 88 the kernel still ran five blocks an SM; ptxas fits the same code in 80 without spilling when asked
  (`scripts/ptxas-occupancy.rb`, "Occupancy steps"): six blocks, 22.45 -> 19.3 us for the 1216-block launch, faster than
  nvcc's (whose code needs its 96). The cap applies only to a kernel with at most half the SM's warps resident: the q4_0
  kernel without the gate (10 blocks of 4 warps, 48 registers) capped to 40 for 12 blocks took 9.93 instead of 9.69 us
  in decode.
- GELU's `tanhf` was a double-precision `expm1` under fast math (220 `DFMA`s and seven f64 division calls a row in the
  tail, cold for SWIGLU but 1100 of the kernel's 2575 instructions): now `tanh.approx.f32` as nvcc's. The registers did
  not change.
- The tail's and the shared stores' bounds checks repeated one test of a thread index (19 traps): a repeat of a passed
  check goes (check_prove.cpp). 1216 blocks 19.34 -> 19.30 us.

Decode (`llama-simple -n 128`, every ggml-cuda unit rebuilt; nvcc, main (f54552a1c's codegen) and this interleaved, three
rounds of three runs, the machine shared with other builds: the last round at load 15-20):

| build | eval (last round) | GPU kernel time per run |
| --- | --- | --- |
| nvcc | 485-501 tok/s (487 with `GGML_CUDA_PDL=0`) | 222.6 ms (PDL off) |
| main | 458-463 tok/s | 235.7 ms |
| this | 483-485 tok/s | 223.7 ms |

Per call in decode (nsys; nvcc with PDL off): fused q4_0 by launch 32 / 224 / 1216 blocks main 1.39 / 3.66 / 22.63 us,
this 1.36 / 3.25 / 19.58, nvcc 1.14 / 3.27 / 21.14; the q4_0 kernel without the gate 9.70 / 9.68 / 9.48 (main / this /
nvcc); the q8_0 output projection 480.7 / 480.4 us both. The kernels now sum to nvcc's within 0.5%; what is left of the
tok/s gap is nvcc's programmatic dependent launch (its kernels start early and overlap the previous one's tail; with
it off nvcc's decode is 487 tok/s). The generated text is unchanged; test-backend-ops MUL_MAT 1187/1187, MUL_MAT_ID
869/869, FLASH_ATTN_EXT 2924/2924.

What is left in the kernel: the 32-block launch (one wave, latency alone) is 5-20% slower than nvcc's (harness / decode);
clock stamps put about 80 cycles of it before the loop (the prologue's branches for `ids`, the bias prefetch's address
chain, the signed `tid / 2` of a thread index nvcc divides unsigned) and about 40 in the barrier, where warp 1 waits on
its shared stores (an `if (use_gate)` per store, each recomputing the shared address, where nvcc unswitches the stores).
The tail's first `threadIdx.x < 32` check is a thread's own trap, so ptxas keeps a `BRA.DIV` before each row's
shuffles. The q4_0 kernel without the gate is 2% slower in decode (9.68 against 9.48 us) and at parity in the harness.


### flash_attn_ext_vec: prologue, frame and epilogue (2026-12-10)

In decode (n_ctx 256, grid 1 x 4 x 14) each block runs the main loop once or not at all, so the kernel is its
prologue, one iteration and its epilogue, a latency chain. A driver-API harness (`cuLaunchKernel` of the cubin with the
decode shapes, CUDA graphs of back-to-back launches, nsys kernel durations; a 32 MB memset between launches for an L2 as
cold as decode's) and `%clock64` stamps at the loop head, the loop exit, the dst store and the end (thread 0 of each
block) located the gap:

- The Q loads waited for the whole prologue: two branches came before them, the ALiBi slope's `powf` (special-cased,
  branchy) and the `__builtin_assume` warp trap, and ptxas does not move a load above a branch. nvcc's `__powf` is
  branch-free and ptxas hoists its Q loads among the first 65 instructions. Now: fast-math `powf` as nvcc's, and the
  assume trap sinks to the end of its straight run (docs/notes/gpu.md). Q loads at instruction 58 (nvcc 65).
- 48 bytes of dead stack (`STACK:48`, nvcc 0): the frame of the inlined helpers' slots, all in registers. Dropped
  (`--dead-frame`), about 25 ns a call.
- The epilogue's remaining device checks (`threadIdx.x < 32` for `KQ_max_shared[j][threadIdx.x]`, which the source does
  not bound: the block could be wider than 32; the sinks block's `j < ncols`, guarded by a branch the range analysis
  does not use; the KQ index chain) cost 110-150 cycles a block in the stamps (removing their traps by hand: 2.46 ->
  2.42 us in the harness). Their vote form did not help. With every check off the kernel matches nvcc's in the harness.
- The mask rows' shared base (`--hoist-parts`, now opt-in) made the main loop 443 SASS instructions (nvcc 444) but the
  kernel slower in both the harness and decode (the prologue's division order changed); `ld.global.nc` for Q (nvcc's
  `.CONSTANT`) made no difference.

Per call (nsys), main (#2390) / this / nvcc: harness with a warm L2 2.26 / 2.16 / 2.18 us, with the 32 MB flush 5.12 /
4.95 / 4.81 us; decode 2.75 / 2.66 / 2.53 us (PDL off for all). To EXIT: 904 / 890 / 827 SASS instructions (main loop
450 / 450 / 444; WARPSYNC on the executed path 2 / 2 / 0, all others in ptxas's BRA.DIV copies). Decode (every
ggml-cuda unit rebuilt, three rounds interleaved, idle GPU): 464.3 / 467.3 / 486.6 tok/s; flash_attn_ext_vec 2.75 /
2.66 / 2.53 us; total kernel time 235.3 / 233.8 / 222.4 ms. test-backend-ops FLASH_ATTN_EXT 2924/2924, MUL_MAT 1187/1187,
MUL_MAT_ID 869/869. The generated text changes after its 20th word and is now the same as nvcc's build: rope's
`powf(theta_scale, ...)` is `__powf` as nvcc's (with only the flash-attention unit rebuilt it was unchanged).

### Branch facts and warp traps for the remaining checks (2026-12-10)

The device checks that were still in flash_attn_ext_vec's epilogue and in the fused-gate mul_mat_vec_q's tail
(docs/notes/gpu.md, "Branch facts" and "Warp traps for checks"):

- flash_attn_ext_vec: the check prover now uses branch conditions. That removes the three `KQ[... + tid]` checks under
  `if (tid < D)`, the sinks' `KQ_max[j]` after `if (j >= ncols) break;`, and dst_meta's `KQ_max[tid]` under
  `gridDim.y != 1 && tid < ncols`, leaving 3 of 6 traps.
  - `KQ_max_shared[j][threadIdx.x]` after the barrier stays, since no bound on blockDim.x is in the source. It is now
    the warp's trap (a vote), and ptxas drops the shuffles' `BRA.DIV`/`WARPSYNC` copies: 1096 -> 992 SASS instructions.
  - Two traps are left:
    - the store's `threadIdx.x < 32` inside `if (threadIdx.y == 0)`, which is divergent to ptxas, so it keeps the
      thread's trap;
    - the `__builtin_assume(tid < nthreads)` vote, about 20 ns a call (its fact proves the main loop's KQ checks).
- mul_mat_vec_q (fused gate): the tail's `threadIdx.x < 32` after `__syncthreads(); if (threadIdx.y > 0) return;` and
  `if (use_gate)` is now the warp's trap. `BRA.DIV` goes from 5 to 0, SASS from 1456 to 992, and ptxas takes 80
  registers instead of 88.
  - `scripts/ptxas-occupancy.rb` then capped it to 72 (7 blocks), which made the 1216-block launch slower (18.8 -> 20.5
    us). A kernel at half the SM's warps (6 x 4 of 48) is no longer capped.
  - The signed `tid / 2` and `tid % 2` lose their sign fixup (`--range-fold`).

Harness, us per call (RTX 5050; mmvq: best of 8 graphs, weights rotated; fa: nsys over graphs). "base" is cdfa4ef08
(#2405's branch) with the same IR.

| kernel | base | this | checks off | nvcc |
| --- | --- | --- | --- | --- |
| flash_attn_ext_vec, warm L2 | 2.167 | 2.122 | 2.149 | 2.18 |
| flash_attn_ext_vec, 32 MB flush | 4.96 | 4.91 | 4.95 | 4.83 |
| mmvq fused, 32 blocks | 1.387 | 1.360 | | 1.292 |
| mmvq fused, 224 blocks | 3.170 | 3.108 | | 3.470 |
| mmvq fused, 1216 blocks | 19.36 | 18.77 | | 21.26 |
| mmvq q4_0 without the gate | 9.650 | 9.641 | | 9.649 |

With the warp traps the kernel is faster than with every check off (2.122 against 2.149 us), because the vote form
also changes ptxas's schedule. Checks off is therefore no longer the floor.

Decode (`llama-simple -n 128`, PDL off for all, three interleaved rounds). The base build is this tree's objects with
mmvq.cu, fattn.cu and the f16-f16 vector instance rebuilt by cdfa4ef08. The load average was 20 at the start; round 2
was disturbed for every build, so the table gives rounds 1 and 3.

| build | tok/s | kernel time per run | fa_vec | mmvq 32 / 224 / 1216 |
| --- | --- | --- | --- | --- |
| base | 460-488 | 221.8 ms | 2.66 us | 1.35 / 3.25 / 19.54 us |
| this | 493-495 | 219.4 ms | 2.64 us | 1.34 / 3.20 / 18.93 us |
| nvcc | 487-488 | 222.4 ms | 2.53 us | 1.14 / 3.27 / 21.15 us |

The generated text is the same for all three builds. test-backend-ops (full rebuild): FLASH_ATTN_EXT 2924/2924,
MUL_MAT 1187/1187, MUL_MAT_ID 869/869.

Still to do:
- flash_attn_ext_vec is still 4% behind nvcc in decode (2.64 against 2.53 us), though it matches or beats nvcc in the
  warm harness. Two causes are known:
  - the assume's warp trap before the loop-entry branch, about 20 ns;
  - the thread trap inside `if (threadIdx.y == 0)`, about 6 ns.
- The 32-block mmvq launch is still 1.34 against 1.14 us in decode (1.36 against 1.29 in the harness). Its loop has 46
  IMADs to nvcc's 17, which is the row address chain of uint32 indices (loop strength reduction and nonnegativity).
  The per-store `if (use_gate)` before the barrier is also still there.
