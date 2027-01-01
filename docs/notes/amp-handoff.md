# C++ AMP: picking the work up on another device

State of the C++ AMP work (`docs/notes/amp.md` has the design and the limits), for whoever continues it on another machine,
in particular one with a GPU. Everything here was built and run on x86-64 Linux with Vulkan on lavapipe, a CPU
implementation, and `tests/amp/run.sh` on an RTX 5050 ([amp.md](amp.md), "On a GPU").

## Where the code is

| What | Where |
|---|---|
| Headers | `lib/amp/include` (`amp.h`, `amp_math.h`, `amp_graphics.h`, the generated `amp_short_vectors.h`) |
| Front end (`-fcppamp`) | `3rd/edg`, the fork take-cheeze/edg-compiler |
| Build driver | `scripts/sycl-build.rb --amp` |
| Tests | `tests/amp/run.sh`; `tests/amp/shampoo/run.sh` (needs a checkout of its own) |

The submodule pin is on the fork's branch `claude/gracious-euler-vkk7lu`. Keep that branch until the fork's `main` has the
commit, or a fresh clone cannot fetch it.

## Set up

```sh
git clone https://github.com/take-cheeze/nfcxx && cd nfcxx
git submodule update --init --depth 1 3rd/edg
scripts/setup-edg.sh      # the host front end, build/edg
scripts/setup-pathb.sh    # the device pass's front end, build/pathb
tests/amp/run.sh
```

Both front ends are needed: kernels are compiled by the Path B one, host code by the other. For Vulkan, install what CI
does (`spirv-tools libvulkan-dev mesa-vulkan-drivers`, or the GPU's driver for the last). `tests/amp/run.sh` skips what it
cannot run and says so: without `build/edg` only the g++ host tests run, which check neither `restrict` nor a device.

One program:

```sh
scripts/sycl-build.rb --amp --backend=vulkan --cxx=$PWD/nfcxx tests/amp/saxpy.cpp -o /tmp/saxpy && /tmp/saxpy
```

## To do on a GPU

1. `tests/amp/run.sh` on another GPU's Vulkan driver (NVIDIA passes). `members.cpp` and `math2.cpp` use `double` in kernels, so expect them to
   fail on a device without it. `math2.cpp` holds `double` functions to a few ULP, which a driver that rewrites float
   arithmetic can break: lavapipe did until the code stopped relying on it.
2. The other runtimes, never tried with AMP: `--backend=opencl` and `--backend=level-zero` (they need `spirv-val`, the
   headers and the loader).
3. `tests/amp/shampoo/run.sh <checkout> <out> --backend=vulkan --cxx=$PWD/nfcxx`. It last ran before the texture and math
   additions.
4. Compare `accelerator().description`, `dedicated_memory` and `supports_double_precision` with the device
   (`tests/amp/host_api.cpp` prints them). The last is false on Vulkan because the SYCL layer cannot tell.

## The C++ AMP book's samples

[AdeMiller/CppAmp](https://github.com/AdeMiller/CppAmp) (MS-PL). Chapters 4, 7, 9 and 12, `CaseStudies/Reduction` and
ReverseString compiled on the CPU path. **They have not been run.** `tests/amp/samples/stubs` stands in for the Windows and
PPL headers they include. Each is built as one program from its main source, through a wrapper:

```sh
git clone https://github.com/AdeMiller/CppAmp /tmp/CppAmp
printf '#include <amp.h>\n#include <windows.h>\nusing namespace concurrency;\n#include "%s"\n' \
  /tmp/CppAmp/Samples/Chapter4/main.cpp > /tmp/wrap.cpp
scripts/sycl-build.rb --amp --cpu --cxx=$PWD/nfcxx -I$PWD/tests/amp/samples/stubs /tmp/wrap.cpp -o /tmp/chapter4
```

First make, in your copy of the samples, the changes for what MSVC accepts and this front end does not:
`std::exception("...")` to `std::runtime_error("...")` and `unsigned int Rank` to `int Rank` in Chapter 12, and
`max<long>` with a `(long)` argument for the mixed-type `max` in `Reduction.cpp`. ReverseString has no `main`: add an empty
one to its wrapper.

## Open

- Direct3D interop, staging `data()` and pitches, `double` precision for the math functions beyond `exp`, `exp2`, `log`,
  `log2`, `sin`, `cos`, `tan` and `pow`.
- The texture and math API added last follows MSVC's from memory; check it against Microsoft's reference.
- Lavapipe before Mesa 26 runs a workgroup-memory access for the lanes outside its branch too and checks no bounds, which
  made `vulkan tiles` segfault now and then. Both SPIR-V emitters clamp the word index for it.
- `asin` (4e-4 relative) and `atan` (2e-5) are as loose as the driver on Vulkan. SYCL's own `log`, `sinh` and `tanh` are
  the driver's too: only the AMP headers compute the fragile ranges themselves.

## Updating the front end

The fork takes upstream (`edgcpp/compiler`, `main`) by merging it. Then build both front ends: nfcxx patches their sources
by matching text (`scripts/edg-repro.rb`, `scripts/setup-pathb.sh`) and stops with `N matches, expected M` where upstream
changed the text. Read upstream's commit before moving the patch: it may have fixed what the patch was for. The merge of
`6c9d69db9f` removed three patches that way. The fork's recorded test outputs under `3rd/edg/tests` then need its own CI.
