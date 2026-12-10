# ELVM: C and C++ to EIR

[ELVM](https://github.com/shinh/elvm) (shinh's Esoteric Language VM) is a small IR, EIR, with translators to some
60 targets: Brainfuck, Whitespace, Befunge, Unlambda, sed, TeX, Vim script, C, JavaScript, and others. Its own
front end is a port of 8cc that compiles a C subset with `sizeof(int) == 1`. `scripts/pathb-eir-emit.rb` gives it
nfcxx's front end instead: a C or C++ program is lowered to Path B IR (`docs/notes/pathb-stage2.md`) and emitted as EIR,
with the C++ layout and integer semantics of x86-64 Linux kept exactly.

```
scripts/elvm-build.rb prog.cpp -o prog.eir                 # C++ (or C) -> Path B IR -> EIR, linked with lib/elvm/elvm_rt.c
build/elvm/eir-run prog.eir                                # the repository's EIR interpreter (tests/elvm/run.sh builds it)
ELVM_ELC=.../elvm/out/elc scripts/elvm-build.rb --elvm-target bf prog.cpp -o prog.bf   # then any ELVM back end
tests/elvm/run.sh                                          # tests/elvm/*.cpp and *.c
ELVM_SUITES="tests/cases tests/wasm" tests/elvm/run.sh      # plus the EXPECT programs of those suites
```

## The machine EIR offers

Six registers (A, B, C, D, SP, BP) of one word, unsigned words of at least 24 bits on most back ends, word-addressed
memory of 2^24 words, `mov add sub load store`, compare-and-jump, compare-to-0/1, `putc`, `getc` (0 at the end of the
input), `exit` (no status), and nothing else: no multiply, divide, shift, bitwise operation, carry flag or call
instruction. Code is not in memory; a label's value is the number of its basic block, and `jmp REG` jumps to such a
value. Execution starts at the label `main`.

## Representation

**One cell per byte.** Every byte of the C++ program is a memory cell that holds 0..255. The IR's LP64 layout is kept
as it is: struct offsets, `sizeof`, pointer arithmetic, unions, `memcpy` of objects, the bytes of a `long long`, all as
on x86-64. A pointer is the 8-byte little-endian value of a cell address (addresses fit in the low 3 bytes).

The alternative, a value per word, is what ELVM's 8cc does (`char`, `int`, `long` and pointers are all one 24-bit
word). It is faster, but a 32- or 64-bit integer does not fit, so C++'s integer semantics (wrapping at 2^32, 64-bit
`long`, `uint8_t` arithmetic, byte access to an object) would change. Byte cells keep them exact.

**Arithmetic in helper routines.** Each integer operation of the IR is a call of a hand-written EIR routine
(`rt_add`, `rt_sub`, `rt_mul`, `rt_udiv`/`rt_sdiv`, `rt_shl`/`rt_shr`, `rt_and`/`rt_or`/`rt_xor`, `rt_cmpu`/`rt_cmps`,
`rt_ext`, ...) on cell groups of the operation's width: addition with a carry per byte, multiplication by columns of
byte products (an 8x8-bit product is eight shift-and-add steps), division by restoring long division one bit at a
time, AND/OR/XOR by taking each byte apart into bits with compares. The emitter passes the cell addresses of the
operands in fixed cells (1..4 and 12..14). A pointer becomes a cell address (`rt_b2w`, a few dozen steps) for each
load or store through it; a slot or a static object is addressed directly.

The cost is speed: a 64-bit division is a few thousand EIR steps, a 32-bit add a few dozen. ELVM's slow targets
(Brainfuck, Unlambda) were already slow; this is a constant factor on top.

**Registers and frames.** An IR register (`%N`) is a group of cells in its function's frame. A call reserves 8 cells per
argument below SP (aggregates are passed by address, as the IR passes them), rounded up to 16, pushes the label of the
return point and jumps. The callee pushes BP, sets BP = SP and reserves its frame: the return label is at BP + 1, the
argument cells at BP + 2 + 8i (a parameter register lives there), slots and registers below BP. SP is 16-aligned at
every call, so BP is 14 modulo 16 in every frame, and the emitter places each slot so that its address has the slot's
alignment (a program that checks `alignof` of a local sees what it would on x86-64). The result comes back in the cells
16..23. `alloca` and the unlowered VLA form lower SP and align it down to 16.

**Function pointers.** A function's value is the address of its cell in a table in the static data that holds its
label. A call through a pointer loads the label from that cell and jumps. Function pointers are therefore ordinary
data addresses that fit in a pointer, compare and convert like any other, and live in static initializers.

**Static data** starts at cell 128 (below it are the fixed cells of the calling convention and the helpers): the reached
globals and string literals at their alignment, then the function table, then a pool of the constants the code uses.
The heap starts after the data, the stack grows down from cell 16777200.

**Linking.** The emitter takes several IR files and links them: names with internal linkage are made unique per file,
COMDAT (`weak`) definitions are merged, aliases are followed, and a weak reference to a function or object nothing
defines is null. Only what `main`, the constructors and the destructors reach is emitted, so a header's unused inline
functions are never looked at. A call of a function that no file defines is refused, with its name.

**Checked operations.** Division by zero, `INT_MIN / -1`, a shift count out of range, `bounds`, `nonnull`,
`unreachable` and `trap` print `trap: KIND` (div0, overflow, shift, bounds, null, unreachable, trap) and stop.

**Exceptions.** EIR cannot unwind a frame it did not plan for, and this first step does not: the landing pads are
neither emitted nor followed, and `__cxa_throw` prints `trap: exception` and stops. A `try` whose body does not throw
runs as written.

## The runtime

`lib/elvm/elvm_rt.c` is the C library subset, written in C without headers and lowered to IR by the same front end
(`scripts/elvm-build.rb` caches it in `build/elvm/elvm_rt.ir`): `printf` and its relatives (`%d %i %u %x %X %o %c %s %p`
with flags, widths, precisions and the length modifiers; no floating point conversion), `puts`, `putchar`,
`getchar`, `fwrite`, `malloc`/`free`/`calloc`/`realloc` (a bump allocator with a free list), `memcpy` and the string
functions, `exit`, `atexit`, `__cxa_atexit`, `abort`, `__assert_fail`, `strtol`/`atoi`, operator `new` and `delete`
(the aligned forms too), the guards of function-local statics, the RTTI classes' vtable objects, EDG's VLA runtime
(`__vla_alloc`, `__vla_dealloc`), and the GCC `__atomic_*` functions of 1, 2, 4 and 8 bytes (one thread: plain
accesses). It reaches the machine through built-ins the emitter expands inline: `__elvm_putc`, `__elvm_getc`,
`__elvm_exit`, `__elvm_heap_base`, `__elvm_print_exit`, `__elvm_dtors`. The entry calls the constructors, `main(1,
{"elvm", NULL})`, then `__elvm_finish`, which runs the `atexit` handlers and the destructor functions, prints
`exit N` under `--print-exit` (ELVM has no exit status; the tests read this line) and exits.

## The reference interpreter

`tools/eir-run/eir-run.c` is an EIR interpreter written from ELVM.md's description of the format (not from ELVM's
sources), so that the tests run without an ELVM checkout: words of 24 bits (`--word-bits` for others), 2^24 cells,
a step limit (`--steps`) against hangs. It reads the subset of EIR that the emitter writes and that ELVM's parser
accepts (`.text`, `.data`, `.long`, `.string`, labels, `#` comments, the 21 instructions). `ELVM_ELI` runs the tests on
ELVM's own `eli` instead, and `ELVM_ELC` with `ELVM_TARGET=c` also takes each program through ELVM's C back end. Neither
was run when this was written (building ELVM was not possible in that environment), so the EIR has been checked against
ELVM's parser by reading it (`ir/ir.c`: identifiers of at most 63 characters, `main` as the entry, data laid out from
address 0 in source order, text labels starting basic blocks), not by running it.

## Results

`tests/elvm/run.sh`: 8 programs (printf, 64-bit arithmetic at the limits, virtual functions with `new`/`delete` and
templates, recursion, `switch`, `goto`, function pointers, variadic functions, a VLA, bit-fields, `getchar` with
`malloc`/`realloc`, a C17 program, a division-by-zero trap, a refusal), all pass on `eir-run`.

`ELVM_SUITES="tests/cases tests/wasm"`: every `// EXPECT: N` program of the two suites that the emitter accepts gives
g++'s result, except the three `tests/cases` programs that throw an exception (they stop with `trap: exception`, as
above). The ones refused use floating point, need a function the runtime lacks (`fclose`, `ldexp`, `strcoll`,
`std::thread`, `__cxa_bad_cast`, `raise`, ...), a typeinfo object of the C++ runtime (`_ZTIi`), an `ifunc`, or a host
import (`tests/wasm/calls.cpp`); the three `reflection_*` cases need `-freflection`, which the suite does not pass.

## Not done (the next steps, each refused by name)

- **Floating point.** Every float operation, conversion and register is refused. The plan: lower them to calls of a
  soft-float library in the runtime (written in C over the integer bit patterns, like the rest), and give `printf` its
  `%f %e %g`.
- **Exceptions.** A throw needs the frames between it and the handler: each function with landing pads would register
  its frame and its current `eh-state` in a chain, and `__cxa_throw` would walk the chain, match the typeinfo against
  each pad's clauses (`eh-types`, the action chain), restore SP and BP and jump to the pad.
- **The C++ runtime's objects**: typeinfo of the fundamental types (`_ZTIi`), `std::exception`'s vtable, and the rest of
  libstdc++'s out-of-line functions a program calls (`std::__throw_length_error`, `std::thread`, ...).
- **Speed**: shifts by a constant as byte moves, comparisons and additions inline for 1- and 4-byte values, and
  keeping a pointer's word next to its bytes so that a load through it needs no conversion.
- **mruby**: the emitter runs under CRuby through `scripts/mrb.rb`; it has not been run on mruby.
