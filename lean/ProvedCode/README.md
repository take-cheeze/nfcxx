# lean/ProvedCode: machine-code contracts for code the nfcxx Lean route emits (a pilot)

The Lean proofs elsewhere under `lean/` are about Lean definitions. What runs is what the nfcxx Lean frontend, QBE and
the runtime make of them, all trusted. This directory tries the other end on two tiny functions: a theorem about the
x86-64 instructions of the emitted function, saying that it computes the Lean definition. It follows
[Doppio](https://github.com/leanprover/doppio) and uses its tools unchanged. It is a feasibility pilot, not a
verified compiler: two leaf functions, nothing of the runtime.

## What is proved

`ProvedCode/Fixture.lean` defines

    def isSmall (a : Nat) : Bool := a < 1000
    def clampAdd (a b : Nat) : Nat := if a + b < 1000 then a + b else 1000

The nfcxx Lean route compiles each to a boxed function `leanf_K` and an unboxed entry `leanf_K_ub(ret, args)`, which
takes the address of a result word in `%rdi` and of the argument words in `%rsi`, and returns 1 in `%eax` when it has
written the result, 0 when it gives up (the boxed path then runs). The theorems are about the unboxed entries, as
`asm_text` reads them from `asm/`:

- `ProvedCode.isSmall_meets` (`ProvedCode/IsSmall.lean`), about `asm/leanf_6_ub.s`: called under the System V
  convention with an argument word that is a `Nat` below `2^63`, the function returns to its caller, `%rax` is 1, the
  result word holds 1 if `isSmall a` and 0 if not, it needs no stack, and it reads and writes nothing but the argument
  word, the result word and its return address.
- `ProvedCode.clampAdd_meets` (`ProvedCode/ClampAdd.lean`), about `asm/leanf_7_ub.s`: with two argument words below
  `2^63`, the function returns; if `a + b < 2^63` then `%rax` is 1 and the result word holds `clampAdd a b`; if not,
  `%rax` is 0 and the result word is untouched. It uses 8 bytes of stack, restores `%rbp` and the other callee-saved
  registers, and never reaches the `callq abort` it contains.

Both are stated with Doppio's `Contract.Meets`: for every program that contains these directives at some place, every
caller's memory `R` disjoint from the contract's, every run from the entry reaches the return address with `R`
unchanged, and every memory access on the way lies in the bytes the contract names. `#print axioms` of both:
`propext`, `Classical.choice`, `Quot.sound`. There is no `sorry`.

## What is trusted, and what the theorems do not say

- **Kraken's model of the instructions** (the processor does what it says), and Lean's kernel.
- **The assembler and linker.** The theorems are about Kraken's directives for the `.s` text, not about bytes. Doppio
  closes this for its own binary with a decoder and a proof about the bytes; nothing of that is done here.
- **`normalize.rb` changes the code.** The assembly under `asm/` is not what QBE wrote; it is that after these
  rewrites, because the reader and Kraken refuse the original:

  | In QBE's output | In `asm/` | Bytes change? |
  | --- | --- | --- |
  | `endbr64` at each entry | removed (Kraken has no `endbr64`) | yes |
  | `leave` | `movq %rbp, %rsp` and `popq %rbp` (Kraken has no `leave`) | yes, same effect |
  | `ud2` after `callq abort` | removed (Kraken has no `ud2`) | yes |
  | `ret` | `retq` | no |
  | `.cfi_*` | removed (the reader allows no such directive) | no instruction bytes; no unwind tables |
  | `.Lxbb342` | `leanf_7_ub__b1` (the reader wants `<function>__<name>`; numbered within the function) | no |
  | `/* end function */` | removed (only `#` comments are read) | no |

  So a program that wants the proved code must assemble the files of `asm/` in the place of the module's own two
  functions. `test.sh` assembles them and runs them on a few inputs; nothing links them into a program.
- **The boxed side.** Callers call `leanf_K`, which untags its arguments, calls `leanf_K_ub`, tags the result, and on
  a bignum or a refusal calls the runtime (`leanrt_nat_lt_v`, `leanrt_nat_add`, ...). No theorem here covers `leanf_K`,
  the tagging, reference counts or `tests/lean-pathb/runtime/leanrt.c`.
- **The contract is read by a person.** It says what the entry computes for arguments below `2^63`; that the caller
  passes such words, and what it does with a 0 in `%eax`, is the boxed side's business.
- **One file, two builds.** `Fixture.lean` is compiled by nfcxx's exporter and imported by the proofs, both under Lean
  4.37.1. The definitions are the same text; that the exporter's build and the proofs' mean the same by it is trusted
  (for `Nat.add`, `Nat.lt` and `ite` on literals).

## Build

Lean 4.37.1 (`lean-toolchain`; with elan on `PATH`, Lake fetches it). Lake fetches Doppio at the commit in
`lake-manifest.json` (and con-leche, which Doppio's lakefile names and nothing here builds); Kraken comes inside
Doppio's tree.

    cd lean/ProvedCode
    lake build        # Kraken, AsmRead, X86WP, then the two proofs; prints the axioms of both theorems

Measured on a 4-core machine: under a minute of wall time and about 2.7 GB at the peak for the whole build (150
modules; the largest single `lean` process 1.5 GB). The two proofs take 1 s and 2 s. Doppio's own proof is not built.

    ./regen.sh        # compile Fixture.lean with the nfcxx Lean route again, normalize, compare with asm/
    ./regen.sh --write  # replace asm/ instead (then update the sha256 in ProvedCode/Text.lean and rebuild)
    ./test.sh         # assemble asm/*.s and run them on a few inputs

`regen.sh` needs what `scripts/lean-pathb-run.sh` needs (Lean 4.37.1 for `lean/`, Ruby, QBE). The function numbers
(`leanf_6_ub`) are positions in the lowered module: a change of the fixture or of what the lowering compiles for it
can move them, and `regen.sh` then reports a difference. The labels inside a function are numbered by `normalize.rb`
within the function, so they do not move.

## Files

- `ProvedCode/Fixture.lean`: the two definitions and a `main` that uses them.
- `asm/`: the normalized assembly and its `MANIFEST` of sha256 sums, which `ProvedCode/Text.lean` pins.
- `ProvedCode/Text.lean`: `asm_text_open`, the reading of `asm/` into Kraken's directives.
- `ProvedCode/IsSmall.lean`, `ProvedCode/ClampAdd.lean`: the contracts and their proofs.
- `normalize.rb`, `regen.sh`, `test.sh`, `harness.c`: from the nfcxx Lean route to `asm/`, and a run of it.

## Licenses of what this depends on

Nothing of Doppio or Kraken is copied into this repository; Lake fetches them. Doppio is under the Apache License
2.0, Kraken (https://github.com/AeneasVerif/kraken, a copy of which Doppio carries) under the MIT License. The proofs
here follow the shape of Doppio's proof of its `pa_gap` and use its tactics (`xenter`, `xrun`, `xend`, `xent`, `xsep`).
