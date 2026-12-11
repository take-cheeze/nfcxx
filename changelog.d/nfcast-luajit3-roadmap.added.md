- nfcast (`lib/ast`) takes the rest of LuaJIT 3.0's syntax plan (issue #1475):
  - a compound assignment calls its metamethod with a third argument `true` (`__add(a, b, true)`), so the metamethod can update
    its left operand in place;
  - `...name` builds no table when the function only reads `name[k]` and `name.n`;
  - a line directive's name takes Lua's escapes, and a name that starts with a space is a string chunk.
- `State::bind_globals` (`NFCAST_BIND=1`) is the early binding of the 3.0 roadmap (issue #1092, "repurpose global+ scope"):
  - `math.abs` and the like are resolved to constants when the chunk is loaded;
  - a misspelled field (`math.maxx`) is a load error;
  - the C tier and the JIT compile kernels and loops that use the bound `math.sqrt`, `math.abs`, `math.pi` and `math.huge`.
- See `docs/notes/luajit.md`. The tests are in `tests/ast/luajit/meta.lua`, `tests/ast/luajit/bind`, `tests/ast/tier.cpp` and
  `tests/ast/jit.cpp`.
