// nfcasbind (lib/asbind) with pointer parameters and conversions in more places, against the real AngelScript engine: a T *
// parameter to a value type (a primitive, an enum, string, a bound value class) is `T &inout` (with
// asEP_ALLOW_UNSAFE_REFERENCES; left out without it) and a const T * one `const T &in`, on free functions, methods,
// constructors and factories; the string, vector, callback and handle conversions on free operators (and their reversed
// forms) and on constructors and factories; postfix ++/-- declared in a virtual base; a reference type's own copy assignment
// as opAssign; an enum of an unsigned 32-bit type (its values as the script's int, bit for bit) and one wider than int (not
// registered: one refused registration). tests/angelscript/run.sh builds it like game.cpp and compares the output with
// pointers.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptstdstring.h>

#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace ptrs {
enum Color { Red, Green = 7 };
enum Flags : unsigned { Low = 1, High = 0x80000000u }; // High is -2147483648 to the script, the same bits
enum Wide : long long { Narrow = 1, Huge = 1LL << 40 }; // not a script enum: refused, and what uses it is left out

struct Vec {
  int x = 0, y = 0;
};

// pointers to value types: T * is T &inout, const T * is const T &in
void bump(int *p) { *p += 1; }
void scale(Vec *v, int k)
{
  v->x *= k;
  v->y *= k;
}
int len2(const Vec *v) { return v->x * v->x + v->y * v->y; }
void recolor(Color *c) { *c = Green; }
void append(std::string *s, const char *t) { *s += t; } // a pointer and a conversion in one call
double mid(const double *a, const double *b) { return (*a + *b) / 2; }
unsigned flag_bits(Flags f) { return (unsigned)f; }
bool is_high(Flags f) { return f == High; }
int *peek() { return nullptr; } // a pointer result to a value type: not mapped
Wide widen(int v) { return (Wide)v; } // uses an enum that is not registered: left out

struct Acc {
  int total = 0;
  void add_to(int *dst) const { *dst += total; }
  void take(const Vec *v) { total += v->x + v->y; }
  static void reset(int *p, int to = 0) { *p = to; } // Acc::reset(int &inout), and with the default argument
};

// a value type constructed from a pointer and from converted types
struct Box {
  int w = 0;
  std::string label;
  Box(const Vec *v) : w(v->x + v->y), label("vec") {}
  Box(const char *l) : w(-1), label(l) {}
  Box(std::string_view l, const std::vector<int> &ws) : label(l)
  {
    for (int x : ws) w += x;
  }
};

// free operators with converted operands
struct Path {
  std::string s;
};
Path operator/(const Path &p, std::string_view part) { return {p.s + "/" + std::string(part)}; }          // opDiv(const string &in)
bool operator==(const Path &p, const char *s) { return p.s == s; }                                       // opEquals(const string &in)
Path operator+(std::string_view root, const Path &p) { return {std::string(root) + p.s}; }               // opAdd_r(const string &in)
int operator*(const Path &p, const std::vector<int> &w) { return (int)p.s.size() * (int)w.size(); }      // opMul(const array<int> &in)
std::string operator|(const Path &p, const std::function<std::string(std::string_view)> &f) { return f(p.s); } // opOr(fn @)
std::vector<std::string> operator%(const Path &p, char) { return {p.s}; } // char has no script type: left out

// reference types: factories with converted parameters and handles, a copy assignment of their own (opAssign)
struct [[=nfcasbind::ref]] Item {
  inline static int live = 0;
  std::string name;
  Item(const char *n) : name(n) { live++; }
  Item(const Item &o) : name(o.name) { live++; }
  Item &operator=(const Item &o)
  {
    name = o.name + "'"; // (marks the copy: opAssign is this function)
    return *this;
  }
  ~Item() { live--; }
  void add_ref() { refs++; }
  void release()
  {
    if (--refs == 0) delete this;
  }

private:
  int refs = 1;
};
struct [[=nfcasbind::ref]] Crate {
  inline static int live = 0;
  std::vector<Item *> items;
  int bonus = 0;
  std::string tag;
  Crate(const std::vector<Item *> &v, std::string_view t) : items(v), tag(t)
  {
    live++;
    for (Item *i : items) i->add_ref();
  }
  Crate(Item *first, const std::function<int(int)> &f) : items{first}, bonus(f(10))
  {
    live++;
    first->add_ref();
  }
  Crate(int *count) : bonus(*count) // a pointer to a value type: int &inout, the factory writes it
  {
    live++;
    *count += 1;
  }
  Crate(const Crate &) = delete;
  ~Crate()
  {
    live--;
    for (Item *i : items) i->release();
  }
  std::string names() const
  {
    std::string s;
    for (Item *i : items) s += (s.empty() ? "" : ",") + i->name;
    return s;
  }
  void add_ref() { refs++; }
  void release()
  {
    if (--refs == 0) delete this;
  }

private:
  int refs = 1;
};

// postfix ++/-- in a virtual base (through a wrapper, as its other members)
struct [[=nfcasbind::ref]] Counted {
  inline static int live = 0;
  int n = 0;
  Counted() { live++; }
  virtual ~Counted() { live--; }
  int operator++(int) { return n++; }
  int operator--(int) { return n--; }
  void drain(int *out) { *out += n; } // a virtual base's method with a pointer (through its wrapper)
  Counted &operator++()
  {
    ++n;
    return *this;
  }
  void add_ref() { refs++; }
  void release()
  {
    if (--refs == 0) delete this;
  }

private:
  int refs = 1;
};
struct [[=nfcasbind::ref]] Meter : virtual Counted {
  int step = 1;
  Meter() = default;
};
} // namespace ptrs

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
string upper(const string &in s) { return s + "!"; }
void main() {
  int n = 41;
  bump(n);
  Vec v;
  v.x = 3; v.y = 4;
  scale(v, 2);
  Color c = Red;
  recolor(c);
  string s = "ab";
  append(s, "cd");
  double a = 1, b = 4;
  print("pointers: " + n + " " + v.x + "," + v.y + " len2=" + len2(v) + " color=" + c + " " + s + " mid=" + mid(a, b));
  Acc acc;
  acc.take(v);
  int t = 1;
  acc.add_to(t);
  int z = 9, w = 9;
  Acc::reset(z);
  Acc::reset(w, 3);
  print("methods: total=" + acc.total + " t=" + t + " reset=" + z + "," + w);
  print("flags: " + Low + " " + High + " bits=" + flag_bits(High) + " high=" + is_high(High) + "," + is_high(Low));
  Box b1(v), b2("lbl"), b3("sum", {1, 2, 3});
  print("boxes: " + b1.w + ":" + b1.label + " " + b2.w + ":" + b2.label + " " + b3.w + ":" + b3.label);
  Path p;
  p.s = "usr";
  Path q = p / "lib";
  Path r = "/" + q;
  print("paths: " + q.s + " " + r.s + " eq=" + (q == "usr/lib") + "," + (q == "x") + " mul=" + (p * array<int> = {1, 2}) +
        " or=" + (q | upper) + " " + (q | function(x) { return "<" + x + ">"; }));
  Item@ i1 = Item("axe"), i2 = Item("bow");
  array<Item@> items = {i1, i2};
  Crate@ c1 = Crate(items, "pair");
  Crate@ c2 = Crate(i1, function(x) { return x * 3; });
  int made = 5;
  Crate@ c3 = Crate(made);
  print("crates: " + c1.names() + "/" + c1.tag + " " + c2.names() + "+" + c2.bonus + " " + c3.bonus + " made=" + made);
  i1 = i2;
  print("assign: " + i1.name + " " + i2.name + " same=" + (i1 is i2));
  Meter@ m = Meter();
  int was = m++;
  m++;
  ++m;
  int then = m--;
  int drained = 100;
  m.drain(drained);
  print("meter: was=" + was + " then=" + then + " n=" + m.n + " drained=" + drained);
}
)";

int main()
{
  // without unsafe references: `int &inout` cannot be declared, so the T * functions are left out, the const T * ones bound
  {
    asIScriptEngine *e = asCreateScriptEngine();
    e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
    RegisterStdString(e);
    RegisterScriptArray(e, true);
    int failed = nfcasbind::bind_namespace<^^ptrs>(e);
    std::printf("safe engine: failures=%d bump=%d len2=%d add_to=%d take=%d\n", failed,
                e->GetGlobalFunctionByDecl("void bump(int &inout)") != nullptr,
                e->GetGlobalFunctionByDecl("int len2(const Vec &in)") != nullptr,
                e->GetTypeInfoByName("Acc")->GetMethodByName("add_to") != nullptr,
                e->GetTypeInfoByName("Acc")->GetMethodByName("take") != nullptr);
    e->ShutDownAndRelease();
  }

  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  e->SetEngineProperty(asEP_ALLOW_UNSAFE_REFERENCES, true); // before binding: T * parameters need it
  RegisterStdString(e);
  RegisterScriptArray(e, true);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print)));
  int failed = nfcasbind::bind_namespace<^^ptrs>(e);
  std::printf("registration failures: %d\n", failed);
  std::printf("absent: peek=%d widen=%d Wide=%d opMod=%d\n", e->GetGlobalFunctionByDecl("int peek()") != nullptr,
              e->GetGlobalFunctionByDecl("Wide widen(int)") != nullptr, e->GetTypeInfoByName("Wide") != nullptr,
              e->GetTypeInfoByName("Path")->GetMethodByName("opMod") != nullptr);
  std::printf("declarations:\n");
  for (const char *fn : {"bump", "scale", "len2", "recolor", "append", "mid"})
    for (asUINT i = 0; i < e->GetGlobalFunctionCount(); i++)
      if (std::string_view(e->GetGlobalFunctionByIndex(i)->GetName()) == fn) std::printf("  %s\n", e->GetGlobalFunctionByIndex(i)->GetDeclaration());
  for (const char *tn : {"Path", "Box", "Meter", "Item"}) {
    asITypeInfo *t = e->GetTypeInfoByName(tn);
    for (asUINT i = 0; i < t->GetBehaviourCount(); i++) {
      asEBehaviours b;
      asIScriptFunction *f = t->GetBehaviourByIndex(i, &b);
      if (b == asBEHAVE_CONSTRUCT || b == asBEHAVE_FACTORY) std::printf("  %s\n", f->GetDeclaration());
    }
    for (asUINT i = 0; i < t->GetMethodCount(); i++) std::printf("  %s\n", t->GetMethodByIndex(i)->GetDeclaration());
  }
  asITypeInfo *crate = e->GetTypeInfoByName("Crate");
  for (asUINT i = 0; i < crate->GetFactoryCount(); i++) std::printf("  %s\n", crate->GetFactoryByIndex(i)->GetDeclaration());

  asIScriptModule *mod = e->GetModule("pointers", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("pointers", script);
  if (mod->Build() < 0) {
    std::puts("build failed");
    return 1;
  }
  asIScriptContext *ctx = e->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl("void main()"));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) {
    std::printf("execute: %d %s\n", r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
    return 1;
  }
  ctx->Release();
  e->ShutDownAndRelease();
  std::printf("host: live items=%d crates=%d meters=%d\n", ptrs::Item::live, ptrs::Crate::live, ptrs::Counted::live);
  // one refusal per engine: the enum wider than int
  bool ok = failed == 1 && ptrs::Item::live == 0 && ptrs::Crate::live == 0 && ptrs::Counted::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
