- Path B compiles C and C++ for Windows x64: `scripts/pathb-cc.rb --target=mingw64` writes a COFF object for MinGW-w64's
  assembler and linker (MinGW's C runtime and libstdc++). It adds EDG's `mingw64` target (LLP64, MS bit-fields, 2-byte `wchar_t`,
  MinGW gcc's predefined macros) and QBE `amd64_win` landing pads, jump tables, SEH unwind information and the
  `__gxx_personality_seh0` exception tables. Weak definitions become COMDAT sections, and start-up functions go in `.ctors`.
  `tests/poly/win32.sh` builds the nfcpoly Win32 test host (host, library and Lua) with it and runs it under Wine: 55 of 55
  checks. See `docs/notes/pathb-windows.md`.
