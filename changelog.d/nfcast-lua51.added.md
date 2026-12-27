- nfcast (`lib/ast`) runs Lua 5.1 programs with `State::lua51` (or `NFCAST_LUA51=1`): numbers are floats that print without `.0`,
  integer arguments are truncated, `goto` is a name, unknown escapes stand for their character, vararg functions have `arg`, and the
  libraries have 5.1's functions (`unpack`, `loadstring`, `table.getn`, `math.pow` ..). `docs/notes/ast.md`, "Lua 5.1".
