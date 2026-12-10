// nfcpoly: operating system access for scripts, opt-in: raw Linux system calls, calls into native libraries (the Win32 API
// on Windows: kernel32.dll, user32.dll, ...; any shared object on POSIX) and native memory, for every language of a Context
// (docs/notes/poly.md, "System calls and the Win32 API"). Link nfcpoly_sys.cpp (-ldl on older glibc).
//
//   nfcpoly::Context ctx;
//   nfcpoly::bind_sys(ctx);      // without this call a script has none of the names below
//   ctx.eval_void("ruby",   "syscall(syscall_nr('write'), 1, \"hi\\n\", 3)");                       // Linux
//   ctx.eval_void("python", "win32_call('user32', 'MessageBoxA', 'i32', 0, 'text', 'title', 0)");   // Windows
//
// Linux only
//   syscall(nr [, a1 .. a6])          the raw system call NR; returns what the kernel returns, -errno on failure
//   syscall_nr(name)                  the number of a system call on this architecture ("write", "getpid", ...); an error when unknown
//   sys_const(name)                   an integer constant of the headers (O_CREAT, AT_FDCWD, EPOLLIN, EBADF, TIOCGWINSZ, ...)
//   sys_sizeof(struct [, field]), sys_offsetof(struct, field)   the layout of a structure ("stat", "st_size")
//   syscall_nr and these three come from tables generated from the target's own headers (scripts/gen-poly-linux-sys.rb:
//   lib/poly/nfcpoly_sys_linux_<arch>.inc, x86_64, aarch64 and riscv64); on another architecture they know no names.
// Every platform
//   native_call(lib, sym, ret [, a1 .. a12])   calls the function SYM of the library LIB (dlopen / LoadLibrary; nil or "" is the
//                                     program itself). RET is the C return type: "void" (nil), "i8" "u8" "i16" "u16" "i32" "u32"
//                                     "i64" "u64" "ptr" (integers), "bool" (an int, nonzero is true), "str" (a char* read as a
//                                     NUL-terminated string, nil for NULL), "wstr" (the same for a UTF-16 wchar_t* on Windows)
//   native_error()                    errno (POSIX) or GetLastError() (Windows) as it was right after the last native_call / syscall
//   strerror(code)                    the text of an errno value (POSIX) or of a GetLastError code (Windows)
// Windows only (the same functions under their Win32 names)
//   win32_call(dll, sym, ret [, a1 .. a12])   native_call; on 32-bit x86 the function is __stdcall (WINAPI)
//   win32_last_error()                native_error
// Windows, built with -DNFCPOLY_SYS_WIN32_META and the table of scripts/setup-poly-win32meta.sh (Microsoft's win32metadata)
//   win32(name [, a1 .. a12])         calls the API function name with the DLL, arity, return type and calling convention of the
//                                     metadata; a string for a PWSTR parameter is passed as UTF-16
//   win32_const(name)                 an integer constant of the Win32 API (MB_OK, ERROR_INVALID_HANDLE, ...)
//   win32_fn(name)                    the signature win32 uses, as text
//
// Arguments of syscall, native_call and win32_call are integer-class only (no float or double parameter): nil is 0 (NULL),
// false / true are 0 / 1, an integer is passed as it is (a negative one as its two's complement), a Mem is its address, and a
// string is the address of a NUL-terminated copy that lives for the call (read-only for the callee: what it writes there is
// lost; pass a Mem for an output buffer). Variadic functions (printf) must not be called this way.
//
// Mem: native memory owned by the script (freed when the script's wrapper is collected; zero-filled)
//   Mem.new(size)                     size bytes (Go: NewMem(size))
//   mem_str(s), mem_wstr(s)           a Mem holding S and a NUL: bytes, or UTF-16 code units (S is UTF-8; for the W functions of Win32)
//   m.addr(), m.size()                the address (an integer, to store inside structures) and the size in bytes
//   m.read(off, len), m.write(off, s) bytes as a string; write returns the number of bytes written
//   m.cstr(off), m.wstr(off)          the NUL-terminated string at OFF (wstr: UTF-16, returned as UTF-8)
//   m.get(off, type), m.set(off, type, v)   one value of TYPE: "i8" .. "u64", "ptr", "f32", "f64" (native byte order)
//   every access is bounds checked
// mem_read(addr, len), mem_cstr(addr), mem_wcstr(addr)    reads memory at a raw address (from a returned pointer): not checked
//
// The ast engine and astro get the functions; astro has no classes, so it has no Mem (a string argument still works).
// There is no sandbox: a script that has these can do anything the process can, and a wrong pointer crashes the process.
#pragma once
#include "nfcpoly.hpp"

namespace nfcpoly {

void bind_sys(Context& ctx);

}  // namespace nfcpoly
