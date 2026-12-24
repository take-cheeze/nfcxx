# Fast call stack capture (`lib/backtrace`)

`lib/backtrace/nfcxx_backtrace.h` captures the call stack as return addresses, after Branimir Karadzic's
[Fast call stack backtrace](https://bkaradzic.github.io/posts/fast-call-stack-backtrace/). It is one header for C and C++,
for allocation tracking, profilers and logs, where a capture is made often and symbols are looked up later, if at all.

```cpp
#include "lib/backtrace/nfcxx_backtrace.h"
uintptr_t pcs[32];
uint32_t n = nfcxx_backtrace_fast(0, 32, pcs);    // skip, max, out: innermost first
uint32_t m = nfcxx_backtrace_exact(0, 32, pcs);   // the same through _Unwind_Backtrace
```

| Function | How | Needs |
| --- | --- | --- |
| `nfcxx_backtrace_fast` | follows the saved frame pointers | code with frame pointers; x86-64, i386, AArch64 (0 elsewhere) |
| `nfcxx_backtrace_exact` | libgcc's unwinder | unwind tables |
| `nfcxx_backtrace_walk` | the fast walk from a given frame pointer up to a given stack end | the caller knows the stack (a coroutine's, a signal stack) |

## Frame pointers

- **Path B**: nothing to pass. QBE sets up `%rbp` (`x29`) in every function that makes a call; a leaf without a frame is
  never on the stack above a capture.
- **gcc backend** (`nfcxx` and `nfcc`): `-fno-omit-frame-pointer`, as with gcc itself.
- **Fallback**: a program (or, with `NFCXX_PATHB_FALLBACK=gcc`, a C unit) that Path B does not build goes to gcc with
  `-fno-omit-frame-pointer`, so its stacks stay whole. An explicit `-fomit-frame-pointer` still wins.
- **Libraries**: the C library and libstdc++ are mostly built without frame pointers. A capture in a callback (`qsort`) gives
  the callback's caller and then ends, or misses frames or has a wrong entry. Use the exact one there.

## Tail calls

A function that ends in a call can leave its frame to the callee, and then no capture sees it: gcc does this at `-O2`, and
Path B on x86-64 at every `-O` level (gcc: not at `-O0` and `-O1`). `-fno-optimize-sibling-calls` keeps the callers on both
backends (`qbe -S`, `scripts/qbe-amd64.patch`); of it and `-foptimize-sibling-calls` the last wins. An inlined function has no
frame on either backend.

## Differences from the article

- The article checks that each frame pointer is above the last one and aligned. Code without frame pointers can leave any
  value in the register, so that alone can read unmapped memory. Here each record must also lie below the end of the thread's
  stack, which is always readable, so the walk cannot fault.
- The stack's bounds are asked once per thread (`pthread_getattr_np`) and kept in a thread-local variable. That first call is
  slow and can allocate: make it early in a thread that captures inside an allocator or a signal handler.
- On a stack that is not the thread's own (a coroutine's, `sigaltstack`) the fast capture returns 0: use
  `nfcxx_backtrace_walk` with that stack's end.
- Not included: the unrolled `__builtin_return_address(N)` variant (Path B refuses levels other than 0, and it finds nothing
  the walk does not), and Windows (`RtlCaptureStackBackTrace`).

## Cost

`tests/backtrace/run.sh bench`, 24 frames, one x86-64 cloud VM:

| Backend | fast | exact | glibc `backtrace()` |
| --- | ---: | ---: | ---: |
| Path B | 44 ns | 1.9 us | 1.9 us |
| gcc `-O2` | 22 to 35 ns | 2.1 to 3.4 us | 2.0 to 3.4 us |

## Tests

`tests/backtrace/run.sh`, both backends: the two captures give the same return addresses for the program's frames through
recursion, a virtual call, a lambda, a template and a second thread; skip and max; a capture inside `qsort` and on a
coroutine's stack; hand-made records
with bad links; the callers that tail calls leave out, with and without the option, through `nfcc` and `nfcxx`; and the fallback
to gcc. Also run once by hand, built by gcc with frame pointers: AArch64 (qemu) and i386. Not run: macOS, and
Path B's own AArch64 code.
