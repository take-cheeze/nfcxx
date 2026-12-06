// nfcasbind (lib/asbind) with list initialization, against the real AngelScript engine: a constructor whose parameter is a
// std::initializer_list<E>, a std::span<const E> or a std::vector<E> is the type's list constructor (a value type,
// asBEHAVE_LIST_CONSTRUCT: `Poly p = {1, 2, 3};`) or list factory (a reference type, asBEHAVE_LIST_FACTORY:
// `Bag@ b = {1.5, 2.5};`), `{repeat E}`. Lists of int, int8, double (8 bytes, 4 bytes off their alignment in the engine's
// buffer), an enum, string, a registered value class, handles of a garbage collected type, empty lists, lists of lists
// (each inner one a value type's list constructor), and a list longer than an std::initializer_list constructor takes.
// tests/angelscript/run.sh builds it like game.cpp and compares the output with lists.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptstdstring.h>

#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <span>
#include <string>
#include <vector>

namespace shapes {
enum Color { Red, Green, Blue };

struct Point {
  int x = 0, y = 0;
};

// a value type from a std::initializer_list<int>
struct Poly {
  std::vector<int> v;
  Poly() = default;
  Poly(std::initializer_list<int> l) : v(l) {}
  int size() const { return (int)v.size(); }
  int at(int i) const { return v[i]; }
  int sum() const
  {
    int s = 0;
    for (int x : v) s += x;
    return s;
  }
};

// strings, through a std::span
struct Words {
  std::vector<std::string> w;
  Words(std::span<const std::string> s) : w(s.begin(), s.end()) {}
  std::string join(const std::string &sep) const
  {
    std::string r;
    for (std::size_t i = 0; i < w.size(); i++) r += (i ? sep : "") + w[i];
    return r;
  }
};

// a registered value class, through a const std::vector & (also the array constructor it is anyway)
struct Path {
  std::vector<Point> pts;
  Path(const std::vector<Point> &p) : pts(p) {}
  int length() const
  {
    int n = 0;
    for (std::size_t i = 1; i < pts.size(); i++) {
      int dx = pts[i].x - pts[i - 1].x, dy = pts[i].y - pts[i - 1].y;
      n += (dx < 0 ? -dx : dx) + (dy < 0 ? -dy : dy);
    }
    return n;
  }
};

// small elements (packed in the buffer) and an enum (4 bytes there), by value vectors
struct Bytes {
  std::vector<std::int8_t> b;
  Bytes(std::vector<std::int8_t> v) : b(std::move(v)) {}
  int total() const
  {
    int s = 0;
    for (int x : b) s += x;
    return s;
  }
};
struct Palette {
  std::vector<Color> c;
  Palette(std::initializer_list<Color> l, int = 0) : c(l) {}
  int count(Color k) const
  {
    int n = 0;
    for (Color x : c) n += x == k;
    return n;
  }
};

// lists of lists: each inner list a Poly
struct Shape {
  std::vector<Poly> parts;
  Shape(std::initializer_list<Poly> l) : parts(l) {}
  int count() const { return (int)parts.size(); }
  int total() const
  {
    int s = 0;
    for (const Poly &p : parts) s += p.sum();
    return s;
  }
};

// a counted reference type: its list factory, of doubles
struct [[=nfcasbind::ref]] Bag {
  inline static int live = 0;
  std::vector<double> d;
  int refs = 1;
  Bag(std::initializer_list<double> l) : d(l) { live++; }
  ~Bag() { live--; }
  void add_ref() { refs++; }
  void release()
  {
    if (--refs == 0) delete this;
  }
  int size() const { return (int)d.size(); }
  double sum() const
  {
    double s = 0;
    for (double x : d) s += x;
    return s;
  }
};

// a garbage collected one from a list of its own handles (which it keeps: a cycle when it is in it)
struct [[=nfcasbind::gc]] Crowd : nfcasbind::gc_counted {
  inline static int live = 0;
  std::vector<Crowd *> members;
  Crowd(std::span<Crowd *const> m) : members(m.begin(), m.end())
  {
    live++;
    for (Crowd *c : members)
      if (c) c->add_ref();
  }
  ~Crowd() override
  {
    live--;
    for (Crowd *c : members)
      if (c) c->release();
  }
  int size() const { return (int)members.size(); }
  void join(Crowd *c) // Crowd@+
  {
    c->add_ref();
    members.push_back(c);
  }
};

int total(const Poly &p) { return p.sum(); }
} // namespace shapes

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
Poly kept = {10, 20, 30};
void main() {
  Poly p = {1, 2, 3, 4};
  print("poly: " + p.size() + " values, sum " + p.sum() + ", third " + p.at(2) + ", total " + total(p));
  Poly none = {};
  print("empty poly: " + none.size());
  Poly full = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
  print("sixteen: sum " + full.sum());
  Words w = {"lists", "of", "strings"};
  print("words: " + w.join(" "));
  Path path = {Point(), Point(), Point()};
  print("path of default points: " + path.length());
  Point a; a.x = 3; a.y = 4;
  Point b; b.x = -1; b.y = 4;
  Path walk = {Point(), a, b};
  print("walk: " + walk.length());
  Bytes bytes = {int8(1), int8(-2), int8(3), int8(100)};
  print("bytes: " + bytes.total());
  Palette pal = {Red, Blue, Blue, Green, Blue};
  print("palette: " + pal.count(Blue) + " blue, " + pal.count(Red) + " red");
  Shape s = {{1, 2}, {3, 4, 5}, {}, {6}};
  print("shape: " + s.count() + " parts, total " + s.total());
  Bag@ bag = {1.5, 2.25, 3};
  print("bag: " + bag.size() + " values, sum " + bag.sum());
  Bag@ empty = {};
  print("empty bag: " + empty.size());
  Crowd@ x = {};
  Crowd@ y = {x, x, null};
  x.join(y);                  // x <-> y
  print("crowd: " + y.size() + " members, x has " + x.size());
}
void too_long() {
  Poly p = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17};
  print("not reached: " + p.size());
}
)";

static int run(asIScriptModule *mod, const char *decl)
{
  asIScriptContext *ctx = mod->GetEngine()->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl(decl));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED)
    std::printf("%s: %s\n", decl, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "did not finish");
  ctx->Release();
  return r;
}

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  RegisterScriptArray(e, true); // (Path's constructor from a vector is also one from an array)
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC

  int failed = nfcasbind::bind_namespace<^^shapes>(e);
  std::printf("registration failures: %d\n", failed);
  for (const char *t : {"Poly", "Words", "Path", "Bytes", "Palette", "Shape", "Bag", "Crowd"}) {
    asITypeInfo *ti = e->GetTypeInfoByName(t);
    std::string list;
    for (asUINT i = 0; ti && i < ti->GetBehaviourCount(); i++) {
      asEBehaviours b;
      asIScriptFunction *f = ti->GetBehaviourByIndex(i, &b);
      if (b == asBEHAVE_LIST_CONSTRUCT || b == asBEHAVE_LIST_FACTORY) list = f->GetDeclaration(false); // (named $list)
    }
    std::printf("%s: %s\n", t, list.empty() ? "no list" : list.c_str());
  }

  asIScriptModule *mod = e->GetModule("lists", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("lists", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }
  int r = run(mod, "void main()");
  int r2 = run(mod, "void too_long()");

  // the global the script initialized from a list
  auto *kept = static_cast<shapes::Poly *>(mod->GetAddressOfGlobalVar(mod->GetGlobalVarIndexByName("kept")));
  std::printf("host: kept has %d values, sum %d\n", kept ? kept->size() : -1, kept ? kept->sum() : -1);
  bool kept_ok = kept && kept->size() == 3 && kept->sum() == 60;

  e->GarbageCollect(asGC_FULL_CYCLE);
  std::printf("host: after a full cycle: bags=%d crowds=%d\n", shapes::Bag::live, shapes::Crowd::live);
  e->ShutDownAndRelease();
  std::printf("host: after shutdown: bags=%d crowds=%d\n", shapes::Bag::live, shapes::Crowd::live);
  bool ok = failed == 0 && r == asEXECUTION_FINISHED && r2 == asEXECUTION_EXCEPTION && kept_ok && shapes::Bag::live == 0 &&
            shapes::Crowd::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
