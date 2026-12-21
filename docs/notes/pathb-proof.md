# Path B proof verification (`pathb-proof`)

Status: implemented on the Path B C++ route, powered by **Lean 4** (`lean/NfcxxIR`, `omega`, `bv_decide`, `decide`) with **zero Z3 / external solver dependency**.

Original inspiration and contract notation: **[faithandbrave/proof_cpp](https://github.com/faithandbrave/proof_cpp)** (Akira Takahashi).

## Overview

`pathb-proof` lowers C++ functions to Path B mid-level IR (`be/nfcxx_ir.c`, `pathb-dump --ir --proof`), performs symbolic execution to generate verification conditions (`tools/pathb-proof/`), and discharges all verification conditions using **Lean 4** (`NfcxxIR.Proof`, `omega`, `bv_decide`, `decide`).

```
C++ source ──cpfe (--ir --proof)──▶ Path B IR ──▶ [ pathb-proof (symexec) ]
                                                        │
                                                        ▼
                                     Lean 4 (lean/NfcxxIR + omega / bv_decide)
                                     ──▶ proved / counterexample
```

## Setup

```sh
scripts/setup-pathb.sh          # builds cpfe with annotate / --proof IR support
scripts/setup-pathb-proof.sh    # builds Lean 4 NfcxxIR & nfcxx_ir
```

## Usage

Standalone prover:

```sh
scripts/pathb-proof foo.cpp
scripts/pathb-proof foo.cpp --all --std=c++20 --check-nan
scripts/pathb-proof foo.cpp --emit-lean=foo_proof.lean
```

Path B compiler (`scripts/pathb-cc.rb`) and driver (`scripts/nfcxx.rb`):

```sh
ruby scripts/pathb-cc.rb --proof-gate foo.cpp
ruby scripts/pathb-cc.rb --proof foo.cpp -o foo.o
./nfcxx -fproof foo.cpp
```

## How Lean 4 discharges all VCs

- **`bv_decide` (Lean 4 built-in SAT/bitvector solver)**: signed integer overflow, shifts (`c++17` vs `c++20+`), division by zero / `INT_MIN / -1`, array `bounds`, `nonnull`, `std::optional` / `std::vector` preconditions, and **concrete counterexamples** on refutation.
- **`omega` + `NfcxxIR.Proof` lemmas**: mathematical-integer contracts, loop invariants (`sum_step`, `sum_bound`), termination (`decreases`), and `modifies { p[lo .. hi] }` array frame conditions (`arrayRangeHavoc`).
- **Abstract IEEE-754 float model (`bv_decide`)**: `--check-nan`, `isnan`, `isinf`, `isfinite` propagation across `fadd`/`fsub`/`fmul`/`fdiv`.
- **`nfcxx_ir proof FILE...`**: validates Path B `--proof` IR forms (`annotate`, `noexcept`, `param-nonnull`, `fn-decl`) in Lean 4 (`lean/NfcxxIR/Proof.lean`).
