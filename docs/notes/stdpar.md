# `std::execution::par_unseq` on an NVIDIA GPU, a processor or a Hexagon DSP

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

Algorithms:

- Loops: `for_each`, `for_each_n`, `transform` (both forms), `fill`, `fill_n`, `copy`, `copy_n`, `replace`, `replace_if`,
  `replace_copy`, `replace_copy_if`, `swap_ranges`, `reverse`, `reverse_copy`, `adjacent_difference`, and for trivially copyable
  types `uninitialized_fill`, `uninitialized_fill_n`, `uninitialized_copy`, `uninitialized_copy_n`.
- Reductions: `reduce`, `transform_reduce`, and those that are one over the indices: `count`, `count_if`, `find`, `find_if`,
  `find_if_not`, `all_of`, `any_of`, `none_of`, `mismatch`, `equal`, `lexicographical_compare`, `adjacent_find`, `is_sorted`,
  `is_sorted_until`, `is_partitioned`, `min_element`, `max_element`, `minmax_element`. A search has no early end: the predicate
  is called for every element.
- The elements that are kept: `copy_if`, `remove_copy`, `remove_copy_if`, `unique_copy`, `partition_copy`, and in place (of
  trivially copyable elements from 4096 on, through a second array) `remove`, `remove_if`, `unique`, `stable_partition`,
  `partition`. Two launches over pieces of the range (`compact_indices`): each piece's count, then, after the host has added
  the counts before each piece, each piece's elements to their places. The predicate is called twice for an element.
- `merge`: cut into tasks as a sort's merges are.
- Scans: `inclusive_scan`, `exclusive_scan`, `transform_inclusive_scan`, `transform_exclusive_scan`, also in place. Two launches
  over pieces of the range (`scan_indices`): each piece's total, then, after the host has combined the totals before each piece,
  each piece's results. The type is trivially copyable; the operation is associative, and floating-point sums differ from the
  host's in their last bits.
- Sorts: `sort` and `stable_sort` of trivially copyable elements from 4096 on, both stable (`sort_indices`); `nth_element` and
  `partial_sort` sort the whole range. Each piece is sorted
  by merging, then the pieces are merged pair by pair, every merge cut into as many tasks as there are pieces (a task finds by
  bisection where its part of the output begins in the two runs). It takes a second array of the range's size. 4,000,000 random
  `int`s on this processor (32 threads): 20 ms, the library's `std::sort` 333 ms; on one thread 253 ms. On a DSP behind the
  network the elements' way there and back is most of the time (6.4 s from this PC).

- Searches for a sequence: `search`, `find_end`, `search_n`, `find_first_of`. A reduction over the places where the sequence
  may begin; each place compares the whole sequence, so a long sequence that nearly matches at many places is slow.
- `is_heap`, `is_heap_until`: a reduction over the elements that are above their parent.
- `rotate` (three reversals, no second array), `rotate_copy`, and `move`, `uninitialized_move`, `uninitialized_move_n` of
  trivially copyable elements (the copies).
- The set operations on sorted ranges: `includes`, `set_intersection`, `set_difference`, `set_union`,
  `set_symmetric_difference`. An element of a run of equal ones is kept by its place in the run and the other range's number
  of equal ones (`set_keep`: two bisections an element), then the kept ones are compacted as `copy_if`'s are. `set_union` and
  `set_symmetric_difference` (trivially copyable elements, from 4096 on) compact into second arrays and merge those.
- `inplace_merge` of trivially copyable elements from 4096 on, through a second array.

The others that take a policy (`generate`, the heap's `push`, `pop` and `sort`, `shift_left`, ...) keep the library's host
implementation, and so does every algorithm on iterators that are not random access. (`generate` calls its function in
order on the host; a generator usually keeps a state.)

## As a build system's compiler

`CXX=scripts/stdpar-cxx` takes the arguments of a compiler. Each C++ compile is a `stdpar-build.rb --fallback -c`: a loop the
device cannot take (a host variable, a call the device lacks) runs on the host, with a `stdpar-build: on the host:` message,
where the plain build refuses it. A link gets `-ldl`. Only objects that launch something get the second (device) pass.

## What differs from the library

- A loop that names a host variable directly (a global, or a static local) is refused at build time, unless the variable is a
  constant with its value in the program. The kernel would have its own copy. Capture the value, or a pointer to it.
- Math: `sqrt`, `fabs`, `floor`, `ceil`, `trunc`, `rint`, `fma`, `fmin`, `fmax` in double and float. Anything else the C library
  provides (`exp`, `log`, `pow`, `sin`, ...) is refused on a GPU: the device path has no double-precision version of them. A
  processor and a DSP have the library's (`CPU_MATH` in `scripts/stdpar-build.rb`: exponentials, logarithms, powers, the
  trigonometric and hyperbolic functions and their inverses, `cbrt`, `hypot`, `fmod`, `erf`, `round`, `copysign`, in both
  precisions), whose last bits may differ from the host's.
- No virtual calls or calls through pointers to host functions on a GPU (refused); on a processor and a DSP a loop with a call
  through a pointer runs on the host, since the address may be one of the host's code. No allocation, no exceptions (they are
  stripped from the kernel), no I/O other than `printf`.
- A reduction is combined block by block in shared memory, so the host adds at most 64 partial results. `reduce` and
  `transform_reduce` need a trivially copyable result type of at most 128 bytes and, as the standard says, an associative and commutative
  operation: the order differs from the host's, so floating-point sums differ in their last bits.
- A functor that cannot be copied as bytes (it captures a `std::vector` by value) runs on the host.
- Each call waits for its kernel. A launch and wait costs about 9 us (a reduction 12 us), so short loops are faster on the host.
  Spin waiting is already the driver's default here.

## On this processor and on a Hexagon DSP

`scripts/stdpar-build.rb --target=cpu` (or `hexagon`, or `NFCXX_STDPAR_TARGET`) builds the same kernels as CUDA source is built
for those targets ([cuda-cpu.md](cuda-cpu.md)): C from `tools/pathb-c-emit`, run by `build/libnfcxx_cudart_cpu.so`, which the
program is linked with. Every object of a program is built for one target.

- A launch is blocks of one thread, each with a piece of the range (at most 64 pieces), so a kernel is a plain loop over
  neighbours that the C compiler unrolls and vectorizes (`-O3`). A reduction gives one partial result a piece, in the range's
  order. A transform whose output is one of its inputs has its own loop body with that range named once: the compiler vectorizes
  only ranges that it sees to be apart.
- `cpu`: the kernels read the host's memory, and every loop the emitter takes runs on the device's threads (`NFCXX_CPU_THREADS`).
- `hexagon`: the DSP has its own memory (32-bit addresses) behind the Hexagon worker (`NFCXX_HEXAGON_WORKER=HOST:PORT`), so it
  reads only what it has a copy of. The allocations of `new` from 64 KiB on are such memory (`nfcxx_cpu_mirror_alloc` in
  `lib/cuda/cpu/runtime.cpp`): the DSP allocates, and the host maps its own pages **at the same address**, so a pointer into it is
  one on both sides, also a pointer stored in such memory. Which side has the newer bytes is kept by the pages' protection: a
  launch sends the blocks the host wrote and leaves all of them without access; the host's first read of a block brings it back
  whole, and its first write marks it. Launches in a row move nothing.
- A loop body with a pointer to other host memory (the stack, a small allocation, a container captured by reference) runs on the
  host. The launch looks at the body's words that are pointers: the build reads them from the device code, where every use of a
  member names its offset and type (`kernel_pointer_words` in `scripts/stdpar-build.rb`), so the unused bytes between members
  count for nothing. Where the code shows nothing of a body, the host's own guess serves (`add_words` in `nfcxx_stdpar.hpp`).
- Pointers kept in copied memory are followed: before host memory is sent, its words are looked through for addresses of other
  copied memory and of host memory without a copy, and a loop whose body leads to the latter runs on the host. So does every
  loop without a worker.
- What a kernel does with addresses is read from its code after the passes (`kernel_address_flags`). The step of the words that
  are looked at is 8 bytes, or less where the kernel's code has a struct with a pointer at another offset or of another size
  (a packed struct). A kernel that makes an address from a number (a cast of an integer) runs on the host, since nothing says
  where such an address leads. Memory that a kernel which stores addresses may have written counts as leading to all copied
  memory until the host has its bytes again and they are looked through.
- A system call on copied memory goes wrong where the program's own read or write would not: the kernel does not come to the
  handler that brings the bytes back. The runtime has the C library's calls that hand memory to the kernel in front of the
  library's own (`read`, `write`, `pread`, `pwrite`, `readv`, `writev`, `preadv`, `pwritev`, `recv`, `send`, `recvfrom`,
  `sendto`, `recvmsg`, `sendmsg`, `getrandom`, `fread`, `fwrite` and their `_unlocked` forms, which streams end in too) and
  does there what the fault would have done. Any other call that hands such memory to the kernel still fails.
- The DSP's kernels are built with its vector unit (`-mhvx -mhvx-ieee-fp -fvectorize`; `NFCXX_STDPAR_HVX=0`: without). Its
  compiler vectorizes integer loops by itself. Its cost model never takes a float loop, so the build gives the innermost loops
  that work on floats a hint with a float's 32 lanes (`hint_float_loops` in `scripts/stdpar-build.rb`). The hint also lets the
  compiler reorder a float sum that such a loop makes: a reduction's, which `std::reduce` allows, and one in a loop of the
  program's own function, whose last bits then differ from the host's. `NFCXX_STDPAR_HVX_FLOAT=0`: no hints.

What is not safe on a DSP: a system call other than those above on copied memory while the DSP's copy is newer (it fails with
`EFAULT`), or one of them while another thread launches a loop; a pointer in memory that starts at an odd address inside its
allocation (the steps are counted from the allocation's start); an object built for the target that is loaded after the first
loop ran. A number in copied memory that is the address of something in this process counts as a pointer to it, and the loop
runs on the host (`NFCXX_CPU_TRACE=2` says why a loop did).

Numbers, V68 cDSP of a Radxa Dragon Q8B (4 threads) against one of the board's ARM cores (`g++ -O2`), a launch over 2^20 or 2^15
elements, kernel time on the DSP without the transfer:

| loop | DSP, 2^20 | ARM, 2^20 | DSP, 2^15 | ARM, 2^15 |
|---|---|---|---|---|
| `y = a * x + y`, float (32 lanes) | 1.15 ms | 0.31 ms | 0.03 ms | 0.011 ms |
| a 16-bit blend, in place (64 lanes) | 0.60 ms | 0.22 ms | 0.011 ms | 0.024 ms |
| sum of squares, float (32 lanes) | 0.42 ms | 0.23 ms | 0.015 ms | 0.022 ms |

Without the hint the two float loops are scalar: 13.7 ms and 4.1 ms at 2^20. A kernel's first launch costs about 4 ms once.
From a PC, a launch costs about 13 ms on top (the worker's fixed 64 KiB each way on a 100 Mbit link), and a megabyte that
crosses about 0.2 s.

### The host side on the DSP's board

The 13 ms a launch are the link between the PC and the board. The host side can run on the board instead, built there by the
board's own compiler, since the host pass is ordinary C++ and both compilers give a loop body's type the same name:

    # on the PC: the kernels, and the DSP's program as a file (any run with NFCXX_HEXAGON_PROGRAM writes it when it is not there)
    scripts/stdpar-build.rb --target=hexagon --image-source=image.cpp prog.cpp -o prog
    NFCXX_HEXAGON_PROGRAM=prog.dsp NFCXX_HEXAGON_WORKER=board:39520 ./prog
    # to the board: prog.cpp, image.cpp, prog.dsp, lib/stdpar, lib/vulkan/cuda_runtime.h, lib/cuda/cpu (runtime.cpp, the headers,
    # hexagon/hexagon_protocol.h) and 3rd/onnx-remote-transport, in the repository's layout
    g++ -std=c++17 -O2 -fPIC -shared -pthread lib/cuda/cpu/runtime.cpp 3rd/onnx-remote-transport/remote_transport.cpp -o libnfcxx_cudart_cpu.so -ldl
    g++ -std=c++17 -O2 -D__NFCXX_STDPAR_CPU__ -include lib/stdpar/nfcxx_stdpar.hpp -Ilib/stdpar prog.cpp image.cpp -L. -lnfcxx_cudart_cpu -Wl,-rpath,$PWD -ldl -pthread -o prog
    NFCXX_HEXAGON_PROGRAM=prog.dsp NFCXX_HEXAGON_WORKER=127.0.0.1:39520 ./prog

`NFCXX_HEXAGON_PROGRAM=FILE` makes the runtime keep the linked program in FILE and take it from there when it is there, so the
board needs no Hexagon toolchain. Nothing checks that FILE belongs to the program's images. On the Q8B a launch then costs
about 1 ms on top of its kernel (the worker's round trip), and a megabyte that crosses about 30 ms. That is still more than one
of the board's ARM cores needs for the loops of the table, so the DSP frees the ARM cores but does not beat one of them there.

Tests: `tests/cuda/cpu/run.sh` and `tests/cuda/hexagon/run.sh` run `tests/cuda/stdpar/algo.cpp`, `mirror.cpp` and `math.cpp` for their target.

## stdexec

`lib/stdpar/nfcxx_stdexec.hpp` has `nfcxx_stdexec::device_scheduler`, a scheduler for stdexec (the reference implementation of
`std::execution`'s senders; not in this repository, C++20). The build is the same (`scripts/stdpar-build.rb -std=c++20
-I stdexec/include`, any target), and the device is the build's.

```cpp
nfcxx_stdexec::device_scheduler dev;
auto work = stdexec::schedule(dev) | stdexec::bulk(stdexec::par_unseq, n, [x, y, a](std::size_t i) { y[i] += a * x[i]; });
stdexec::sync_wait(std::move(work));
```

- `schedule()` completes at once on the thread that starts the work. The scheduler's domain rewrites a `bulk`, `bulk_chunked` or
  `bulk_unchunked` that completes on it into the loop of a `par_unseq` algorithm: one kernel over the indices, launched and waited
  for when the work before it has completed. So the rules above hold: the function is copied as bytes, and what the device cannot
  take or reach runs on the host. `starts_on(dev, ...)`, `continues_on(dev)` and `when_all` of such work behave as stdexec defines.
- A bulk stays a loop of the host when its policy is `seq`, when its shape is no integer, and when the work before it sends
  values: the function takes those by reference, and they are the host's objects.
- Nothing runs at the same time as the host here: a launch waits. Two pieces of work under `when_all` run one after the other.

Test: `tests/cuda/stdpar/exec.cpp`, in the three suites when `NFCXX_STDEXEC_INCLUDE` names stdexec's include directory (checked
with stdexec at its commit 0a7b8ba; the customization uses names of its implementation, `__forward_like` and the policy's
`__get`, which may move).

## Not done

- A compiler driver option in `nfcxx` itself (`scripts/stdpar-cxx` stands in for it).
- AMD GPUs and the Vulkan path.
- Sorts and scans.

Test: `tests/cuda/stdpar/run.sh`.
