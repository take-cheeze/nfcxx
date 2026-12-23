- pathb: `pathb-cc --target=mingw64` (Windows x64, MinGW-w64) works again and covers most of what the Linux target does: thread-local
  variables (emulated TLS), extern data in DLLs, `long double`, `__int128`, `_Float128`, variable-length arrays, inline assembly, GNU vectors,
  aliases and weak definitions. `scripts/pathb-ldrt.rb --target=mingw64` builds the runtime archive a program links.
  `tests/pathb-windows/run.sh` runs the Path B corpora under Wine (`docs/notes/pathb-windows.md`).
