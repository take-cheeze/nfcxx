// nfcasbind (lib/asbind) with nested namespaces and virtual bases, against the real AngelScript engine: bind_namespace<^^atlas> binds the
// namespaces in atlas into script namespaces of their names (atlas::geo::Point is geo::Point, atlas::geo::shape::Kind is
// geo::shape::Kind), an unnamed namespace with the one around it, and every declaration names a type of another namespace by
// its script namespace in full: from the root, from a sibling (phys naming geo::Point), from a child, in a field, a method, a
// constructor, a free operator, a funcdef and a base class. A diamond of virtual bases (life) has the shared base's field as
// property accessors, its methods (counting ones too) through wrappers, and handle casts to and from it. It binds twice, into the global namespace and into app, and runs
// the same script in each. tests/angelscript/run.sh builds it like game.cpp and compares the output with
// spaces.expected.txt.
#include "nfcasbind.hpp"

#include <scriptstdstring.h>

#include <cstdio>
#include <functional>
#include <string>

namespace atlas {
namespace geo {
struct Point {
  int x = 0, y = 0;
  Point(int x = 0, int y = 0) : x(x), y(y) {}
  int manhattan() const { return (x < 0 ? -x : x) + (y < 0 ? -y : y); }
};
Point operator+(const Point &a, const Point &b) { return Point(a.x + b.x, a.y + b.y); }
enum class Dir { north, east, south, west };
Point step(Dir d) { return d == Dir::north ? Point(0, 1) : d == Dir::east ? Point(1, 0) : d == Dir::south ? Point(0, -1) : Point(-1, 0); }

namespace shape {
enum Kind { dot, box };
struct Rect {
  Point lo, hi;                          // a type of the namespace around it
  Kind kind = box;
  int area() const { return (hi.x - lo.x) * (hi.y - lo.y); }
};
} // namespace shape
} // namespace geo

namespace phys {
struct [[=nfcasbind::ref]] Body {
  inline static int live = 0;
  geo::Point pos;                        // a sibling's type
  geo::Dir facing = geo::Dir::north;
  Body(geo::Point p) : pos(p) { live++; }
  virtual ~Body() { live--; }
  void move(int n) { for (int i = 0; i < n; i++) pos = pos + geo::step(facing); }
  geo::shape::Rect bounds() const { return {pos, geo::Point(pos.x + 2, pos.y + 3), geo::shape::box}; }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
private:
  int refs = 1;
};
struct [[=nfcasbind::ref]] Ship : Body {     // a base class of the same namespace
  Ship(geo::Point p) : Body(p) {}
  int crew = 4;
};
int sum_with(const std::function<int(geo::Point)> &f) { return f(geo::Point(1, 2)) + f(geo::Point(3, 4)); }
} // namespace phys

// a diamond: Person is Named and Aged, both virtually Counted
namespace life {
struct [[=nfcasbind::ref]] Counted {
  inline static int live = 0;
  int id = 0;                            // at no fixed offset in Named, Aged, Person: get_id / set_id
  Counted() { live++; }
  virtual ~Counted() { live--; }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
  int bump(int by = 1) { return id += by; }
private:
  int refs = 1;
};
struct [[=nfcasbind::ref]] Named : virtual Counted {
  std::string name;
  std::string greet(const std::string &how = "hi") const { return how + " " + name; }
};
struct [[=nfcasbind::ref]] Aged : virtual Counted {
  int age = 0;
  void birthday(int n = 1) { age += n; }
};
struct [[=nfcasbind::ref]] Person : Named, Aged {
  Person(const std::string &n, int a) { name = n; age = a; }
};
} // namespace life

namespace {
int hidden = 5;                          // an unnamed namespace: bound with atlas
}

int scale = 10;
geo::Point scaled(const geo::Point &p) { return geo::Point(p.x * scale, p.y * scale); } // a child's type from the root
const char *dir_name(geo::Dir d) { return d == geo::Dir::north ? "north" : d == geo::Dir::east ? "east" : "other"; }
} // namespace atlas

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

// N:: is the namespace the library is bound into ("" or "app::")
static const char *script = R"(
void main() {
  N::geo::Point p = N::geo::Point(1, 2) + N::geo::step(N::geo::Dir::east);
  print("point: " + p.x + "," + p.y + " manhattan=" + N::geo::Point(-3, 4).manhattan());
  N::geo::shape::Rect r;
  r.hi = N::geo::Point(4, 5);
  print("rect: area=" + r.area() + " kind=" + (r.kind == N::geo::shape::box ? "box" : "dot"));
  N::phys::Body@ b = N::phys::Body(N::geo::Point(1, 1));
  b.facing = N::geo::Dir::north;
  b.move(3);
  N::geo::shape::Rect bb = b.bounds();
  print("body: " + b.pos.x + "," + b.pos.y + " bounds=" + bb.lo.x + "," + bb.lo.y + "-" + bb.hi.x + "," + bb.hi.y);
  N::phys::Ship@ s = N::phys::Ship(N::geo::Point(0, 0));
  @b = s;
  b.move(2);
  print("ship: " + s.pos.x + "," + s.pos.y + " crew=" + s.crew);
  print("sum_with: " + N::phys::sum_with(function(q) { return q.x * q.y; }));
  N::scale = 3;
  N::geo::Point t = N::scaled(N::geo::Point(2, 5));
  N::life::Person@ ada = N::life::Person("Ada", 36);
  ada.birthday();
  ada.birthday(2);
  ada.id = 7;
  ada.bump();
  print("person: " + ada.greet() + " / " + ada.greet("hello") + " age=" + ada.age + " id=" + ada.id + " " + ada.bump(10));
  N::life::Named@ named = ada;
  N::life::Counted@ counted = named;
  counted.id += 3;
  N::life::Named@ back = cast<N::life::Named>(counted);
  N::life::Aged@ aged = cast<N::life::Aged>(counted);
  print("bases: " + named.name + " id=" + counted.id + " back=" + back.name + " age=" + aged.age);
  print("root: " + t.x + "," + t.y + " " + N::dir_name(N::geo::Dir::east) + " hidden=" + N::hidden);
}
)";

static bool run(const char *into)
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC

  e->SetDefaultNamespace(into);
  int failed = nfcasbind::bind_namespace<^^atlas>(e);
  e->SetDefaultNamespace("");
  std::printf("into '%s': registration failures: %d\n", into, failed);
  std::printf("funcdefs:");
  for (asUINT i = 0; i < e->GetFuncdefCount(); i++) {
    asITypeInfo *f = e->GetFuncdefByIndex(i);
    std::printf(" %s::%s", f->GetNamespace(), f->GetFuncdefSignature()->GetDeclaration());
  }
  std::printf("\n");

  std::string src = script, prefix = *into ? std::string(into) + "::" : std::string();
  for (std::size_t i; (i = src.find("N::")) != std::string::npos;) src.replace(i, 3, prefix);
  asIScriptModule *mod = e->GetModule("spaces", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("spaces", src.c_str());
  if (mod->Build() < 0) { std::puts("build failed"); return false; }
  asIScriptContext *ctx = e->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl("void main()"));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) std::printf("execute: %d %s\n", r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
  ctx->Release();
  e->ShutDownAndRelease();
  atlas::scale = 10;
  std::printf("host: live bodies=%d counted=%d\n", atlas::phys::Body::live, atlas::life::Counted::live);
  return failed == 0 && r == asEXECUTION_FINISHED && atlas::phys::Body::live == 0 && atlas::life::Counted::live == 0;
}

int main()
{
  bool ok = run("") && run("app");
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
