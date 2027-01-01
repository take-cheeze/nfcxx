# AnTT beside Lean (`antt/`)

[AnTT](https://github.com/anthropics/rattle/tree/main/antt) is a proof assistant for predicative Cartesian cubical type
theory (research preview, Apache 2.0): a dependent type theory with Agda-like syntax, a small kernel that rechecks every
term the elaborator makes, and a second, slow kernel (`antt-core`) that rechecks the terms `antt check` wrote. nfcxx keeps
its formal side in Lean 4 (`lean/`, `docs/notes/lean-pathb.md`); `antt/` is the same kind of project in AnTT, with the same
set-up (a pinned tool built by a script into `build/`, a test that skips when the tool is missing).

## Set-up

    scripts/setup-antt.sh   # shallow, sparse clone of the pinned rattle commit into build/antt-src, cargo build --release
    tests/antt/run.sh       # skips with a message when build/antt/bin/antt is missing

The build needs rustup (the nightly in `antt/rust-toolchain.toml`, fetched by it) and a C compiler; it takes about 15 minutes
and 9 GiB of memory on a first run. It installs `build/antt/bin/antt`, `build/antt/bin/antt-core` and `build/antt/lib`, AnTT's
standard library with its links resolved (`cp -rL`; the library keeps ported files as links into `third_party/`).
`ANTT_SRC` names a checkout of the rattle repository to build instead of cloning.

`antt/antt-project.json` is the project file: the library `nfcxx` (`src/`) mounting `std` from `../build/antt/lib`.

    cd antt && ../build/antt/bin/antt check src            # the finishing line: exit 0 only with no hole and no error
    cd antt && ../build/antt/bin/antt check --allow-holes --goals src   # while working: each hole's context and goal

## What is there

- `src/Poly.antt`: `lean/NfcxxIR/Poly.lean` in AnTT, the PolCert criterion for reordered instances
  (`docs/notes/uop-validate.md`). `valid src tgt` holds when `tgt` runs `src`'s instances, each once, with every conflicting
  pair in the same order; `valid_sound` proves that `tgt` then ends in `src`'s state for any meaning of the instances
  (`Sem`) that writes only its write locations and computes them only from its read locations. The proof goes through
  `split_spec`, `exec_append`, `commute` and `hoist`, as the Lean one does.
- `src/Ir.antt`: the IR of nfcxx (`docs/notes/pathb-stage2.md`) in AnTT, a subset (unsigned integers, registers, slots, `if`, `loop`)
  with an executable semantics, for the proofs about C++ functions of `docs/notes/antt-contracts.md`.
- `src/NatEq.antt`: equality of naturals with its soundness, for the traces.
- `src/PolyExample.antt`: three instances over two locations. `valid` is computed by `refl`: a hoisting that keeps every
  conflicting pair in order is valid; a swap of a conflicting pair, an instance that is not in the source, and one that runs
  twice are not.

Differences from the Lean file, all in what the statements are over: locations and instances are any types with a Boolean
equality test that is sound (`leqb_sound`, `ieq_sound`), where Lean has `Nat` locations and the derived `DecidableEq` of its
record `Inst`; membership is the Boolean `memb`, in the validator and in the two laws of a meaning (`frame`, `local_`), where
Lean has `∈`. A client instantiates the section's parameters, as `PolyExample.antt` does. The trace reader (`parseTrace`) and
`explain` stay on the Lean side, which is the executable: AnTT has no `main`, so `nfcxx_ir poly` keeps running `valid` on
the traces of `scripts/uopgen/uopgen.rb --validate --trace`, and what AnTT adds is the proof, checked a second time by a
different kernel.

## Lean and AnTT on the same traces

`lean/` and `antt/` meet at the instance traces that `scripts/uopgen/validate.rb` writes (`V.trace`, the files `nfcxx_ir poly`
reads, `docs/notes/uop-validate.md`). `scripts/uopgen/antt_trace.rb TRACE` turns one into an AnTT module: the writes and reads of
each instance as a table, the source and target as lists of ids, and one claim, `valid ... src tgt ≡ true` (or `≡ false` with
`--expect=invalid`), proved by `refl`. `antt check` accepts the module exactly when the proved `valid` (`antt/src/Poly.antt`,
numbers compared by `antt/src/NatEq.antt`) gives that verdict, so the verdict on a real trace is computed by the function that
`valid_sound` is about. `tests/antt/run.sh` does this for three traces from `tests/antt/mktrace.rb` (the 400 instances of the
tiled matmul, the same with the first target instance moved to the end, and a small matmul), and, where the Lean checker is built
(`cd lean && lake build nfcxx_ir`), runs `nfcxx_ir poly` on the same files and requires the same verdict. The Lean side of that
comparison runs where the Lean checker is built (`cd lean && lake build nfcxx_ir`; the toolchain of `lean/lean-toolchain` through elan): the three traces agree. It skips when the binary is absent.

This does not prove that Lean's `valid` and AnTT's `valid` are the same function: they are two ports of one definition, and the
agreement on traces is a test. What is proved, in AnTT, is soundness of the AnTT one; the Lean file has its own proof of the Lean one.

## What is checked

`tests/antt/run.sh`:

1. `antt check src` accepts every module, with no hole (the cache is a fresh directory, so nothing is taken on trust).
2. `antt-core --show NAME` over the cache of that check rechecks `valid_sound`, `commute`, `hoist` and `split_spec` with the
   slow kernel and reports `axioms: none`; its printed statement is the one to read against the intended claim.
3. A copy of the project with a false claim added (`tests/antt/Bad.antt`: the swapped pair is valid) is refused.
4. The traces above: AnTT's verdict, and Lean's when it is built.

What is trusted is what AnTT says it trusts (its fast kernel, serializer, cache and the Rust toolchain; `antt/README.md` of the
rattle repository, "Trusted base"), and that the elaborator turns the text into the intended statement.

## AnTT in short, from this port

- A definition is shut until an `unfolding f` line under the signature, and a recursive call must be on part of the clause's
  pattern; a `where` helper cannot call the function it is under, so the call is made in the clause and passed in.
- A case split that keeps the equation is a helper over the value and `refl`, as `split_spec` does for `ieq y x` and for
  the result of `split`.
- The tactics are terms (`rw`, `simp`, `cc`, `omega`, `grind`); the proofs here are written with paths, `∙`, `ap` and `rw`.
- `antt check --allow-holes --goals src` shows each hole's goal.
