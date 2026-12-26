# pathb-jit: Path B's IL to machine code in process

`tools/pathb-jit` compiles the IL that Path B writes ([docs/il](../il/il.txt)) to machine code in memory, in the calling process: `tools/pathb-cg` makes the
assembly, `tools/qbe-as` the objects, and a loader puts them into memory. It is the code generator and the assembler of a normal build, so the code is the same as
a native build's (without its `-O` extras: loops are not vectorized). There is no child process, file or `dlopen`. `lib/eval` can run snippets with it ([eval.md](eval.md), "In process").

It took the place of `tools/qbe-mir` (qbemir), which had two code generators of other projects, MIR and sljit (the submodules `3rd/mir` and `3rd/sljit`), and a translator
from the IL for each. Those, `scripts/setup-qbe-mir.sh` and the `QBEMIR_*` variables are gone.

```
ruby scripts/pathb-jit.rb        # build/pathb-jit: libpathb-jit.so, libpathb-jit.a, pathb-jit, libnfcxxld.so
build/pathb-jit/pathb-jit [--time] [--cache DIR] [--threads N] [-l LIB]... FILE.ssa... [-- ARG...]     # runs the units' main
tests/pathb-jit/all.sh           # the tests; PATHB_JIT_ARCH=aarch64 or riscv64: with that machine's cross compilers and qemu
```

The IL of a program: `NFCXX_PATHB_IL=1 nfcxx -c X.cpp -o X.ssa`. C++ needs `-l libstdc++.so.6 -l libatomic.so.1 -l build/pathb-jit/libnfcxxld.so` (long double, `__int128`).

The machines are x86-64, AArch64 and RISC-V (64 bits), all on Linux: the one that the library is built for. `CXX=riscv64-linux-gnu-g++ CC=riscv64-linux-gnu-gcc ruby
scripts/pathb-jit.rb` builds `build/pathb-jit-riscv64`.

## The library

`tools/pathb-jit/pathb-jit.h` has the interface. A `PathbJit` is a context: add units of IL text (`pathb_jit_add_il`), link once (`pathb_jit_link`), run the constructors
(`pathb_jit_init`), and take addresses (`pathb_jit_sym`). Contexts are independent, and any number of them may be used in any number of threads. An error is a message with the
unit's name and the line (`pathb_jit_error`), and the process goes on.

- A name that the units do not define is looked up with `dlsym`; two units with a local function of the same name have one each.
- `pathb_jit_fini` runs the destructors, those that the code registered with `__cxa_atexit` too, as a `dlclose` does, and `pathb_jit_free` frees the code. Both refuse when the code
  imports something that registers a handler which cannot run early (`atexit`, `on_exit`, the destructor of a `thread_local` object).
- The `.so` has the C++ runtime inside and exports `pathb_jit_*` and GDB's two names. The `.a` is one object with the same names; the host links `-ldl -lpthread`.

## How it works

1. `compile.cpp` finds where each definition of a unit begins, without reading it, and cuts the unit into parts. Up to four threads (`pathb_jit_threads`) take the parts, when there
   are 12 KB of IL for each; a small unit stays in the caller's thread. A part is read, compiled and assembled by itself: all of its types, and its own data and functions. Within a part each
   stage goes over 48 functions before the next stage starts, which keeps the stage's code in the processor's cache (a tenth of the time).
2. What the unit does not define is reached through a slot, as in position-independent code, and calls that are too far through a stub.
3. `load.cpp` puts the sections of all objects into one mapping, resolves the names (the first definition that is not weak) and applies the relocations (`reloc.cpp`); then the code becomes
   executable and read-only. The unwind tables go to the process's unwinder, so exceptions pass between the code and the host.

What Path B adds to its assembly is a comment of the IL, `# pathb-WORD ...`: `startup` (constructors and destructors), `text` (assembly), `object` (an object: the helpers of GNU vectors,
which the C++ compiler makes), `weak`, `alias`, and AArch64's `hidden-...`. The small functions that `scripts/pathb-ssa-build` appends (`pathb_check`, `__pathb_fence`, ...) are the
library's own.

### Inline asm

An inline `asm` is a function in assembly, in a `# pathb-text` comment ([inline-asm.md](inline-asm.md)). `tools/qbe-as` assembles it in process; what it refuses goes to `$CC`
(or `cc`) in a child process, as everything does with `PATHB_JIT_AS=cc`. `PATHB_JIT_DEBUG=1` says which one it was. Unlike a linker, the loader has no indirect functions (`ifunc`).

### Thread-local data

The address of a thread-local variable is the result of a call (`tls.cpp`), made once per function where all of its uses are behind it and outside of loops. Each thread gets a context's block when it
first asks, and it is freed when the thread ends, after the destructors of `thread_local` objects.

### Frame and return addresses

`__builtin_frame_address(0)` and `__builtin_return_address(0)` are calls that read the caller's frame, as in a native build. On riscv64 the code keeps no chain of frames, so
`__builtin_frame_address(1)` has no meaning there.

### Memory

Small vectors that are made and dropped took a quarter of the compile time with `malloc`. `tools/pathb-cg/alloc.cpp` has a `new` and `delete` of its own with lists of free blocks by size, without locks,
for a thread while a `cg::Heap` lives; the `pathb-cg` program uses it too. In `libpathb-jit.a` they are not there, as they would be the host's.

## macOS

On Apple silicon the same commands build and test it; the libraries keep their `.so` names. There is no x86-64 macOS target. What differs from AArch64 Linux:

- **Objects:** `tools/qbe-as` and `cc` write Mach-O. `macho.cpp` makes the ELF object of it that says the same (names without their first underscore, `__eh_frame` as `.eh_frame`,
  `__mod_init_func` as `.init_array`, macOS's relocations as AArch64 ELF's), so there is one loader, and the code cache has ELF objects there too.
- **Frames:** the compact unwind tables are for the linker, so qbe-as writes an `__eh_frame` entry for every function here. macOS 15's unwinder crashes when an exception lands in code
  that was registered with `__register_frame` and has no Mach-O header, so `frames.cpp` answers the unwinder's lookups (`__unw_add_find_dynamic_unwind_sections`) with the tables and a
  header. Before macOS 14, which lacks that, it is `__register_frame` (not tested).
- **Thread-local data** has no descriptors (`cg::Options::plain`): it is reached by the call above, as on Linux.
- **Calls** follow Apple's convention: arguments on the stack take their own size, and variadic ones are all on the stack.
- **Inline asm** has Mach-O syntax.
- **Memory:** the library there has the process's `new` and `delete`, not `alloc.cpp`'s: libc++ is a library of its own, which would free with its `delete` what code inlined in
  this one took with ours. (On Linux the C++ library is inside.) The `pathb-jit` program has `alloc.cpp`'s, which all of its process uses then.

Not there: data that holds an address in 32 bits (a process has no memory in the first 4 GB), a difference of symbols whose second one is in another section, a debugger's view of the code (LLDB
does not read ELF objects there), line numbers, and a hardened runtime (untried: it would need the entitlement `allow-unsigned-executable-memory`).

`PATHB_JIT_ARCH=aarch64 PATHB_JIT_MACHO=1 tests/pathb-jit/all.sh` runs the suites with macOS's objects and calling convention on Linux, with AArch64's cross compiler, clang and qemu. The code under
`__APPLE__` (the unwinder, the C++ runtime) runs in CI's macOS job only.

## Code cache

`pathb_jit_cache(j, DIR)` keeps the objects of a context in one file, named by a hash of the units and of the library's build. It is checked against damage, and read, loaded and relocated instead
of compiling; a file is written under another name and renamed. The directory stays within `PATHB_JIT_CACHE_MAX` bytes (with `K`, `M` or `G`; 256M by default, 0 for no bound): a write
that goes past it removes the files that were used least recently, down to three quarters. `pathb-jit --cache-trim DIR` does it by hand.

## Debuggers

GDB's JIT interface gets the objects with their addresses, when the process is traced at the link or with `PATHB_JIT_GDB=1`: names in backtraces, breakpoints by name, the call frame information of inline
asm, and lines (`NFCXX_IR_LOC=1 nfcxx -g`, `pathb-ssa-build --debug-lines`). `PATHB_JIT_GDB=0` turns it off. `PATHB_JIT_DUMP=1` prints the assembly.

## Cost

x86-64, 4 cores, ms; the best of 80 to 150 rounds of a new context, its link and its release (MIR: 12). `big.ssa` is 500 small functions (360 KB of IL), `eh.ssa` the 372
functions of `tests/pathb-ir/eh_libstdcxx_throw` (400 KB), "one function" is `$kdot` alone. qbemir's columns are its last version's, which compiled in one thread; sljit's code had
counters by default, so that MIR could compile the hot functions again.

| compile | pathb-jit | with 2 threads | with 1 thread | sljit | sljit with counters | MIR `-O0` | MIR `-O2` |
|---|---:|---:|---:|---:|---:|---:|---:|
| `big.ssa` | 4.5 | 8.0 | 13.4 | 3.8 | 5.4 | 41 | 91 |
| `eh.ssa` | 4.0 | 6.7 | 11.7 | 5.2 | 6.2 | 33 | 66 |
| one function | 0.05 | 0.05 | 0.05 | 0.07 | | 0.21 | 0.29 |
| `big.ssa` from the cache | 0.24 | | | 0.51 | | | |
| `eh.ssa` from the cache | 0.40 | | | 0.78 | | | |

One thread alone needs 2.3 to 3.5 times sljit's time, which allocated registers in one pass and optimized nothing, and less than MIR at any level.
Where one thread's time goes (ms a unit, `big.ssa` and `eh.ssa`): reading the IL 2.1 and 2.2, SSA 0.7 and 1.0, the optimizer 1.0 and 1.0, instruction selection 0.9 and 0.8,
register allocation 3.9 and 2.9, writing the assembly 0.8 and 0.7, the assembler 1.9 and 2.7. Half a millisecond more was the system's: a block of more than 8 KB was
malloc's, which maps and unmaps the large ones (the text, the object, a section's bytes) each time; a thread keeps the last ones it freed now (`alloc.cpp`). No function has more than 5% of the instructions (callgrind). The assembler
keeps the bytes of each instruction line that names no symbol, by the line's text (`Asm::instruction`): a unit has a few hundred different ones, so nine in ten lines are
not parsed. The text between the two is still a quarter of the time, but little of that is the text as such. Handing the assembler instructions without text was tried (the emitter's
pieces noting a name and operands as they print, a session of the assembler that takes them, and the bytes kept by name and operands): the objects were the same, and a unit
took 13.2 ms where the text takes 12.4. A repeated line costs about 55 ns to write and 40 ns to find, and operands as data cost as much to pass, compare and encode. Of the
assembler's 2.5 ms, the lines that are found again are a quarter; the rest is writing the object (0.8 ms), the directives (unwind information above all) and the lines that
name a symbol (jumps and calls), each of which can get a short path of its own in the assembler, as a byte of data on a line has.

`big.ssa` is all loops over arrays, which `hoist` and `reduce` (`opt.cpp`) work on: 1.7 ms of its 13.4 are theirs. For that, the product of two 48x48 matrices of
doubles (`kmatmul` of `tests/pathb-jit/host/kernels.ssa`, 100 times) runs in 6.5 ms where it took 8.2, which is what MIR `-O2` took. `eh.ssa` has few such loops and takes what it took.

qbemir could compile a function at its first call, and compile sljit's hot functions again with MIR. Here all of a unit is compiled at the link, once.
