# Path B for Windows x64 (MinGW-w64)

Path B compiles C and C++ for Windows x64 with `scripts/pathb-cc.rb --target=mingw64`. The output is a COFF object for
MinGW-w64's toolchain: `tools/qbe-as` assembles it (or `x86_64-w64-mingw32-as`, for what it refuses; `docs/notes/pathb-qbe-as.md`) and `x86_64-w64-mingw32-g++` links it, with MinGW's C runtime
and libstdc++. Programs run on Windows, or under Wine. `tests/poly/win32.sh` builds the nfcpoly Win32 test host this way (the
host, the library and Lua; see "Tests" below).

```sh
scripts/pathb-cc.rb --target=mingw64 -std=c++17 -I lib/poly prog.cpp -o prog.o
x86_64-w64-mingw32-g++ prog.o -static -o prog.exe "$(scripts/pathb-ldrt.rb --target=mingw64)" -latomic
```

The archive that `scripts/pathb-ldrt.rb --target=mingw64` builds (once, into `build/pathb-ldrt-mingw64`) and names has the runtime
helpers of `be/nfcxx_ldrt.c` (`long double`, `__int128`, `_Float128`) and EDG's for variable-length arrays and complex numbers. A
program that uses none of these links without it. Without `-static` the program uses MinGW's DLLs.

It needs the Path B harness built with MinGW-w64 installed (`scripts/setup-pathb.sh` writes the target's predefined-macro table
then; without it `pathb-dump` refuses the target) and QBE (`scripts/setup-qbe.sh`).

Link-time optimization: `--lto` and `scripts/pathb-lto.rb --run` (`docs/notes/pathb-lto.md`, "Windows x64").

## The pieces

**Front end (EDG).** `mingw64` is a target configuration of its own
(`3rd/edg/cmake/macro-conf/support/target/mingw64/base.cmakedef`, configuration #9 of the linux-x86_64 platform). It is the host
x86-64 configuration with Windows' data model, as MinGW-w64's gcc has it:

- LLP64: `long` is 4 bytes. `size_t`, `ptrdiff_t` and the C++ ABI's offset types are `long long`.
- `wchar_t` is 2 bytes (unsigned short).
- Bit-fields are allocated as MSVC does (gcc's `-mms-bitfields`, MinGW's default).
- `long double` is x87, 16 bytes, 16-aligned.
- `va_list` is a `char*`. `src/sys_predef.c` gives an x86-64 target its SysV structure only when `long` is not 4 bytes.
- The 8-byte `__atomic_*_8` / `__sync_*_8` built-ins, which EDG's table declares with `unsigned long`, take `unsigned long long`
  (`src/sys_predef.c`), and `offset_flags` of `__base_class_type_info` is `long long` (`src/lower_eh.c`), as in libstdc++'s `<cxxabi.h>`.

A layout probe compiled by both (scalars, `long`/`double` structures, MS bit-fields, unions, `wchar_t`, `max_align_t`) agrees with
MinGW gcc's static assertions.

The predefined macros are MinGW gcc's own (`scripts/win-predef.rb --mingw64`, into `lib_mingw64/predefined_macros.txt` of the
harness's base directory). This keeps gcc's `__GCC_*` (atomics, IEC 559), `__GXX_*` (ABI version, typeinfo comparison) and
`__SEH__`, as the Linux tables keep the host gcc's. EDG's built-in Linux macros (`__linux__`, `__unix__`, `_GNU_SOURCE`, ...) are
not entered for this target (`src/sys_predef.c`). Without that, `_WIN32` and `__linux__` were both defined, and portable code
took its Linux branch.

`pathb-dump --target=mingw64` is hosted: the include directories and the GNU version are those of `x86_64-w64-mingw32-g++` /
`-gcc` (`NFCXX_CXX`, `NFCXX_CC` override them). `lib/pathb/mingw64_macros.h` is preincluded. It maps `__declspec(x)` to
`__attribute__((x))`, as gcc's built-in does, and defines `__INTMAX_C` / `__UINTMAX_C`.

**IR (`be/nfcxx_ir.c`).** `va_list` is a pointer (`NFCXX_IR_VALIST_PTR=1`, as on i386): `va_copy` copies 8 bytes, and `va_arg`
reads 8-byte slots. An aggregate of 1, 2, 4 or 8 bytes is in its slot; any other size is passed by reference, and so are
`long double`, `__int128` and `_Float128`.

- The program's `long` is printed as `int` (`be/nfcxx_be.c`), so `long` in an IR text is a 64-bit integer, as on the LP64 targets.
- A `long double` result, complex or not, goes through the hidden pointer, like a structure of its size: no x87 thunks.
- `fpclassify` gives MinGW's `FP_*` values. The classification built-ins on a `long double` call glibc's names, which the archive has.
- A COMDAT constant is marked `(rodata)`. libstdc++ has its copies in `.rdata$SYM`, and GNU ld rejects a copy in `.data$SYM`.
- `std::type_info::operator==` is local to the unit. libstdc++.a defines it as an ordinary symbol, and from C++23 the header
  defines it inline; the COMDAT copy clashes (MinGW gcc 13 has the same link error at `-O0`).

**SSA route (`scripts/pathb-ssa-build`).** An IR whose first line has `(long 4)` and `(pointer 8)` is LLP64, and the QBE target must be `amd64_win` (`PATHB_QBE_TARGET`, set by `pathb-cc.rb`).

- **Weak definitions** (inline functions, template instances, their local statics, the assembly helpers) are COMDAT sections,
  `.text$SYM` / `.data$SYM` / `.rdata$SYM` with `.linkonce discard`, as MinGW gcc emits them (`win_comdat!`). A PE `.weak`
  definition is a weak external with a default (`.weak.SYM.ANCHOR`). GNU ld resolved those wrongly against libstdc++'s COMDAT
  copies of the same functions: `std::string`'s constructor overflowed the stack, and `std::vector` crashed in the demangler.
  The unwind data of a function in a COMDAT section goes into sections associated with it (gas does this).
- **`__attribute__((weak))` definitions** are PE weak externals, as gcc writes them, so that a strong definition in another object
  replaces them. Each has a section of its own: gas adds the offset of a weak symbol in its section to a reference twice, which is
  harmless at offset 0. (gcc avoids it for functions with `.def`; its weak data at another offset is read from the wrong address.)
- **Extern data** is read through a cell `.refptr.SYM`, a COMDAT constant with the object's address (`win_refptrs`, and QBE's
  `emit.c` for `copy extern`): the object can be a DLL's (`std::cout` of libstdc++-6.dll).
- **Thread-local variables** are emulated, as in MinGW's gcc: `__emutls_v.SYM` (size, alignment, index, initial value) and
  `__emutls_t.SYM` (the initial value, when it is not zero), and `__emutls_get_address` of libgcc for the address.
- **Inline assembly helpers** (`Qbe.asm_block`) take the block in `%rcx`, save `%rsi` and `%rdi` too, and leave 32 bytes of shadow space.
- **Aliases** are `.globl` (or `.weak`) and `.set`. An `ifunc` is refused: PE has no such symbol.
- **Start-up functions** go into `.ctors` / `.dtors` (priority P: `.ctors.(65535-P)`), which MinGW's CRT runs. It does not run
  `.init_array`.
- `.type` / `.size` are not written (PE has neither). The `check` helper takes its argument in `%ecx` and gives `abort` its
  32-byte shadow space.
- The GNU vector helpers (`docs/notes/pathb-vectors.md`) are compiled by MinGW's g++, as COMDAT functions.

**Code generation.** `tools/pathb-cg` makes the code (`docs/notes/pathb-cg.md`, "x86-64 Windows"), with QBE as its fallback and for
`NFCXX_PATHB_CODEGEN=qbe`. The conventions below are those of both.

**QBE (`3rd/qbe`, `amd64_win`).** QBE's Windows x64 ABI (`amd64/winabi.c`) is extended to what Path B emits:

- Every stack argument has a slot of 8 bytes, and a floating-point one is read into an SSE register.
- A copy passed by reference is 16-aligned when it has 16 bytes or more.
- `__int128` (the type `:__nfcxx_i128`) is returned in `%xmm0`, as gcc does.
- `ehptr` / `ehsel` in a landing pad are `%rax` / `%rdx`.
- Jump tables (`jtab`) are written in the function's own section, after its code, so that a COMDAT function keeps its tables.
- The prologue and epilogue keep the Windows x64 conventions, with SEH unwind information:
  - The frame is `%rbp`-based in a function with calls, varargs, `alloca` or callee-saved registers.
  - Callee-saved GPRs and XMM6–15 are stored by `mov`/`movaps` below `%rbp` (`.seh_savereg` / `.seh_savexmm`).
  - `.seh_pushreg %rbp`, `.seh_stackalloc` and `.seh_setframe` describe the frame. A function with calls ends in a `nop`,
    so that a final call's return address is inside it.
  - XMM15, QBE's SSE scratch register, is callee-saved on Windows. It is saved in any function that uses SSE.
- Exceptions use MinGW's zero-cost scheme. The function's LSDA (the Itanium layout, as on Linux) goes in `.seh_handlerdata`
  for `.seh_handler __gxx_personality_seh0, @unwind, @except` (`__gcc_personality_seh0` for cleanups only). The catch types
  are `.long CELL-.` references to `.quad` cells in `.data`, as gcc's `DW_EH_PE_pcrel|indirect` for PE. A landing pad resets
  `%rsp` to the bottom of the frame.

There is no EDG runtime for this target: exceptions, RTTI and `operator new` are MinGW's libstdc++. EDG's setjmp EH lowering
is not used (Path B always lowers to tables), so the configuration's `SETJMP_FUNC` names no function nfcxx defines.

## Tests

`tests/poly/win32.sh` builds `tests/poly/sys.cpp` with the Lua backend twice on x86_64. Once with MinGW's g++, and once with
Path B: `tests/poly/sys.cpp`, `lib/poly/nfcpoly.cpp`, `nfcpoly_lua.cpp`, `nfcpoly_sys.cpp` and the Lua sources (with `ldo.c` as
C++) through `pathb-cc.rb --target=mingw64`. The win32metadata table is compiled by MinGW's gcc. It is 6 MB of generated
initializers, over the front end's 300 s limit. Path B does compile it with `--timeout=0`, in 44 minutes, and a program with
everything compiled by Path B, the table included, passes the same 55 checks; the test keeps gcc for the table to stay fast. Both builds run
under Wine, and both pass all 55 checks: the Win32 calls through `win32_call` and the metadata table, `Mem`, and exceptions
thrown by host functions and caught across the script engine. `WIN32_COMPILERS=gcc` or `pathb` selects one. i686 is built by
gcc only (Path B's i386 target is Linux's).

`tests/pathb-windows/run.sh` runs the Linux corpora (`tests/pathb-qbe/cases`, `tests/pathb-qbe/multi`, `tests/cases`) for Windows
under Wine: 217 programs. 188 give their `EXPECT` status. 13 do not, and give the same status as MinGW's g++ (a `long` of 4 bytes, no
null weak references). 13 are not for this target: g++ does not build them. 3 are in `known.txt` with the reason. The counts are the
same with `qbe-as` and with gas, and linked with `-static` and with MinGW's DLLs (`--shared`). The `multi` cases have units compiled by
gcc for the other side of the calling convention. Nothing was run on Windows itself, only under Wine 9.

`.github/workflows/pathb-windows.yml` runs it both ways, and `tests/poly/win32.sh`, on changes to Path B and to the submodule pins.
It sets `PATHB_WINDOWS_REQUIRE=1`, which makes a missing tool or front-end target a failure and not a SKIP: a pin bump that
drops the target's commits has happened, and nothing noticed.

Not done: i686 Windows, the loop vectorizer (its QBE pass is `amd64_sysv` only), `-g` line tables (no CodeView or DWARF for PE), and
the nfcxx driver (`nfcxx --target=...`). Only `pathb-cc.rb` takes the target. GNU vectors in a signature are passed between Path B units
only. A function with calls saves `%xmm6`-`%xmm14` whether it uses them or not: QBE treats every SSE register as the caller's.
