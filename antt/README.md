# antt/: AnTT side of nfcxx

The AnTT project of nfcxx, beside `lean/`: see `docs/notes/antt.md`.

    scripts/setup-antt.sh               # build AnTT into build/antt (~15 min)
    cd antt && ../build/antt/bin/antt check src
    tests/antt/run.sh                   # antt check, the slow kernel antt-core, a wrong proof refused

- `src/Poly.antt`: the verified validator for reordered instances (`lean/NfcxxIR/Poly.lean`), `valid_sound` proved.
- `src/PolyExample.antt`: worked cases computed by `refl`.
- `src/NatEq.antt`: equality of unary naturals with its soundness, for the traces.
- `../scripts/uopgen/antt_trace.rb`: an instance trace of uopgen as an AnTT module whose `refl` proves `valid`'s verdict on it.
- `../scripts/antt-contracts.rb`: Rattle-style `requires`/`ensures` in magic comments of any input language, typed by AnTT (`docs/notes/antt-contracts.md`).
- `src/Ir.antt`: the Path B IR, a subset, with an executable semantics: `scripts/antt-ir.rb` turns the IR of a function and its contract into a term and a statement to prove (`tests/antt/contracts/ClampProof.antt`).
- `src/Hoare.antt`: verification conditions `wpc`/`wp` for the IR subset, loops through an invariant, with their soundness (`wp_sound`, `run_sound`, `run_sound_inv`); the proofs of `clamp`, `twice`, `max3` and `mul3` go through it.
- `../scripts/antt-verify.rb`: a C++ source with `//@` contracts and `//@ proof` lines to a verdict, in one command.
