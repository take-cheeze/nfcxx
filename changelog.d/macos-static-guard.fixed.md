- macOS (`--backend=gcc`): in a shared library nfcxx built, a function's second local `static` could be taken as already
  constructed, because the guard variables were 4 bytes where the system's runtime writes 8. Rebuild the front end
  (`scripts/setup-edg.sh`).
