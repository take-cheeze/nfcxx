- `-flto` on Path B: a parameter for which every call of an internal function passes the same constant is that constant inside
  the function. Lua's `table.sort` runs 7% faster. `NFCXX_LTO_CONST_PARAMS=0` turns it off.
