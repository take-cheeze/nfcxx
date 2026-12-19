- antt: AnTT (Anthropic's cubical proof assistant, `anthropics/rattle` `antt/`) beside Lean. `scripts/setup-antt.sh` builds the
  pinned AnTT into `build/antt`; `antt/` is an AnTT project with `lean/NfcxxIR/Poly.lean` ported (`valid_sound`, the PolCert
  reordering criterion, proved) and worked cases computed by `refl`; `tests/antt/run.sh` runs `antt check`, rechecks with the
  slow kernel `antt-core` and refuses a wrong proof (skips without antt); `docs/notes/antt.md`.
  `scripts/uopgen/antt_trace.rb` turns a uopgen instance trace (the file `nfcxx_ir poly` reads) into an AnTT module that states the
  verdict of the proved `valid` and proves it by `refl`; `tests/antt/run.sh` runs three traces through it and compares with
  `nfcxx_ir poly` when the Lean checker is built.
