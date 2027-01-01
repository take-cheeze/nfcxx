# Path B's own code generator, for x86-64 (Linux, macOS and Windows), 32-bit x86, arm64 (Linux and macOS), riscv64, riscv32, C-SKY and the PSP

`tools/pathb-cg` makes the assembly for x86-64, arm64 and riscv64 Linux, x86-64 and arm64 macOS, x86-64 Windows, 32-bit x86 (real mode as well), bare-metal C-SKY and the PSP's Allegrex ([pathb-psp.md](pathb-psp.md)). `scripts/pathb-cc.rb` builds it into `build/pathb-cg` with the host's C++ compiler
(`scripts/pathb-cg.rb`) at the first compile. `tools/pathb-jit` has its sources built in, to compile in process ([pathb-jit.md](pathb-jit.md)).

It took the place of [QBE](https://c9x.me/compile/), whose fork `take-cheeze/qbe` was the submodule `3rd/qbe`: that, `scripts/setup-qbe.sh`,
`scripts/qbe-amd64.patch` and the switch `NFCXX_PATHB_CODEGEN` are gone, and older notes that name them or files of QBE mean that repository. The IL, which QBE's
documentation describes with the fork's additions, is in [docs/il](../il/il.txt), and its tests are in `tests/il`.

When pathb-cg cannot be built or cannot compile something, the compile fails with a message, and `scripts/pathb-cc.rb`
and `scripts/pathb-ssa-build` with status 98: the drivers end the build then, and do not try gcc, which would hide it (`tests/pathb-cg/no-qbe.sh`).
A script that turns IL into assembly takes the generator from
`ruby scripts/pathb-cg.rb`, which prints the path and builds it when it is missing or old: `qbe=${QBE:-$(ruby "$root/scripts/pathb-cg.rb")}`
in a shell script, `ENV["QBE"] || PathbCg.path` in Ruby. mrbbc's native builds run it through `scripts/mrbbc-codegen` ([mrbbc-pathb.md](mrbbc-pathb.md)). It takes QBE's arguments, and without `-t` it compiles for the host.

It reads QBE's IL and writes assembly text, as QBE does, so nothing around it changes: the emitter with its lowerings, the driver's
work on the text, `tools/qbe-as`. The data is written as the same text as QBE's. The text between it and the assembler costs a few milliseconds a part; feeding
`qbe-as`'s encoder directly is possible later.

`pathb-ssa-build` uses it for the targets `amd64_sysv`, `amd64_apple`, `amd64_win`, `i386`, `i386_regparm3`, `arm64`, `arm64_apple`, `rv64`, `csky`, `csky_fpu` and `mips_psp`, unless `--qbe=` or `NFCXX_QBE` names another executable with its command line (an older pathb-cg, to compare).
The assembly cache of the Rust route ([mrustc-speed.md](mrustc-speed.md), "The assembly cache") cuts its output into functions.

## What it takes

All that QBE compiles, for each target; nothing goes to QBE. What QBE's parser refuses is an error here too, with the file and the line (`parse.cpp`): unknown words,
an operand of another class than its definition, a phi that does not fit the jumps to its block, a remainder of floats, thread-local
variables or an environment on i386, and so on. An error ends the tool with status 1 and leaves no output. `--qbe=PATH`, which said what gets the rest once, is ignored.

Forms that only hand-written IL has, and what becomes of them:

- Memory of the frame beyond 1 GB in all is taken from the stack pointer at run time, as that of `alloca` is: an offset has 32 bits.
- A temporary with definitions of class `w` and of class `l` is a `w`: each definition as a long is another temporary, whose low half goes to this one.
- A temporary that is not defined on each way to its use gets a phi, with 0 for the others (`astray` in `opt.cpp`).
- A symbol where a float is read is the bits of its address.
- The block `@eh.lp` is the landing pad of all calls outside of it, for libgcc's personality routine (`__gcc_personality_v0`).
- `-U` leaves the unwind tables of a function with exception tables, which are of no use without them.

## The stages

One function at a time (`ir.h` has the data); on inputs of at least 64 KiB with at least four functions, `main.cpp`
splits top-level items with a fast scanner, parses `type`/`data`/`dbgfile` sequentially, and parses, compiles, and
emits functions in parallel across up to 8 worker threads (`-j N` or `PATHB_CG_THREADS=N` overrides), scheduled
largest-first with per-worker `Module` instances and per-function float constant pools merged in input order (O(1)
hashed lookup once a pool reaches 16 entries) so the output is byte-identical to `-j 1`. In `opt.cpp` and `slp.cpp`,
loop-only passes (`hoist`, `reduce`, `heads`, `vectorize`, `hoist_syms`, `hoist_loads`, `ivsr`) are skipped when the
function has no loops, and SLP (`straight`) bails out before `count_uses` when no block has a candidate store pair.

1. `parse.cpp`: the IL, one definition after another, a function as instructions over numbered temporaries. The classes of the operands are checked at the function's end. A `dbgloc` is no instruction: it becomes an attribute of the
   instructions after it, so `-g` cannot change the code. Neither is `rare`, which pathb-cg adds to the IL: a line of a block that says the
   block is rarely run, as one that ends in a trap is. Such a block goes behind the function's others and no value is kept in a register for it.
   Two more lines are promises of who made the IL (mrbbc's lowering, for a function's frame of registers). `own %s` says of the
   `alloc` %s that between two calls its memory is read and written only through addresses that are made from %s in this function
   (a callee may read and write all of it, and so may the collector it runs; no pointer that is loaded from memory points there).
   `dead %p, N, V` says that the N bytes (1, 2, 4 or 8) at %p are read by nothing before they are stored again, and that they
   may hold the integer V (0 when it is left out) or any value that was stored there before. It is a store of V that no pass
   counts on: it hides no earlier store and gives no later load its value.
2. `opt.cpp`: reachable blocks, dominators, loops; SSA form for temporaries with several definitions; value numbering with
   simplifications; divisions by constants; jump threading (`jumpthread`: redirects unconditional predecessors through side-effect-free `jnz` blocks whose incoming phi or integer comparison is known along the edge, updating successor phis while preserving SSA dominance and natural loops; a predecessor that makes the comparison the phi brings takes the branch itself, and one way of a predecessor's own conditional branch is redirected as a jump is, unless the branch's other way already goes there); a block that only one block jumps to is the end of that block, and a block of nothing but phis on the way to another block's phis is left out (`merge_blocks`, in turn with the jump threading up to three times: `a || (b && c)` is then compare-and-jump with no `setcc`; `tests/pathb-cg/cases/branch-on-joined.ssa`); what a loop computes from values made before it goes before it (`hoist`: sums, products,
   shifts, extensions, conversions of ints, which cannot fail; into the one block that leads to the loop); a product of the loop's
   count gets a count of its own (`reduce`: `b + (k * 48 + j) * 8` is a pointer that 384 is added to; where the count steps by a
   number, three instructions or more go for it, three such values a loop at most).
   Three steps before the threading take a flag that is only tested away. `thread_known`: a block that does nothing but branch on a
   value that a block before it has branched on already (`c = a < b; if (c) x = 20; else x = 0; if (c) ...`, or the value passed by a
   phi, read by that branch alone, to a join that tests it behind empty blocks) is left out by the block on each way of the first
   branch, which jumps to where the second one goes for it; never into a loop from outside it. `forward_joins`: an empty block whose
   phis are read once, by the phis of the block it jumps to, gives its predecessors to that block, so a flag that several tests
   clear reaches the block that tests it as the constants themselves, which the threading then follows. Neither takes a loop's
   header, a landing pad, a block of another loop or of the other kind (`rare`), or an edge that the target has already.
3. `isel.h`: selection from the end of each block to its start, with what all targets share: calls and parameters, exceptions, copies.
   `x64-isel.cpp` and `a64-isel.cpp` say what an instruction of the machine takes in (addresses, loads, immediates, comparisons) and
   which registers the ABI gives to an argument.
   On x86-64 a branch on a comparison with a number that another block made, or that has other readers, compares again instead of
   testing the comparison's value. The sign of `(a ^ s) & (b ^ s)` for `s = a + b` (or of `(a ^ s) & (a ^ b)` for `s = a - b`, or the
   same with a number taken away written as its negative added), which is how the IL asks whether a signed sum overflowed, is the
   sum's own overflow flag when the four instructions end the block and nothing else reads the three in the middle: `add; jo`. A
   function whose calls are all tail calls (the call ends its block and its result is returned or unread, no stack argument, no
   `alloc`) has no frame, as one without calls: a wrapper that adds an argument is the jump alone.
4. `regalloc.cpp`, for any `Machine` (`ir.h`: its registers, and which of them a call keeps): first which values are in registers at each point (spilling what is used furthest away, by loop depth), then
   registers in a walk over the dominator tree, with hints for calls, two-address forms and phis; moves on edges in parallel;
   slots shared by phis; constants made anew instead of spilled.
5. `emit.h`: names, the order of the blocks and the exception tables; `x64-emit.cpp` and `a64-emit.cpp`: the frame and the text.
   On x86-64 a loop without another in it, of up to 64 bytes, does not cross from one line of the cache to the next (`tight`): `.p2align 6,,SIZE-1`, by
   an estimate of its size, goes to the next line only from where it would. Otherwise a loop starts at a multiple of 16. The product of two matrices
   (35 bytes, 8 instructions, no value that waits for another) took from 3.8 to 6.5 ms by the place of its loop alone; the addresses of its data did
   not matter. Loops that wait for a chain of additions (`kdot`) or for calls do not notice.

A value of class `w` has zeros in the high half of its register when an instruction with a 32-bit result made it; `opt.cpp` drops
`extuw` on that ground (`bits`). Constants of class `w` are kept sign-extended, so one that takes the place of such a value where
it is used as a long is extended with zeros (`find` with a class).

Two `and`s with constants are one. A value that can have only one bit set (`x & 4`) and is compared with that bit is compared with 0
instead, which the selection takes as a `test` of the bit and a jump: the tests of tags and flags have this form.

The count of the zero bits below the lowest one that is set arrives as the sum of the bits of `~x & (x - 1)` where the front end has
no instruction for it (`__builtin_ctz` in C++: 20 instructions and four constants of 64 bits). On x86-64 `bitscans` (`opt.cpp`) makes
it `bsf` and a `cmov` that gives the width for 0, as the sum does; value numbering drops the `cmov` behind a branch that tested the
value against 0 (a `select` whose condition a branch decided is its operand). The sum of the bits of any other value stays, and so do
the parts of the sum that something else reads (`tests/pathb-cg/cases/bit-sum-scan.ssa`).

`%r11` and `%xmm15` are never allocated. A cycle of moves holds one value in one of them; moves between two slots of the same cycle
go through the other.

## Exceptions

The directives are QBE's (`ehpad`, `ehunwind`, ...; [pathb-zero-cost-eh.md](pathb-zero-cost-eh.md) describes them), and so is the form of the tables
(`emit.h`, `tables`). What is different is that the exception's way is an edge of the control flow graph here. `split_calls`
(`parse.cpp`) ends a block behind each call that a landing pad may follow, with an edge to the pad next to the one to the rest of
the block. Dominators, liveness and the slots then need no rules of their own: what a pad reads is live at the end of the call.

- A pad starts with nothing in registers but the exception and the selector (`MEh`: `%rax`, `%rdx`). All else that it reads has a
  slot, stored where the value was made, or is made anew (`entry` in `regalloc.cpp`).
- Moves for a pad's phis cannot go behind the call. They get a landing pad of their own, which jumps to the shared one. (They
  come from temporaries that hand-written IL defines more than once: the IL itself can have no phi with operands in a pad, as no jump leads there.)
- What only an exception leads to counts as cold: it goes to the end of the function, and does not keep values in registers.
- A call of a function that throws nothing (`ehnothrow`) has no edge and no call site. One that has to end in `std::terminate` has
  no call site either, which is how the personality routine knows.
- `DW.ref.NAME`, the pointers to the typeinfos, are defined once in a file.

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

The parts of an `alloc` in the entry block (a field of a structure) that only loads and stores of one size use, its address going nowhere
else, become temporaries first (`promote.cpp`), with phis where they are needed; a float's bits read as an integer are a `cast`. The SSA emitter's IL has few of them, but
`scripts/pathb-qbe-emit.rb`, which the other languages go through, leaves each variable in a slot: a function of the native `mrbc_rb` with
12,385 of them had a frame of 86 KB (552 bytes with QBE), and the program ran out of stack. A function that calls `setjmp` is safe because
the emitters pass the addresses of its slots to a call.

What is left of such allocs is looked at last (`frame.cpp`): a store of bytes that nothing reads any more goes, and allocs that are in use
at different times, from the first store that is read to the last read in the order of the blocks, share a place, the largest first. An
aggregate that is passed or returned by value counts as read there. Not in a function that calls `setjmp`.
`tests/mrustc/hashing.rs` went from 77 KB of text to 60 KB (QBE: 62 KB).

The value numbering (`opt.cpp`) also knows what memory holds: a load of what was just stored or loaded takes the value. It follows
blocks and joins. Into a loop goes what is known before it and nothing in the loop may write. Two symbols may be names of one object (an
alias). Stores to an object that nothing reads go.

- A load of a part of a wider value that was stored takes its bits (a shift and an extension). When the wide value is a copy of a structure
  one of whose fields was stored last, it takes that field's value. A copy (`blit`) passes on what is known of its source, and one of 1, 2, 4
  or 8 bytes is a load and a store from the start (`copies` in `promote.cpp`; not with 32-bit registers).
- A copy of a copy reads the first object: when a frame object was filled by a copy from another and is copied on, or returned, with no
  store or call in the block between, the second copy reads the first's source, and the copy between them goes when nothing else reads
  it (`forward_copies`; `tests/pathb-cg/cases/copy-of-copy.ssa`). The result object of a function that returns another's result by value
  was 18 moves of 16 bytes in scept:re's `fill_result<2>` and is 6.
- A copy of 16 to 64 bytes that were stored 8 bytes or less at a time reads them so too, not 16 at once (`Opt::parts`). A store of 16 bytes where
  the copy reads 16 is no such part: a vector that is passed by value goes to the stack whole, and its callee reads it whole (two stores
  of 8 under a load of 16 cost scept:re's scanners a fifth of their time).
- A branch on a condition that a branch before it has decided goes (`Opt::known`).
- A load of a local's slot that some of the ways to a block left a value in and others did not (a call on them may have written it)
  is read at the end of each of the others, and is the phi of them all (`Opt::forward`, `PartHeld`). It stays so down the blocks
  with one predecessor while nothing writes there. Each of the other ways must end in a jump to the block; a read on a way that
  never comes to the load is one of the function's own slot, which is always there. Blocks of two to four predecessors.

These matter beyond the instructions they save. A processor cannot forward two stores to one load: the load waits until both are in the
cache, and with a load that misses the cache before them that is long. In `tests/mrustc/bench/hash.rs` two such loads took 5 ms of 37,
which showed as samples on the instruction behind them (`perf record -e cpu-clock`), not in the instruction counts.
Against QBE that program was 7% slower, and is 3% slower now.

As a loop reads its memory once when nothing in it writes there, an atomic load has to be a `vload...` (the SSA emitter's are): a loop
that waits for another thread would not end (`tests/mrustc/spin_wait.rs`).

A store that every side of a join ends with, to one place, becomes one store behind the join, of a phi of the values
(`sink`): the load of it after the join then takes the phi, and sides that only compute are left, which may become
conditional moves. Only instructions that touch no memory and call nothing may follow the store on its side. A store that
another store to the same bytes follows on every way on, with no load that may read them, no call and no return between,
goes (`overwritten`): the lowering of a dynamic language writes each step of a chain to the same register of its frame.
A back edge ends that search. (A volatile store is a call, and stays.)

The stores to an `own` alloc wait (`Opt::delay`, after `overwritten`). A store to a known offset of it is taken from its
place and made where something may read it: before a call or another instruction that is not pure, before a load that
overlaps it (a load of all of it takes its value, and nothing is made), before a store that writes a part of it, before an
access through an address of the alloc whose offset is not known (addresses are followed through copies, additions and
phis; one that a call returned may be of any own alloc), and on the edge into a block that not all ways reach with the same
store waiting, such as a loop's head. It is never made where the place is dead first: another store writes all of it, the
function returns, or a `dead` marker follows. Where the ways to a block leave different values waiting, the value is a phi;
a way that leaves none may be a rarely run one that goes nowhere else, which then reads the place at its end. A store is
only taken from its place when every place it would be made at is in a rarely run block or right before a call of
another block (the way with the call pays for it, and no way makes the store more often than before); the others stay,
since a value that waits in a register across the function's hot code costs more than its store. So a register of a
frame that only a slow way's call reads is stored on the slow way.
A marker is dropped with what waits for its place only where the place holds a value that was stored: behind a call
that follows a store to it, which the pass makes before the call at the latest, or behind the first store to it on each
way, which then stays in its place. The collector of a callee that looks at the whole frame so finds a value the register
had, if not its last. Other markers are taken out and change nothing. Functions with landing pads are left alone.
On optcarrot's frames (mrbbc, 180 frames) this takes 1.5% of the instructions (44.13M to 43.48M a frame); most of a hot
block's stores stay, as their value is read where ways meet that are not marked rare.

A volatile store is a call in the IL, a volatile load an operation of its own (`vload...`, `Vload`): it is made once, in its place, also when
nothing uses it, no other instruction takes it as its memory operand, and what is known of the memory ends at it, so a loop that waits for
one reads its other memory again each time.

## Null checks

With `-N` (the driver's default on x86-64 Linux) `if (p == 0) pathb_check(1, 5)` goes when the processor makes the check: when each way on
from it comes to a load that is used or a store at `p` + less than 4096, or to the end of the program in another failed check, before a call or
anything else that is seen from outside (`NullChecks` in `opt.cpp`; the rule of our QBE's `nullck`). It is the last
change of the code before the selection, so that no access moves away behind it.

## x86-64 Windows

`amd64_win` is the x86-64 of Linux (`Options::win`, `Mw64`) with these differences (`docs/notes/pathb-windows.md` has the rest of the target):

- The first four arguments are in registers by their place, whatever their kind, and the caller leaves 32 bytes for them below those on the
  stack. A variadic function stores its registers there, so `va_list` is one pointer; a call of one passes a float in both registers. An
  aggregate of 1, 2, 4 or 8 bytes is a number, and of another the address of a copy is passed.
- A call keeps `rsi`, `rdi` and `xmm6` to `xmm15`, so the allocator's own SSE register is `xmm5`.
- The unwind tables are SEH's (`.seh_...`). They describe a frame whose base is a multiple of 16 bytes below `rbp`, up to 240, and no more
  than the frame has: Windows wants the frames of a stack in their order, and refuses to stop at one that is below its callee's
  (`STATUS_INVALID_UNWIND_TARGET`). No `pop` restores a register, as the unwinder takes `add`, `pop` and `ret` behind a call for the
  function's end, where it asks for no handler. The exception tables are the Itanium ones, in the function's `.seh_handlerdata`.
- A frame of 4096 bytes or more, and memory from `alloca`, is touched page by page (`___chkstk_ms`), which QBE does not do.
- An external object's address comes from `.refptr.NAME`. The jump tables are behind the function, in its section. No stack guard.

`cross.sh amd64_win` needs MinGW-w64's gcc (`win-cc.rb`) and Wine (`win-run.sh`).

## 32-bit x86

`i386` (gcc's cdecl) and `i386_regparm3` (gcc's `-mregparm=3`) go through the x86-64 selection and emitter (`Options::ia32`, `Mi32`):

- `long.cpp`, right behind the SSA form, makes two words of each long: a pair of temporaries, phis, parameters and arguments. A sum's
  carry is a comparison, a product is `mull` with the cross products, a division is a call of libgcc's function, and a shift by a constant
  is moves and shifts. Every later stage sees words only. The second word of a call's result is `Callhi`, behind the call.
- Floats, thread-local variables, landing pads and atomic operations on longs are errors, as QBE has none of them there either.
- Six registers (`%ebp` is always the frame's base) and none for the allocator itself: a move between two slots is a push and a pop, a
  cycle is `xchgl`. `%esi` and `%edi` have no byte registers, so a value whose low byte is read or written prefers the other four, and
  is exchanged with one of them for the instruction where it got none.
- An address may be a symbol, a base, a scaled index and a number at once.
- All arguments are on the stack (behind the first three words with regparm; all of them for a variadic function), an aggregate's result
  is always in memory, and the callee removes the hidden address without regparm. `%esp` is a multiple of 16 at a call.
- `-m16` adds `.code16gcc`. The code there has a limit in size, so loops are not aligned.
- No jump tables are asked for, no conditional moves, unwind tables, stack guard or position independent code.

`cross.sh i386` and `cross.sh i386_regparm3` need gcc's `-m32` but no 32-bit C library (`ia32-cc.rb`). `.text` and `.data` of
`tests/pathb-i386` with `-m16`, in bytes (`basic`, `calls`, `misc`, `volatile_bits`, `boot_like`): 845, 2,564, 741, 1,690 and 2,719 with pathb-cg, 983, 2,751,
750, 1,845 and 2,953 with QBE.

## C-SKY

`csky` is the CK803 (ABI v2, little endian, floats by libgcc), `csky_fpu` the same with an FPU for floats, whose calls pass them in
general registers all the same. [pathb-csky.md](pathb-csky.md) is about the target; here it is every value a word:

- `csky-lower.cpp` (`soften`) runs first on the SSA form. Floats become the words of their bits, and operations on them libgcc's calls,
  or an `Fpw` on two registers for the FPU's. Atomic operations and larger copies become calls; so does the address of a thread-local variable
  (`__emutls_get_address`, once a block). `long.cpp` then makes pairs of words of the longs, as for i386.
- An aggregate may be partly in registers and partly on the stack (`Place::rest`). The arguments are one array of words, the first four
  of them in `r0` to `r3`.
- There is no unaligned access: a copy uses words when both sides are known to be aligned on 4, which is what the type or the
  allocation says, else smaller pieces (`Sel::aligned`).
- `r13` is the emitter's; `r8` is the frame's only in a function where `sp` moves, and in one that calls `__builtin_setjmp` or
  `__builtin_unwind_init` (`Mcskyfp`). An exchange with a slot that is out of an instruction's reach borrows two registers on the stack.
- A comparison is the last instruction of its block (`MCmp`), as on riscv64, and knows its immediates, so that the emitter has a choice
  between `cmpnei`, `btsti` and the jumps against 0.
- Each symbol has a section of its own, as with QBE: the programs are linked with `--gc-sections`.

`cross.sh csky` and `cross.sh csky_fpu` need `CSKY_CC` and `CSKY_QEMU`; `tests/csky/run.sh` runs whole programs. The code and tables
of 49 of the cases in `tests/c` and `tests/cases` with `-Os`: 51,698 bytes, 62,426 with QBE.

## The PSP

`mips_psp` is the Allegrex under `psp-gcc`'s EABI: [pathb-psp.md](pathb-psp.md) has the calling convention, the code generator's part
(`mips-isel.cpp`, `mips-emit.cpp`; `soften` and `split_longs` as for C-SKY, with floats of single precision in the FPU's registers) and
the tests.

## arm64

- `x16` and `v31` are the allocator's own (as `%r11` and `%xmm15` are), `x17` is the emitter's for an address or a number that an
  instruction has no room for, and `x18` is the platform's.
- A call keeps 8 bytes of `v8` to `v15`: floats stay in them, values of 16 bytes do not.
- The operand that an instruction takes in is a shift or an extension of a register, a product (`madd`, `msub`), or an inverted value
  (`bic`, `orn`, `eon`). Loads and stores next to each other become pairs in the text.
- The frame is above `x29`: `x29` and `x30`, the saved registers, the values, the objects, the guard word. The outgoing arguments are
  below it.
- An aggregate of up to four floats of one size is in as many registers, another of up to 16 bytes in one or two general ones, and a
  larger one is a copy whose address is passed. What an instruction defines is two registers at most, so the registers of such a result
  are stored in its object as a part of the call (`MCallInfo::into`).
- Loads and stores have no order here (`Qbe.weak_order`), so the emitter asks for atomic ones: `aloadub`, `aloaduh`, `aloadw`, `aloadl`
  `%p` and `astoreb`, `astoreh`, `astorew`, `astorel` `%v, %p`, which are this generator's own (arm64 and rv64; to the optimizer they
  are an `Xadd`, a barrier). They are `ldar` and `stlr`. `xadd` and `cmpxchg` are loops of `ldaxr` and `stlxr`, or `ldaddal` and `casal`
  for macOS, whose processors all have them. All are sequentially consistent, whatever order was asked for; a relaxed load or store is
  a plain one. A thread fence is a call of `__pathb_fence` (`dmb ish`). What else is atomic is libatomic's. For QBE, which has no atomic
  operations and no jump tables on arm64, the emitter leaves all of them to libatomic, and writes decision trees.
- There is no vectorizer: QBE's is not used for arm64 either.
- QBE's `va_start` counts a general register as free that an aggregate too large for the rest of them has closed; this one does what
  GCC does (`tests/pathb-cg/cross.sh arm64`, the random signatures).

## arm64 macOS

`arm64_apple` is the arm64 of above (`Options::apple`) with these differences:

- The text is Mach-O's: an underscore before each name that is not quoted, local labels with `Lx`, `@page` and `@pageoff`, other sections,
  no symbol types or sizes. The exception tables reach a type through `NAME@GOT`, so there is no `DW.ref.NAME`.
- What is on the stack has its own size and alignment: a `char` takes one byte, and a structure of floats is packed. The variadic arguments
  are all there, in 8 bytes each, so `va_list` is one pointer and there is no area for the registers. An aggregate that is aligned on
  16 bytes may start at an odd register.
- The caller extends an argument of 8 or 16 bits to 32 (`sb`, `ub`, `sh`, `uh` in the IL), and the callee its result. (On Linux, AAPCS64, the function
  that takes it extends it, from the same types of its parameters: `Parser::exts`.) The SSA emitter uses
  those types there (`Qbe.param_cls`); the older one (`--emitter=mruby`) passes a `w`, which is wrong for one on the stack.
- A thread-local variable is a descriptor, and its address is what the function in there returns (`Tlv`, a call). The value numbering
  leaves one of them where one is enough.
- No stack guard, as QBE has none there.

`cross.sh arm64_apple` runs on macOS, and on Linux with clang and `tests/pathb-cg/apple-cc.rb`. That compiles the C parts for macOS, checks
that clang assembles each file as Mach-O, and then translates the assembly to ELF's terms to run it.

## x86-64 macOS

`amd64_apple` is the x86-64 of Linux in Mach-O's terms: the names, local labels, sections, thread-local variables and exception tables of
`arm64_apple` (a type is `NAME@GOTPCREL+4` there), no `endbr64`, `@plt` or stack guard. The calling convention is that of Linux.

QBE has no unwind tables there, and so no exceptions; here they are as elsewhere, but without the directives of an epilogue, and with the saved
registers after the pushes, the lowest first. Then the frame has a compact form (`__compact_unwind`), which the assembler makes from the order of
the directives without a look at the offsets.

`cross.sh amd64_apple` is as that of `arm64_apple`.

## riscv64

- A register is numbered as the machine does. `t4` and `ft11` are the allocator's own, `t6` is the emitter's, and `s0` is only used as the
  frame pointer of a function whose stack pointer moves. The registers with 2-byte loads and stores (`x8` to `x15`) are handed out first
  (`Machine::near`), which makes sqlite's `.text` 5.8% smaller.
- A value of 32 bits is held sign-extended, as the `...w` instructions leave it. `Opt::widths()` runs last: it makes each step between 32
  and 64 bits an `Ext`, and drops those of a register that has the value already.
- There are no flags. A comparison (`MCmp`) is the last instruction of its block and only holds the operands that the branch then
  compares. There are no conditional moves either, so only a choice between 0 and 1 loses its branch.
- The calling convention is lp64d: floats go in general registers when the others are used up or the argument is behind the `...`, an
  aggregate of one or two numbers with a float among them in one register each, and the second half of an aggregate may be on the stack
  while the first is in a register. A `va_list` is one pointer.
- `__builtin_return_address(0)` and `__builtin_frame_address(0)` are written in place, as there is no frame pointer to find them with.
- Atomic operations as for arm64: loads and stores between `fence`s, `amoadd.aqrl`, a loop of `lr.aqrl` and `sc.rl` (the psABI's mapping,
  so that they agree with GCC's code). There are vectors with `-V -Y` only (below).
- `tools/qbe-as` assembles it, unwind tables as well: the linker makes code shorter, so it computes the distances in them.

QBE's `rv64` has no exceptions, and stops at some functions (moves between two spill slots, for one; `sqlite3.c` is among what it does not compile).

## riscv32

`-t rv32` is RV32IM and `-t rv32i` the same without the M extension, both ILP32 with soft float; `-t rv32f` and `-t rv32d` are
RV32IM with hardware floats, ILP32F and ILP32D. All are little endian. The arch is riscv64's, whose selector and emitter have both
widths; longs become pairs of words in `split_longs`, and the floats that the FPU does not hold become words in `soften`, as for
C-SKY.

- The calls are gcc's ILP32: words in `a0` to `a7`, then the stack; a long is two words, in an even register only when it is variadic, and on
  8 bytes on the stack; an aggregate over 8 bytes is passed by the address of the caller's copy.
- ILP32F and ILP32D: a float (ILP32D: and a double) goes in `fa0` to `fa7` and comes back in `fa0`, and so do aggregates of one or two
  numbers with a float among them. A variadic float, and one that finds no float register free, goes as the words of its bits
  (`soften`). A double moves to and from two words through a slot of the frame: RV32 has no instruction between them.
- Thread-local variables are relative to `tp`, as gcc's are. Atomics are libatomic's and libgcc's calls (no A extension is used).
- `rv32i`: the products and quotients that the optimizer leaves become `__mulsi3`, `__divsi3` and the rest (`libmul`), after it has run.
- Copies of aggregates make no access wider than their alignment.
- `--obj` writes the object with `tools/qbe-as` (`--arch=riscv32`), without the compressed instructions and the relaxation marks.

### C and C++

`nfcxx --target=rv32i` (and `rv32`), and `nfcc` of the same, compile with `scripts/nfcxx-rv32.rb`; the toolchain
(`RV32_PREFIX`, default `riscv32-none-elf-`, else `riscv64-unknown-elf-` or xPack's `riscv-none-elf-` with their rv32 libraries)
gives the headers, assembles and links. `pathb-dump` reads the source as EDG's `linux_riscv32`, with the toolchain's predefined
macros in place of the front end's (`scripts/pathb-rv32.rb`). The start-up code is the toolchain's: a bare-metal newlib one leaves
`tp` unset, which `thread_local` needs. `-c` takes assembly (`.S`), which the toolchain assembles; `-MD`/`-MMD`/`-MP`/`-MF` write
dependency files with its preprocessor.

- `-mabi=ilp32f` and `ilp32d` compile for `rv32f` and `rv32d`; `-march` names the machine (`rv32imafc` and `rv32imafdc` when it is
  not given), with the M extension. A soft-float ABI takes no F or D.
- `-flto` works as on the other targets. `NFCXX_PATHB_AS=qbe-as` assembles with `tools/qbe-as`; the default is GNU `as`, which marks
  what the linker may relax.
- `std::atomic` and the `__atomic_` and `__sync_` built-ins are served by `be/nfcxx_atomic32.c`, which the driver links: each
  operation masks interrupts (`mstatus.MIE`) for its duration. That is enough for one hart in machine mode. Code that runs
  elsewhere (user mode, several harts) defines `__nfcxx_atomic_lock` and `__nfcxx_atomic_unlock` itself; the runtime's are weak.
- `long double` is binary128, and its values are computed by the functions of `be/nfcxx_ldrt.c` and libgcc.
  They need the toolchain's `libgcc` for the arch and ABI, and take their own copy of what they call from it: gcc's quad routines
  are wrong with other integer helpers linked ahead of them, as a LiteX firmware links its `compiler-rt` (gcc's own code there still
  wants `-lgcc` first).
- Several harts: build with the A extension (`-march=rv32imac`, or the rv32f and rv32d defaults). The runtime's lock is then a
  word that the harts take in turn as well as the interrupt mask, and function-local statics are made once
  (`be/nfcxx_guard32.c`). Harts that share memory without A define `__nfcxx_atomic_lock` and `__nfcxx_atomic_unlock` themselves.
  A program's startup gives each hart a stack and a thread-local block (`tp`): `tests/pathb-cg/rv32/smp` does so on qemu's virt
  machine. Exceptions and the C library's own locks on several harts are not looked at.
- On the board, `HARTS=2 CHECKS=1 NFCXX=1 CPU_VARIANT=minimal CLOCK=27 tests/veryl/litex/run.sh` adds a second CPU without
  caches and a one-bit lock to the SoC and runs `harts.cpp`, which has its own lock functions and, with `NFCXX_RV32_GUARDS`,
  the guards of local statics. A dual-core VexRiscv SMP (coherent caches, the A extension) does not fit the chip: nextpnr
  finds no placement with the L2 cache off and TLBs of 2 entries, at 83 % of the LUTs and 363 blocks of LUT RAM.
- Atomic loads that are not relaxed call the runtime, which fences.
- `CHECKS=1 NFCXX=1 tests/veryl/litex/run.sh` runs `features.cpp` on a Tang Nano 20K: atomics against a timer interrupt, `long
  double` and float arithmetic. With `CPU_TYPE=femtorv CPU_VARIANT=petitbateau` the CPU has an FPU for `float`, which rounds
  toward zero and whose division is not exactly rounded: the test has gcc's answers there.
- A toolchain whose gcc emulates thread-local storage (xPack's) does not share `thread_local` variables between its own objects and
  the ones that `nfcxx` compiles.

Inline assembly: `r`, `m`, `A`, `I`, `J`, `K`, `i` and tied operands, `%z`, `%i`, local register variables (`asm("a7")`), clobbers,
and `asm goto`. An operand of 8 bytes and a flag output are refused. As on the other targets, the statement is a call of a helper
that has the template (`Qbe.asm_block_rv32` in `scripts/pathb-ssa-qbe.rb`): the template cannot name the caller's frame or registers.

`NFCXX=1 tests/veryl/litex/run.sh` builds that script's LiteX firmware with these drivers.

`RV32_CC=riscv32-none-elf-gcc tests/pathb-cg/cross.sh rv32` (and `rv32i`, `rv32f`, `rv32d`) runs the tests under `qemu-riscv32`,
the drivers' too when the front end is built. The compiler has to have newlib and libstdc++ for the arch and ABI. CI runs all four
with xPack's toolchain (`.github/workflows/rv32.yml`).

## Loops of vectors

(`vval.cpp` is another thing: the C++ front end's GNU vectors, whose plain operations arrive as calls of helpers and become `Vec` instructions on
values before `promote`; [pathb-vectors.md](pathb-vectors.md), "Plain operations as instructions".)

`-V` (the driver's default) turns `vec.cpp` on: a counted loop that works on elements of arrays gets a loop of 16-byte vectors (SSE2) in
front of it, and the scalar loop does what is left. The head of the file has the blocks. Different from QBE's `vec.c`:

- The number of iterations is computed before the loop, so no comparison in it can overflow, and unsigned, pointer and `!=` tests work, up or
  down, with any step that is a power of two.
- The addresses are copied as they are; only their step is analysed. Two arrays of which one is written are compared as the exact
  ranges `[first, first + length)` at run time. A 32-bit index whose extension the loop's test does not vouch for (`a[2 * i + 1]`, or an unsigned one
  in a loop that counts with a sign) has its last value compared before the loop.
- The body may have branches: it becomes one line of instructions, each with the condition that it is under, and masks choose where the ways meet.

Taken:

- elements of 1, 2, 4 and 8 bytes, ints and floats. With two sizes in a loop the largest fills a vector and the others are in the low part of one:
  `char` or `short` to `int`, `int` to `double`, and back. Where no value of the loop needs more than 8 or 16 bits, the lanes have 1 or 2 bytes (below);
- add, sub, mul (of 64 bits with `-Y`, below), div of floats, and, or, xor, shifts by constants, neg, the conversions, comparisons and signed right shifts (of 64-bit ints with `-Y`),
  the index itself as a value, several inductions;
- `sqrt`, `fmin`, `fmax`, and `a < b ? a : b` of floats (below), and the smaller and larger of ints, also as `b ^ ((a ^ b) & -(a < b))`;
- the reductions add, sub, and, or, xor (of floats with `-F`), the least and the greatest of ints; also under a condition;
- a step of one element back, in a loop either way, and of two: one element of two is read, or both are read or written;
- with `-Y`, bytes at every second or third place (rgb24, a halved plane), at 8 pixels a step or more: a load shuffles the bytes it needs
  out of 8 or 16 bytes at a time (`vpshufb`), none before the first or after the last byte that the loop reads. Stores are written only when every
  byte of a step is stored, without an access of the same array in between. `tests/vectorize/stride.sh`.
- with `-Y`, loads of 4 bytes at computed places, `base[x]` with `x` computed from what the loop reads: a gather (`vpgatherdd`). The loop
  has no store, or `base` is a variable of the module that is not exported, whose size is known, and C tests that no store is in it (a place
  may be anywhere in the variable). A gather under a condition is none. `tests/vectorize/gather.sh`.

Left scalar, because the vectors would touch memory that the scalar loop does not:

- a store under a condition with SSE2, unless the other way stores at the same address too. To write the old value back is a write that another
  thread, or a page that is only read, sees (QBE does it all the same: `tri` in its `vec-if.ssa`, `fguard` in `vec-fif.ssa`). The same for a load under a condition whose address is not read in any case. `-Y` has
  `vpmaskmov` for elements of 4 and 8 bytes;
- a store at every other element (QBE writes the ones between back), and at some bytes of each two or three.

And because of a lesser worth: products and signed right shifts of 64 bits without `-Y` (two lanes are no gain), calls, loops with a second exit, an outer loop, loads of 1, 2 or 8 bytes by an index from an array, floats to unsigned.
A loop whose body has a check left (`pathb_check`) has a second exit.

**64 bits (`-Y`).** AVX2 multiplies only the low 32 bits of each 64-bit lane: `vpmuludq` without a sign, `vpmuldq` with one. `vec.cpp`
keeps a range for each 64-bit value too (`wide`: from the 32-bit values it was extended from, through sums, products, masks and shifts; all
of them where it could wrap) and takes one of the two where both factors are in its 32 bits. Other products are three of `vpmuludq`, and a
signed shift is a shift, an exclusive or and a subtraction. With `-Yq` (AVX-512 DQ and VL, at 32 bytes) those are `vpmullq` and `vpsraq`.
`tests/vectorize/wide.sh` has factors that give another result with a wrong choice.

**Lanes that are as small as the values.** C computes with `int` what pixels hold in a byte. `vec.cpp` keeps a range for each value (`Rng`): from the memory it was
loaded from, through sums, products, shifts, minima and clamps. A loop over bytes and shorts whose results are the same in 16 bits (or 8) has lanes of that size, with memory
elements that may be smaller still: 8 or 16 pixels in a vector in place of 4 or 8. A 3x3 dilation has lanes of bytes, a box blur of 16 bits. Two forms need the high half
of a product, which `pmulhw` and `pmulhuw` give: `(x * c + r) >> k` with `k` from 16 on (and `x * y` of two values of 16 bits with the same sign, with
no `r` below the high half: `tests/vectorize/mulh.c`), and a division by a constant, whose 16-bit inverse is tried
for all of the dividend's values when it is chosen. SSE2 has the smaller and larger only of unsigned bytes and signed shorts; for the other two a comparison and masks do.

**Floats.** `fpmath.cpp` runs before the other passes. A comparison of floats whose outcome the ranges of both sides say is a constant, so the check that a
float fits its integer goes away behind a clamp, and no longer is a second exit. With `-M` `sqrt`, `fmin` and `fmax` (and the `f` ones) are instructions: `sqrt` where its argument cannot be
below 0, since else it sets `errno` (`-Me`: everywhere), `fmin` and `fmax` where one argument cannot be a NaN (a converted integer, or a
quotient of finite numbers by what is never 0), which is what `minps` gives back. A module that defines one of
those names itself is compiled without `-M` (`scripts/pathb-ssa-build`).

**Overlap.** Up to 160 pairs of arrays are compared before the loop, and a loop has up to 256 accesses (a window of 11 x 11 of two planes). Accesses to one array at several distances (`x - 3` to `x + 3`) are one range.

Milliseconds for a gray 1080p frame on one thread (Ice Lake server, a shared machine), the C programs of the vision front end's compiler (`scripts/uopgen/vision/host.rb`); the pixels are the same in all columns, and gcc's options are `-O3 -march=native` with
vectors of 64 bytes:

| filter | before | now | `-mavx2` | gcc |
|---|---|---|---|---|
| `dilation` | 2.6 | 0.26 | 0.24 | 0.17 |
| box blur | 8.3 | 1.5 | 1.2 | 1.0 |
| `sobel` | 18 | 6.4 | 4.4 | 1.2 |
| `pp7` | 133 | 81 | 48 | 14 |
| `deband` | 36 | 28 | 28 | 5.6 |
| `rotate` | 33 | 29 | 29 | 7.3 |

`deband` and `rotate` read computed places, bytes, which are not gathered. Their loops also have a second exit, the check of a variable shift.

A subscript of an array has a check against its length (below), which is a second exit unless the index is shown to be in range. The image
programs (`scripts/uopgen/targets/host_image.rb`) read their tables for nfcc through a pointer, `(lut + 0)[x]` (gcc's loops of that form were half as fast): the graph says that `x` is in the
table, and then the row of table reads and arithmetic is one vector loop of gathers, instead of a loop for the places, one of `vpgatherdd`
in inline assembly and one for the arithmetic.

Measured again on 2026-12-27 on another machine (a 2.1 GHz Xeon with AVX-512, one thread, best of 1.2 s), after two changes. `lowbits`
(`opt.cpp`) takes away an extension of a byte or half that only extensions and stores as narrow look behind, which C's arithmetic on
`int16_t` leaves after each operation. And the image programs of `host_image.rb` leave their intrinsics out for nfcc, which makes a call of
each one ([pathb-vectors.md](pathb-vectors.md)):

| filter | before | now | gcc `-march=native` | gcc `-mavx2` |
|---|---|---|---|---|
| `boxblur=2` | 276 | 1.37 | 1.54 | 2.07 |
| `sobel` | 2.6 | 1.7 | 1.0 | 1.2 |
| `pp7=8` | 33 | 22 | 11 | 15 |
| `dilation` | 0.17 | 0.17 | 0.15 | 0.16 |
| `rotate=.1` | 28 | 28 | 3.6 | 5.8 |
| `deband` | 26 | 25 | 2.2 | 3.1 |

The last two read computed places in loops that stay scalar.

`boundschecks` (`opt.cpp`) takes away a check of an index or a shift count, `x >= N` without a sign, where `x` is shown to be one of
0..N-1: from the test of its loop (a counter that goes up from 0 or above), a mask, a product with a number, a narrow load, or a phi of
such values (`n < 256 ? n : 256`). `gvn` only removes a check that was made before, so a table of 1920 read in a loop to 1920 kept its
check, which is a second way out of the loop for the vectorizer. What cannot be shown stays; `tests/pathb-cg/bounds.c` runs both kinds.

The vectorizer compares two arrays in C where they could overlap, at most 32 pairs a loop. Two local arrays, or a local array and a
symbol's, need no comparison (`object`, `vec.cpp`): nothing else is known to be apart.

`slp.cpp` does the same without a loop: four stores of 4 bytes side by side, or two of 8, whose values come from the same operations of loads side by side,
constants, or one value for all. All is done at the place of the last store. Where a load stands behind one of the stores and may read what that wrote, a comparison
of the addresses chooses between the vectors and the scalar code. There has to be an operation: a mere copy would wait for the smaller
stores that made it. It is always 16 bytes, and SSE.

With `-Y` (`--avx2`) the vectors have 32 bytes (class `Y`), and the instructions are AVX2's. Only the blocks of the vector loop, the one before it (the
constants) and the one behind it (the sums) are written in VEX (`Blk::wide`), and the last of them ends with `vzeroupper`: no 32-byte value
lives longer, so the calls, returns and SSE instructions of the rest never meet a register whose high half is in use, and that code is the same
as without `-Y`. The value numbering takes no `Y` from another loop for that reason. VEX instructions have a result register of their own and
read memory at any address, so loads become operands. The frame stays aligned on 16 bytes. A loop of a known length under one 32-byte vector, or with accesses less than that
apart, gets 16-byte ones. One that turns out to have fewer iterations than a vector has lanes runs in the scalar code: there is no 16-byte loop between. There is no other effect: no fused multiply-add, no AVX outside of loops.

**AVX2 where the processor has it (`-V -Yd`).** `-Y` says that every processor the code runs on has AVX2. `-Yd` leaves that
to the run: `vec.cpp` looks at each loop twice (`Vectorizer::loop`). First with AVX2 and vectors of 32 bytes only; when that gives a
loop, its entry test also reads `__pathb_avx2`, an `int` that is not 0 where the processor has AVX2 and the system saves the registers' high
halves. Then again, without AVX2, at the scalar loop that is left: the vectors of 16 bytes come behind the wide ones, run where the
flag is 0, and take the vectors of 16 bytes that the wide loop left (`make` gives the scalar loop one way in again for that, the
block `E`, with the phis of all that comes from the wide loop). A loop that has no vectors of 32 bytes is as with `-V`. Everything
of AVX is in the wide loop's own blocks, behind the test; `fpmath.cpp`'s instructions of `-Y` (`roundsd`) are not used.
The object defines `__pathb_avx2` itself, weak and 0, so a program without a runtime links and runs the vectors of 16 bytes; mrbbc's
runtime has the strong one, set before `main` from `cpuid` and `xgetbv` (`mrbrt.c`; `MRBBC_NO_AVX2` in the environment leaves it 0).
On riscv64 `-V -Yd` is the V extension where the processor has it: every loop that `-V -Y` gives vectors tests `__pathb_rvv`
before them and is the scalar loop where it is 0 (there are no other vectors to fall back to), straight code gets none, and no
instruction of the extension is outside the tested loops. mrbbc's runtime sets the flag from the kernel's `AT_HWCAP` (`MRBBC_NO_RVV`
leaves it 0). `tests/pathb-cg/cross.sh rv64` runs random loops with the flag 0 on a processor without the extension and with 1 on
registers of 128 and 256 bits. On x86-64 it is ELF only; on the other targets `-Yd` is nothing, and with `-Y` too.

**arm64 (`-t arm64 -V`).** Advanced SIMD is part of every arm64 processor, so there `-V` alone vectorizes and nothing is tested
when the program runs. The vectorizer writes the operations it has for RVV (16 bytes of a register, `VMovx`, `VNarrow`, `VTurn`,
`VSlide`, `VMinmax`), and `a64-emit.cpp` has an instruction or two for each; a vector with fewer lanes is the low bytes of the
register, loaded and stored as `h`, `s` or `d`. A function with vectors keeps v29 and v30 for the emitter (`Ma64v`). What Advanced
SIMD has no instruction for is refused in `plan`: a load or store of each second element or under a mask (RVV's `vlse` and masked
`vle`), and a product of 64-bit lanes. Straight code (`slp.cpp`) gets no vectors on arm64, and Mach-O gets none at all (not run
by a test). `tools/qbe-as` has the encodings (`tests/qbe-as/cases-arm64/simd.s`), so `--obj` works. `tests/pathb-cg/cross.sh arm64`
runs the random loops: of 320 in each kind, 298 of the plain and 301 of the exact ones are vectorized (the same as with RVV), 137
of the mixed ones (RVV: 191). `scripts/mrbbc-codegen` passes `-V -Yd`. `tests/pathb-cg/run.sh`
runs random loops with the flag 1 and 0.

On riscv64 `-V -Y` (`--vectorize --avx2`) is the V extension, RVV 1.0; `-V` alone does nothing there. The vectorizers are the same, with vectors of 16 bytes
whatever the length of a register is (each `vsetivli` names the lanes), and what RVV has in place of SSE2's sequences: conversions between all
sizes, products of ints, comparisons of longs, the least and greatest, loads and stores under a condition, and `vlse`/`vsse` for each second
element, also of stores with nothing between them. A vector is in the `v` register with the number of the `f` register that the allocator gives it, so
a function has 29 of them: `v0` holds masks, `v1` belongs to the emitter, and `v31` to the moves. No `v` register survives a call. The emitter keeps
track of the last `vsetivli` in a block and writes the next only when lanes or sizes change. The text begins with `.option arch, +v`, so the assembler
needs no `-march`, and the program needs such a processor.

40,000 passes over 4,096 elements, seconds of processor time (the best of 60 parts, on a shared machine). QBE's columns are its `-V` and `-V -Y`, gcc's `-O2`
and `-O2 -mavx2`:

| loop | scalar | QBE | pathb-cg | gcc | QBE `-Y` | pathb-cg `-Y` | gcc `-mavx2` |
|---|---|---|---|---|---|---|---|
| `a[i] = b[i] + c[i]`, float | 0.127 | 0.127 | 0.032 | 0.039 | 0.127 | 0.016 | 0.042 |
| `a[i] += b[i] * k`, double | 0.108 | 0.127 | 0.052 | 0.051 | 0.127 | 0.030 | 0.061 |
| `s += a[i] * 3`, int | 0.105 | 0.030 | 0.035 | 0.042 | 0.014 | 0.011 | 0.042 |
| `a[i] = min(b[i], m)`, int | 0.111 | 0.145 | 0.030 | 0.043 | 0.139 | 0.015 | 0.035 |
| `a[i] = b[i] * c[i] + i`, int | 0.213 | 0.213 | 0.055 | 0.045 | 0.213 | 0.020 | 0.045 |
| `a[i] = b[i] * 0.5`, int to double | 0.116 | 0.070 | 0.060 | 0.042 | 0.069 | 0.030 | 0.042 |
| `a[i] = c[i] + m`, signed char to int | 0.099 | 0.071 | 0.029 | 0.035 | 0.071 | 0.012 | 0.035 |
| `s += u[i]`, unsigned char | 0.084 | 0.063 | 0.019 | 0.042 | 0.066 | 0.007 | 0.042 |
| `u[i] = v[i] ^ m`, unsigned char | 0.097 | 0.085 | 0.005 | 0.035 | 0.085 | 0.003 | 0.034 |
| `if (b[i] > m) a[i] = c[i]`, int | 0.148 | 0.132 | 0.148 | 0.101 | 0.149 | 0.017 | 0.132 |
| `if (b[i] > m) s += c[i]`, int | 0.112 | 0.147 | 0.097 | 0.112 | 0.138 | 0.015 | 0.111 |
| `a[i]` in 2 to 9, by `if`s, float | 0.107 | 0.085 | 0.043 | 0.065 | 0.086 | 0.022 | 0.064 |
| `s = max(s, c[i])`, int | 0.085 | 0.043 | 0.034 | 0.083 | 0.043 | 0.017 | 0.047 |
| `i` from `n - 1` to 0: `a[i] = b[i] + c[i]`, int | 0.127 | 0.127 | 0.032 | 0.041 | 0.125 | 0.015 | 0.041 |
| pairs (complex numbers), float | 0.128 | 0.127 | 0.022 | 0.032 | 0.128 | 0.019 | 0.028 |
| `a[i] = b[2 * i] + b[2 * i + 1]`, int | 0.094 | 0.063 | 0.011 | 0.018 | 0.063 | 0.007 | 0.018 |
| four statements for `i` to `i + 3`, `i += 4`, float | 0.127 | 0.127 | 0.064 | 0.013 | 0.127 | 0.064 | 0.015 |
| `a[i] = b[i] + m`, 13 at a time | 0.119 | 0.086 | 0.036 | 0.084 | 0.084 | 0.055 | 0.046 |
| the same, 6 at a time | 0.100 | 0.084 | 0.071 | 0.053 | 0.084 | 0.107 | 0.053 |

The four statements compare the addresses in each iteration, which gcc does once before the loop. The sum under a condition stays scalar without `-Y`, as `c[i]` may not be
there where the condition does not hold.

## Options

- `-G strong|all`: the guard word is below the saved registers. The objects are below it in the IL's order, the last (an array) next to it, and the spilled
  values at the bottom.
- `-n`: values move between slots without `%xmm15`; a cycle of them is resolved with pushes and pops.
- `-A`: the address of a symbol is an immediate.
- `-S`: no tail calls (`-fno-optimize-sibling-calls`).
- `-N`: null checks are left to the processor (above).
- `-z`: for size: loops are not aligned and, on x86-64, functions are aligned to 2 bytes, not 16.
- `-f`: each function in a section of its own, `.text.NAME` (ELF), for the linker's `--gc-sections`; C-SKY has them always.
- `-B`: no `endbr64` at the start of a function (x86-64), for a program that is not linked for indirect branch tracking.
- `-V`, `-Y`, `-F`: loops of vectors, of 32 bytes, with sums of floats in another order.
- `-M`, `-Me`: `sqrt`, `fmin` and `fmax` are the C library's, and may be instructions; `-Me`: `errno` does not matter.
- `-R`: a line on the standard error output for each loop: how many elements a vector has, or why it was left scalar, with the line of the source if there is a line table.
- `--obj` (or `-c`): assemble the generated assembly directly to an object file in process via `tools/qbe-as`, without writing a temporary `.s` file or spawning `qbe-as` (supported for `amd64_sysv`, `amd64_apple`, `amd64_win`, `i386`, `i386_regparm3`, `arm64`, `arm64_apple` and `rv64`; returns status 3 if `qbe-as` refuses an instruction).

What the drivers make of GCC's options, `nfcc` and `nfcxx` alike (`scripts/pathb-options.rb`; `tests/vectorize/options.sh`):

| option | `tools/pathb-cg` |
|---|---|
| `-ftree-vectorize`, `-fno-tree-vectorize` | `-V` (the default), without |
| `-mavx2`, `-mavx512*`, a `-march=` with AVX2 (`haswell`, `x86-64-v3`, `znver3`, ..., and `native` where this processor has it) | `-Y` |
| with AVX2, `-mavx512dq -mavx512vl`, or a `-march=` with them (`x86-64-v4`, `icelake-server`, `znver4`, ..., and `native`); `-mno-avx512f`, `-dq` or `-vl` against it | `-Yq` |
| the same, with `-mprefer-vector-width=512` | `-Yz`: a loop whose largest values have 8 bytes has 8 lanes, those of 8 bytes in zmm registers (`tests/vectorize/zmm.sh`) |
| the same, and AVX-512 BW | `-Yw`: also a loop of integers whose largest values have 1, 2 or 4 bytes, without reductions, gathers, mask loads and stores or reversed or strided elements, is built with 64, 32 or 16 lanes, all its vectors in zmm registers |
| `-mno-avx2`, `-mno-avx`, `-mprefer-vector-width=128` | without `-Y`; the first two also against a later `-march=` |
| `-fassociative-math` | `-F` |
| `-ffast-math`, `-funsafe-math-optimizations` | `nfcxx`: `-F`, and the first `-Me`. `nfcc` gives such a unit to gcc |
| `-fno-math-errno` | `-Me` |
| `-fno-builtin`, `-fno-builtin-sqrtf` and so on, `-ffreestanding` | no `-M` (else it is the default) |
| `-fopt-info-vec`, `-fopt-info-vec-missed`, `-fopt-info-vec-all` | `-R`: the loops that are vectorized, those that are not, both. Functions out of a cache are not listed |

A loop that stays scalar for want of an option says so: `root: line 14: loop not vectorized: a call (of sqrt, which may set errno: -fno-math-errno)`.

## Checks

`tests/pathb-cg/flags/` has the branches on a value already tested, the overflow flag and the functions that only jump away, each with the forms that have to stay (a value changed or read between, a third operand, a carry, a call whose result is used or that takes an `alloc`'s address) and a C program for the values. `tests/pathb-cg/run.sh` runs the tests of the IL (`tests/il`, which are QBE's) and `cases/` through it, and random functions (`fuzz.rb`; they throw and catch as well). What those have to print,
the C++ compiler says: `il-c.rb` writes their IL as C++, which runs on this machine, whatever the target is. It has the target's NaN and, for csky_fpu, 0 for
a denormal float. `pads.il` has the forms of the exception tables that the emitter does not write, `swap.rb` makes
values that change places far away in a frame, and input that is not the IL has to give the line. Random signatures (`abi.rb`) are compiled by it, twice, and by the C compiler, and each calls
the others' functions: scalars and structures by value, variadic or not. `PATHB_CG_FUZZ=3000 PATHB_CG_SEED=5000` runs others. A NaN's sign may differ, since the order of
the operands decides it; the random functions have no NaN but the default one.
The random loops (`loops.rb`) run with four kinds of bodies, with and without `-Y` and `-F`, against `il-c.rb`'s scalar code: one size of elements, the same with floats
that show each rounding, bodies with several sizes, branches and steps (`mixed`), and straight-line groups over arrays that overlap (`straight`). A fifth kind (`pixels`) has the arithmetic of images: neighbours, rounding shifts, divisions, clamps, and floats that become
pixels again, with `-M` and `-Me`. `cases/vec-edge.ssa`
has arrays next to pages without access, or that are only read, and indices that wrap.

`tests/pathb-cg/cross.sh arm64`, `cross.sh rv64`, `cross.sh arm64_apple`, `cross.sh amd64_apple`, `cross.sh amd64_win`, `cross.sh i386`, `cross.sh i386_regparm3`, `cross.sh csky`, `cross.sh csky_fpu` and `cross.sh mips_psp` do the same for those, on such a machine or with a cross compiler and an emulator (qemu; the PSP's is PPSSPP). `cross.sh rv64` has the random loops too, with registers of 128 and 256 bits.

Any suite can be run with it: `NFCXX_BACKEND=pathb NFCXX_PATHB_FALLBACK=error` (without the last, a failed
compile may silently be the C++ compiler's).
`tests/pathb-qbe` and `tests/pathb-eh-tables` run it themselves; `QBE=PATH` runs them with another executable.

The random functions were compared with QBE's code before, and found as many faults in QBE as in it. The fixes are in the fork (`test/shift-flags.ssa`, `ext-and-phi.ssa`,
`swap-slots.ssa`, `isel7.ssa`; `i386/slots.ssa` and `i386/ops.ssa`).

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

For arm64, `sqlite3.c` has a `.text` of 1,338,732 with pathb-cg, 1,939,144 with QBE and 1,005,392 with GCC `-O2`.
For riscv64 it has 964,340 with pathb-cg and 698,682 with GCC `-O2`; QBE does not compile it.

What QBE does and this does not is at the end of "Loops of vectors".
