# The PSP's Allegrex (`mips_psp`)

`tools/pathb-cg -t mips_psp` writes the assembly for Sony's PSP: the Allegrex, a little-endian MIPS II core with a few of
MIPS32's instructions (`seb`, `seh`, `ext`) and an FPU for single precision, under the EABI of pspdev's `psp-gcc`. Its
objects call and are called by that compiler's. `scripts/pathb-ssa-build --target=mips_psp FILE.ir` takes a 32-bit Path B
IR to it; a function that it cannot compile fails the compile, as for every target.

There is no front end for it yet: `nfcxx` and `nfcc` have no `--target=psp`. What reaches it is IR that is made for
32 bits already, which is mrbbc's (`mrbbc_lower --value=4 --pointer=4`): rpg-maker-clone's PSP player compiles its Ruby
that way, through C and `psp-gcc` so far.

## The toolchain and the emulator

- pspdev ([pspdev/pspdev](https://github.com/pspdev/pspdev), a release's `pspdev-ubuntu-latest-x86_64.tar.gz`): `psp-gcc`
  (15.2 here), whose `psp-as` assembles and whose `psp-gcc` links. Assemble with `psp-gcc -G0 -O2 -c`: `-O2` lets the
  assembler put the instruction before a jump into its delay slot where the emitter has not written the slot itself
  (below), `-G0` is the SDK's (no small data).
- PPSSPP's `ppsspp-headless` runs the programs. It goes by the name of the file (`.elf`), wants an absolute path, and
  shows what a program prints only in its log, so `tests/pathb-cg/psp-run.sh` passes the arguments, the output and the
  status through files on `host0:` (`tests/pathb-cg/psp/main.c` is the main of each test).

## The calling convention

As `psp-gcc` has it (checked against its output, and by the random signatures below):

- Eight general registers (`$4` to `$11`) and eight of the FPU (`$f12` to `$f19`), counted apart; then the stack, in
  words from its lowest address, with no room kept for the registers.
- A `float` is in an FPU register. A `double` and a `long long` are two words: in an even register and the next one, or
  on the stack at a multiple of 8. The FPU has no doubles: they are libgcc's (`__adddf3`, ...).
- An aggregate of a word or less is passed as that word (as a float if it is one `float`), one of 8 bytes that is aligned
  on 8 as such a pair. Any other is passed by its address, and the callee copies it: `soften` writes both sides.
- A result of up to 8 bytes is in `$2` and `$3` (`$f0` for a float); a larger one is written to the address that comes
  as the first argument, which is returned.
- A variadic function keeps the general registers that are left right below the arguments on the stack; its `va_list`
  is one address, which is aligned on 8 for a `double` or a `long long`.
- `$16` to `$23`, `$30` and `$f20` to `$f31` are kept by a call. The stack pointer is a multiple of 8.

## The code generator

The stages are those of C-SKY ([pathb-cg.md](pathb-cg.md), "C-SKY"), in `csky-lower.cpp`, `long.cpp`, `mips-isel.cpp` and
`mips-emit.cpp`:

- `soften` turns doubles into the words of their bits and their operations into libgcc's calls, as for C-SKY, but leaves
  the floats of single precision: they are values of class `s` in the FPU's registers (`Machine::regs[1]`), computed by
  its instructions. Conversions between a float and a signed word are the FPU's; the others are calls
  (`__fixunssfsi`, `__floatdisf`, ...). Thread-local variables are emulated (`__emutls_get_address`), atomic
  operations are calls (`__atomic_fetch_add_4`, `__sync_val_compare_and_swap_4`), which the program has to bring.
- `split_longs` makes pairs of words of the longs. The high half of a product is `mult` and `mfhi`, so a division by a
  constant is a multiplication, unlike on C-SKY.
- Numbers have 16 bits (`addiu`, `slti`; `andi`, `ori` and `xori` without a sign); an address is a register and such a
  number, or a symbol (`lui` and the access, `%hi` and `%lo`). A comparison is the last instruction of its block
  (`MCmp`): the jump is `beq` or `bne` of two registers, a jump against 0, or `slt` into `$1` and a jump.
- A comparison of floats sets the FPU's condition (`c.eq.s`, `c.olt.s`, `c.ole.s`, `c.un.s`, with the operands exchanged
  or the sense inverted): a jump reads it (`bc1t`, `bc1f`), a value takes it out of the control register (`cfc1`).
- There is no unaligned access: a copy uses words when both sides are known to be aligned on 4, as on C-SKY.
- `$1`, `$24` and `$25` are the emitter's (an address or number that is out of reach, what a jump compares, a move
  between two slots), as `$f10` and `$f11`. `$26` to `$28` are left alone. `$30` is the frame's in a function where
  `sp` moves.
- Nothing is one of the assembler's macros that take `$at` (each function is in `.set noat`). The emitter does not make
  a number or a symbol's address again in a register that still has it within a block, takes a copy of a register that
  has one of two instructions, and does not make the high half of an address again in `$1` for the next access of the
  same place: the allocator makes a constant anew at each use, which costs an instruction or two here.
- All but one run of bits (`and x, -5`) is `ins` with `$0`, as the low bits and a field are `andi` and `ext`.
- Delay slots (`slots` in `mips-emit.cpp`, over the function's text, with the registers that are alive at each label):
  1. a jump reads what the instruction before it wrote (its comparison): an earlier instruction of the block that
     nothing on the way down depends on goes behind the comparison;
  2. `if c goto A; x; goto B; A:`, an edge with one move, is `if not c goto B` as a jump that runs its slot only when
     it is taken (`beql` and the like), with `x` in the slot;
  3. the instruction before a jump, or before the call of a name, that the jump does not read is written into the
     slot, between `.set noreorder` and `.set reorder` (the assembler does that only where no label is at the
     instruction and no slot written here is near);
  4. a jump that compares and still has nothing takes the instruction behind it when that cannot fault (no load but
     from the frame, no store) and nothing reads its result where the jump goes;
  5. what is left takes a copy of the first instruction where it goes and goes behind that, a jump that compares as
     one that runs its slot only when it is taken. That saves no space, only the `nop`'s time.

  The FPU's instructions, `HI` and `LO`, and a number of two instructions are left to the assembler's `reorder`
  mode. Of the 40,711 empty slots of the world below, 5,857 are left (`psp-gcc -Os`: 4,299).
- One copy of a return that restores registers; the others jump to it.
- A small branch that only chooses a value is `movn` or `movz` (`ifconvert`, as on the machines that have conditional
  moves): by the value that is compared with 0, the `xor` of the two that are compared, or a `slt`; a side that is 0 is
  `$0`.
- Blocks that do the same and go on to the same places are one (`merge` in `opt.cpp`, for this target only): what
  differs between them, such as the number that a call takes, is a phi, when the block is longer than twice its phis.
  The ends of two blocks are cut off and merged the same way when they are longer than their phis, the longest such end
  first. A direct call stays one: blocks that call different functions are not merged. This is what a C compiler's
  cross-jumping does; mrbbc's lowering writes the same call sequence at every send of a method.
- The address of a frame slot and a number of 16 bits take no register over a call (`regalloc.cpp`): they are one
  instruction wherever they are made, where a register that a call keeps costs its store and load in the frame.
  Without that, the merged blocks' longer lives cost more than the merging saves (100 KB of the world below).
- Exception tables are as `psp-g++` writes them (the personality and the types indirect and absolute, not relative).
- No tail calls (as C-SKY), no `__builtin_return_address`, `__builtin_frame_address`,
  `__builtin_setjmp` or `__builtin_unwind_init` (refused), no inline assembly (`pathb-ssa-build` refuses an asm block).

## Tests

`tests/pathb-cg/cross.sh mips_psp`, with `psp-gcc` and `ppsspp-headless` on `PATH` (`PSP_CC`, `PSP_EMU`); it is skipped
without them:

- those of `tests/il` that take no 64-bit address (the list of `tests/il/tools/test-csky.sh`), and its C-SKY tests of
  floats, immediates, jump tables and thread-local variables;
- random functions (`fuzz.rb`), against the C++ that `il-c.rb` makes of them, as for the other targets. That runs on
  the machine of the tests, whose NaN has other bits than libgcc's and the emulator's, so for this target a float that
  is not finite becomes 0 where it is made (the driver's `find` and `fins`);
- random signatures (`abi.rb`) between the IL and `psp-gcc`'s C, both ways: scalars, narrow ones, aggregates, variadic;
- a jump table, values that change places in near and far slots (`swap.rb`), and `tests/il/csky/eh.ssa` with its C++
  driver: exceptions thrown by `psp-g++`'s code, caught and
  passed on by landing pads;
- `tests/pathb-cg/psp/small.ssa`: stores that move behind a join or are written over, conditional moves, and three ways
  that end with the same call, whose text has to have that call once and the conditional moves (the same functions with
  64-bit addresses are `cases/store-sink.ssa`, for the other targets).

1,000 random programs and 500 sets of signatures passed (`PATHB_CG_SEED=1000 PATHB_CG_FUZZ=1000`).

## mrbbc

`scripts/pathb-ssa-build --no-unwind --target=mips_psp world.ir -o world.s` compiles what `mrbbc_lower --value=4
--pointer=4` writes. Two things in that IR were new to the SSA route (`scripts/pathb-ssa.rb`, `scripts/pathb-ssa-qbe.rb`),
which until now only read the C++ front end's:

- a byte offset that is an operand, not a literal (`(offset %p %n)`, `(offset %p (const int 0))`): an index of bytes;
- a register that is read on a path that did not define it, behind a flag that says which path it was (a Float's box):
  it is a variable, as an assigned register is, whose value on the other paths is zero
  (`tests/pathb-ssa/cases/undominated_let.ir`).

The two dispatchers are tables, as for C-SKY (`scripts/pathb-csky-dispatch.rb`), and a struct of one word is a scalar
(`scalarize_word_structs`). A world of 37 MB of IR needs a deep stack in the converter under CRuby
(`ulimit -s unlimited`, `RUBY_THREAD_VM_STACK_SIZE=1073741824`), and takes 2 min 47 s (`psp-gcc -Os` on the C: 2 min 45 s),
of which the code generator itself is under 2 s (`PATHB_SSA_TIMES=1` lists the phases).

Checked by hand, not by a suite of the tree yet (`tests/mrbbc/lower/run.sh` has no such target):

- each program of `tests/mrbbc/lower` compiled both ways (this route, and `scripts/pathb-c-emit.rb` with `psp-gcc -O1`),
  linked with the runtime that `psp-gcc` compiled (`-DMRBBC_VALUE=4 -DMRBBC_NO_REGEXP=1`) and run under PPSSPP: 1,329 of
  the 1,333 print the same and end with the same status; the other 4 have flags that name a file, which that loop did
  not pass on, and were not lowered. This route's objects are 3 % smaller in all (10,446,191 bytes against 10,802,000);
- rpg-maker-clone's PSP player linked with its world compiled by this route in place of `psp-gcc`'s object: it boots
  under PPSSPP, runs the world's top level (every class and method definition), and with the repository's sample project
  (`data/maix-hello`) reaches and runs `RPG2k::Scene::Title`, with the heap of the `psp-gcc` build.

rpg-maker-clone's RPG Maker 2000/2003 world for the PSP (its size-over-speed lowering, 37 MB of IR), in bytes:

| | `.text` | read-only and initialized data | all that is loaded |
|---|---|---|---|
| `pathb-c-emit.rb`, `psp-gcc -Os` | 3,360,404 | 295,869 | 3,658,721 |
| `pathb-ssa-build --target=mips_psp --gc-data` | 3,146,144 | 306,976 | 3,455,389 |

Before the emitter filled delay slots itself and cleared bits with `ins`, the code was 3,350,092 bytes of the lowering of
that time, against `-Os`'s 3,447,100. The data was 90 KB larger than `psp-gcc`'s: the lowering writes the name of every
symbol as a string of its own beside the blob that has them all, and a C compiler drops a static object that nothing
reads, which `tools/pathb-cg` does not. `pathb-ssa-build --gc-data` leaves those out of the IL (0.8 s of the world's
167 s, of which the e-graph pass is 132 s); the lowering's text keeps them, because build scripts read the names there
(`scripts/wio/mrbbc_names.rb`, rpg-maker-clone's test for `Regexp`). What is left of the difference is that all the data
is in `.data` here, and that `psp-gcc` merges equal strings. With the default
lowering the code is larger than `-Os`'s: 13,836 bytes against 12,081 for one small program.

A later world of rpg-maker-clone (the same lowering; its C through `psp-gcc -Os` is 3,435,888 bytes of code, 3,734,813
loaded), the IL of `--gc-data` through `tools/pathb-cg` alone, in bytes of code:

| | `.text` | all that is loaded |
|---|---|---|
| as above | 3,187,684 | 3,474,421 |
| stores of both sides of a join as one behind it (`sink`) | 3,176,264 | 3,463,001 |
| conditional moves | 3,167,760 | 3,454,497 |
| a value of one bit against 0, not against the bit | 3,139,232 | 3,425,969 |
| stores that a later one writes over (`overwritten`) | 3,108,276 | 3,395,013 |
| no register over a call for a slot's address or a small number | 3,101,884 | 3,388,621 |
| blocks that do the same as one, and their ends | 3,066,764 | 3,353,501 |

That is 10.2 % less than `psp-gcc -Os` loads. Where `psp-gcc`'s function is still the smaller one (1,900 of them, by
100 KB in all) no single cause is left that stands out: it keeps fewer registers that the function has to save, and
forwards more of what was stored.
