# GNU extended inline assembly (qbe backend)

QBE has no inline-assembly construct, so the IL cannot carry a `__asm__` block the way GCC's or LLVM's IR can. cproc
lowers each statement-level `__asm__` the way Cranelift's rustc backend (`rustc_codegen_cranelift`) does: the asm becomes
an **out-of-line thunk** emitted as assembly text, and the call site passes a pointer to a stack slot carrying the
operand values. The thunk owns register allocation — it loads the inputs from the slot into the registers the
constraints ask for, runs the template, and stores the outputs back — so the QBE IL only ever sees an ordinary call.

This is the `funcasm` function in cproc's `qbe.c` (a commit of the fork, `3rd/cproc`).
`scripts/qbe-cc` passes `-a FILE`; cproc writes the thunks there and the script appends them to the assembly, after the
weak-symbol pass, as local functions.

## Pipeline

```
C with __asm__  ->  cproc  ->  QBE IL (a call to nfcxx_asm_thunk.N)  +  thunk.s (the thunk body)
                                   |                                        |
                                 qbe                                        |
                                   v                                        v
                                out.s  <------------------ appended -------- +   ->  cc -c
```

A statement `asm("addq %2, %0" : "=r"(r) : "0"(a), "r"(b))` becomes, at the call site:

```
%slot =l alloc8 16          # one 8-byte cell per register operand
storel %a, %slot            # tied input seeds the output's cell
%p =l add %slot, 8
storel %b, %p
call $nfcxx_asm_thunk.0(l %slot)
%r =l loadl %slot           # read the output back
```

and the thunk:

```
nfcxx_asm_thunk.0:
	pushq %rbx               # a callee-saved register holds the slot pointer; %rsp is 16-aligned again
	movq  %rdi, %rbx
	movq  0(%rbx), %rax      # load fed operands
	movq  8(%rbx), %rcx
	addq %rcx, %rax          # the template, operands substituted
	movq  %rax, 0(%rbx)      # store outputs back
	popq  %rbx
	ret
```

The slot pointer lives in a callee-saved register (rbx, then r12–r15) so the template may clobber anything caller-saved;
the call already tells QBE that caller-saved registers and memory are clobbered. A callee-saved register the asm clobbers
(or a callee-saved fixed operand) is push/popped in the thunk, and with an even number of pushes 8 bytes more keep %rsp
16-aligned for a call in the template. An operand the constraint leaves to the compiler takes a caller-saved register,
or, when the asm clobbers them all (the kernel's `call_on_stack()`, which calls a function from the template), a
callee-saved one the thunk preserves. Early-clobber (`&`) is automatically satisfied, since every operand has its own
register and the values round-trip through the slot.

## Supported (x86_64 only, and i386)

- `__asm__` / `asm`, with or without `volatile` (every lowered asm is a call, which QBE never reorders or removes).
- Output constraints `=r`, `+r`; input `r`; tied operands (`"0"`–`"9"`).
- Fixed general registers: `a` `b` `c` `d` `S` `D` (rax, rbx, rcx, rdx, rsi, rdi).
- Immediate inputs `i` / `n` (integer constant expressions).
- Symbolic operands `%[name]`; operand modifiers `%b %w %k %q` (byte/word/long/quad register names), `%c`/`%n`
  (bare / negated immediate), and `%=` (a unique number per expansion).
- Clobbers: `"memory"` and `"cc"` (no-ops — the call is already a full barrier), and named general registers.
- Scalar operands up to 8 bytes in registers; a tied input wider than its output is loaded whole (the kernel's
  `put_user` ties a pointer to an `int` output).
- Memory operands `m`, `o`, `V`: the slot carries the object's address, the thunk loads it into a register, and `%N`
  is `(reg)`, so the asm reads and writes the object itself (an array is the array, not its decayed pointer; a large
  struct is fine: only the address moves). Nothing is copied back.
- Multiple alternatives in one operand (`rm`, `ir`, `qm`, `g`, `Ir`, `er`, ...): the first `,` alternative, and within
  it the choice gcc makes -- an immediate when the operand is a constant that one of the immediate letters accepts
  (the ranges of `I J K L M N e Z` are checked), otherwise a register when a register letter is present, otherwise
  memory.
- Symbol addresses as immediates: `"i"(&x)`, `"i"(func)`, `"i"(&s.member)`, `"i"(&a[2])` expand to `$sym+off`
  (`%c`/`%P`: `sym+off`; `%a`: `sym+off(%rip)`, as gcc writes it). Under `cproc -p` a static symbol named only by an
  asm operand is kept alive by a `# nfcxx:ref $sym` comment in the IL of the function holding the asm.
- Address operands `p` (the kernel's `this_cpu_read_stable`: `"p"(&pcpu_hot.current_task)` with `%a`): a constant
  address is a symbol immediate as above, any other address goes in a register, and `%a` of a register is `(%reg)`.
- Flag outputs `=@cc<cond>` (`=@ccz`, `=@ccnz`, ...): `set<cond>` and `movzbl` in the thunk, after the template.
- Register variables (`register long x asm("r11")`) as operands take their register; `%rsp` (the kernel's
  `ASM_CALL_CONSTRAINT "+r"(current_stack_pointer)`) is named in the template but never moved.

## asm goto

`asm goto("..." : outputs : inputs : clobbers : labels)` keeps the thunk model. `%l[name]` and `%lN` (labels numbered
after the operands) name a stub inside the thunk; the stub writes the label's number (from 1) into a cell of the slot
and leaves through the thunk's normal exit, which stores the outputs; falling through writes 0. At the call site the
outputs are stored, then the cell is compared with each label's number and control goes to that C label. The
kernel's static branches put a 5-byte nop in the template and record it and the label in `__jump_table`; when the
kernel patches the nop into a `jmp`, the jump lands on the stub, so the patched branch goes where gcc's would.

## File-scope asm

A basic `__asm__("text");` at file scope (the kernel's `EXPORT_SYMBOL`, which writes a `.export_symbol` entry) goes to
the side file as it is, after `.text` (the section an assembly file starts in) and marked to survive pruning. The
kernel's uses switch sections themselves and switch back. Ordinary nfcc C still runs qbe-prep, which refuses
file-scope asm other than its `.globl`/`.set` forms; kernel mode does not run it.

## Refusals in dropped functions (`cproc -p`)

The kernel's headers define `always_inline` helpers whose asm is satisfiable only after inlining: `bitops.h` asks for
`"i"(1 << (nr & 7))` with `nr` a parameter. A file that never calls the helper is still valid C to gcc, which drops the
function unseen. Under `-p` (pruning, which kernel mode uses) a refusal inside a function body is therefore deferred:
`error()` jumps back to `funcasm`, the message is written into the function's IL as `# nfcxx:error MSG`, and it is
reported only if pruning keeps the function. Each thunk is written to the side file after a `#nfcxx:owner NAME` line
naming its function, and the thunks of dropped functions are removed with them -- their text can name symbols the
program does not have (`call __put_user_4`).

## Asm that cannot be reached

Each thunk, its symbol operands and a deferred refusal are kept with the block of the asm statement, and the function
writes out only those of the blocks reachable from its start. A constant `switch` or `if` condition jumps straight to
its target, so the kernel's `cmpxchg`, which switches on `sizeof(*ptr)`, has no thunk for its `cmpxchgb` case when the
operand is 8 bytes wide (it would not even assemble: `%rsi` with a `b` suffix); asm after a `return` or `break` is
dropped. QBE removes the unreachable blocks, and with them the calls of the thunks left out.

## The i386 targets

The same thunk model on `i386` (cdecl) and `i386_regparm3` (gcc's `-mregparm=3`, the kernel's real-mode boot code), with
its 32-bit instructions:

- The slot pointer arrives in `%eax` (regparm3) or at `4(%esp)` (cdecl), and the thunk moves it into its holder
  register first. Callee-saved: `%ebx`, `%esi`, `%edi`, `%ebp`.
- Registers: the eight i386 ones. `%esi` and `%edi` have no byte form, so a byte operand, a `q` constraint and a flag
  output take `%eax`, `%ecx`, `%edx` or `%ebx`.
- Operands of 8 bytes are refused. A memory operand's pointer is a word.
- `%rip`-relative symbol operands are absolute on i386, as the code is non-PIC.
- Anything outside this subset is refused, as on x86_64.

`test/i386/asm.c` in the cproc fork checks fixed registers, byte and flag outputs, a clobbered `%ebx` (`cpuid`) and a
memory operand against gcc `-m32`. The kernel's real-mode files (`arch/x86/boot`) use `in`/`out`, `movw %%fs`,
`btl` with a flag output and `cpuid`; they compile through these thunks.

## Not yet supported (refused, never miscompiled)

Each of these raises a compile error rather than quietly producing wrong code:

- Any target other than x86_64 and the i386 targets; the CIL backend and Mach-O (`qbe-cc` withholds `-a` there).
- SSE/floating operands (`x`, `v`, `Yz`, …).
- Operands in a file-scope `asm`.
- More register operands than the free registers hold (one callee-saved register stays for the slot pointer).

## Testing

`tests/c/inline_asm_*.c` (run by `tests/c/run.sh`) cover the basic forms, fixed registers, clobber preservation, and
(`inline_asm_mem.c`) the kernel's memory-operand shapes: `"+m"` atomics, `"Ir"` bit numbers, `xchg`, `cmpxchg` with
`"+a"` and `"=qm"`, `"rm"`/`"g"` alternatives, `"i"(&symbol)`, and `"m"` on arrays and large structs.
They run on both backends: the gcc backend compiles the asm with the host GCC (a reference), the qbe backend exercises
`funcasm`. They are marked `// X86-ONLY` since the instructions are x86.

## Path B (x86-64 ELF)

Path B uses the same thunk model, one level down. `be/nfcxx_ir.c` prints a statement it does not know as
`(asm-block "HEX" (opnd KIND "CODE" SIZE ARG ["NAME" [OFF]])... (clobber "ax")... (label "l")...)`, the template in hex plus
each operand in gcc's order. `scripts/pathb-ssa-qbe.rb` (`asm_block_lines`, `Qbe.asm_block`) emits a call of a weak helper
`__pathb_asm_<digest>` with a block of eight bytes per operand, and the helper text reaches the assembly through the
`# pathb-text` marker (`scripts/pathb-ssa-build`). Fences, barriers, `rdtsc` and the like keep their own classes and
never reach the helper.

- KIND: `in`, `out`, `inout` (`+`), `mem` (the cell holds the object's address; the template sees `(%reg)`), `flag`
  (`=@cc<cond>`: `set<cond>` after the template), `imm` (an integer constant that one of `i n I J M K N L e Z` accepts; the
  template gets `$N`, `%c`/`%P` the bare value, `%n` its negation), `sym` (the address of a static object or function plus an
  offset, from `"i"` or `"p"`: `$sym+off`, `%c`/`%P` `sym+off`, `%a` `sym+off(%rip)`; the address is also stored in the
  operand's cell so the reference keeps a static object that only the asm names alive) and `gsel` (asm goto, below).
- Only the first alternative of a constraint is read. An immediate is taken when the operand is a suitable constant, else a
  register when a register letter is present, else memory. `p` with a non-constant pointer is a register (`%a` is `(%reg)`).
- `%[name]` is resolved in the helper from the operand names the IR carries; tied operands (`"0"`, `"[name]"`) share a register.
- Register clobbers (`ax bx cx dx si di r8`-`r15`) leave the register out of the pool the helper allocates from; the helper
  saves `rbx` and `r12`-`r15` anyway, so a clobbered callee-saved register is preserved. `memory`, `cc` and `xmm*` need
  nothing (the call already clobbers them). The frame keeps `%rsp` 16-aligned for a `call` in the template.
- asm goto: the IR adds a `gsel` operand (a 4-byte slot) and `(label "name")` items. `%l[name]` / `%lN` name a stub in the
  helper that writes the label's number (from 1) into the cell and leaves by the normal exit; after the block the IR
  compares the cell with each number and jumps to the C label (`(if (eq int SEL N) (then (goto L)))`).
- Still refused, by name: SSE/x87/MMX constraints other than the existing `x` form, a wider-than-8-byte operand, a bit-field
  or other non-lvalue memory operand, clobbers of `bp`, `sp`, x87 or MMX registers, and more than 8 asm goto labels.

Path B's IL run in process by qbemir (`--il`, docs/notes/qbe-mir.md, "Inline asm") keeps the helpers' text as the
same `# pathb-text` comments; qbemir has the system's assembler make an object of them at link time and loads it
itself, so the helpers can name the IL's own static data.

## Path B: asm goto, constant immediates and `static_cpu_has`

Path B (`NFCXX_BACKEND=pathb`, be/nfcxx_ir.c `ir_asm_general`) lowers asm to `(asm-block ...)` helpers. The kernel's
`_static_cpu_has` and `alternative_msr_write` / `mds_clear_cpu_buffers` needed three more pieces
(tests/c/inline_asm_kernel_alt.c, built by tests/nfcc/run.sh):

- An `"i"` operand that is not a constant in the front end (`"i"(1 << (bit & 7))`, `"i"(&caps[bit >> 3])` with a parameter
  `bit`) is printed as `(opnd immv ...)` / `(opnd symv ...)` with the value. The IR inliner (scripts/pathb-ir-opt.rb) now
  inlines callees that hold `goto` and `label` (each copy's labels get an `.iN` suffix; the label names inside an
  `asm-block` keep their spelling, they are what `%l[name]` of the template names), so the argument is a constant in the
  caller, the e-graph folds the expression, and scripts/pathb-ssa-qbe.rb turns the operand into an immediate or a symbol
  plus offset (`asm_symbol_of`). An operand that is still not constant refuses the function, as before.
- An `asm goto` whose template is empty or a nop takes the general lowering (it was refused as `asm-goto`).
- A `"m"` operand that EDG folded to a constant (a `static const u16 ds = 0x18`) is read from a stack copy.

The plain qbe backend (cproc) does not inline, so the same file stays an `XFAIL-qbe` there.

## Rust's `asm!` (the monomir route)

`scripts/monomir-asm.rb` reads the `ASM2 (...)` statement of mrustc's monomir dump and `emit_asm`
(`scripts/monomir-to-pathb.rb`) prints it as `(asm-block ...)`, with the same helpers as C's. The program aborts where it
reaches a form that is not translated, and the build names it (`not translated: asm!`).

- Each operand that is written has a cell of eight bytes: its input is stored there, the block's operand is the cell, and
  its output is copied to its place after the block. So `inout(reg) a => b`, `=> _` and `out(reg) _` need no form of their own.
- Classes: `reg`, `reg_abcd` (code `Q`), `reg_byte`, `xmm_reg` and `ymm_reg` of integers, pointers, `f32`, `f64`, vectors of
  16 and 32 bytes, and `MaybeUninit` of these (moved as bytes); the names of the general registers but `r11`, `rbp` and
  `rsp`, and `xmm0`-`xmm15` and `ymm0`-`ymm15`. For a vector (an operand of 16 or 32 bytes) the block has the address of the
  cell, and the helper reads and writes it with `movups` or `vmovups`. A register's own name is a code of the block's
  (`r8`, `xmm3`), beside C's letters. `out("r11") _`, and a discarded vector or mask register, is a clobber or nothing.
- An operand without a modifier is the 64-bit register, or the byte of `reg_byte`, whatever its type is, as in rustc; `:e`
  `:x` `:l` `:h` `:r` are GNU's `k` `w` `b` `h` `q`, and `:x` `:y` of a vector register `x` `t`.
- The text is Intel's syntax unless `options(att_syntax)`: it stands between `.intel_syntax noprefix` and `.att_syntax
  prefix`. (The assembler takes the helper's `%rax` in either.) `const` and `sym` operands are bare in both.
- `options(noreturn)` ends the block in the dump. The other options only allow what a call of a helper does not need.
- The rewrites of the MIR look for what an `ASSIGN` or a `CALL` writes. A function with an `asm!` is not given to them.
- mrustc: `sym` paths are resolved, and a `const` operand is evaluated as an inline `const { }` block
  (`scripts/mrustc-instances.patch`). `clobber_abi` of the C ABI is an output that is discarded for each register that a
  call changes and no operand names; `options(raw)` leaves the text as it is. It refuses `label` operands.
- Not translated: `zmm`, `kreg` and x87 operands, `global_asm!` (mrustc stops there) and any target but x86-64. The
  intrinsics that most of `std::arch`'s vector functions are made of (`simd_*`) are not either, asm or not.

`tests/mrustc/asm.rs`, `asm_forms.rs`, `asm_edges.rs` and `asm_vectors.rs` (`run-monomir.sh`); rustc prints the same for the
last three.
