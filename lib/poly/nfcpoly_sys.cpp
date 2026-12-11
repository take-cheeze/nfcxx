// nfcpoly: raw Linux system calls, native library calls (the Win32 API on Windows) and native memory for scripts. Opt-in with
// nfcpoly::bind_sys(ctx); see nfcpoly_sys.hpp for what a script gets and docs/notes/poly.md, "System calls and the Win32 API".
// Built only on the public binding API (bind_fn, def_class), so every language backend gets the same functions.
#include "nfcpoly_sys.hpp"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#if defined(NFCPOLY_SYS_WIN32_META)
#include "nfcpoly_win32_meta.h"
#endif
#else
#include <dlfcn.h>
#if defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#endif
#endif

namespace nfcpoly {
namespace {

using Word = std::intptr_t;
using detail::Var;

constexpr int kMaxNativeArgs = 12;

// ---- the last error, as it was right after the last native call --------------------------------------------------
long long g_last_error = 0;

// ---- UTF-8 <-> UTF-16 (for the W functions of Win32; done here so that it is the same on every platform) -----------
std::u16string utf8_to_utf16(const std::string& s) {
  std::u16string out;
  out.reserve(s.size());
  std::size_t i = 0, n = s.size();
  while (i < n) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    char32_t cp;
    int len;
    if (c < 0x80) { cp = c; len = 1; }
    else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; len = 2; }
    else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; len = 3; }
    else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; len = 4; }
    else { cp = 0xFFFD; len = 1; }
    bool bad = len > 1 && i + len > n;
    for (int k = 1; !bad && k < len; ++k) {
      unsigned char cc = static_cast<unsigned char>(s[i + k]);
      if ((cc & 0xC0) != 0x80) bad = true;
      else cp = (cp << 6) | (cc & 0x3F);
    }
    if (bad) { cp = 0xFFFD; len = 1; }
    else if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && (cp < 0x10000 || cp > 0x10FFFF)) ||
             (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;  // overlong, out of range or a surrogate
    i += static_cast<std::size_t>(len);
    if (cp >= 0x10000) {
      cp -= 0x10000;
      out.push_back(static_cast<char16_t>(0xD800 + (cp >> 10)));
      out.push_back(static_cast<char16_t>(0xDC00 + (cp & 0x3FF)));
    } else {
      out.push_back(static_cast<char16_t>(cp));
    }
  }
  return out;
}

void put_utf8(std::string& out, char32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

// The UTF-16 string of COUNT units at P (a lone surrogate becomes U+FFFD).
std::string utf16_to_utf8(const unsigned char* p, std::size_t count) {
  std::string out;
  out.reserve(count);
  auto unit = [p](std::size_t k) {
    char16_t u;
    std::memcpy(&u, p + 2 * k, 2);
    return u;
  };
  for (std::size_t k = 0; k < count; ++k) {
    char32_t u = unit(k);
    if (u >= 0xD800 && u <= 0xDBFF && k + 1 < count && unit(k + 1) >= 0xDC00 && unit(k + 1) <= 0xDFFF) {
      u = 0x10000 + ((u - 0xD800) << 10) + (unit(k + 1) - 0xDC00);
      ++k;
    } else if (u >= 0xD800 && u <= 0xDFFF) {
      u = 0xFFFD;
    }
    put_utf8(out, u);
  }
  return out;
}

std::size_t utf16_len(const unsigned char* p, std::size_t limit) {  // units before the NUL unit, at most LIMIT
  std::size_t k = 0;
  while (k < limit && (p[2 * k] | p[2 * k + 1]) != 0) ++k;
  return k;
}

// ---- Mem: native memory a script owns --------------------------------------------------------------------------
struct Mem {
  std::vector<unsigned char> buf;  // never resized, so addr() is stable for the life of the object (a move keeps it)
  std::size_t n = 0;               // the size the script asked for (buf has at least one byte, so a 0-byte Mem has an address)

  Mem() : buf(1) {}
  explicit Mem(long long size) {
    if (size < 0) throw std::invalid_argument("Mem: negative size");
    if (size > (1LL << 40)) throw std::length_error("Mem: size too large");
    n = static_cast<std::size_t>(size);
    buf.assign(n ? n : 1, 0);
  }
  unsigned char* data() { return buf.data(); }
  const unsigned char* data() const { return buf.data(); }

  // OFF and LEN as a range inside the buffer, or an error.
  std::size_t at(long long off, long long len) const {
    if (off < 0 || len < 0 || static_cast<unsigned long long>(off) > n ||
        static_cast<unsigned long long>(len) > n - static_cast<std::size_t>(off))
      throw std::out_of_range("Mem: offset " + std::to_string(off) + " length " + std::to_string(len) +
                              " is outside the " + std::to_string(n) + " bytes");
    return static_cast<std::size_t>(off);
  }
};

std::size_t type_size(const std::string& t) {
  if (t == "i8" || t == "u8") return 1;
  if (t == "i16" || t == "u16") return 2;
  if (t == "i32" || t == "u32" || t == "f32") return 4;
  if (t == "i64" || t == "u64" || t == "f64") return 8;
  if (t == "ptr") return sizeof(void*);
  throw std::invalid_argument("unknown type '" + t + "' (i8 u8 i16 u16 i32 u32 i64 u64 ptr f32 f64)");
}

Value mem_get(const Mem& m, long long off, const std::string& t) {
  std::size_t sz = type_size(t);
  const unsigned char* p = m.data() + m.at(off, static_cast<long long>(sz));
  auto load = [p](auto x) {
    std::memcpy(&x, p, sizeof x);
    return x;
  };
  if (t == "f32") return Value(Var::real(load(0.0f)));
  if (t == "f64") return Value(Var::real(load(0.0)));
  long long v;
  if (t == "i8") v = load(std::int8_t());
  else if (t == "u8") v = load(std::uint8_t());
  else if (t == "i16") v = load(std::int16_t());
  else if (t == "u16") v = load(std::uint16_t());
  else if (t == "i32") v = load(std::int32_t());
  else if (t == "u32") v = load(std::uint32_t());
  else if (t == "ptr") v = static_cast<long long>(load(Word()));
  else v = load(std::int64_t());  // i64, and u64 as its bit pattern
  return Value(Var::integer(v));
}

long long integer_of(const Value& v, const char* what) {  // for Mem.set: no strings (their copy would not outlive the call)
  const Var& x = v.var();
  switch (x.kind()) {
    case Var::Nil: return 0;
    case Var::Bool: return x.b() ? 1 : 0;
    case Var::Int: return x.i();
    case Var::Obj:
      if (x.ci()->key == detail::type_key<Mem>()) return static_cast<long long>(reinterpret_cast<Word>(static_cast<Mem*>(x.ptr())->data()));
      return static_cast<long long>(reinterpret_cast<Word>(x.ptr()));
    default: break;
  }
  if (x.kind() == Var::Float) return v.as<long long>();  // a whole float; else a ConversionError
  throw std::invalid_argument(std::string(what) + ": an integer, nil, a boolean or a Mem is wanted, not " + v.class_name());
}

void mem_set(Mem& m, long long off, const std::string& t, const Value& v) {
  std::size_t sz = type_size(t);
  unsigned char* p = m.data() + m.at(off, static_cast<long long>(sz));
  auto store = [p](auto x) { std::memcpy(p, &x, sizeof x); };
  if (t == "f32" || t == "f64") {
    double d = v.as<double>();
    if (t == "f32") store(static_cast<float>(d));
    else store(d);
    return;
  }
  long long i = integer_of(v, "Mem#set");
  switch (sz) {
    case 1: store(static_cast<std::uint8_t>(i)); break;
    case 2: store(static_cast<std::uint16_t>(i)); break;
    case 4: store(static_cast<std::uint32_t>(i)); break;
    default: store(static_cast<std::uint64_t>(i)); break;
  }
}

Mem mem_wstr(const std::string& s) {
  std::u16string w = utf8_to_utf16(s);
  Mem m(static_cast<long long>(2 * (w.size() + 1)));
  if (!w.empty()) std::memcpy(m.data(), w.data(), 2 * w.size());
  return m;
}

// ---- arguments of native calls ---------------------------------------------------------------------------------
// One argument as a machine word. A string is copied into TEMP, which lives for the call.
Word arg_word(const Value& v, int index, std::string& temp) {
  const Var& x = v.var();
  if (x.kind() == Var::Str) {
    temp = x.s();  // c_str() adds the NUL
    return reinterpret_cast<Word>(temp.c_str());
  }
  if (x.kind() == Var::Float && v.as<double>() != static_cast<double>(static_cast<long long>(v.as<double>())))
    throw std::invalid_argument("argument " + std::to_string(index) +
                                " is a float: only integer, pointer and string arguments can be passed");
  if (x.kind() == Var::Nil || x.kind() == Var::Bool || x.kind() == Var::Int || x.kind() == Var::Float || x.kind() == Var::Obj)
    return static_cast<Word>(integer_of(v, "argument"));
  throw std::invalid_argument("argument " + std::to_string(index) + ": " + v.class_name() +
                              " cannot be passed (an integer, nil, a boolean, a string or a Mem is wanted)");
}

// ---- loading libraries and calling into them ----------------------------------------------------------------------
void* open_library(const Value& lib) {
  static std::map<std::string, void*> cache;  // never closed: a function pointer may be kept by the script as an integer
  std::string name = lib.is_nil() ? std::string() : lib.as<std::string>();
  auto it = cache.find(name);
  if (it != cache.end()) return it->second;
  void* h;
#if defined(_WIN32)
  h = name.empty() ? reinterpret_cast<void*>(GetModuleHandleA(nullptr)) : reinterpret_cast<void*>(LoadLibraryA(name.c_str()));
  if (!h) throw std::runtime_error("cannot load '" + name + "' (error " + std::to_string(GetLastError()) + ")");
#else
  h = dlopen(name.empty() ? nullptr : name.c_str(), RTLD_NOW);
  if (!h) {
    const char* e = dlerror();
    throw std::runtime_error("cannot load '" + name + "': " + (e ? e : "dlopen failed"));
  }
#endif
  cache[name] = h;
  return h;
}

void* find_symbol(void* lib, const std::string& lib_name, const std::string& sym) {
  void* f;
#if defined(_WIN32)
  FARPROC p = GetProcAddress(static_cast<HMODULE>(lib), sym.c_str());
  std::memcpy(&f, &p, sizeof f);
#else
  f = dlsym(lib, sym.c_str());
#endif
  if (!f) throw std::runtime_error("no function '" + sym + "' in '" + lib_name + "'");
  return f;
}

// A call through a pointer of twelve machine words, the caller removing them: right for any non-variadic function of up to
// twelve integer or pointer parameters on x86-64 (System V and Windows x64) and AArch64, and for __cdecl on 32-bit x86.
Word call_words12(void* f, const Word* a) {
  using F = Word (*)(Word, Word, Word, Word, Word, Word, Word, Word, Word, Word, Word, Word);
  static_assert(kMaxNativeArgs == 12, "call_words12 passes twelve words");
  F fn;
  std::memcpy(&fn, &f, sizeof fn);
  return fn(a[0], a[1], a[2], a[3], a[4], a[5], a[6], a[7], a[8], a[9], a[10], a[11]);
}

#if defined(_WIN32) && defined(__i386__)
// 32-bit x86: WINAPI is __stdcall, where the callee pops its arguments, so the call must pass exactly as many as it takes.
template <std::size_t... I>
Word call_stdcall(void* f, const Word* a, std::index_sequence<I...>) {
  using F = Word(__stdcall*)(decltype((void)I, Word())...);
  F fn;
  std::memcpy(&fn, &f, sizeof fn);
  return fn(a[I]...);
}
template <std::size_t... N>
Word call_n(void* f, const Word* a, int n, std::index_sequence<N...>) {
  Word r = 0;
  ((n == static_cast<int>(N) ? (r = call_stdcall(f, a, std::make_index_sequence<N>{}), 0) : 0), ...);
  return r;
}
Word call_words(void* f, const Word* a, int n) {
  return call_n(f, a, n, std::make_index_sequence<kMaxNativeArgs + 1>{});
}
#else
// Every other ABI: the caller removes the arguments, so passing twelve to a function that reads fewer is harmless.
Word call_words(void* f, const Word* a, int) { return call_words12(f, a); }
#endif

Value convert_result(Word r, const std::string& ret) {
  long long v;
  if (ret == "void") return Value();
  if (ret == "str" || ret == "wstr") {
    if (!r) return Value();
    const unsigned char* p = reinterpret_cast<const unsigned char*>(r);
    if (ret == "str") return Value(Var::string(std::string(reinterpret_cast<const char*>(p))));
    return Value(Var::string(utf16_to_utf8(p, utf16_len(p, static_cast<std::size_t>(-1) / 4))));
  }
  if (ret == "bool") return Value(Var::boolean(static_cast<std::int32_t>(r) != 0));
  if (ret == "i8") v = static_cast<std::int8_t>(r);
  else if (ret == "u8") v = static_cast<std::uint8_t>(r);
  else if (ret == "i16") v = static_cast<std::int16_t>(r);
  else if (ret == "u16") v = static_cast<std::uint16_t>(r);
  else if (ret == "i32") v = static_cast<std::int32_t>(r);
  else if (ret == "u32") v = static_cast<std::uint32_t>(r);
  else if (ret == "i64" || ret == "u64" || ret == "ptr") v = static_cast<long long>(r);
  else throw std::invalid_argument("unknown return type '" + ret + "' (void i8 u8 i16 u16 i32 u32 i64 u64 ptr bool str wstr)");
  return Value(Var::integer(v));
}

Value native_call(const Value& lib, const std::string& sym, const std::string& ret, const Value* args) {
  convert_result(0, ret);  // refuse an unknown return type before the call
  void* f = find_symbol(open_library(lib), lib.is_nil() ? "the program" : lib.as<std::string>(), sym);
  Word w[kMaxNativeArgs] = {};
  std::string temps[kMaxNativeArgs];
  int n = 0;
  for (int k = 0; k < kMaxNativeArgs; ++k) {
    if (args[k].is_nil()) continue;
    w[k] = arg_word(args[k], k + 1, temps[k]);
    n = k + 1;
  }
  // A trailing nil is a NULL that still counts on 32-bit stdcall; the script passes 0 there. Elsewhere it makes no difference.
#if defined(_WIN32)
  SetLastError(0);
  Word r = call_words(f, w, n);
  g_last_error = static_cast<long long>(GetLastError());
#else
  errno = 0;
  Word r = call_words(f, w, n);
  g_last_error = errno;
#endif
  return convert_result(r, ret);
}

std::string error_text(long long code) {
#if defined(_WIN32)
  char* text = nullptr;
  DWORD len = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr,
                             static_cast<DWORD>(code), 0, reinterpret_cast<char*>(&text), 0, nullptr);
  std::string s = len && text ? std::string(text, len) : "error " + std::to_string(code);
  if (text) LocalFree(text);
  while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '.')) s.pop_back();
  return s;
#else
  return std::strerror(static_cast<int>(code));
#endif
}

#if defined(__linux__)
// The tables scripts/gen-poly-linux-sys.rb generates from the target's own headers (one file per architecture). Plain sorted
// arrays, not a std::map built from a braced list: EDG (eccp) crashes on a std::map<std::string, long> initializer list of about
// 60 pairs or more (20 compile).
struct SysName {
  const char* name;
  long long value;
};
struct SysField {
  const char* type;   // struct TYPE
  const char* field;  // "" for the whole struct
  long long offset;   // 0 for the whole struct
  long long size;     // 0 for a flexible array member
};
#if defined(__x86_64__)
#include "nfcpoly_sys_linux_x86_64.inc"
#define NFCPOLY_SYS_HAVE_TABLES 1
#elif defined(__aarch64__)
#include "nfcpoly_sys_linux_aarch64.inc"
#define NFCPOLY_SYS_HAVE_TABLES 1
#elif defined(__riscv) && __riscv_xlen == 64
#include "nfcpoly_sys_linux_riscv64.inc"
#define NFCPOLY_SYS_HAVE_TABLES 1
#endif

template <std::size_t N>
const SysName* find_name(const SysName (&table)[N], const std::string& name) {
  std::size_t lo = 0, hi = N;  // sorted by strcmp
  while (lo < hi) {
    std::size_t mid = (lo + hi) / 2;
    int c = std::strcmp(table[mid].name, name.c_str());
    if (c == 0) return &table[mid];
    if (c < 0) lo = mid + 1;
    else hi = mid;
  }
  return nullptr;
}

long long syscall_number(const std::string& name) {
#ifdef NFCPOLY_SYS_HAVE_TABLES
  if (const SysName* s = find_name(kSysCalls, name)) return s->value;
#endif
  throw std::invalid_argument("syscall_nr: unknown system call '" + name + "'");
}

long long sys_const(const std::string& name) {
#ifdef NFCPOLY_SYS_HAVE_TABLES
  if (const SysName* s = find_name(kSysConsts, name)) return s->value;
#endif
  throw std::invalid_argument("sys_const: unknown constant '" + name + "'");
}

const SysField& sys_field(const std::string& type, const std::string& field, const char* who) {
#ifdef NFCPOLY_SYS_HAVE_TABLES
  for (const SysField& f : kSysFields)
    if (type == f.type && field == f.field) return f;
#endif
  throw std::invalid_argument(std::string(who) + ": unknown " +
                              (field.empty() ? "struct '" + type + "'" : "field '" + type + "." + field + "'"));
}

long long do_syscall(long long nr, const Value& a1, const Value& a2, const Value& a3, const Value& a4, const Value& a5,
                     const Value& a6) {
  std::string temps[6];
  Word w[6] = {arg_word(a1, 1, temps[0]), arg_word(a2, 2, temps[1]), arg_word(a3, 3, temps[2]),
               arg_word(a4, 4, temps[3]), arg_word(a5, 5, temps[4]), arg_word(a6, 6, temps[5])};
  errno = 0;
  long r = ::syscall(static_cast<long>(nr), static_cast<long>(w[0]), static_cast<long>(w[1]), static_cast<long>(w[2]),
                     static_cast<long>(w[3]), static_cast<long>(w[4]), static_cast<long>(w[5]));
  if (r == -1 && errno != 0) {  // libc turned the kernel's -errno into -1 and errno: give the kernel's value back
    g_last_error = errno;
    return -static_cast<long long>(errno);
  }
  g_last_error = 0;
  return r;
}
#endif

#if defined(_WIN32) && defined(NFCPOLY_SYS_WIN32_META)
// ---- the Win32 API from Microsoft's metadata (nfcpoly_win32_meta.h; the table scripts/setup-poly-win32meta.sh generates) ----
unsigned arch_flag() {
#if defined(__i386__) || defined(_M_IX86)
  return NFCPOLY_W32_ARCH_X86;
#elif defined(__aarch64__) || defined(_M_ARM64)
  return NFCPOLY_W32_ARCH_ARM64;
#else
  return NFCPOLY_W32_ARCH_X64;
#endif
}

template <class T>
std::size_t lower_bound_name(const T* table, unsigned n, const std::string& name) {
  std::size_t lo = 0, hi = n;
  while (lo < hi) {
    std::size_t mid = (lo + hi) / 2;
    if (std::strcmp(table[mid].name, name.c_str()) < 0) lo = mid + 1;
    else hi = mid;
  }
  return lo;
}

long long win32_const(const std::string& name) {
  std::size_t i = lower_bound_name(nfcpoly_w32_consts, nfcpoly_w32_nconsts, name);
  if (i < nfcpoly_w32_nconsts && name == nfcpoly_w32_consts[i].name) return nfcpoly_w32_consts[i].value;
  throw std::invalid_argument("win32_const: unknown constant '" + name + "'");
}

const nfcpoly_w32_fn& win32_find(const std::string& name, const char* who) {
  std::size_t i = lower_bound_name(nfcpoly_w32_fns, nfcpoly_w32_nfns, name);
  bool seen = false;
  for (; i < nfcpoly_w32_nfns && name == nfcpoly_w32_fns[i].name; ++i) {
    if (nfcpoly_w32_fns[i].flags & arch_flag()) return nfcpoly_w32_fns[i];
    seen = true;
  }
  throw std::invalid_argument(std::string(who) + ": " + (seen ? "'" + name + "' does not exist on this architecture"
                                                             : "unknown function '" + name + "'"));
}

const char* w32_type_name(unsigned t) {
  static const char* const names[] = {"void", "i8",   "u8",   "i16",  "u16",  "i32",     "u32", "i64",   "u64", "isize",
                                      "usize", "ptr", "pstr", "pwstr", "BOOL", "BOOLEAN", "f32", "f64", "struct", "other"};
  return t < sizeof names / sizeof *names ? names[t] : "?";
}

std::string win32_fn_desc(const std::string& name) {
  const nfcpoly_w32_fn& f = win32_find(name, "win32_fn");
  std::string s = std::string(f.dll) + " " + f.name + "(";
  for (unsigned k = 0; k < f.nparams; ++k) s += std::string(k ? ", " : "") + w32_type_name(nfcpoly_w32_params[f.params + k]);
  s += std::string(") -> ") + w32_type_name(f.ret);
  if (f.flags & NFCPOLY_W32_SETLASTERROR) s += ", SetLastError";
  if (f.flags & NFCPOLY_W32_CDECL) s += ", cdecl";
  return s;
}

// What convert_result calls the result type; null when the call cannot return it through the integer register.
const char* w32_ret_conv(unsigned t) {
  switch (t) {
    case NFCPOLY_W32_VOID: return "void";
    case NFCPOLY_W32_I8: return "i8";
    case NFCPOLY_W32_U8: case NFCPOLY_W32_BOOLEAN: return "u8";
    case NFCPOLY_W32_I16: return "i16";
    case NFCPOLY_W32_U16: return "u16";
    case NFCPOLY_W32_I32: case NFCPOLY_W32_BOOL: return "i32";  // BOOL stays an integer: GetMessage returns -1 on failure
    case NFCPOLY_W32_U32: return "u32";
    case NFCPOLY_W32_I64: return "i64";
    case NFCPOLY_W32_U64: return "u64";
    case NFCPOLY_W32_ISIZE: return sizeof(Word) == 8 ? "i64" : "i32";
    case NFCPOLY_W32_USIZE: return sizeof(Word) == 8 ? "u64" : "u32";
    case NFCPOLY_W32_PTR: return "ptr";
    case NFCPOLY_W32_PSTR: return "str";
    case NFCPOLY_W32_PWSTR: return "wstr";
    default: return nullptr;  // f32, f64, a struct by value
  }
}

// win32(name, args...): the DLL, the parameter types, the result type and the calling convention come from the metadata. A string
// argument for a UTF-16 parameter (PWSTR, PCWSTR) is converted to UTF-16; missing trailing arguments are 0 (NULL).
Value win32_meta_call(const std::string& name, const Value* args) {
  const nfcpoly_w32_fn& f = win32_find(name, "win32");
  const char* ret = w32_ret_conv(f.ret);
  if (!ret) throw std::invalid_argument("win32: " + name + " returns " + w32_type_name(f.ret) + ", which cannot be returned here");
  for (int k = f.nparams; k < kMaxNativeArgs; ++k)
    if (!args[k].is_nil())
      throw std::invalid_argument("win32: " + name + " takes " + std::to_string(f.nparams) + " arguments, more were given");
  if (f.nparams > kMaxNativeArgs)
    throw std::invalid_argument("win32: " + name + " takes " + std::to_string(f.nparams) + " arguments, more than " +
                                std::to_string(kMaxNativeArgs));
  Word w[kMaxNativeArgs] = {};
  std::string temps[kMaxNativeArgs];
  std::u16string wtemps[kMaxNativeArgs];
  for (int k = 0; k < f.nparams; ++k) {
    unsigned t = nfcpoly_w32_params[f.params + k];
    const Value& a = args[k];
    if (t == NFCPOLY_W32_F32 || t == NFCPOLY_W32_F64 || t == NFCPOLY_W32_STRUCT || t == NFCPOLY_W32_OTHER)
      throw std::invalid_argument("win32: parameter " + std::to_string(k + 1) + " of " + name + " is " + w32_type_name(t) +
                                  ", which cannot be passed here");
    if (t == NFCPOLY_W32_PWSTR && a.is_string()) {
      wtemps[k] = utf8_to_utf16(a.as<std::string>());
      w[k] = reinterpret_cast<Word>(wtemps[k].c_str());
    } else {
      w[k] = arg_word(a, k + 1, temps[k]);
    }
  }
  void* fp = find_symbol(open_library(Value(Var::string(f.dll))), f.dll, f.name);
  SetLastError(0);
  Word r = (f.flags & NFCPOLY_W32_CDECL) ? call_words12(fp, w) : call_words(fp, w, f.nparams);
  g_last_error = static_cast<long long>(GetLastError());
  return convert_result(r, ret);
}
#endif

}  // namespace

void bind_sys(Context& ctx) {
  ctx.def_class<Mem>("Mem")
      .ctor<long long>()
      .method_fn("addr", [](const Mem& m) { return static_cast<long long>(reinterpret_cast<Word>(m.data())); })
      .method_fn("size", [](const Mem& m) { return static_cast<long long>(m.n); })
      .method_fn("read", [](const Mem& m, long long off, long long len) {
        return std::string(reinterpret_cast<const char*>(m.data()) + m.at(off, len), static_cast<std::size_t>(len));
      })
      .method_fn("write", [](Mem& m, long long off, const std::string& s) {
        std::memcpy(m.data() + m.at(off, static_cast<long long>(s.size())), s.data(), s.size());
        return static_cast<long long>(s.size());
      })
      .method_fn("cstr", [](const Mem& m, long long off) {
        std::size_t o = m.at(off, 0);
        const void* nul = std::memchr(m.data() + o, 0, m.n - o);
        std::size_t len = nul ? static_cast<std::size_t>(static_cast<const unsigned char*>(nul) - (m.data() + o)) : m.n - o;
        return std::string(reinterpret_cast<const char*>(m.data()) + o, len);
      })
      .method_fn("wstr", [](const Mem& m, long long off) {
        std::size_t o = m.at(off, 0);
        return utf16_to_utf8(m.data() + o, utf16_len(m.data() + o, (m.n - o) / 2));
      })
      .method_fn("get", mem_get)
      .method_fn("set", mem_set);
  ctx.bind_fn("mem_str", [](const std::string& s) {
    Mem m(static_cast<long long>(s.size() + 1));
    std::memcpy(m.data(), s.data(), s.size());
    return m;
  });
  ctx.bind_fn("mem_wstr", mem_wstr);
  // The raw readers take the address as a Value: in Go, native_call's result is an `any`, which then needs no type assertion.
  ctx.bind_fn("mem_read", [](const Value& a, long long len) {
    long long addr = integer_of(a, "mem_read");
    if (len < 0) throw std::invalid_argument("mem_read: negative length");
    if (!addr && len) throw std::invalid_argument("mem_read: NULL address");
    return std::string(reinterpret_cast<const char*>(static_cast<Word>(addr)), static_cast<std::size_t>(len));
  });
  ctx.bind_fn("mem_cstr", [](const Value& a) {
    long long addr = integer_of(a, "mem_cstr");
    if (!addr) throw std::invalid_argument("mem_cstr: NULL address");
    return std::string(reinterpret_cast<const char*>(static_cast<Word>(addr)));
  });
  ctx.bind_fn("mem_wcstr", [](const Value& a) {
    long long addr = integer_of(a, "mem_wcstr");
    if (!addr) throw std::invalid_argument("mem_wcstr: NULL address");
    const unsigned char* p = reinterpret_cast<const unsigned char*>(static_cast<Word>(addr));
    return utf16_to_utf8(p, utf16_len(p, static_cast<std::size_t>(-1) / 4));
  });

  auto call = [](const Value& lib, const std::string& sym, const std::string& ret, const Value& a1, const Value& a2,
                 const Value& a3, const Value& a4, const Value& a5, const Value& a6, const Value& a7, const Value& a8,
                 const Value& a9, const Value& a10, const Value& a11, const Value& a12) {
    const Value args[kMaxNativeArgs] = {a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12};
    return native_call(lib, sym, ret, args);
  };
  auto last_error = [] { return g_last_error; };
  ctx.bind_fn("native_call", call, 3);
  ctx.bind_fn("native_error", last_error);
  ctx.bind_fn("strerror", [](long long code) { return error_text(code); });
#if defined(_WIN32)
  ctx.bind_fn("win32_call", call, 3);
  ctx.bind_fn("win32_last_error", last_error);
#if defined(NFCPOLY_SYS_WIN32_META)
  ctx.bind_fn("win32_const", win32_const);
  ctx.bind_fn("win32_fn", win32_fn_desc);
  ctx.bind_fn("win32", [](const std::string& name, const Value& a1, const Value& a2, const Value& a3, const Value& a4,
                          const Value& a5, const Value& a6, const Value& a7, const Value& a8, const Value& a9, const Value& a10,
                          const Value& a11, const Value& a12) {
    const Value args[kMaxNativeArgs] = {a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12};
    return win32_meta_call(name, args);
  }, 1);
#endif
#endif
#if defined(__linux__)
  ctx.bind_fn("syscall", do_syscall, 1);
  ctx.bind_fn("syscall_nr", syscall_number);
  ctx.bind_fn("sys_const", sys_const);
  ctx.bind_fn("sys_sizeof", [](const std::string& type, const Value& field) {  // the struct, or one of its fields
    return sys_field(type, field.is_nil() ? std::string() : field.as<std::string>(), "sys_sizeof").size;
  }, 1);
  ctx.bind_fn("sys_offsetof", [](const std::string& type, const std::string& field) {
    return sys_field(type, field, "sys_offsetof").offset;
  });
#endif
}

}  // namespace nfcpoly
