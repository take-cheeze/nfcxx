# `std::execution::par_unseq` on an NVIDIA GPU

`scripts/stdpar-build.rb prog.cpp -o prog` builds a C++17 (or later) program whose `par_unseq` algorithms run as GPU kernels.
It needs no `.cu` file, no annotation and no CUDA SDK: the source is ordinary C++.

```cpp
std::for_each(std::execution::par_unseq, v.begin(), v.end(), [a](double &x) { x *= a; });
```

## How it works

- `lib/stdpar/nfcxx_stdpar.hpp` overloads the algorithms for `parallel_unsequenced_policy`. Each one is a loop over indices in
  the kernel template `__nfcxx_range_kernel<F>`.
- The build compiles the source twice with the same front end. In the device pass a call only names `__nfcxx_range_kernel<F>`, so
  every instance the program uses is instantiated; each is lowered to PTX by `tools/pathb-ptx-emit`. In the host pass the call
  finds the instance by `typeid(F).name()`, loads the image through `libcuda.so.1` and launches it. This is how the SYCL path
  finds its kernels too.
- Pointers, iterators and references are the host's own: the kernels read the heap, stacks and globals reached through pointers by
  HMM (or ATS). Without it, without a GPU, or with `NFCXX_STDPAR=0`, the same calls run as loops on the host.
  `NFCXX_STDPAR_TRACE=1` says where each call ran.
- **Speed needs managed memory.** With HMM the kernels can read ordinary memory, but across the bus at every access: the pages
  did not move to the GPU, also after `cuMemPrefetchAsync`. So `new` and `delete` are replaced
  (`lib/stdpar/nfcxx_stdpar_new.hpp`): allocations of 64 KiB and more are CUDA managed memory, as with `nvc++ -stdpar=gpu`.
  Memory from `malloc`, `mmap`, the stack and static arrays stays where it is, which is correct but slow.
  `NFCXX_STDPAR_MANAGED=0` turns the replacement off. A `fork`ed child must not touch the parent's managed blocks.

Algorithms: `for_each`, `for_each_n`, `transform` (both forms), `fill`, `fill_n`, `copy`, `reduce`, `transform_reduce`.
The others that take a policy (`sort`, `stable_sort`, the scans, `count_if`, ...) keep the library's host implementation.

## As a build system's compiler

`CXX=scripts/stdpar-cxx` takes the arguments of a compiler. Each C++ compile is a `stdpar-build.rb --fallback -c`: a loop the
device cannot take (a host variable, a call the device lacks) runs on the host, with a `stdpar-build: on the host:` message,
where the plain build refuses it. A link gets `-ldl`. Only objects that launch something get the second (device) pass.

## What differs from the library

- A loop that names a host variable directly (a global, or a static local) is refused at build time, unless the variable is a
  constant with its value in the program. The kernel would have its own copy. Capture the value, or a pointer to it.
- Math: `sqrt`, `fabs`, `floor`, `ceil`, `trunc`, `rint`, `fma`, `fmin`, `fmax` in double and float. Anything else the C library
  provides (`exp`, `log`, `pow`, `sin`, ...) is refused: the device path has no double-precision version of them.
- No virtual calls or calls through pointers to host functions, no allocation, no exceptions (they are stripped from the
  kernel), no I/O other than `printf`.
- A reduction is combined block by block in shared memory, so the host adds at most 64 partial results. `reduce` and
  `transform_reduce` need a trivially copyable result type of at most 128 bytes and, as the standard says, an associative and commutative
  operation: the order differs from the host's, so floating-point sums differ in their last bits.
- A functor that cannot be copied as bytes (it captures a `std::vector` by value) runs on the host.
- Each call waits for its kernel. A launch and wait costs about 9 us (a reduction 12 us), so short loops are faster on the host.
  Spin waiting is already the driver's default here.

## Not done

- A compiler driver option in `nfcxx` itself (`scripts/stdpar-cxx` stands in for it).
- AMD GPUs and the Vulkan path.
- Sorts and scans.

Test: `tests/cuda/stdpar/run.sh`.
