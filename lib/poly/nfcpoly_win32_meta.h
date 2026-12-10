/* nfcpoly: the Win32 API as data, generated from Microsoft's win32metadata (Windows.Win32.winmd of the NuGet package
 * Microsoft.Windows.SDK.Win32Metadata) by scripts/gen-poly-win32meta.rb, which scripts/setup-poly-win32meta.sh runs into
 * build/poly-win32meta/nfcpoly_win32_meta.c. lib/poly/nfcpoly_sys.cpp reads it on Windows (win32_const, win32_fn, win32):
 * docs/notes/poly.md, "System calls and the Win32 API". Plain C, so that any C or C++ compiler builds the generated file. */
#ifndef NFCPOLY_WIN32_META_H
#define NFCPOLY_WIN32_META_H

#ifdef __cplusplus
extern "C" {
#endif

/* The C type of a parameter or a result, as far as a call through machine words needs it. */
enum nfcpoly_w32_type {
  NFCPOLY_W32_VOID = 0,
  NFCPOLY_W32_I8, NFCPOLY_W32_U8, NFCPOLY_W32_I16, NFCPOLY_W32_U16, NFCPOLY_W32_I32, NFCPOLY_W32_U32,
  NFCPOLY_W32_I64, NFCPOLY_W32_U64,
  NFCPOLY_W32_ISIZE, NFCPOLY_W32_USIZE, /* pointer-sized integers (INT_PTR, LPARAM, SIZE_T, ...) */
  NFCPOLY_W32_PTR,                      /* any other pointer, a handle (HWND, HANDLE, ...), a function pointer, a COM interface */
  NFCPOLY_W32_PSTR,                     /* char* text: PSTR, PCSTR */
  NFCPOLY_W32_PWSTR,                    /* UTF-16 text: PWSTR, PCWSTR */
  NFCPOLY_W32_BOOL,                     /* BOOL, a 32-bit int */
  NFCPOLY_W32_BOOLEAN,                  /* BOOLEAN, an 8-bit unsigned */
  NFCPOLY_W32_F32, NFCPOLY_W32_F64,
  NFCPOLY_W32_STRUCT,                   /* a structure or union passed or returned by value */
  NFCPOLY_W32_OTHER                     /* anything else the generator could not classify */
};

/* An integer constant or enum member, by its C name (MB_OK, ERROR_ACCESS_DENIED, ...). Sorted by name (strcmp). */
struct nfcpoly_w32_const {
  const char* name;
  long long value;  /* unsigned 64-bit values as their bit pattern */
};

/* flags of a function */
#define NFCPOLY_W32_SETLASTERROR 0x01u /* the metadata says the function sets the last error */
#define NFCPOLY_W32_CDECL 0x02u        /* __cdecl; otherwise WINAPI (__stdcall on x86) */
#define NFCPOLY_W32_ARCH_X86 0x10u     /* the architectures that have it; all three when the metadata names none */
#define NFCPOLY_W32_ARCH_X64 0x20u
#define NFCPOLY_W32_ARCH_ARM64 0x40u

/* An exported function. Sorted by name (strcmp); a name may repeat with different architectures. */
struct nfcpoly_w32_fn {
  const char* name;      /* MessageBoxW */
  const char* dll;       /* the DLL the metadata names, as written there (USER32.dll) */
  unsigned int params;   /* index of the first parameter type in nfcpoly_w32_params */
  unsigned char nparams;
  unsigned char ret;     /* enum nfcpoly_w32_type */
  unsigned char flags;
};

extern const struct nfcpoly_w32_const nfcpoly_w32_consts[];
extern const unsigned int nfcpoly_w32_nconsts;
extern const struct nfcpoly_w32_fn nfcpoly_w32_fns[];
extern const unsigned int nfcpoly_w32_nfns;
extern const unsigned char nfcpoly_w32_params[]; /* enum nfcpoly_w32_type, nparams per function */
extern const char nfcpoly_w32_version[];        /* the version of the metadata package the tables were generated from */

#ifdef __cplusplus
}
#endif
#endif
