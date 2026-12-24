# Path B's own x86-64 code generator

`tools/x64cg` can take QBE's place for x86-64 Linux: `NFCXX_PATHB_CODEGEN=x64` (`qbe`, or unset, is QBE, the default). `scripts/x64cg.rb`
builds it into `build/x64cg` with the host's C++ compiler, at the first compile that asks for it.

It reads QBE's IL and writes assembly text, as QBE does, so nothing around it changes: the emitter with its lowerings, the driver's
work on the text, `tools/qbe-as`. That also makes the fallback simple. A function it does not compile is left in the IL that it
gives to QBE (`--qbe=PATH`), together with the data, and its own text goes behind QBE's; the two parts call each other as the ABI
says. QBE is not run when nothing is left for it. The text between it and the assembler costs a few milliseconds a part; feeding
`qbe-as`'s encoder directly is possible later.

`pathb-ssa-build` uses it for the target `amd64_sysv` when `NFCXX_ASM_CACHE` is empty. The variable is part of the compile cache's key.

## What goes to QBE

- functions with exception tables (`ehpad`, `ehunwind`, ...): in exception-heavy C++, about half of them;
- variadic definitions, `vaarg`;
- conversions between floats and unsigned 64-bit integers;
- `alloc` outside of the entry block or of a size that is not constant;
- by value: aggregates that are empty, of an odd size or large;
- objects aligned on more than 16;
- everything, for another target than `amd64_sysv` and for an option of QBE's that it does not know (`-G`, `-n`, ...).

`NFCXX_X64CG=stats` prints them, with the reason, on the standard error output of the tool (which the driver shows only when it
fails). `NFCXX_X64CG=strict` makes a failure that is not such a refusal an error; without it, QBE gets that function as well.
`NFCXX_X64CG_ONLY=A,B` compiles only the functions number A+1 to B, to search for one that is wrong.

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

## Checks

`tests/pathb-x64cg/run.sh` runs QBE's own tests and `cases/` through it, and random functions (`fuzz.rb`) through both code generators,
whose programs have to print the same. `X64CG_FUZZ=3000 X64CG_SEED=5000` runs others. A NaN's sign may differ, since the order of
the operands decides it; the random functions have no NaN but the default one.

Any suite can be run with it: `NFCXX_PATHB_CODEGEN=x64 NFCXX_X64CG=strict NFCXX_PATHB_FALLBACK=error` (without the last, a failed
compile may silently be the C++ compiler's).

The random functions found as many faults in QBE as in it. The fixes are in the fork (`test/shift-flags.ssa`, `ext-and-phi.ssa`,
`swap-slots.ssa`).

## Measured

`sqlite3.c`, `-O2`, on the machine that it was written on (noisy, best of several):

| | QBE | x64cg | GCC `-O2` |
|---|---|---|---|
| code generation (CPU) | 0.89 s | 0.51 s | |
| functions compiled | all | 1,667 of 1,690 | |
| `.text` | 1,419,056 | 1,416,252 | 1,033,834 |
| a benchmark of queries | 2.36 s | 2.28 s | 1.45 s |
