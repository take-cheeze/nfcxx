- Lean frontend: a portable C route. `scripts/lean-pathb-run.sh -c DIR` writes a lowered module as C
  (`scripts/lean-pathb-c-emit.rb`) with the runtime, for targets QBE has no assembly for or none that was ever run:
  macOS, Windows, WebAssembly. The runtime builds without its POSIX-only parts (`-DLEANRT_PORTABLE`), with POSIX
  threads, Win32 threads or none, and no longer assumes a 64-bit `long`. `leanrt.h` declares every function the
  lowering can call. The proved autograd built this way for wasm32 answers every test case like the native library.
  docs/notes/lean-pathb.md, "Portable C".
