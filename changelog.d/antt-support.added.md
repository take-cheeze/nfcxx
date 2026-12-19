- antt: AnTT (Anthropic's cubical proof assistant, `anthropics/rattle` `antt/`) beside Lean. `scripts/setup-antt.sh` builds the
  pinned AnTT into `build/antt`; `antt/` is an AnTT project with `lean/NfcxxIR/Poly.lean` ported (`valid_sound`, the PolCert
  reordering criterion, proved) and worked cases computed by `refl`; `tests/antt/run.sh` runs `antt check`, rechecks with the
  slow kernel `antt-core` and refuses a wrong proof (skips without antt); `docs/notes/antt.md`.
