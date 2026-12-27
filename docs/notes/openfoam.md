# OpenFOAM: CPU build and accelerator offload (handoff to a GPU machine)

State on 2026-12-27, x86-64 Linux, OpenFOAM v2612 (`48d196c29aabdc989c23834c09a55e83f632d7f5`), written with **no GPU**; see
"Results on a GPU machine" below. No test
script or CI job covers OpenFOAM; what is below was run by hand.

## Where it stands

| What | Result |
| --- | --- |
| `libOpenFOAM` (640 objects), Path B, no gcc fallback | builds and links (`tools/openfoam/build.sh`) |
| `foamDictionary` on the `icoFoam` cavity case, `Test-dictionary` | run, exit 0 |
| `Test-Tensor` | exit 0, "Passed all 8030254 tests" |
| 78 files sampled from `OpenFOAM`, `finiteVolume`, `meshTools`, `fileFormats`, `surfMesh`, `OSspecific` | all compile |
| 27 files with `FOAM_OFFLOAD` code, compiled with `-DFOAM_OFFLOAD`, host | 16 compile. 11 do not (before the fix below); `g++` with the same include set rejects 10 of them too, the 11th was the compiler bug |
| A solver, a tutorial run, results compared with `g++` | **not done** |

One compiler bug was found and fixed: a constant initializer of a class with a vtable pointer ahead of a
non-polymorphic base was refused (`ir_class_members` in `be/nfcxx_ir.c`; `tests/cases/constexpr_vptr_base.cpp`).

The 10 files `g++` rejects too are template implementation files compiled on their own, and one file needing an include
directory the probe did not give. They are not evidence of anything, so the offload code in them is untested.

## How OpenFOAM offloads

It is standard C++, not OpenMP target or a vendor API (bar two pragmas in `ListExpression.H`):

- `ListPolicy::for_each_n`, `transform_n` and friends (`containers/Lists/policy/ListPolicy.H`) pass
  `std::execution::par_unseq` when `FOAM_OFFLOAD` is defined and the loop has 1000 elements or more.
- The files mentioning `FOAM_OFFLOAD`, `ListPolicy` or `std::execution` mostly call `std::transform`, `for_each`, `copy`,
  `transform_reduce`, `fill_n`, `fill`, `sort`, `stable_sort`, `reduce`, `exclusive_scan`.
- Its own rules for this are `wmake/rules/linux64Nvidia-gpu` (`nvc++ -stdpar=gpu -gpu=mem:unified,managed`),
  `linux64Amd-gpu` (`amdclang++ --hipstdpar`) and `linux64Acpp` (`acpp --acpp-stdpar`).
- Functors hold **references to host objects** (`const labelUList&` and so on, `lduMatrixATmul.C`), so a kernel has to
  read pageable host memory, the stack included.

So support means: nfcxx turns `par_unseq` algorithm calls into kernels. No solver is ported.

## What nfcxx has and lacks for it

| Piece | State |
| --- | --- |
| Kernels from templates and functors | SYCL path (`scripts/sycl-build.rb`): yes, from any instantiation. CUDA path: a launch that depends on an enclosing template parameter is refused (`gpu.md`) |
| `for_each` / `transform_reduce` over an index range | prototyped by hand in `tools/openfoam/ldu_cg.cpp`; no `std::execution` layer exists |
| `double` | PTX, amdgcn, SPIR-V: yes. WGSL: no |
| Reductions | `lib/sycl` takes 4-byte types only; the prototype sums fixed chunks of 256 itself |
| Pageable host memory in kernels | PTX with HMM/ATS: should work, **not tried**. SYCL Vulkan translates USM pointers, not ones inside copied structs or references (`sycl-vulkan.md`), so no |
| More than one translation unit with kernels | CUDA: yes. SYCL: OpenCL and Level Zero only; Vulkan loads one image per program |

Recommendation: NVIDIA first. Take the kernels' discovery from the SYCL path's device pass (compile the same unit again,
emit every instantiated kernel entry), lower them with `tools/pathb-ptx-emit`, and rely on HMM for the references.

## On the GPU machine

Set up once (`README.md`): `git submodule update --init --depth 1`, `scripts/setup-edg.sh`, `scripts/setup-pathb.sh`;
`apt-get install flex libfl-dev zlib1g-dev`.

**1. Can kernels reach host memory?** This decides the plan.

```
nvidia-smi -q | grep -i 'addressing'      # expect HMM or ATS
./nfcxx tools/openfoam/hmm_probe.cu -L$CUDA_HOME/lib64 -lcudart -o hmm_probe && ./hmm_probe
```

Expected: `pageableMemoryAccess=1`, `heap: ok`, `stack: ok`, exit 0. The probe was compiled here (CUDA libraries from
`scripts/fetch-cuda-libs.sh`, `NFCXX_SM=86`) but never run. Exit 2 means no pageable access: then OpenFOAM's data has
to live in managed memory and the reference members have to be rewritten, a much larger job. If `nvcc` is there, build
the probe with it too, to tell a driver limit from a compiler bug.

**2. The solver loops on real hardware.**

```
scripts/sycl-build.rb --cpu tools/openfoam/ldu_cg.cpp -o ldu_cpu && ./ldu_cpu
scripts/sycl-build.rb --backend=vulkan tools/openfoam/ldu_cg.cpp -o ldu_vk && NFCXX_SYCL_VK_TIMING=1 ./ldu_vk
scripts/sycl-build.rb --backend=vulkan -D REFS tools/openfoam/ldu_cg.cpp -o ldu_ref && ./ldu_ref
```

Here, on the CPU and on lavapipe, the first two print `max rel diff 2.63e-16` and `cells 13824 faces 39744 iters 189
true residual 9.166e-11`, and the third `refs: 0 wrong`. On a GPU the device addresses differ from the host's for the
first time: watch the first two, and expect the third to fail. `./ldu_vk N` takes the grid side for timing.

**3. OpenFOAM on the CPU.**

```
tools/openfoam/build.sh                   # fetches v2612 into build/openfoam; about 12 minutes on 4 cores
```

## Results on a GPU machine

2026-12-27, RTX 5050 (driver 620.70, `Addressing Mode: HMM`), x86-64 Linux.

- **Kernels reach host memory.** `hmm_probe.cu`, built by nfcxx and by nvcc: `pageableMemoryAccess=1`, `heap: ok`, `stack: ok`,
  exit 0. OpenFOAM's reference members need no rewrite on such a machine.
- **Solver prototype.** `ldu_cg.cpp` on the CPU and on Vulkan (the RTX): both `iters 189 true residual 9.166e-11`; max rel diff
  2.63e-16 and 2.69e-16. With `-D REFS` the Vulkan run faults on the device (`Xid 13`, MMU fault), as expected.
- **Time, 64^3 cells** (one run each, cause not looked into): CPU 0.66 s, Vulkan on the RTX 21 s.
- **The CUDA path cannot take the shape a `par_unseq` layer needs yet.** A kernel template over the functor, launched from a
  function template, builds with nvcc and runs; nfcxx refuses it (exit 3): the rewriter deduces the instance from the source
  text. It does not take `Axpy{...}` as an argument, nor find the declaration `Axpy ax{...};`, and a lambda's type has no name to
  find. So the layer needs the device pass to discover the instances (the plan above), not more deduction rules.

## Next steps

1. Build `finiteVolume`, `meshTools` and their dependencies, then `blockMesh` and `icoFoam`; run the cavity tutorial and
   compare the fields with a `g++` build. Only `libOpenFOAM` has been built so far.
2. Write the `par_unseq` layer for NVIDIA: `for_each`, `transform`, `transform_reduce`, `fill`, `copy` first; the sorts
   and scans can stay on the host (or reuse `lib/cuda/cub`, `gpu.md`).
3. Run a `linux64Nvidia-gpu` style build of `lduMatrix` and the PCG solver with it; time it against the CPU on a mesh
   large enough to matter (1M cells and up).

`std::execution` itself: with libstdc++, the parallel policies use TBB when its headers are installed and run serially
otherwise. Here TBB was absent, so a `FOAM_OFFLOAD` host build is not a parallel build.
