# C++ AMP

Status: **first step**. `lib/amp/include/amp.h` maps a part of C++ AMP onto the SYCL subset, so a kernel is a SYCL kernel
and needs no back end of its own. Tested on the CPU path (g++ and nfcxx) and on Vulkan with lavapipe
(`tests/amp/run.sh`). Not tested on a real GPU.

```
scripts/sycl-build.rb --amp --cpu prog.cpp -o prog                          # kernels are C++ loops
scripts/sycl-build.rb --amp --backend=vulkan --cxx=./nfcxx prog.cpp -o prog # kernels to SPIR-V
```

`--cxx=./nfcxx` is needed for a GPU: the host finds a kernel by the mangled name of its type, which g++ spells differently.

The interest is in running existing AMP code: Microsoft deprecated AMP in Visual Studio 2022 and removed it in 2026. For
Windows and Direct3D there is [nanoha](https://github.com/tanikaze-project/nanoha) with the
[otoha](https://github.com/tanikaze-project/otoha) runtime, which this header takes as the reference where the
specification is unclear.

## Supported

`index<N>`, `extent<N>` and their arithmetic; `array_view<T, N>` (over pointers, containers, C arrays, arrays and no
source; `section`, rows with `[i]`, `view_as`, `synchronize`, `refresh`, `discard_data`); `array<T, N>`;
`parallel_for_each` over an extent of any rank; tiles (below); `copy`; 32-bit integer atomics; `fast_math` and `precise_math` float
functions; minimal `accelerator` and `accelerator_view`, which are not used to pick a device.

## Tiles

`extent.tile<D0, D1, D2>()` gives a `tiled_extent` (with `pad()` and `truncate()`), and `parallel_for_each` over it runs
the kernel with a `tiled_index` in work-groups of that size (a SYCL `nd_range`). It throws `invalid_compute_domain` when
the tiles do not divide the extent.

- `tile_barrier`: all of `wait` and `wait_with_*_memory_fence` are one full barrier.
- `tile_static` is a macro for `static thread_local`. On the CPU the items of a tile are fibers of one thread; on Vulkan
  the emitter places a kernel's `thread_local` variables in Workgroup memory (`wgs_layout`), with atomics routed there.
  As in AMP it takes no initializer, and its contents at the start of a tile are unspecified.

## Data model

A data source (the memory under `array_view`s, or what an `array` owns) has a shadow in USM shared memory, which kernels
use. Host code uses the program's memory.

- A launch looks through the bytes of the kernel object for pointers to shadows. Only those sources are uploaded (when the
  host copy is newer), and all of them count as written, also through `array_view<const T>`.
- `synchronize()`, a host access through a view and the death of the last view copy a written source back.
- A write to the program's memory that goes around the views needs `refresh()`.
- A view may lie inside the data of an earlier one (they then share it). One that only partly overlaps it, or contains
  it, throws `runtime_exception`: make the largest view first.

## Differences and limits

- `restrict(...)` is a macro that drops its arguments. There is no overloading on `cpu` and `amp`, and the `amp`
  restrictions are not checked: what the device emitter refuses is what fails.
- A kernel cannot capture an `array` by reference on a GPU (SYCL has no reference captures); the launch throws. Capture an
  `array_view` of it.
- `index` is also a POSIX function. `<amp.h>` hides it only when it comes before any header that includes `<strings.h>`
  (`<cstring>`, `<string>`, ...). Include `<amp.h>` first, or write `concurrency::index`.
- `extent` of an `array_view` or `array` is a plain data member, where MSVC has a read-only property: do not assign to it.
- Missing: textures and short vectors; `reinterpret_as`; `copy_async`; Direct3D interop.
- Tile sizes are not held to AMP's limit of 1024 items; the device's limit applies.

## Next

1. `restrict` in the EDG front end: overloading and checks, which also allows fixing the `index` clash properly.
2. Textures and short vectors, then the shaders of [shampoo](https://github.com/wx257osn2/shampoo) offscreen.
