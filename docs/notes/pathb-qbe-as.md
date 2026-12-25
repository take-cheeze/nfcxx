# The assembler for QBE's output

`tools/qbe-as` assembles what QBE (`amd64_sysv`, `i386`, `arm64`, `rv64`) and Path B write into an x86-64, i386, arm64 or riscv64 ELF object
(`--arch=x86_64`, `--arch=i386`, `--arch=arm64`, `--arch=riscv64`; the host's by default), an x86-64 COFF object for Windows
(`--arch=x86_64 --format=coff`), or a Mach-O object for macOS (`--format=macho`, x86-64 and arm64).

It is Path B's assembler for x86-64, arm64 (`PATHB_QBE_TARGET=arm64`, or an arm64 host), riscv64 (`rv64`) and `--i386` (`--m16` too) Linux objects: `scripts/pathb-cc.rb`
runs it in place of `cc -c`. `scripts/setup-pathb.sh` builds it (`scripts/qbe-as.rb`, into `build/qbe-as`), else the first compile
does, always with the host's `c++`, whatever `CXX` says. Without a C++ compiler `cc -c` assembles as before; a build that failed is not
tried again until a source changes (`build/qbe-as/qbe-as.failed`). `NFCXX_PATHB_AS` chooses:

- unset: as above;
- `gas`: always `cc -c`, that is GNU as;
- `qbe-as`: the same as unset, but an assembler that cannot be built is an error.

`--target=mingw64` takes it too, with `x86_64-w64-mingw32-as` for what it refuses; `NFCXX_MINGW_AS` names another assembler to run instead.

`--target=csky` and the other hosts keep their assemblers (`csky`'s is the tree's own, `tools/csky-as`). The linker is still the toolchain's.

The PHP front end (`scripts/php-build.sh`) uses it the same way, on x86-64 and arm64 Linux.

Two in-process compilers use it by default, with `cc` for what it refuses:

- on x86-64, arm64 and riscv64, qbemir's inline asm (`docs/notes/qbe-mir.md`, "Inline asm"), through the library below; `QBEMIR_AS=gas` turns it off;
- on x86-64 and arm64, nfcast-rb's compiled tier (`docs/notes/nfcast-rb.md`, "The compile"): `qbe-as` and `ld -shared` in place of
  `cc -shared`; `NFCAST_RB_AS=cc` turns it off.

nfcast's loop JIT uses its encoder without text (below). The sljit and MIR tiers keep their own: the encoder is part of those libraries.

## The library

`build/qbe-as/libqbe-as.so` (`scripts/qbe-as.rb --lib`; `tools/qbe-as/libqbe-as.h`) has one function, `qbe_as_object`: text in,
the object's bytes or the reason of a refusal out. It keeps no state, so any number of threads may call it. Its C++ runtime is
linked in and hidden, and a C host `dlopen`s it without linking C++.

## The encoder without text

`tools/qbe-as/x86-encode.h` (with `base.h`, and nothing to link) is the x86-64 and i386 part of the assembler with the operands as values.
`x86.cpp` reads text into them; a code generator makes them itself:

```
namespace x86 = qbeas::x86;
static const x86::Mnemonic addq("addq"), movq("movq");             // looked up once
x86::encode(bytes, addq, {x86::imm(8), x86::r64(4)});              // addq $8, %rsp
x86::encode(bytes, movq, {x86::mem(3, 16), x86::r64(0)});          // movq 16(%rbx), %rax
```

The operands are in AT&T order, the bytes are those GNU as chooses (the shortest form), and a form without an encoding throws
`qbeas::Refusal`. It has no symbols: `rip(d)` takes the displacement as a number, and jumps to labels are the generator's (their sizes are
part of its layout). `lib/ast/nfcast_jit.cpp` is the user.

`arm64-encode.h` and `riscv64-encode.h` are the same for those, and `arm64.cpp` and `riscv64.cpp` read text into them. Nothing in the
tree generates code with them yet. Their operands are in the order of the text:

```
namespace a64 = qbeas::arm64;
a64::encode(bytes, "stp", {a64::x(29), a64::x(30), a64::pre(31, -16)});            // stp x29, x30, [sp, #-16]!
a64::encode(bytes, "ldr", {a64::d(0), a64::mem(1, a64::w(2), a64::SXTW, 3)});       // ldr d0, [x1, w2, sxtw #3]
a64::encode(bytes, "csel", {a64::x(0), a64::x(1), a64::x(2), a64::name("lt")});
a64::encode(bytes, "cbz", {a64::w(0), a64::imm(12)});                              // 12 bytes on

namespace rv = qbeas::riscv64;
static const rv::Mnemonic li("li"), ld("ld");                                      // looked up once
rv::encode(bytes, li, {rv::x(10), rv::imm(0x123456789)});                          // the instructions GNU as expands it to
rv::encode(bytes, ld, {rv::x(10), rv::mem(2, 8)}, true);                           // compressed where GNU as does
```

A branch ends in its distance in bytes. All arm64 instructions take 4 bytes, and so do riscv64 branches (never compressed), so a forward one can
be encoded with 0 and again when the distance is known. arm64 takes the general, FP, Advanced SIMD, LSE and CRC instructions of the
assembler, not SVE. An instruction takes about 15 ns on riscv64 and 70 to 110 ns on arm64, which finds the name each time.

## The contract

- What it accepts, it assembles as GNU as 2.42 does: the same section contents, relocations, symbols, groups, `.eh_frame`,
  and the line table and stub `.debug_info` of `.loc`. Only the order of sections and symbols, and the producer string, may
  differ.
- What it does not know, it refuses: exit status 3, `file:line: reason` on stderr, no object. `pathb-cc.rb` then runs
  `cc -c` on the file, so inline assembly it does not take still compiles. The fallback prints nothing; run
  `build/qbe-as/qbe-as -o x.o x.s` on the `--keep` directory's `.s` to see the reason.
- Another status is an error (1: a file cannot be read or written).

It takes the general instructions, SSE to SSE4.1 as QBE and Path B use them, some AVX and AVX2, basic x87, TLS and GOT
relocations, COMDAT groups, `.cfi_*` and `.loc`, and AVX-512 (F, BW, DQ, VL, CD, VBMI, IFMA, VNNI, BITALG and FMA; `x86-avx512.h`, a table
written by hand). Not: expressions of symbols other than a difference, code for other modes, and forms GNU as takes only with a warning
or a guess (no operand size, an immediate it shortens).

For Windows (`coff.cpp`) the reference is MinGW's `as` 2.41. It takes `.section` with PE flags, `.linkonce`, `.def` ... `.endef`, `.seh_*` (into
`.pdata` and `.xdata`), `.secrel32`, `.rva`, `.comm` and `.lcomm`. Not: `.weak`, `.cfi_*`, `.loc`, debug sections, `@` operands, and a
reference to a place inside another COMDAT section (GNU as adds the offset twice).

For macOS (`macho.cpp`) the reference is the assembler in LLVM's clang 18, for macOS 11. It takes what QBE's Apple targets write: sections with their types,
`@PAGE`, `@PAGEOFF`, `@GOTPAGE`, `@TLVPPAGE` and `@GOTPCREL` operands, `.subsections_via_symbols`, `.weak_definition`, `.comm`, `.zerofill`, and
`.cfi_*`, as compact unwind entries and `__eh_frame`. Not: ELF directives, a frame on x86-64 that saves registers and has no `%rbp`, `.loc`, literal
pools, AVX-512, and an AVX form whose operands clang exchanges. `pathb-cc.rb` leaves the unit to `cc -c` when `MACOSX_DEPLOYMENT_TARGET` is set, as
the object names the version. No such object has run on a Mac yet: they are the same as clang's, and `ld64.lld` links them to the same files.

For i386 it takes `.code16gcc` (`Asm::small`, a flag of each branch and alignment), the 32-bit code of a 16-bit segment that `--m16` writes: the `0x66` and `0x67`
prefixes are the other way round, an address without a register has 16 bits, branches are relaxed to 16-bit ones and calls stay 32-bit
ones. Not: `.code16`, 16-bit address registers, SSE, a padding of 130 bytes or more, and what GNU as warns of there (`push %ds`, `iret`).
All x86 modes have `in`, `out`, moves of segment and control registers, `pushw`, `popw`, `lgdt`, `lidt` and segment prefixes.

On every architecture it takes `.macro`, `.rept`, `.irp`, `.irpc`, `.exitm`, `.purgem` and the `.if` family (`macro.cpp`). Not: `.altmacro`,
`.error`, `.ifeqs`, a `'` or a name with a dot in a macro, blanks beside an operator in a macro's argument, and `.exitm` in a `.rept`.

For arm64 it takes the general ARMv8-A instructions, scalar floating point, the Advanced SIMD QBE writes (and a little more), the
exclusive and acquire/release accesses, and the `:lo12:`, `:got:`, `:got_lo12:`, `:tprel_*:` and `:gottprel*:` operands, literal pools (`ldr x0, =5`, `.ltorg`), and
after a `.arch` or `.arch_extension` that has them LSE, CRC32 and the common SVE instructions (`sve.cpp`: arithmetic, comparisons, reductions,
permutations, `while*`, counts, contiguous loads and stores). Not: gathers, scatters, structure loads and logical immediates of SVE, SVE2,
SME, symbols as immediates, LEB128 in code, and alignment after data that is not a multiple of 4 bytes.

On i386 it takes the same instructions less those of 64-bit mode. Not: the GOT and thread-local operands (QBE's `i386` writes
none), 16-bit code.

For riscv64 it takes RV64IMAFD, and behind `.option arch, +v` (before all code) those of the V extension that vectors of integers and floats need, with the CSR instructions, the macros QBE and compilers write (`li`, `lla`, `lga`, `la.tls.ie`, `call`, `tail`, a load or
store of a symbol), `.cfi_*` and `%hi`, `%lo`, `%pcrel_*`, `%got_pcrel_hi` and `%tprel_*`. Its objects are those of `cc -c` for `rv64gc`: the
compressed form of an instruction where GNU as takes it, and `R_RISCV_RELAX` and `R_RISCV_ALIGN` for the linker's relaxation. With
`-mno-relax`, and in the library (for a loader that does not relax), it has neither, as `as -mno-relax` with GNU as's own default
`-march`. Not: compressed instructions by their names (`c.nop`), `.option` but for `arch, +v`, `la`, `.loc`, and `.sleb128` of symbols.

The parts for one architecture are `x86.cpp` and `x86-encode.h` (both x86 ones), `arm64.cpp` and `riscv64.cpp`; `parse.cpp`, `object.cpp` and `dwarf.cpp` are shared.

## GNU as behaviour that is easy to get wrong

- A `call` picks `PLT32` or `PC32` when it is read, by what is known of the symbol so far (`PLT32` when undefined, weak, global
  or written `@plt`); a `jmp` or `jcc` picks at the end. A `call` to a global in the same section keeps its relocation, a
  `jmp` does not. A target with an offset (`sym+4`) is always `PC32`.
- Relaxation follows `relax_segment`: branches only grow, and a forward target beyond an alignment is not moved by the growth so
  far. A simpler loop gives larger branches in big functions (QBE's `_bfmandel`).
- Code padding is 11-byte nops with the shorter one last, behind a `jmp` from 88 bytes on. After data (`.byte`, `.skip`) or a
  prefix on its own it starts with a one-byte nop.
- A reference to a mergeable section keeps its symbol, even a `.L` one, when it is relative or has an offset.
- Local commons (`.local` and `.comm`) go behind everything else in `.bss`.
- i386 objects have `.rel` sections, with the addend in the field; a call is `R_386_PC32` unless it says `@PLT`; `%eax` and an
  address have a short `mov`, and the padding is made of `lea`, with a jump from 24 bytes on.
- On arm64 every section has a symbol, and mapping symbols (`$x`, `$d`) mark where code and data change. In data sections `$d` comes
  only with the first alignment or fill, `.eh_frame`'s is behind the contents of the first CIE, and one that nothing follows is
  dropped.
- On arm64 only an undefined, global or weak target of a branch keeps its relocation; an `adrp` always has one. The reference of an
  instruction to a mergeable section takes the section's symbol, unless it has an offset.
- On riscv64 nearly every reference keeps its relocation and names its symbol, also a local one (`.L0 ` for a place without a name): the
  linker may move code. A difference is an `ADD`/`SUB` pair unless both symbols are in one data section. Mapping symbols are in code
  sections only, and the first `$x` of a section names the architecture. A conditional branch to another section, a weak or an
  undefined symbol, or beyond 4 KiB is the inverse one over a `jal`.
- In riscv64's `.eh_frame` the length of a function is an `ADD32`/`SUB32` pair, and so is a step between two `.cfi_*` (`SET6`/`SUB6`, `SET8`/`SUB8`, ...)
  unless both are in one of GNU as's frags. GNU as also writes the pair where its buffer was full between the two. `scripts/qbe-as-check.rb` lets those pass
  when nothing in between can shrink. A `.uleb128` of a difference is a `SET_ULEB128`/`SUB_ULEB128` pair (binutils 2.41 and later read them).
- With compressed instructions an alignment is as many nops as the worst place needs and an `R_RISCV_ALIGN`, whatever its maximum says,
  and code sections end with zeros up to their alignment. Whether an instruction is compressed depends on the mnemonic, not only on its
  bits: `mv a0, a1` is, `add a0, a1, zero` is not (`riscv_compress`).
- Conditional branches of riscv64 also shrink, and the first guess of their size takes what is ahead by its place in GNU as's frag. That
  starts anew after a `call`, a `%hi`, an alignment and a `.zero` (`Section::breaks`). It also does where a 4 KiB buffer of GNU as's is full, which
  qbe-as does not follow: a branch near its limit could then have another, as valid, size (not seen in 34,000 random sources).

- COFF: `L...` is a local name as `.L...` is. A field holds the addend, relative to its end. A global symbol in the same section is
  resolved, unlike ELF's, and other references become the section's symbol and an offset, unless the target is undefined, common or in
  a COMDAT section. `/` begins a comment only at the start of a statement, sections are padded to their alignment, and the alignment of a
  `.comm` goes to the linker through `.drectve`.
- Mach-O: only `L...` is a local name; `.L...` is a symbol. The linker moves atoms (what is between two symbols), so a local label
  becomes its atom and an offset. In a section of literals or initializers, which has no atoms, it becomes an address, or a symbol once
  a reference with an offset names it (and later references then name it too: `in_reloc`). A local label just before a symbol is refused: clang
  gives it to the one or the other. arm64 has a symbol `ltmpN` at the start of each section. An alias has the flags of what it names.

## Speed

On a 21 MB source (1.7 million lines) it takes 0.16-0.20 s where `as` takes 0.21-0.31 s. A typical unit takes about 2.5 ms with
either; not starting the `cc` driver saves another 1.5 ms.

## Tests

`tests/qbe-as/run.sh` compares objects with GNU as's (for arm64 and riscv64: `aarch64-linux-gnu-as` and `riscv64-linux-gnu-as` on another host) for its cases, every padding length, random sources, what `tools/pathb-cg` makes of `tests/il`, and Path
B's output, checks what must be refused, the library (`lib.c`, 8 threads), the encoder without text (`encode-x86.cpp`, `encode-arm64.cpp`, `encode-riscv64.cpp`: every mnemonic with random
operands), random statements of AVX-512, LSE and SVE, right and wrong (`lines.rb`: it must take what GNU as takes, less some of SVE), random macros (`macros.rb`), random Windows sources (`coff.rb`, against `x86_64-w64-mingw32-as` when it is installed) random macOS sources (`macho.rb`, against clang 18 when it is installed), and when the driver uses and builds it, and runs programs built with it (the arm64 and riscv64 ones under
qemu-user). `scripts/qbe-as-check.rb FILE.s...` compares the two
assemblers on any source; `scripts/qbe-as-fuzz.rb DIR [COUNT] [SEED]` writes random ones. Both take `--arch=`; the first also `--arch=mingw64`, `macos-arm64` and `macos-x86_64`.
