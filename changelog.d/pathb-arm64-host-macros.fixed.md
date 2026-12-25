- Path B on arm64 hosts defines `__aarch64__` (and `__arm64__` on macOS), not `__x86_64__` and `__SSE2__`. On macOS a program that
  calls `stat` links now. `__ARM_NEON` is not defined: Path B has no `<arm_neon.h>`.
- Path B on arm64 Linux: plain `char` is unsigned, as in the ABI and with GCC. It was unsigned in constant expressions and signed at run
  time. `nfcxx` takes `-fsigned-char` and `-funsigned-char`, which it ignored with a warning.
- Path B on arm64 Linux: `va_arg(ap, long double)` moves on to the next argument.
- Path B on arm64 Linux: `wchar_t` is `unsigned int`, as in the ABI and with GCC. It was `int`.
- Path B on arm64 Linux: `long double` is IEEE binary128 in constants, limits and `__LDBL_*` too, and its calling convention is on by
  default. Constants had x87's 64 bits of precision, and programs that pass a `long double` were built with GCC
  (`NFCXX_LONG_DOUBLE_ABI=off` refuses them as before).
- Path B on arm64 macOS: `long double` is 8 bytes, as in the ABI, and `__LDBL_*` match. It was x87's 16-byte type, and programs that
  pass one did not build. `__linux__`, `__unix__`, `__ELF__` and `_GNU_SOURCE` are no longer defined there.
- Path B on arm64: a variadic function, or one with all argument registers in use, can return a class with a copy constructor or
  destructor.
- Path B on arm64 Linux: `*` and `/` of `std::complex<long double>` crashed in a program that does not use `<iostream>`.
- Path B on arm64: `va_list` is the ABI's type, `std::__va_list` on Linux and `char *` on macOS. It was x86-64's: `sizeof` and the layout of a
  struct that holds one were wrong, and a C++ function with a `va_list` parameter did not link with the host compiler's objects.
- Path B on arm64 Linux: a variadic function can have a `long double` parameter or result, and be called through a pointer. A function
  that returns a class with a copy constructor or destructor and has a `long double` parameter was not defined under its name, and
  calls of one from another object passed the wrong argument.
- Path B on arm64 macOS: a call through a pointer to a variadic function that returns a class crashed.
