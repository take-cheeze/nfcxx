# The x86-64 assembler for QBE's output

`tools/qbe-as` assembles what QBE (`amd64_sysv`) and Path B write into an x86-64 ELF object. Path B's driver uses it when asked:

```
NFCXX_PATHB_AS=qbe-as ./nfcxx a.cpp -o a
```

`scripts/pathb-cc.rb` then builds it on first use (`scripts/qbe-as.rb`, into `build/qbe-as`) and runs it in place of
`cc -c`. Unset or `gas` keeps GNU as. It is used for x86-64 Linux objects only: `--i386`, `--target=mingw64`, `--target=csky`
and the other hosts keep their assemblers. The linker is still the toolchain's.

Two in-process compilers use it by default on x86-64, with `cc` for what it refuses:

- qbemir's inline asm (`docs/notes/qbe-mir.md`, "Inline asm"), through the library below; `QBEMIR_AS=gas` turns it off;
- nfcast-rb's compiled tier (`docs/notes/nfcast-rb.md`, "The compile"): `qbe-as` and `ld -shared` in place of
  `cc -shared`; `NFCAST_RB_AS=cc` turns it off.

The sljit and MIR tiers and nfcast's loop JIT keep their own encoders: they write code into memory without going through text.

## The library

`build/qbe-as/libqbe-as.so` (`scripts/qbe-as.rb --lib`; `tools/qbe-as/libqbe-as.h`) has one function, `qbe_as_object`: text in,
the object's bytes or the reason of a refusal out. It keeps no state, so any number of threads may call it. Its C++ runtime is
linked in and hidden, and a C host `dlopen`s it without linking C++.

## The contract

- What it accepts, it assembles as GNU as 2.42 does: the same section contents, relocations, symbols, groups, `.eh_frame`,
  and the line table and stub `.debug_info` of `.loc`. Only the order of sections and symbols, and the producer string, may
  differ.
- What it does not know, it refuses: exit status 3, `file:line: reason` on stderr, no object. `pathb-cc.rb` then runs
  `cc -c` on the file, so inline assembly it does not take still compiles. The fallback prints nothing; run
  `build/qbe-as/qbe-as -o x.o x.s` on the `--keep` directory's `.s` to see the reason.
- Another status is an error (1: a file cannot be read or written).

It takes the general instructions, SSE to SSE4.1 as QBE and Path B use them, some AVX and AVX2, basic x87, TLS and GOT
relocations, COMDAT groups, `.cfi_*` and `.loc`. Not: macros, `.if`, expressions of symbols other than a difference, AVX-512,
code for other modes, and forms GNU as takes only with a warning or a guess (no operand size, an immediate it shortens).

## GNU as behaviour that is easy to get wrong

- A `call` picks `PLT32` or `PC32` when it is read, by what is known of the symbol so far (`PLT32` when undefined, weak, global
  or written `@plt`); a `jmp` or `jcc` picks at the end. A `call` to a global in the same section keeps its relocation, a
  `jmp` does not. A target with an offset (`sym+4`) is always `PC32`.
- Relaxation follows `relax_segment`: branches only grow, and a forward target beyond an alignment is not moved by the growth so
  far. A simpler loop gives larger branches in big functions (QBE's `_bfmandel`).
- Code padding is 11-byte nops with the shorter one last, behind a `jmp` from 88 bytes on. After data (`.byte`, `.skip`) or a
  prefix on its own it starts with a one-byte nop.
- A reference to a mergeable section keeps its symbol, even a `.L` one, when it is relative or has an offset.

## Speed

On a 21 MB source (1.7 million lines) it takes 0.16-0.20 s where `as` takes 0.21-0.31 s. A typical unit takes about 2.5 ms with
either; not starting the `cc` driver saves another 1.5 ms.

## Tests

`tests/qbe-as/run.sh` compares objects with GNU as's for its cases, every padding length, random sources, QBE's tests and Path
B's output, checks what must be refused and the library (`lib.c`, 8 threads), and runs a program built with it. `scripts/qbe-as-check.rb FILE.s...` compares the two
assemblers on any source; `scripts/qbe-as-fuzz.rb DIR [COUNT] [SEED]` writes random ones.
