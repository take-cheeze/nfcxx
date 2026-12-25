# Link-time optimization of CUDA device code (`-flto` on `.cu`)

Without `-flto` the device code of a `.cu` file is a program of its own, as with nvcc's default (whole-program) mode: a kernel
that calls a `__device__` function of another file is refused at the compile (`call of _Z5scaleii (not a function of this
module)`). With `-flto` on the compiles and on the link, such calls work, and the inliner sees both units:

    nfcxx -flto -c main.cu -I$CUDA_HOME/include
    nfcxx -flto -c lib.cu  -I$CUDA_HOME/include
    nfcxx -flto main.o lib.o -L$CUDA_HOME/lib64 -lcudart -o prog

It is what nvcc does with `-rdc=true -dlto`; `scripts/nfcxx-cuda` maps those options to it. The host half of a unit has no
part in this; its own link-time optimization is `docs/notes/pathb-lto.md` (Path B stores no host IR for a `.cu` unit).
Test: `tests/cuda/lto/run.sh`.

## The compile

`scripts/nfcxx-cuda-device.rb` (`lto_stages`):

1. `cuda-rewrite --device --exports` keeps the `__device__` functions with external linkage (not `static`, `inline` or a
   template) even when no kernel of the file reaches them. If the device pass refuses the unit with them, it is built as
   without `-flto` (`NFCXX_LTO_VERBOSE=1` says so), and a link that needs one reports it as undefined.
2. The device IR, before any pass, goes into the section `.nfcxx.lto.cu` of the object, gzipped, with the unit's ID, the
   options that shape device code (architecture, fast-math, fmad, the pass switches) and the names of its kernels. The
   section is written by an `asm` in the host copy, so both back ends store it, and the linker drops it (`SHF_EXCLUDE`).
3. A unit whose device code is whole gets its image as usual ("whole"). A unit that calls a function it does not define has
   none ("link"), nor has a unit with a device variable (below), any unit with `-fno-fat-lto-objects`, or a source given on
   the link's own command line.

A "link" object refers to the symbol `__nfcxx_cuda_link_with_flto`, which only the link step defines, so a link without `-flto`
fails by that name instead of making a program without device code.

In the host copy a `__device__` prototype whose function another unit defines is a weak external. It is never called there. A
`__host__ __device__` function that is not `static`, `inline` or a template has external linkage on the host too, so the host code
of another unit can call it.

## The link

`scripts/pathb-lto-cuda.rb`, called by both back ends' links:

1. reads the units of the objects and of the archive members the link takes. The other members are spare: the first that
   defines a device function nothing else defines is used for it, because the host linker cannot know that device code needs
   one. Kernels of spare members are not compiled;
2. for each "link" unit, collects the units that define what it calls, and what those call. Only units with the same device
   options are put together. A "whole" unit keeps its image and is only a source of functions;
3. merges each such set with `scripts/pathb-lto-merge.rb --device`, then runs the IR passes, the PTX emitter and `ptxas` for the
   kernels of the "link" units;
4. adds one object to the link: the images, and for each "link" unit a table `__nfcxx_cuda_lto_ID` from its kernels to their names
   and images. `lib/cuda/nfcxx_cuda.h` reads it when the program starts; units of one image share one loaded library.

`NFCXX_LTO_VERBOSE=1` names the units compiled together, and `NFCXX_LTO_KEEP=DIR` keeps the merged IR and the PTX.

The separate device link of nvcc is the same step without the host link: `scripts/nfcxx-cuda -dlink a.o b.o lib.a -o dlink.o`
(`scripts/pathb-lto-cuda.rb --dlink`) writes that object, and any C++ compiler links it with the units' objects. CMake's
`CUDA_SEPARABLE_COMPILATION` works this way (`tests/cuda/cmake/separable`). It has no host link to ask which archive members are
taken, so it compiles the kernels of all of them.

## Device variables

`__device__` and `__constant__` variables that are not `const`, with or without `-flto`: scalars, arrays, pointers and structs, with a
constant initializer or none, `static`, in namespaces, `extern` and `inline`. (A `const` one is a value that device code reads, as
before.) The host's object of that name is the variable's symbol: `cudaMemcpyToSymbol`, `cudaMemcpyFromSymbol`, their `Async`
forms, `cudaGetSymbolAddress` and `cudaGetSymbolSize` are macros of `lib/cuda/nfcxx_cuda.h`, which find the variable in the unit's
image with `cudaLibraryGetGlobal`.

- The rewriter lists a unit's variables (`--kernels=FILE` writes `FILE.vars`), and the emitters take their IR names as `--var=NAME`: a
  `.visible .global` in PTX, a `protected addrspace(1) externally_initialized` global on AMD. A `__constant__` variable is a
  `.visible .const` in PTX: the rewriter gives it the section `.nv.constant`, which the IR and the merge keep.
- A `__device__` variable is one object, so the kernels that share one are always in one image: the emitter keeps them in one module.
- A `__constant__` variable has a copy in each image whose kernels read it, so it does not keep kernels together. The host writes all
  the copies; `cudaGetSymbolAddress` of a variable with several copies is `cudaErrorInvalidSymbol`.
- With `-flto` a unit that has a variable gets its image from the link.
- Without `-flto` the host's object is internal to the unit, as the variable is.

## AMD GPUs

With `NFCXX_CUDA_TARGET=amdgpu` all of this is the same, with `tools/pathb-amdgpu-emit` and clang in place of the PTX emitter and
`ptxas`. `tests/cuda/lto/run.sh` runs its variable and cross-file programs on an NVIDIA GPU and on an AMD GPU, each when there is one.

## The cache

With `--cache=DIR` (`NFCXX_CACHE`), a compile keeps the unit's IR and image in `DIR/cu-device`. A link keeps the images of each set of
units there, in the directory `NFCXX_LTO_CACHE` or `NFCXX_CACHE` names. The key has the IR, the options and the digests of the tools.

## Names

- `static` functions of the same name in two units are renamed (`NAME__nfcxx_ltoK`, K the unit's index).
- A kernel or a strong function that several units define (in a header, say) stays each unit's own, as without `-flto`: a program
  that builds without the option builds with it. `nvlink` reports a duplicate instead.
- An `inline` variable is one object for all the units that have it.
- A use in a unit that does not define the function or variable, when two others do, is an error that names them.
- A function or variable that no unit defines is an error that names it and the units that use it.

## What is not done

- `__managed__` variables, and `const` device variables read from the host by their symbol.
- A device variable whose initializer has an address (`__device__ int *p = &x;`) is refused.
- `-flto=thin` merges the device code, as `-flto` does. `ld -r` keeps the sections of its inputs, and the final link runs the step.
- Kernels that share `__device__` variables cannot be split: a set that is over the PTX size budget (`NFCXX_CUDA_MAX_PTX_LINES`) is refused.
