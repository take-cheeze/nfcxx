- nfcast (`lib/ast`) parses the LuaJIT 3.0 syntax: the ternary `c ? a : b`, safe navigation `a?.b` / `a?.[k]` / `f?.(x)` /
  `o?.:m()` / `o:m?.()`, nil-coalescing `a ?? b`, `!`, `&&`, `||`, `!=`, the arithmetic shift `~>>` (with `__sar`), compound
  assignment (`+= -= *= /= //= %= &= |= ~= <<= >>= ~>>= ..=`), the soft keywords `continue` and `const`, short functions
  (`x -> e`, `|a, b| -> e`), named varargs `...name`, underscores in numbers and `# line "file"` directives, with LuaJIT's
  semantics and error messages. The C tier and the JIT compile `continue`, `?:` and `~>>` in hot loops.
- nfcast has LuaJIT's `bit` library and `table.new` / `table.clear`.
- `NFCAST_EXT=0` (or `State::ext_syntax = false`) restores the strict Lua 5.4 parser and leaves out those libraries.
- See `docs/notes/luajit.md`. The tests are in `tests/ast/luajit` and `tests/ast/jit.cpp`.
