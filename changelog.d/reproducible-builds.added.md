- Reproducible builds (`docs/notes/reproducible.md`): `SOURCE_DATE_EPOCH` sets `__DATE__` and `__TIME__`, `-ffile-prefix-map=`,
  `-fmacro-prefix-map=` and `-fdebug-prefix-map=` work, and `NFCXX_PATHB_FALLBACK=none` makes a program that the default backend does
  not build an error instead of a gcc build.
- An nfcxx tree that cannot be written (an installed copy, a Nix store path) compiles and links; files made on first use go to a directory
  of the user's (`NFCXX_STATE_DIR`).
