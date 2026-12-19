# antt/: AnTT side of nfcxx

The AnTT project of nfcxx, beside `lean/`: see `docs/notes/antt.md`.

    scripts/setup-antt.sh               # build AnTT into build/antt (~15 min)
    cd antt && ../build/antt/bin/antt check src
    tests/antt/run.sh                   # antt check, the slow kernel antt-core, a wrong proof refused

- `src/Poly.antt`: the verified validator for reordered instances (`lean/NfcxxIR/Poly.lean`), `valid_sound` proved.
- `src/PolyExample.antt`: worked cases computed by `refl`.
