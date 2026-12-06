// nfcasbind (lib/asbind) with script classes implementing a C++ interface, against the real AngelScript engine: a class
// annotated [[=nfcasbind::script_interface]] is a script interface whose methods are its pure virtual functions (int, string, a
// value class, const), its proxy (derived from nfcasbind::script_proxy) calls the script class's methods, and host
// functions take a script object as Behavior *, const Behavior &, std::shared_ptr<Behavior> (kept and called later, from the
// host) and std::unique_ptr<Behavior>; an interface in a nested namespace. A script exception in a script method is passed
// on to the script that called the host function (caught by its try/catch), or thrown as nfcasbind::script_error to the
// host when no script runs; every script object is released by the end. tests/angelscript/run.sh builds it like game.cpp
// and compares the output with behaviors.expected.txt.
#include "nfcasbind.hpp"

#include <scriptstdstring.h>

#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace behaviors {
struct Point {
  int x = 0, y = 0;
  Point(int x = 0, int y = 0) : x(x), y(y) {}
};

struct [[=nfcasbind::script_interface]] Behavior {
  virtual ~Behavior() = default;
  virtual int think(int tick) = 0;
  virtual std::string name() const = 0;
  virtual Point aim(const Point &from, int range) = 0;
  virtual void hit(int damage) = 0;
  int describe_count = 0; // (not virtual: no part of the interface)
};

// the proxy: each pure virtual function calls the script method
struct BehaviorProxy : nfcasbind::script_proxy<Behavior> {
  inline static int live = 0;
  explicit BehaviorProxy(asIScriptObject *o) : script_proxy(o) { live++; }
  ~BehaviorProxy() { live--; }
  int think(int tick) override { return call<^^Behavior::think>(tick); }
  std::string name() const override { return call<^^Behavior::name>(); }
  Point aim(const Point &from, int range) override { return call<^^Behavior::aim>(from, range); }
  void hit(int damage) override { call<^^Behavior::hit>(damage); }
};

// host code calling through the interface
int run(Behavior *b, int ticks)
{
  int sum = 0;
  for (int t = 1; t <= ticks; t++) sum += b->think(t);
  return sum;
}
std::string describe(const Behavior &b) { return "<" + b.name() + ">"; }
Point aim_at(Behavior &b, const Point &p) { return b.aim(p, 10); }
bool is_null(Behavior *b) { return b == nullptr; }
std::string once(std::unique_ptr<Behavior> b) { return b->name() + ":" + std::to_string(b->think(100)); }

std::vector<std::shared_ptr<Behavior>> &kept()
{
  static std::vector<std::shared_ptr<Behavior>> v;
  return v;
}
void keep(std::shared_ptr<Behavior> b) { kept().push_back(std::move(b)); }
int kept_count() { return (int)kept().size(); }

// an interface in a nested namespace (the script's ai::Planner), with a type of the namespace around it
namespace ai {
struct [[=nfcasbind::script_interface]] Planner {
  virtual ~Planner() = default;
  virtual Point next(const Point &at) const = 0;
};
struct PlannerProxy : nfcasbind::script_proxy<Planner> {
  using script_proxy::script_proxy;
  Point next(const Point &at) const override { return call<^^Planner::next>(at); }
};
Point walk(const Planner &p, int steps)
{
  Point at;
  for (int i = 0; i < steps; i++) at = p.next(at);
  return at;
}
} // namespace ai
} // namespace behaviors

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }
// the exception of the active context (as the scripthelper add-on's getExceptionInfo), for a catch block
static std::string exception_info()
{
  asIScriptContext *c = asGetActiveContext();
  return c && c->GetExceptionString() ? c->GetExceptionString() : "";
}

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
class Wander : Behavior {
  int think(int t) { return t * 2; }
  string name() const { return "wander"; }
  Point aim(const Point &in from, int range) { return Point(from.x + range, from.y); }
  void hit(int damage) {}
}
class Guard : Behavior {
  string id;
  int hp = 10;
  Guard(const string &in id) { this.id = id; }
  int think(int t) { return hp > 0 ? t + 100 : 0; }
  string name() const { return "guard " + id + " hp=" + hp; }
  Point aim(const Point &in from, int range) { return Point(from.x, from.y - range); }
  void hit(int damage) { hp -= damage; }
}
class Broken : Behavior {
  int think(int t) { if (t == 2) { int z = 0; return t / z; } return t; }
  string name() const { return "broken"; }
  Point aim(const Point &in from, int range) { return from; }
  void hit(int damage) { array<int> a; a[damage] = 1; }
}
class Diagonal : ai::Planner {
  Point next(const Point &in at) const { return Point(at.x + 1, at.y + 2); }
}
void main() {
  Wander w;
  print("run: " + run(w, 3) + " " + run(Guard("a"), 2));
  print("describe: " + describe(w) + " " + describe(Guard("b")));
  Point p = aim_at(w, Point(1, 2));
  Guard g("c");
  Point q = aim_at(g, Point(1, 2));
  print("aim: " + p.x + "," + p.y + " " + q.x + "," + q.y);
  print("null: " + is_null(null) + " " + is_null(w));
  print("once: " + once(g));
  keep(w);
  keep(g);
  keep(Broken());
  print("kept: " + kept_count());
  try {
    run(Broken(), 3);
    print("not caught");
  } catch {
    print("caught: " + exception_info());
  }
  Behavior@ b = Guard("d");
  print("handle: " + b.name() + " " + run(b, 1));
  Point end = ai::walk(Diagonal(), 3);
  print("walk: " + end.x + "," + end.y);
}
)";

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  RegisterScriptArray(e, true);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC
  e->RegisterGlobalFunction("string exception_info()", NFCASBIND_FN(cdecl_, (&exception_info)));

  int failed = nfcasbind::bind_namespace<^^behaviors>(e);
  std::printf("registration failures: %d\n", failed);
  for (asUINT i = 0; i < e->GetObjectTypeCount(); i++) {
    asITypeInfo *t = e->GetObjectTypeByIndex(i);
    if (!(t->GetFlags() & asOBJ_SCRIPT_OBJECT)) continue;
    std::printf("interface: %s%s%s", t->GetNamespace(), *t->GetNamespace() ? "::" : "", t->GetName());
    for (asUINT j = 0; j < t->GetMethodCount(); j++) std::printf(", %s", t->GetMethodByIndex(j)->GetDeclaration(false));
    std::printf("\n");
  }
  std::printf("proxies registered: %s\n", e->GetTypeInfoByName("BehaviorProxy") || e->GetTypeInfoByDecl("ai::PlannerProxy") ? "yes" : "no");
  for (asUINT i = 0; i < e->GetGlobalFunctionCount(); i++) {
    std::string d = e->GetGlobalFunctionByIndex(i)->GetDeclaration(true, true);
    if (d.find("Behavior") != std::string::npos || d.find("Planner") != std::string::npos) std::printf("function: %s\n", d.c_str());
  }

  asIScriptModule *mod = e->GetModule("behaviors", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("behaviors", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }

  asIScriptContext *ctx = e->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl("void main()"));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) {
    std::printf("execute: %d %s\n", r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
    return 1;
  }
  ctx->Release();

  // the host keeps three script objects through proxies, and calls them with no script running
  auto &k = behaviors::kept();
  std::printf("host: kept %d, live proxies %d\n", (int)k.size(), behaviors::BehaviorProxy::live);
  for (auto &b : k) {
    try {
      int sum = 0;
      for (int t = 1; t <= 3; t++) sum += b->think(t);
      std::printf("host: %s thinks %d\n", b->name().c_str(), sum);
    } catch (const nfcasbind::script_error &x) {
      std::printf("host: %s failed: %s\n", b->name().c_str(), x.what());
    }
  }
  k[1]->hit(4);
  std::printf("host: after hit %s, think %d, aim %d,%d\n", k[1]->name().c_str(), k[1]->think(1), k[1]->aim({5, 5}, 2).x, k[1]->aim({5, 5}, 2).y);
  try {
    k[2]->hit(7);
    std::puts("host: hit not thrown");
  } catch (const nfcasbind::script_error &x) {
    std::printf("host: hit failed: %s\n", x.what());
  }
  k.clear(); // releases the script objects (before the engine is shut down)
  std::printf("host: live proxies %d\n", behaviors::BehaviorProxy::live);
  e->ShutDownAndRelease();
  bool ok = failed == 0 && behaviors::BehaviorProxy::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
