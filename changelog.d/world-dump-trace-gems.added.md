- In a bc2cpp build that keeps every method's bytecode (`BC2CPP_BYTECODE_KEPT=1`, the script world), a reflective send
  in a method body no longer keeps every body. What it may call stays callable, interpreted, so it is a note. When the
  world dump traced the site, the names it was called with become roots and are compiled, without
  `BC2CPP_WORLD_TRUST_TRACE=1` and from any trace (`docs/notes/mrbbc-world-dump.md`). `compiled_run.rb --world-dump` now
  takes the dump with `--until exit` and the first benchmark's arguments, so the trace covers a whole run.
- `mrbbc_lower --unused-gems` prints the gems a program can leave out: no method or class it can name is theirs
  (`docs/notes/mrbbc-pathb.md`). `--without-unused-gems` lowers without them, and `BC2CPP_MRBBC_UNUSED_GEMS=1` makes
  bc2cpp's mrbbc backend and the script-world builder do so and link without their runtime parts. A program that makes
  Symbols at run time and calls methods by them keeps every gem. For `scripts/llvm-to-pathb.rb`, 13 gems go, and the
  mrbbc build's `.text` is 12 KB smaller.
