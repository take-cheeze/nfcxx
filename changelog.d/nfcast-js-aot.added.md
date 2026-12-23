- `tools/nfcast-js-aot` lowers JavaScript functions to C++ to be built into a player next to nfcast-js, for targets without
  a JIT (WebAssembly, PSP). A function a game's script compiles to the same bytecode runs lowered, anything else is
  interpreted as before. An integer kernel runs 17 times faster, code over
  typed arrays and classes 1.8 times, object-heavy code 1.2 to 1.4 times. `docs/notes/nfcast-js.md`, "Ahead of time".
