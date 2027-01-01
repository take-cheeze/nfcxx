# C++ AMP

Status: **first step**. `lib/amp/include/amp.h` maps a part of C++ AMP onto the SYCL subset, so a kernel is a SYCL kernel
and needs no back end of its own. Tested on the CPU path (g++ and nfcxx) and on Vulkan with lavapipe
(`tests/amp/run.sh`), where an NVIDIA GeForce RTX 5050 passes all of it (see "On a GPU").

```
scripts/sycl-build.rb --amp --cpu prog.cpp -o prog                          # kernels are C++ loops
scripts/sycl-build.rb --amp --backend=vulkan --cxx=./nfcxx prog.cpp -o prog # kernels to SPIR-V
```

`--cxx=./nfcxx` is needed for a GPU: the host finds a kernel by the mangled name of its type, which g++ spells differently.

The interest is in running existing AMP code: Microsoft deprecated AMP in Visual Studio 2022 and removed it in 2026. For
Windows and Direct3D there is [nanoha](https://github.com/tanikaze-project/nanoha) with the
[otoha](https://github.com/tanikaze-project/otoha) runtime, which this header takes as the reference where the
specification is unclear.

## On a GPU

Run `tests/amp/run.sh` with the GPU's Vulkan driver (`VK_ICD_FILENAMES`). On NVIDIA:

- `--amp` asks the kernels to keep NaN and infinity (`SignedZeroInfNanPreserve`); without it the driver folded
  `0 / (v - v)` to a number. The runtime drops the request on lavapipe, which keeps them anyway and whose 25.2 release does the
  folding only when asked.
- Everything a kernel calls is inlined. A call left in place keeps values in the invocation's stack, which was then memory
  across the bus: a 16M-element saxpy took 1371 ms a launch instead of 38 ms.
- Views' and arrays' data, the captured values, the statics and a launch's stacks are in device-local memory
  (`rt_vulkan.hpp`, "Device memory"), which the runtime copies to and from through the host-visible heap: the 16M-element
  saxpy runs at 225 GB/s, against 5 GB/s with the data in system memory. A copy back to the host then crosses the bus
  (64 MB in 21 ms, not 3). `NFCXX_SYCL_DEVICE_MEMORY=0` keeps everything in the heap.
- NVIDIA cannot be asked to keep `float` denormals, so a math function may flush them.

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

## Properties

`--cppamp` also takes MSVC's `__declspec(property(get = f, put = g)) T name;` (with `[]` for an indexed one), which AMP
code uses, in host and `restrict(amp)` code and in templates (`tests/amp/property.cpp`). No other `__declspec`
attribute is taken without the front end's Microsoft extensions.

## restrict

With nfcxx (`--amp` passes `-fcppamp`, the front end's `--cppamp`) `restrict(cpu)`, `restrict(amp)` and
`restrict(cpu, amp)` are part of the language; no specifier means `cpu`. Another compiler gets an empty macro.

- Functions with the same signature and disjoint restrictions overload, and a call takes the one that runs where the
  caller does. Overlapping ones (`amp` and `cpu, amp`) are an error.
- A function may only be called from code whose targets it covers: `cpu` code cannot call an `amp` function, an `amp`
  function cannot call an unannotated one, and a `cpu, amp` function can only call `cpu, amp` ones.
- A lambda without a specifier takes the one of the function around it.
- Not held to this: calls made in system headers (`<amp.h>` calling the kernel), calls of functions declared there, and
  of compiler-generated and defaulted members.
- A `restrict(amp)` function is mangled with the abi tag `amp`.
- A `cpu, amp` function may call a function split into a `cpu` one and an `amp` one with the same parameters and return
  type. It is compiled once per pass, as C++ AMP compiles it once per target: the device pass (`sycl-build.rb` adds
  `-fcppamp-device`, the front end's `--cppamp_device`) takes the `amp` one, the host pass the `cpu` one. With `--cpu`
  there is no device pass, so a kernel that goes through a `cpu, amp` function runs the `cpu` one (a kernel's own direct
  call still takes the `amp` one). Do not let such a call decide a type or a constant (a `constexpr` split function as a
  template argument): the two passes would disagree about the program.

### What `amp` code may not contain

Checked in every `restrict(amp)` and `restrict(cpu, amp)` function and lambda outside system headers, templates when they
are instantiated. `tests/amp/restrict_body.cpp` has one line for each.

- Types of parameters, results, locals, members used and intermediate values: `char`, `signed char`, `unsigned char`,
  `wchar_t`, `char8_t`, `char16_t`, `char32_t`, `short`, `long long`, `long double` and other floating types than `float`
  and `double`; pointers to pointers or to functions; pointers to members. `bool`, `int`, `long` and their unsigned
  forms, enumerations of these, references, pointers and arrays of allowed types are fine. (`long` is 64 bits here, not
  MSVC's 32.)
- A class needs members of these types, and no pointer member, bit-field, `bool` off a 4-byte boundary, virtual function
  or virtual base. The classes of `<amp.h>` are trusted, and a lambda's captures are checked where its body uses them (so
  a captured pointer or `this` is refused).
- Virtual functions and calls, recursion (also through other functions, when the cycle is within one translation unit),
  variable argument lists, `throw`, `try`, `new`, `delete`, `goto`, labels, `dynamic_cast`, `typeid`, `asm`.
- `volatile` variables, parameters, members and pointed-to types; character literals.
- Variables with static or thread storage that are not `const`. `tile_static` and other `thread_local` locals are allowed.

A lambda that runs on the accelerator, written in code that does not, captures by reference only `concurrency::array`
and `concurrency::graphics::texture`. Inside accelerator code a lambda may capture by reference.

`tests/amp/restrict_more.cpp` has the lines for recursion, `volatile`, character literals and captures.

Not checked: recursion through another translation unit, a virtual call or a system header; calls of library functions
from system headers (`printf`, though its string is refused). The signature of a function that is only declared is
looked at only through the arguments and result of its calls.

## Data model

A data source (the memory under `array_view`s, or what an `array` owns) has a shadow, which kernels use: device-local
memory on Vulkan, USM shared memory elsewhere. Host code uses the program's memory.

- A launch looks through the bytes of the kernel object for pointers to shadows. Only those sources are uploaded (when the
  host copy is newer), and all of them count as written, also through `array_view<const T>`.
- `synchronize()`, a host access through a view and the death of the last view copy a written source back.
- A write to the program's memory that goes around the views needs `refresh()`.
- A view may lie inside the data of an earlier one (they then share it). One that only partly overlaps it, or contains
  it, throws `runtime_exception`: make the largest view first.

## Textures and short vectors

`<amp_graphics.h>` has the short vectors (`float_2` ... `unorm_4`, with swizzles), `norm` and `unorm`, `texture`,
`texture_view` and `writeonly_texture_view`, and `copy` to and from packed texel data.

- `amp_short_vectors.h` is generated by `scripts/gen-amp-short-vectors.rb`. A swizzle is a union member over the
  components; `norm` and `unorm` components are stored as `float`.
- A texture is a buffer of 32-bit words, `ceil(channels * bits / 32)` to a texel, so launches move it as they move an
  `array_view`. It is not a device image: `sample()` and `gather_*()` filter in the kernel, from the `sampler`'s filter and
  address mode.
- Mipmap levels follow one another in the texture's words; a `texture_view<const T, N>` covers a range of them and
  `sample()` takes a level of detail. There is one accelerator, so a staging texture only remembers its associated
  `accelerator_view`, and it has no `data()`, `row_pitch` or `depth_pitch`. 16-bit float texels are converted in software.

[shampoo](https://github.com/wx257osn2/shampoo)'s six shaders render offscreen with `tests/amp/shampoo/run.sh`, on the CPU
and on Vulkan (lavapipe). shampoo states no licence, so the script takes a checkout and nothing of it is here. The shaders
use the author's `will` library; `tests/amp/shampoo/will_shim.hpp` stands in for the part they need. The script still
rewrites uses of an MSVC `__declspec(property)` member to its getter, for host compilers other than nfcxx.

## Math

`fast_math` and `precise_math` give the same `float` results. `<amp_math.h>` has the rest of MSVC's scalar functions, with
their `f` suffixes, and `concurrency::direct3d` has HLSL's intrinsics; `direct3d::noise` is a gradient noise whose values
differ from Direct3D's. In `precise_math`, `double` `exp`, `exp2`, `log`, `log2`, `sin`, `cos`, `tan` and `pow` are
accurate to `double` precision in kernels (1 to 3 ULP on lavapipe); the other transcendental functions work at `float`
precision. Vulkan has no `log1p`, `expm1` or `erf`, so those are computed from `log` and `exp`; `erf` and `erfc` are good to
a few millionths.

## Accelerators

There is one `accelerator`: the SYCL queue's device (`--backend`), or the host with `--cpu`, which says it is emulated.
`description`, `dedicated_memory` and `supports_double_precision` come from the device; the last is false where the SYCL
layer cannot tell, as on Vulkan. `accelerator_view`, `completion_future` and the constructors that take them are there;
everything has finished when a call returns.

## Differences and limits

- A kernel may capture an `array` or a `texture` by reference. SYCL has no reference captures, so for the length of the
  launch the closure points to a copy of the object that the accelerator can address.
- `index` is also a POSIX function. `<amp.h>` hides it only when it comes before any header that includes `<strings.h>`
  (`<cstring>`, `<string>`, ...). Include `<amp.h>` first, or write `concurrency::index`.
- `extent` of an `array_view` or `array` is a plain data member, where MSVC has a read-only property: do not assign to it.
- On Vulkan, a constructor that zeroes a member array in its initializer list (`T() : v{0, 0} {}`) is refused: zero it in a
  loop. Local arrays initialized with zeros are fine.
- Missing: Direct3D interop. `copy_async` copies before it returns.
- Tile sizes are not held to AMP's limit of 1024 items; the device's limit applies.

[amp-handoff.md](amp-handoff.md) has how to set this up on another device and what is left to try there.

## Next

1. Try the book's and other public samples on Vulkan and a real GPU.
