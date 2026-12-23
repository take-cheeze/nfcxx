# Path B for Windows x64 (MinGW-w64)

Path B compiles C and C++ for Windows x64 with `scripts/pathb-cc.rb --target=mingw64`. The output is a COFF object for
MinGW-w64's toolchain: `tools/qbe-as` assembles it (or `x86_64-w64-mingw32-as`, for what it refuses; `docs/notes/pathb-qbe-as.md`) and `x86_64-w64-mingw32-g++` links it, with MinGW's C runtime
and libstdc++. Programs run on Windows, or under Wine. `tests/poly/win32.sh` builds the nfcpoly Win32 test host this way (the
host, the library and Lua; see "Tests" below).

```sh
scripts/pathb-cc.rb --target=mingw64 -std=c++17 -I lib/poly prog.cpp -o prog.o
x86_64-w64-mingw32-g++ prog.o -static -o prog.exe
```

It needs the Path B harness built with MinGW-w64 installed (`scripts/setup-pathb.sh` writes the target's predefined-macro table
then; without it `pathb-dump` refuses the target) and QBE (`scripts/setup-qbe.sh`).

## The pieces

**Front end (EDG).** `mingw64` is a target configuration of its own
(`3rd/edg/cmake/macro-conf/support/target/mingw64/base.cmakedef`, configuration #8 of the linux-x86_64 platform). It is the host
x86-64 configuration with Windows' data model, as MinGW-w64's gcc has it:

- LLP64: `long` is 4 bytes. `size_t`, `ptrdiff_t` and the C++ ABI's offset types are `long long`.
- `wchar_t` is 2 bytes (unsigned short).
- Bit-fields are allocated as MSVC does (gcc's `-mms-bitfields`, MinGW's default).
- `long double` is x87, 16 bytes, 16-aligned.
- `va_list` is a `char*`. `src/sys_predef.c` gives an x86-64 target its SysV structure only when `long` is not 4 bytes.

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
reads 8-byte slots. An aggregate of 1, 2, 4 or 8 bytes is in its slot; any other size is passed by reference.

**SSA route (`scripts/pathb-ssa-build`).** An IR whose first line has `(long 4)` and `(pointer 8)` is LLP64. `long` is read as
`int`, and the QBE target must be `amd64_win` (`PATHB_QBE_TARGET`, set by `pathb-cc.rb`).

- **Weak definitions** (inline functions, template instances, their local statics, the assembly helpers) are COMDAT sections,
  `.text$SYM` / `.data$SYM` / `.bss$SYM` with `.linkonce discard`, as MinGW gcc emits them (`win_comdat!`). A PE `.weak`
  definition is a weak external with a default (`.weak.SYM.ANCHOR`). GNU ld resolved those wrongly against libstdc++'s COMDAT
  copies of the same functions: `std::string`'s constructor overflowed the stack, and `std::vector` crashed in the demangler.
  The unwind data of a function in a COMDAT section goes into sections associated with it (gas does this).
- **Start-up functions** go into `.ctors` / `.dtors` (priority P: `.ctors.(65535-P)`), which MinGW's CRT runs. It does not run
  `.init_array`.
- `.type` / `.size` are not written (PE has neither). The `check` helper takes its argument in `%ecx` and gives `abort` its
  32-byte shadow space. Thread-local variables are refused (no TLS model yet).

**QBE (`3rd/qbe`, `amd64_win`).** QBE's Windows x64 ABI (`amd64/winabi.c`) is extended to what Path B emits:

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

Checked by hand, besides the test: C (`printf` with varargs, doubles, `long`), structures passed and returned between Path B and
gcc code (8, 12 and 16 bytes, mixed int/float arguments), `std::string`, `std::vector`, and `try`/`catch` across frames.

Not done: i686 Windows, thread-local variables, the loop vectorizer (its QBE pass is `amd64_sysv` only), `-g` line tables
(no CodeView or DWARF for PE), symbol aliases (`.set` with an ELF `.type`), and the nfcxx driver (`nfcxx --target=...`). Only
`pathb-cc.rb` takes the target.
