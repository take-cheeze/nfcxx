# Path B proof verification (`pathb-proof`)

Status: implemented on the Path B C++ route in **Ruby** with a **self-hosted prover** by default (zero external `lean`, `lake`, `python`, or `z3` required at runtime), plus an optional **Lean 4** kernel backend (`--lean-kernel` / `--prover=lean`).

Original inspiration and contract notation: **[faithandbrave/proof_cpp](https://github.com/faithandbrave/proof_cpp)** (Akira Takahashi).

## Overview

`pathb-proof` lowers C++ functions to Path B mid-level IR (`be/nfcxx_ir.c`, `pathb-dump --ir --proof`), performs symbolic execution in Ruby (`tools/pathb-proof/lib/`) to generate verification conditions, and discharges them with:

1. **Self-hosted prover (default, `tools/pathb-proof/lib/self_prover.rb`)** — pure Ruby, no external solver or theorem prover required.
2. **Lean 4 kernel backend (opt-in, `--lean-kernel` / `--prover=lean`)** — invokes external `lake env lean` with `lean/NfcxxIR` (`omega`, `bv_decide`, `decide`).

```
C++ source ──cpfe (--ir --proof)──▶ Path B IR ──▶ [ pathb-proof (Ruby symexec) ]
                                                        │
                              ┌─────────────────────────┴──────────────────────────┐
                              ▼ (default)                                          ▼ (--lean-kernel)
                  self_prover.rb (pure Ruby)                       Lean 4 (lake env lean + NfcxxIR)
                  LIA / BV bit-blast / FP SAT                      omega / bv_decide / Proof lemmas
                              └─────────────────────────┬──────────────────────────┘
                                                        ▼
                                             proved / counterexample
```

## Pointers and references

A local's value is kept by name. A write or read through a pointer or reference to the start of a local or a global is
one of that variable; other constant offsets (fields) are cells of their own. What may alias is forgotten: a write
through a parameter or a global forgets what the other parameters point to, and a write through a pointer whose target
is not known forgets every global, every pointed-to value and every local whose address was taken. An aggregate copy
forgets its destination. So a claim that needs two pointers to be distinct is not provable.
`tests/pathb-proof/cases/pointer_writes.cpp` holds the claims that must and must not be proved.

## Setup

```sh
scripts/setup-pathb.sh          # builds cpfe with annotate / --proof IR support
scripts/setup-pathb-proof.sh    # optional: builds Lean 4 NfcxxIR & nfcxx_ir for --lean-kernel
```

The default self-hosted backend requires no additional setup beyond `cpfe` and Ruby.

## Usage

Standalone prover:

```sh
scripts/pathb-proof foo.cpp                          # self-hosted (default)
scripts/pathb-proof foo.cpp --all --std=c++20 --check-nan
scripts/pathb-proof foo.cpp --lean-kernel            # opt-in Lean 4 backend
scripts/pathb-proof foo.cpp --lean-kernel --emit-lean=foo_proof.lean
```

Path B compiler (`scripts/pathb-cc.rb`) and driver (`scripts/nfcxx.rb`):

```sh
ruby scripts/pathb-cc.rb --proof-gate foo.cpp
ruby scripts/pathb-cc.rb --proof-gate --proof-lean-kernel foo.cpp
ruby scripts/pathb-cc.rb --proof foo.cpp -o foo.o
./nfcxx -fproof foo.cpp
```

## Backends

### Self-hosted prover (`tools/pathb-proof/lib/self_prover.rb`, default)

- **Linear Integer Arithmetic (`LIAContext` + `solve_lia_conjunction`)**: arbitrary-precision integer interval propagation, equality substitution, Fourier-Motzkin elimination with witness reconstruction, array `store` / `arrayRangeHavoc` elimination with congruence axioms, shared `sdiv`/`srem` modeling for positive constant divisors, and triangular sum lemmas (`sum_step`, `sum_bound`, `sum_nonneg`).
- **Fixed-width bit-vectors (`solve_bv`)**: bit-blasting (`add`/`sub`/`neg`/`mul` by constant, shifts, bitwise ops, signed/unsigned comparisons, `sext`/`zext`/`trunc`, `ite`) into a pure-Ruby DPLL SAT solver with occurrence-list BCP and concrete counterexample extraction.
- **Abstract IEEE-754 float model (`solve_fp`)**: Tseitin encoding + DPLL SAT for `--check-nan`, `isnan`, `isinf`, `isfinite` across `fadd`/`fsub`/`fmul`/`fdiv`, producing `NaN`/`Inf`/`0.0`/`finite` counterexamples.
- Tradeoff: zero external dependencies, but does not produce a Lean-kernel-checked certificate.

### Lean 4 kernel backend (`tools/pathb-proof/lib/lean_prover.rb`, `--lean-kernel`)

- **`bv_decide`**: signed integer overflow, shifts (`c++17` vs `c++20+`), division by zero / `INT_MIN / -1`, array `bounds`, `nonnull`, `std::optional` / `std::vector` preconditions, and concrete counterexamples.
- **`omega` + `NfcxxIR.Proof` lemmas**: mathematical-integer contracts, loop invariants (`sum_step`, `sum_bound`), termination (`decreases`), and `modifies { p[lo .. hi] }` array frame conditions (`arrayRangeHavoc`).
- **`nfcxx_ir proof FILE...`**: validates Path B `--proof` IR forms (`annotate`, `noexcept`, `param-nonnull`, `fn-decl`) in Lean 4 (`lean/NfcxxIR/Proof.lean`).
- Note: invokes the external Lean 4 toolchain (`lake env lean`). `nfcxx` also has a separate experimental LCNF-to-Path-B-IR lowerer (`tools/lean/lean_lower`), which does not execute Lean's elaborator or tactics.
