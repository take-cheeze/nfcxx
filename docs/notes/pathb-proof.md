# Path B proof verification (`pathb-proof`)

Status: implemented on the Path B C++ route, with optional Lean 4 kernel verification (`--lean-kernel` / `nfcxx_ir proof`).

Original inspiration and contract notation: **[faithandbrave/proof_cpp](https://github.com/faithandbrave/proof_cpp)** (Akira Takahashi).

## Overview

`pathb-proof` verifies C++ functions at the Path B mid-level IR (`be/nfcxx_ir.c`, `pathb-dump --ir --proof`) using symbolic execution and Z3 (`z3-solver`), and can additionally emit and check Lean 4 proof certificates against nfcxx's Lean 4 kernel (`lean/NfcxxIR`).

```
C++ source ──cpfe (--ir --proof)──▶ Path B IR ──▶ [ pathb-proof (Z3) ] ──▶ pass / counterexample
                                                      │
                                           --lean-kernel / --emit-lean
                                                      ▼
                                         lean/NfcxxIR (nfcxx_ir proof + lake env lean)
```

## Setup

```sh
scripts/setup-pathb.sh          # builds cpfe with annotate / --proof IR support
scripts/setup-pathb-proof.sh    # creates build/pathb-proof/.venv with z3-solver
cd lean && lake build nfcxx_ir  # optional: builds the Lean 4 kernel binary
```

## Usage

Standalone prover:

```sh
scripts/pathb-proof foo.cpp
scripts/pathb-proof foo.cpp --all --std=c++20 --check-nan
scripts/pathb-proof foo.cpp --lean-kernel --emit-lean=foo_proof.lean
```

Path B compiler (`scripts/pathb-cc.rb`) and driver (`scripts/nfcxx.rb`):

```sh
ruby scripts/pathb-cc.rb --proof-gate foo.cpp
ruby scripts/pathb-cc.rb --proof --proof-lean-kernel foo.cpp -o foo.o
./nfcxx -fproof foo.cpp
```

## Lean 4 kernel integration (`lean/NfcxxIR/Proof.lean`)

- `nfcxx_ir proof FILE...`: validates Path B `--proof` IR forms (`annotate`, `noexcept`, `param-nonnull`, `fn-decl`) in Lean 4 (`lean/NfcxxIR/Proof.lean`).
- `pathb-proof --lean-kernel`: runs `nfcxx_ir proof` on the IR and emits a Lean 4 proof module (`import NfcxxIR`) discharging linear-arithmetic and ground verification conditions via Lean 4's `omega` and `decide` tactics, type-checked by `lake env lean`. Any VC outside Lean's `omega`/`decide` fragment (e.g. nonlinear multiplication, floating-point, or array theory) is explicitly marked as discharged by Z3 without `sorry`.
