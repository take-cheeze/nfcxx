# Path B's own x86-64 code generator

`tools/pathb-cg` makes the assembly for x86-64 Linux. `scripts/pathb-cc.rb` builds it into `build/pathb-cg` with the host's C++ compiler
(`scripts/pathb-cg.rb`) at the first compile, and uses QBE when it cannot be built, for the targets it does not have, and for
`--avx2`. `NFCXX_PATHB_CODEGEN=qbe` is QBE, `=own` insists on this one.

It reads QBE's IL and writes assembly text, as QBE does, so nothing around it changes: the emitter with its lowerings, the driver's
work on the text, `tools/qbe-as`. That also makes the fallback simple. A function it does not compile is left in the IL that it
gives to QBE (`--qbe=PATH`), and its own text goes behind QBE's; the two parts call each other as the ABI
says. QBE is not run when nothing is left for it, and the driver does not ask for its binary then. The data is written here, as the same text as QBE's. The text between it and the assembler costs a few milliseconds a part; feeding
`qbe-as`'s encoder directly is possible later.

`pathb-ssa-build` uses it for the target `amd64_sysv` when `NFCXX_ASM_CACHE` is empty. The variable is part of the compile cache's key.

## What goes to QBE

- objects larger than 2 GB;
- a few forms that only hand-written IL has, such as a phi in a landing pad or a remainder of floats;
- everything, for another target than `amd64_sysv` and for an option of QBE's that it does not know (`-m16`, `-d`).

`NFCXX_PATHB_CG=stats` prints them, with the reason, on the standard error output of the tool (which the driver shows only when it
fails). `NFCXX_PATHB_CG=strict` makes a failure that is not such a refusal an error; without it, QBE gets that function as well.
`NFCXX_PATHB_CG_ONLY=A,B` compiles only the functions number A+1 to B, to search for one that is wrong.

## The stages

One function at a time (`ir.h` has the data):

1. `parse.cpp`: the IL into instructions over numbered temporaries. A `dbgloc` is no instruction: it becomes an attribute of the
   instructions after it, so `-g` cannot change the code.
2. `opt.cpp`: reachable blocks, dominators, loops; SSA form for temporaries with several definitions; value numbering with
   simplifications; divisions by constants.
3. `isel.cpp`: selection from the end of each block to its start, which folds addresses, loads, immediates and comparisons into
   what uses them, and calls and parameters by the System V ABI.
4. `regalloc.cpp`: first which values are in registers at each point (spilling what is used furthest away, by loop depth), then
   registers in a walk over the dominator tree, with hints for calls, two-address forms and phis; moves on edges in parallel;
   slots shared by phis; constants made anew instead of spilled.
5. `emit.cpp`: the frame, the order of the blocks, the text.

A value of class `w` has zeros in the high half of its register when an instruction with a 32-bit result made it; `opt.cpp` drops
`extuw` on that ground (`bits`). Constants of class `w` are kept sign-extended, so one that takes the place of such a value where
it is used as a long is extended with zeros (`find` with a class).

`%r11` and `%xmm15` are never allocated. A cycle of moves holds one value in one of them; moves between two slots of the same cycle
go through the other.

## Exceptions

The directives are QBE's (`ehpad`, `ehunwind`, ...; `3rd/qbe/parse.c` describes them), and so is the form of the tables
(`emit.cpp`, `tables`). What is different is that the exception's way is an edge of the control flow graph here. `split_calls`
(`parse.cpp`) ends a block behind each call that a landing pad may follow, with an edge to the pad next to the one to the rest of
the block. Dominators, liveness and the slots then need no rules of their own: what a pad reads is live at the end of the call.

- A pad starts with nothing in registers but the exception and the selector (`MEh`: `%rax`, `%rdx`). All else that it reads has a
  slot, stored where the value was made, or is made anew (`entry` in `regalloc.cpp`).
- Moves for a pad's phis cannot go behind the call. They get a landing pad of their own, which jumps to the shared one. (They
  come from temporaries that hand-written IL defines more than once; a phi that the IL has in a pad itself is refused.)
- What only an exception leads to counts as cold: it goes to the end of the function, and does not keep values in registers.
- A call of a function that throws nothing (`ehnothrow`) has no edge and no call site. One that has to end in `std::terminate` has
  no call site either, which is how the personality routine knows.
- `DW.ref.NAME`, the pointers to the typeinfos, are defined once in a file: by QBE if its part has them, else here.

## Variadic functions, `alloca`, `setjmp`

- `vaarg` is expanded when the IL is read (`parse.cpp`), into the two ways of the ABI: the save area while the offset is in it, or
  the caller's stack. So are the conversions between floats and unsigned 64-bit integers, as sequences of signed ones.
- The save area of a variadic function is an object of its frame. The prologue stores the registers that no named parameter has,
  the SSE ones only if `%al` says that there are any.
- An `alloc` of a constant size that runs once at most (in the entry block, or in a block that only it leads to) is an object of
  the frame. Any other moves `%rsp`. The outgoing arguments stay at the bottom, so its result is above them, and such a function
  restores its registers from the frame rather than with `pop`.
- A structure of an odd size is loaded into a register with two loads that overlap, which read nothing behind its end. (QBE reads
  the whole 8 bytes.)
- In a function that calls `setjmp` or another one that returns twice, no two values or objects share a slot: the second return
  reads what the code behind the first one has no more use for.

## Memory

The value numbering (`opt.cpp`) also knows what memory holds: a load of what was just stored or loaded takes the value. It follows
blocks and joins, not loops. Two symbols may be names of one object (an alias). Stores to an object that nothing reads go.

A volatile store is a call in the IL, a volatile load an operation of its own (`vload...`, `Vload`): it is made once, in its place, also when
nothing uses it, no other instruction takes it as its memory operand, and what is known of the memory ends at it, so a loop that waits for
one reads its other memory again each time.

## Null checks

With `-N` (the driver's default on x86-64 Linux) `if (p == 0) pathb_check(1, 5)` goes when the processor makes the check: when each way on
from it comes to a load that is used or a store at `p` + less than 4096, or to the end of the program in another failed check, before a call or
anything else that is seen from outside (`NullChecks` in `opt.cpp`; the rule of QBE's `nullck`, `scripts/qbe-amd64.patch`). It is the last
change of the code before the selection, so that no access moves away behind it.

## Loops of vectors

`-V` (the driver's default) turns `vec.cpp` on: a counted loop whose body is one line of blocks (after the small branches have become
conditional moves) and works on elements of arrays gets a loop of 16-byte vectors (SSE2) in front of it, and the scalar loop does what
is left. The head of the file has the blocks. Different from QBE's `vec.c`:

- The number of iterations is computed before the loop, so no comparison in it can overflow, and unsigned, pointer and `!=` tests work.
- The addresses are copied as they are; only their step is analysed. Two arrays of which one is written are compared as the exact
  ranges `[first, first + length)` at run time.
- A choice between two values is a mask, whether it was a branch or a comparison used as a number.

Taken: `w`, `l`, `s` and `d` elements, all of one size; add, sub, mul (not `l`), div of floats, and, or, xor, shifts by constants, neg,
comparisons of `w`, the index itself as a value, several inductions, and the reductions add, sub, and, or, xor (of floats with `-F`).

What QBE has and this has not: 32-byte vectors (`-Y`), straight-line code as vectors (SLP), loops that count down, steps of two elements,
stores under a condition, and elements of two sizes (`int` to `double`). Those stay scalar.

40,000 passes over 4,096 elements, seconds (best of several):

| loop | scalar | QBE | pathb-cg | gcc -O2 |
|---|---|---|---|---|
| `a[i] = b[i] + c[i]`, float | 0.068 | 0.024 | 0.012 | 0.040 |
| `a[i] += b[i] * k`, double | 0.079 | 0.049 | 0.027 | 0.045 |
| `s += a[i] * 3`, int | 0.084 | 0.031 | 0.030 | (closed form) |
| `a[i] = min(b[i], m)`, int | 0.057 | 0.050 | 0.015 | 0.043 |

## Options

- `-G strong|all`: the guard word is below the saved registers. The objects are below it in the IL's order, the last (an array) next to it, and the spilled
  values at the bottom.
- `-n`: values move between slots without `%xmm15`; a cycle of them is resolved with pushes and pops.
- `-A`: the address of a symbol is an immediate.
- `-S`: no tail calls (`-fno-optimize-sibling-calls`).
- `-N`: null checks are left to the processor (above).

## Checks

`tests/pathb-cg/run.sh` runs QBE's own tests and `cases/` through it, and random functions (`fuzz.rb`; they throw and catch as well) through both code generators,
whose programs have to print the same. Random signatures (`abi.rb`) are compiled by it, by QBE and by the C compiler, and each calls
the others' functions: scalars and structures by value, variadic or not. `PATHB_CG_FUZZ=3000 PATHB_CG_SEED=5000` runs others. A NaN's sign may differ, since the order of
the operands decides it; the random functions have no NaN but the default one.

Any suite can be run with it: `NFCXX_PATHB_CODEGEN=own NFCXX_PATHB_CG=strict NFCXX_PATHB_FALLBACK=error` (without the last, a failed
compile may silently be the C++ compiler's).
`tests/pathb-qbe` and `tests/pathb-eh-tables` run `$QBE` themselves: there, `QBE` has to be a script that runs `pathb-cg --qbe=/bin/false "$@"`,
which also shows that QBE has no part in it.

The random functions found as many faults in QBE as in it. The fixes are in the fork (`test/shift-flags.ssa`, `ext-and-phi.ssa`,
`swap-slots.ssa`, `isel7.ssa`).

## Measured

`sqlite3.c`, `-O2`, on the machine that it was written on (noisy, best of several):

| | QBE | pathb-cg | GCC `-O2` |
|---|---|---|---|
| code generation (CPU) | 0.89 s | 0.51 s | |
| functions compiled | all | all (1,690) | |
| `.text` | 1,419,056 | 1,331,860 | 1,033,834 |
| a benchmark of queries | 2.39 s | 2.21 s | 1.50 s |

19 C++ programs of `tests/pathb-qbe/cases` that throw a lot or use the standard library's containers (854 functions, all compiled):
`.text` 198,418 with QBE and 196,476 with pathb-cg.

What QBE does and this does not is at the end of "Loops of vectors".
