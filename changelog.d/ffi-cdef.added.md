- `lib/ffi/nfcffi_cdef.hpp` declares C functions at run time (as LuaJIT's `ffi.cdef` does) and calls them directly on x86-64 System V,
  with no compiler. It handles integers, floats, doubles, pointers, strings and variadic functions; it does not handle structs or
  callbacks.
- nfcast (`lib/ast`) gets LuaJIT-style `ffi.cdef`, `ffi.C.name(...)`, `ffi.load`, `ffi.string` and `ffi.buffer` when `NFCAST_FFI=1`.
- nfcpoly's `Context::enable_ffi()` gives the same functions to every language: `ffi.cdef`, `ffi.call`, `ffi.load`, `ffi.buffer`
  and `ffi.string`.
- Tests: `tests/ast/luajit/ffi/ffi.lua` and `tests/poly/ffi.cpp`.
