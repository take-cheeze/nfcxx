-- The ffi library (NFCAST_FFI=1; docs/notes/luajit.md, "ffi"): C prototypes declared at run time and called directly. The
-- functions are the C library's and libm's, so the output is the same everywhere glibc is.
ffi.cdef[[
  size_t strlen(const char *s);
  int abs(int);
  long labs(long);
  double ldexp(double x, int exp);
  int snprintf(char *buf, size_t n, const char *fmt, ...);
  void *memset(void *s, int c, size_t n);
  char *strchr(const char *s, int c);
  int toupper(int c);
  int strcmp(const char *a, const char *b);
  unsigned long long strtoull(const char *s, char **end, int base);
  double strtod(const char *s, char **end);
  typedef struct _IO_FILE FILE;
  int qsort_like(void *base, int (*cmp)(const void *, const void *));  /* declared, never called */
  double fabs(double); float sqrtf(float); float fmaf(float, float, float);
]]
local C = ffi.C
print(C.strlen("hello"), C.abs(-7), C.labs(-12345678901), C.ldexp(0.75, 4), C.ldexp(3, 1))
print(C.toupper(97), C.strcmp("abc", "abd") < 0, C.strchr("key=value", 61), C.strchr("abc", 120))
print(C.strtoull("18446744073709551615", nil, 10), C.strtod("2.5e3xyz", nil))
print(C.strlen == C.strlen)  -- looked up once, then kept in ffi.C

local buf = ffi.buffer(32)
print(buf:size(), C.snprintf(buf, 32, "%d-%s-%.2f|%5.1f", 42, "x", 2.5, 1/3), buf:string())
print(ffi.string(buf), ffi.string(buf:address(), 2))
C.memset(buf, 65, 3)
print(buf:string(), buf:get(1), buf:string(5) == "AAA" .. "x-")
buf:set(3, 0)
print(buf:string(), #buf:string(6))
local s = ffi.buffer("text")
print(s:size(), s:string(), C.strlen(s))

local m = ffi.load("m")
print(m.fabs(-2.5), m.sqrtf(2.25), m.fmaf(2, 3, 0.5))

-- errors
local function err(f, ...)
  local ok, e = pcall(f, ...)
  print(ok, (tostring(e):gsub("^[^:]*:%d+: ", "")))
end
err(function() return C.undeclared_function end)
err(function() return C.strlen() end)
err(function() return C.abs("x") end)
err(function() return C.strlen(1.5) end)
err(function() ffi.cdef("struct s { int a; };") end)
err(function() ffi.cdef("long double f(void);") end)
err(function() return ffi.load("no_such_library_nfcffi") end)
err(function() return buf:get(32) end)
err(function() ffi.cdef("int definitely_not_a_symbol_nfcffi(void);"); return C.definitely_not_a_symbol_nfcffi end)
print(type(ffi.C), ffi.os, ffi.arch)
