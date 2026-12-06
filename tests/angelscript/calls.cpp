// nfcasbind (lib/asbind) with callbacks and default arguments, against the real AngelScript engine: a std::function parameter
// is a funcdef the script passes a function or a lambda to (called back at once, or kept and called later, with string and
// value-class arguments too), and a parameter with a default argument gives an overload without it (free functions,
// methods, static methods, constructors and factories). tests/angelscript/run.sh builds it like game.cpp and compares the
// output with calls.expected.txt.
#include "nfcasbind.hpp"

#include <scriptstdstring.h>

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

namespace calls {
struct Point {
  int x = 0, y = 0;
  Point(int x = 0, int y = 0) : x(x), y(y) {} // Point(), Point(1), Point(1, 2)
};

int apply(const std::function<int(int)> &f, int v) { return f(v); }
int apply_twice(std::function<int(int)> f, int v) { return f(f(v)); } // the same funcdef: registered once
std::string shout(std::function<std::string(const std::string &)> f) { return f("hi") + "!"; }
Point moved(const std::function<Point(Point)> &f) { return f(Point(1, 2)); }

// a callback the host keeps and calls later
struct Timer {
  std::vector<std::function<void(int)>> handlers;
  int ticks = 0;
  void on_tick(std::function<void(int)> f) { handlers.push_back(std::move(f)); }
  void tick(int n = 1)                       // tick() and tick(n)
  {
    for (int i = 0; i < n; i++) {
      ticks++;
      for (auto &h : handlers) h(ticks);
    }
  }
  static int scaled(int v, int k = 10) { return v * k; } // Timer::scaled(v), Timer::scaled(v, k)
};

int volume(int w, int h = 2, int d = 3) { return w * h * d; }

struct [[=nfcasbind::ref]] Node {
  inline static int live = 0;
  std::string name;
  int weight;
  Node(const std::string &n, int w = 1) : name(n), weight(w) { live++; } // Node("a") and Node("a", 5)
  ~Node() { live--; }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
private:
  int refs = 1;
};
} // namespace calls

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
int twice(int v) { return 2 * v; }
int total = 0;
void count(int t) { total += t; }
void main() {
  print("apply: " + apply(twice, 21) + " " + apply(function(v) { return v - 1; }, 10) + " " + apply_twice(twice, 3));
  print("shout: " + shout(function(s) { return s + " there"; }));
  Point p = moved(function(q) { return Point(q.x + 10, q.y * 3); });
  print("moved: " + p.x + "," + p.y);
  Timer t;
  t.on_tick(count);
  t.on_tick(function(n) { total += 100 * n; });
  t.tick();
  t.tick(2);
  print("timer: ticks=" + t.ticks + " total=" + total + " scaled=" + Timer::scaled(4) + "," + Timer::scaled(4, 3));
  Point a, b(5), c(5, 6);
  print("points: " + a.x + "," + a.y + " " + b.x + "," + b.y + " " + c.x + "," + c.y);
  print("volume: " + volume(1) + " " + volume(1, 4) + " " + volume(1, 4, 5));
  Node@ n = Node("leaf"), m = Node("trunk", 7);
  print("nodes: " + n.name + "=" + n.weight + " " + m.name + "=" + m.weight);
}
)";

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC

  int failed = nfcasbind::bind_namespace<^^calls>(e);
  std::printf("registration failures: %d\n", failed);
  std::printf("funcdefs:");
  for (asUINT i = 0; i < e->GetFuncdefCount(); i++) std::printf(" %s", e->GetFuncdefByIndex(i)->GetFuncdefSignature()->GetDeclaration());
  std::printf("\n");

  asIScriptModule *mod = e->GetModule("calls", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("calls", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }

  asIScriptContext *ctx = e->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl("void main()"));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) {
    std::printf("execute: %d %s\n", r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
    return 1;
  }
  ctx->Release();
  // the script's Timer kept two script functions; the module is discarded and the engine shut down with them released
  e->ShutDownAndRelease();
  std::printf("host: live nodes=%d\n", calls::Node::live);
  bool ok = failed == 0 && calls::Node::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
