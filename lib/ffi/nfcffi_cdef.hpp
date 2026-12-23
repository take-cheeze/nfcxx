// nfcffi_cdef: C prototypes written at run time (LuaJIT's ffi.cdef), looked up with dlsym and called directly, with no compiler
// and no generated code. Header only, so that nfcpoly (Context::enable_ffi) and nfcast (the `ffi` library, NFCAST_FFI=1) share it
// without a build dependency. See docs/notes/ffi.md, "cdef".
//
//   nfcffi::cdef::Decls d;
//   d.cdef("size_t strlen(const char *s); double ldexp(double x, int e);");
//   nfcffi::cdef::Lib c;                                   // the program and the libraries it loaded (RTLD_DEFAULT)
//   nfcffi::cdef::Call call(*d.find("ldexp"));
//   call.number(0.75); call.integer(4);
//   double r = call.invoke(c.sym("ldexp")).d;               // 12
//
// What it handles: arguments and results of integer types (bool, char, short, int, long, long long, their unsigned forms,
// size_t, int8_t .. uint64_t and the like), float, double and pointers; variadic functions (the extra arguments get C's
// default promotions). What it does not: structs or unions by value, long double, and more than 6 integer, 8 floating and
// 16 stack arguments. A function pointer parameter is a plain pointer here: a script function for it is compiled with
// nfcffi (docs/notes/poly.md, "Callbacks"; Decls::source is the text that compile takes). The ABI is x86-64 System V; on
// another target every call is an Error.
#pragma once
#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#else
#include <dlfcn.h>
#endif

#include <cctype>
#include <cstdint>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace nfcffi {
namespace cdef {

struct Error : std::runtime_error {
  using std::runtime_error::runtime_error;
};

struct Type {
  // Str is char * (also const): a C string. Ptr is any other pointer (and an array parameter, and a function pointer).
  enum Kind : unsigned char { Void, Int, UInt, Bool, Float, Double, Ptr, Str, Opaque };
  Kind kind = Void;
  unsigned char size = 0;  // bytes, for the integer kinds
  bool callback = false;   // a function pointer (kind Ptr): a script function can be passed for it when nfcffi is linked
  bool is_float() const { return kind == Float || kind == Double; }
  bool is_pointer() const { return kind == Ptr || kind == Str; }
};

struct Proto {
  std::string name;
  Type ret;
  std::vector<Type> params;
  bool variadic = false;
  bool has_callback() const {
    for (const Type& t : params) {
      if (t.callback) return true;
    }
    return false;
  }
};

// ---- the declarations -------------------------------------------------------------------------------------------------
class Decls {
 public:
  Decls() {
    auto i = [](unsigned char n) { Type t; t.kind = Type::Int; t.size = n; return t; };
    auto u = [](unsigned char n) { Type t; t.kind = Type::UInt; t.size = n; return t; };
    Type opaque;
    opaque.kind = Type::Opaque;
    const char* is[] = {"int8_t", "int16_t", "int32_t", "int64_t"};
    const char* us[] = {"uint8_t", "uint16_t", "uint32_t", "uint64_t"};
    for (int k = 0; k < 4; ++k) {
      types_[is[k]] = i(static_cast<unsigned char>(1 << k));
      types_[us[k]] = u(static_cast<unsigned char>(1 << k));
    }
    for (const char* n : {"ssize_t", "ptrdiff_t", "intptr_t", "off_t", "time_t", "intmax_t", "clock_t"}) types_[n] = i(8);
    for (const char* n : {"size_t", "uintptr_t", "uintmax_t"}) types_[n] = u(8);
    types_["wchar_t"] = i(4);
    types_["pid_t"] = i(4);
    types_["uid_t"] = u(4);
    types_["gid_t"] = u(4);
    types_["mode_t"] = u(4);
    for (const char* n : {"FILE", "DIR", "va_list"}) types_[n] = opaque;
  }

  // Reads declarations: function prototypes, `typedef T name;`, and `struct S;` / `union U;` (opaque types, usable behind a
  // pointer). Comments and preprocessor lines are skipped; `extern`, `static`, `inline`, `const`, `volatile`, `restrict` and
  // `__attribute__((...))` are ignored. A declaration that repeats one with the same name replaces it. Throws Error, naming
  // the declaration.
  void cdef(std::string_view text) {
    toks_.clear();
    lex(text);
    pos_ = 0;
    while (pos_ < toks_.size()) declaration();
    source_.append(text);  // the whole text, as C: nfcffi compiles it for the callbacks (nfcpoly's ffi.call)
    source_.push_back('\n');
  }

  const Proto* find(const std::string& name) const {
    auto it = protos_.find(name);
    return it == protos_.end() ? nullptr : &it->second;
  }
  std::size_t size() const { return protos_.size(); }
  // Every cdef text read so far, in order.
  const std::string& source() const { return source_; }

 private:
  struct Tok {
    std::string s;  // an identifier, or the punctuation itself
    bool ident;
  };
  std::vector<Tok> toks_;
  std::size_t pos_ = 0;
  std::map<std::string, Type> types_;
  std::map<std::string, Proto> protos_;
  std::string source_;

  void lex(std::string_view t) {
    std::size_t p = 0;
    bool line_start = true;
    while (p < t.size()) {
      char c = t[p];
      if (c == '\n') {
        line_start = true;
        ++p;
        continue;
      }
      if (c == ' ' || c == '\t' || c == '\r') {
        ++p;
        continue;
      }
      if (line_start && c == '#') {  // a preprocessor line
        while (p < t.size() && t[p] != '\n') ++p;
        continue;
      }
      if (c == '/' && p + 1 < t.size() && t[p + 1] == '/') {
        while (p < t.size() && t[p] != '\n') ++p;
        continue;
      }
      if (c == '/' && p + 1 < t.size() && t[p + 1] == '*') {
        std::size_t e = t.find("*/", p + 2);
        if (e == std::string_view::npos) throw Error("ffi.cdef: unterminated comment");
        p = e + 2;
        continue;
      }
      line_start = false;
      if (std::isalpha(static_cast<unsigned char>(c)) || c == '_') {
        std::size_t s = p;
        while (p < t.size() && (std::isalnum(static_cast<unsigned char>(t[p])) || t[p] == '_')) ++p;
        toks_.push_back({std::string(t.substr(s, p - s)), true});
        continue;
      }
      if (std::isdigit(static_cast<unsigned char>(c))) {  // an array size
        std::size_t s = p;
        while (p < t.size() && std::isalnum(static_cast<unsigned char>(t[p]))) ++p;
        toks_.push_back({std::string(t.substr(s, p - s)), false});
        continue;
      }
      if (t.substr(p, 3) == "...") {
        toks_.push_back({"...", false});
        p += 3;
        continue;
      }
      if (std::strchr("*(),;[]{}", c)) {
        toks_.push_back({std::string(1, c), false});
        ++p;
        continue;
      }
      throw Error(std::string("ffi.cdef: unexpected character '") + c + "'");
    }
  }

  bool at(const char* s) const { return pos_ < toks_.size() && toks_[pos_].s == s; }
  bool accept(const char* s) {
    if (!at(s)) return false;
    ++pos_;
    return true;
  }
  std::string near_token() const { return pos_ < toks_.size() ? "near '" + toks_[pos_].s + "'" : "at the end"; }
  [[noreturn]] void fail(const std::string& what) const { throw Error("ffi.cdef: " + what + " " + near_token()); }
  void expect(const char* s) {
    if (!accept(s)) fail(std::string("expected '") + s + "'");
  }
  void skip_parens() {  // at '(': skip to the matching ')'
    int depth = 0;
    do {
      if (pos_ >= toks_.size()) fail("unbalanced parentheses");
      if (toks_[pos_].s == "(") ++depth;
      if (toks_[pos_].s == ")") --depth;
      ++pos_;
    } while (depth > 0);
  }
  void skip_noise() {
    for (;;) {
      if (accept("const") || accept("volatile") || accept("restrict") || accept("__restrict") || accept("__restrict__") ||
          accept("extern") || accept("static") || accept("inline") || accept("__inline") || accept("__extension__") ||
          accept("register"))
        continue;
      if (at("__attribute__") || at("__asm__") || at("__asm") || at("asm")) {
        ++pos_;
        if (at("(")) skip_parens();
        continue;
      }
      return;
    }
  }

  // The base type: specifiers and a typedef name or `struct S`.
  Type base_type() {
    skip_noise();
    int longs = 0;
    bool is_signed = false, is_unsigned = false, any = false;
    std::string word;  // char, short, int, float, double, void, bool, or a typedef name
    Type named;
    bool have_named = false;
    for (;;) {
      skip_noise();
      if (pos_ >= toks_.size() || !toks_[pos_].ident) break;
      const std::string& w = toks_[pos_].s;
      if (w == "long") {
        ++longs;
      } else if (w == "signed") {
        is_signed = true;
      } else if (w == "unsigned") {
        is_unsigned = true;
      } else if (w == "char" || w == "short" || w == "int" || w == "float" || w == "double" || w == "void" || w == "_Bool" ||
                 w == "bool") {
        if (!word.empty() && !(word == "int" || w == "int")) fail("two type names");
        if (word.empty() || word == "int") word = w;
      } else if (w == "struct" || w == "union" || w == "enum") {
        if (any || have_named) fail("two type names");
        ++pos_;
        if (pos_ >= toks_.size() || !toks_[pos_].ident) fail("expected a tag name");
        named.kind = w == "enum" ? Type::Int : Type::Opaque;
        named.size = 4;
        have_named = true;
      } else if (!any && !have_named && types_.count(w)) {
        named = types_[w];
        have_named = true;
      } else {
        break;  // the declarator's name
      }
      any = true;
      ++pos_;
    }
    if (have_named) {
      if (longs || is_signed || is_unsigned || !word.empty()) fail("a typedef name with other specifiers");
      return named;
    }
    if (!any) fail("expected a type");
    Type t;
    if (word == "void") {
      t.kind = Type::Void;
    } else if (word == "float") {
      t.kind = Type::Float;
    } else if (word == "double") {
      if (longs) fail("long double is not supported");
      t.kind = Type::Double;
    } else if (word == "_Bool" || word == "bool") {
      t.kind = Type::Bool;
      t.size = 1;
    } else {
      t.kind = is_unsigned ? Type::UInt : Type::Int;
      t.size = word == "char" ? 1 : word == "short" ? 2 : longs ? 8 : 4;
      if (word == "char" && !is_signed && !is_unsigned) t.kind = Type::Int;  // plain char is signed on x86-64
    }
    return t;
  }

  // Pointers, then a name (optional unless NEED_NAME), then array brackets (a pointer). A parenthesized declarator, such as a
  // function pointer `int (*cmp)(const void *, const void *)`, is a pointer.
  Type declarator(Type t, std::string* name, bool need_name) {
    bool char_base = t.kind == Type::Int && t.size == 1;
    int stars = 0;
    for (;;) {
      skip_noise();
      if (!accept("*")) break;
      ++stars;
    }
    skip_noise();
    if (at("(")) {  // (*name)(params): a function pointer
      ++pos_;
      while (accept("*")) skip_noise();
      if (pos_ < toks_.size() && toks_[pos_].ident) {
        if (name) *name = toks_[pos_].s;
        ++pos_;
      }
      expect(")");
      if (at("(")) skip_parens();
      Type p;
      p.kind = Type::Ptr;
      p.callback = true;
      return p;
    }
    if (pos_ < toks_.size() && toks_[pos_].ident) {
      if (name) *name = toks_[pos_].s;
      ++pos_;
    } else if (need_name) {
      fail("expected a name");
    }
    while (accept("[")) {
      while (!at("]")) {
        if (pos_ >= toks_.size()) fail("expected ']'");
        ++pos_;
      }
      ++pos_;
      ++stars;
    }
    skip_noise();
    if (stars == 0) return t;
    Type p;
    p.kind = stars == 1 && char_base ? Type::Str : Type::Ptr;
    return p;
  }

  void declaration() {
    if (accept(";")) return;
    if (accept("typedef")) {
      Type base = base_type();
      std::string name;
      Type t = declarator(base, &name, true);
      if (at("(")) {  // typedef of a function type: usable as a pointer only
        skip_parens();
        t.kind = Type::Opaque;
      }
      expect(";");
      types_[name] = t;
      return;
    }
    if (at("struct") || at("union") || at("enum")) {
      std::size_t save = pos_;
      ++pos_;
      if (pos_ < toks_.size() && toks_[pos_].ident) {
        ++pos_;
        if (accept(";")) return;  // struct S; : opaque
        if (at("{")) fail("struct definitions are not supported (declare it opaque: struct S;)");
      }
      pos_ = save;
    }
    Type ret = base_type();
    std::string name;
    ret = declarator(ret, &name, true);
    if (!at("(")) fail("only function declarations and typedefs are supported; expected '('");
    ++pos_;
    Proto p;
    p.name = name;
    p.ret = ret;
    if (ret.kind == Type::Opaque) fail("a struct or union result by value is not supported (in " + name + ")");
    if (accept(")")) {
      // f(): no parameters (C23 and C++), not "any arguments"
    } else if (at("void") && pos_ + 1 < toks_.size() && toks_[pos_ + 1].s == ")") {
      pos_ += 2;
    } else {
      for (;;) {
        if (accept("...")) {
          p.variadic = true;
          expect(")");
          break;
        }
        Type pt = declarator(base_type(), nullptr, false);
        if (pt.kind == Type::Void) fail("a void parameter (in " + name + ")");
        if (pt.kind == Type::Opaque) fail("a struct or union parameter by value is not supported (in " + name + ")");
        p.params.push_back(pt);
        if (accept(")")) break;
        expect(",");
      }
    }
    skip_noise();
    if (!accept(";")) fail("expected ';' after the declaration of " + name);
    protos_[name] = p;
  }
};

// ---- the libraries ----------------------------------------------------------------------------------------------------
// A loaded shared object, or (with no path) the program and every library it has loaded.
class Lib {
 public:
  Lib() : h_(nullptr), own_(false), name_("C") {}
  // NAME is a path ("/usr/lib/libz.so.1", "./libx.so"), or a short name tried as given, then as libNAME.so and libNAME.so.6
  // (ffi.load("m") finds libm.so.6). On Windows LoadLibrary's rules apply ("user32", "user32.dll").
  explicit Lib(const std::string& name) : h_(nullptr), own_(true), name_(name) {
#if defined(_WIN32)
    h_ = reinterpret_cast<void*>(LoadLibraryA(name.c_str()));
    if (!h_) throw Error("ffi.load: cannot load '" + name + "': error " + std::to_string(GetLastError()));
#else
    std::vector<std::string> tries{name};
    if (name.find('/') == std::string::npos && name.find(".so") == std::string::npos) {
      tries.push_back("lib" + name + ".so");
      tries.push_back("lib" + name + ".so.6");
    }
    std::string err;
    for (const std::string& t : tries) {
      h_ = dlopen(t.c_str(), RTLD_NOW | RTLD_LOCAL);
      if (h_) return;
      const char* e = dlerror();
      if (err.empty() && e) err = e;
    }
    throw Error("ffi.load: cannot load '" + name + "': " + err);
#endif
  }
  Lib(const Lib&) = delete;
  Lib& operator=(const Lib&) = delete;
  ~Lib() {
#if defined(_WIN32)
    if (own_ && h_) FreeLibrary(reinterpret_cast<HMODULE>(h_));
#else
    if (own_ && h_) dlclose(h_);
#endif
  }
  // The address of NAME, or null.
  void* find(const std::string& name) const {
#if defined(_WIN32)
    if (own_) return reinterpret_cast<void*>(GetProcAddress(reinterpret_cast<HMODULE>(h_), name.c_str()));
    // no RTLD_DEFAULT: the program's module and the DLLs it has loaded, in the order of loading
    HMODULE mods[1024];
    DWORD bytes = 0;
    if (!K32EnumProcessModules(GetCurrentProcess(), mods, sizeof mods, &bytes)) return nullptr;
    const std::size_t n = bytes < sizeof mods ? bytes / sizeof mods[0] : 1024;
    for (std::size_t i = 0; i < n; i++)
      if (void* p = reinterpret_cast<void*>(GetProcAddress(mods[i], name.c_str()))) return p;
    return nullptr;
#else
    dlerror();
    void* p = dlsym(own_ ? h_ : RTLD_DEFAULT, name.c_str());
    return dlerror() ? nullptr : p;
#endif
  }
  void* sym(const std::string& name) const {
    void* p = find(name);
    if (!p) throw Error("ffi: no symbol '" + name + "' in " + name_);
    return p;
  }
  const std::string& name() const { return name_; }

 private:
  void* h_;
  bool own_;
  std::string name_;
};

// ---- a call ----------------------------------------------------------------------------------------------------------
union Result {
  std::uint64_t u;
  std::int64_t i;
  double d;
  float f;
  void* p;
};

// The arguments of one call, in order. Each is put where x86-64 System V wants it: the first 6 integer-class arguments in
// rdi, rsi, rdx, rcx, r8, r9; the first 8 floating ones in xmm0..xmm7; the others on the stack, in order, 8 bytes each.
// invoke() calls through a variadic function pointer that passes 6 integers, 8 doubles and 16 stack words: the registers
// line up with any prototype of those classes (a non-variadic callee ignores al and the extra words), and a float travels as
// the low half of a double's register, which is where the callee reads it.
class Call {
 public:
  explicit Call(const Proto& p) : proto_(p) {}

  std::size_t count() const { return n_; }
  // The type the next argument takes: the declared parameter, or for an extra argument of a variadic function, nullptr.
  const Type* next_type() const { return n_ < proto_.params.size() ? &proto_.params[n_] : nullptr; }

  // The next argument, of the declared parameter type (an extra argument: its own default promotion).
  void integer(std::int64_t v) {
    const Type* t = next_type();
    if (t && t->is_float()) return number(static_cast<double>(v));
    if (t && (t->kind == Type::Int || t->kind == Type::UInt || t->kind == Type::Bool)) v = narrow(v, *t);
    gpr(static_cast<std::uint64_t>(v));
  }
  void number(double v) {
    const Type* t = next_type();
    if (t && !t->is_float()) throw Error("ffi: argument " + std::to_string(n_ + 1) + " of " + proto_.name + " is not a number");
    if (t && t->kind == Type::Float) {
      float f = static_cast<float>(v);
      std::uint64_t bits = 0;
      std::memcpy(&bits, &f, sizeof f);
      return sse(bits);
    }
    std::uint64_t bits;
    std::memcpy(&bits, &v, sizeof v);
    sse(bits);
  }
  void pointer(const void* p) {
    const Type* t = next_type();
    if (t && !t->is_pointer()) throw Error("ffi: argument " + std::to_string(n_ + 1) + " of " + proto_.name + " is not a pointer");
    gpr(reinterpret_cast<std::uintptr_t>(p));
  }

  // Calls FN with the arguments given; the result's field by proto.ret: i (integers, sign- or zero-extended from their size;
  // bool 0 or 1), d (double), f (float), p (pointers).
  Result invoke(void* fn) {
    if (n_ < proto_.params.size())
      throw Error("ffi: " + proto_.name + " takes " + std::to_string(proto_.params.size()) + " arguments, got " + std::to_string(n_));
#if defined(__x86_64__) && !defined(_WIN32)
    using FI = std::int64_t (*)(std::int64_t, ...);
    using FD = double (*)(std::int64_t, ...);
    using FF = float (*)(std::int64_t, ...);
    double d[8];
    for (int k = 0; k < 8; ++k) std::memcpy(&d[k], &x_[k], sizeof(double));
    std::int64_t g[6];
    for (int k = 0; k < 6; ++k) g[k] = static_cast<std::int64_t>(g_[k]);
    std::int64_t s[16];
    for (int k = 0; k < 16; ++k) s[k] = static_cast<std::int64_t>(s_[k]);
    Result r;
    r.u = 0;
#define NFCFFI_ARGS g[0], g[1], g[2], g[3], g[4], g[5], d[0], d[1], d[2], d[3], d[4], d[5], d[6], d[7], s[0], s[1], s[2], s[3], \
                    s[4], s[5], s[6], s[7], s[8], s[9], s[10], s[11], s[12], s[13], s[14], s[15]
    switch (proto_.ret.kind) {
      case Type::Double: r.d = reinterpret_cast<FD>(fn)(NFCFFI_ARGS); break;
      case Type::Float: r.f = reinterpret_cast<FF>(fn)(NFCFFI_ARGS); break;
      default: {
        std::int64_t v = reinterpret_cast<FI>(fn)(NFCFFI_ARGS);
        const Type& t = proto_.ret;
        if (t.kind == Type::Int || t.kind == Type::UInt) v = narrow(v, t);
        else if (t.kind == Type::Bool) v = (v & 0xff) != 0;
        r.i = v;
      }
    }
#undef NFCFFI_ARGS
    return r;
#else
    (void)fn;
    throw Error("ffi: calls are implemented for x86-64 System V only");
#endif
  }

 private:
  const Proto& proto_;
  std::size_t n_ = 0;
  int ng_ = 0, nx_ = 0, ns_ = 0;
  std::uint64_t g_[6] = {};
  std::uint64_t x_[8] = {};
  std::uint64_t s_[16] = {};

  static std::int64_t narrow(std::int64_t v, const Type& t) {  // C's conversion to the type's width
    if (t.kind == Type::Bool) return v != 0;
    if (t.size >= 8) return v;
    int bits = t.size * 8;
    std::uint64_t mask = (std::uint64_t(1) << bits) - 1;
    std::uint64_t u = static_cast<std::uint64_t>(v) & mask;
    if (t.kind == Type::Int && (u >> (bits - 1)) & 1) u |= ~mask;
    return static_cast<std::int64_t>(u);
  }
  void stack(std::uint64_t v) {
    if (ns_ >= 16) throw Error("ffi: too many arguments for " + proto_.name + " (at most 16 on the stack)");
    s_[ns_++] = v;
  }
  void gpr(std::uint64_t v) {
    ++n_;
    if (ng_ < 6) g_[ng_++] = v;
    else stack(v);
  }
  void sse(std::uint64_t v) {
    ++n_;
    if (nx_ < 8) x_[nx_++] = v;
    else stack(v);
  }
};

}  // namespace cdef
}  // namespace nfcffi
