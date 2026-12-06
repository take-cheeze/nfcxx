// nfcasbind (lib/asbind) with more kinds of reference types, against the real AngelScript engine:
// - a scoped reference type ([[=nfcasbind::scoped]], asOBJ_REF | asOBJ_SCOPED): Buffer, made by its constructors as factories
//   (a list factory too), deleted by its release behaviour at the end of the script's scope, with no handles: a
//   parameter by value is the script's object (`const Buffer &in`) copied into it, a result by value a new object the
//   script owns (`Buffer@`), and assignment is its operator= (opAssign); in a script class's field too;
// - weak references (the weakref add-on's weakref<T> and const_weakref<T>) to counted types: Target counted by
//   nfcasbind::weakref_counted, Cell (garbage collected) by nfcasbind::gc_counted, Own by its own add_ref, release and
//   weakref_flag (asBEHAVE_GET_WEAKREF_FLAG); the script keeps weak references, the objects die (a release, the collector),
//   and the weak references give null;
// - a reference type without handles ([[=nfcasbind::nohandle]], asOBJ_REF | asOBJ_NOHANDLE): Clock, the host's one object
//   a namespace variable registers as a global property.
// tests/angelscript/run.sh builds it like game.cpp (linking the weakref add-on, weakref.o) and compares the output with
// kinds.expected.txt.
#include "nfcasbind.hpp"

#include <scriptstdstring.h>
#include <weakref.h>

#include <cstdio>
#include <initializer_list>
#include <string>

namespace kinds {
struct [[=nfcasbind::scoped]] Buffer {
  inline static int live = 0;
  std::string name;
  int size = 0;
  Buffer() : name("empty") { live++; }
  Buffer(const std::string &n, int s = 0) : name(n), size(s) { live++; }
  Buffer(std::initializer_list<int> l) : name("list") // Buffer b = {1, 2, 3};
  {
    live++;
    for (int x : l) size += x;
  }
  Buffer(const Buffer &o) : name(o.name + "'"), size(o.size) { live++; } // ' marks a copy
  Buffer(Buffer &&o) : name(o.name), size(o.size) { live++; }
  Buffer &operator=(const Buffer &o) // = marks an assignment
  {
    name = o.name + "=";
    size = o.size;
    return *this;
  }
  ~Buffer() { live--; }
  void grow(int n) { size += n; }
  Buffer &twice() // a reference to the script's own object
  {
    size *= 2;
    return *this;
  }
  std::string describe() const { return name + ":" + std::to_string(size); }
  Buffer operator+(const Buffer &o) const { return Buffer(name + "+" + o.name, size + o.size); } // Buffer@ opAdd
  Buffer *self() { return this; } // no handle of a scoped type: not registered
};

int weight(Buffer b, const Buffer &c) { return b.size * 10 + c.size; } // `const Buffer &in`, a copy for b
Buffer join(const Buffer &a, const Buffer &b, const std::string &sep) { return Buffer(a.name + sep + b.name, a.size + b.size); }
void fill(Buffer &b, int n) { b.size = n; }

struct [[=nfcasbind::ref]] Target : nfcasbind::weakref_counted {
  inline static int live = 0;
  std::string name;
  Target(const std::string &n) : name(n) { live++; }
  ~Target() override { live--; }
};

struct [[=nfcasbind::gc]] Cell : nfcasbind::gc_counted {
  inline static int live = 0;
  Cell *next = nullptr; // followed by the collector
  Cell() { live++; }
  ~Cell() override
  {
    live--;
    if (next) next->release();
  }
  void link(Cell *c)
  {
    if (c) c->add_ref();
    if (next) next->release();
    next = c;
  }
};

// its own counting and weak reference flag
struct [[=nfcasbind::ref]] Own {
  inline static int live = 0;
  Own() { live++; }
  ~Own()
  {
    live--;
    if (weak) weak->Release();
  }
  void AddRef() { refs++; }
  void Release()
  {
    if (--refs == 0) {
      if (weak) weak->Set(true);
      delete this;
    }
  }
  asILockableSharedBool *GetWeakRefFlag()
  {
    if (!weak) weak = asCreateLockableSharedBool();
    return weak;
  }
  int value() const { return 42; }

private:
  int refs = 1;
  asILockableSharedBool *weak = nullptr;
};

struct [[=nfcasbind::nohandle]] Clock {
  int ticks = 0;
  void tick() { ticks++; }
  int now() const { return ticks; }
};
inline Clock clock;
void advance(Clock &c, int n) { c.ticks += n; } // no parameter of a nohandle type: not registered
Clock &main_clock() { return clock; }            // a reference to it is


int live_buffers() { return Buffer::live; }
int live_targets() { return Target::live; }
int live_cells() { return Cell::live; }
} // namespace kinds

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
class Holder {
  Buffer b("held", 7);          // a scoped object in a script object, deleted with it
}
void scoped() {
  Buffer a("a", 1);
  Buffer b("b", 2);
  Buffer e;
  print(a.describe() + " " + b.describe() + " " + e.describe() + " live " + live_buffers());
  a.grow(4);
  a.twice().grow(1);
  print("grown " + a.describe());
  {
    Buffer c = a + b;           // a new object from opAdd, owned here
    print("sum " + c.describe() + " live " + live_buffers());
  }
  print("after scope live " + live_buffers());
  print("weight " + weight(a, b) + " live " + live_buffers());
  Buffer j = join(a, b, "-");
  print("join " + j.describe());
  fill(j, 99);
  e = j;                        // opAssign
  print("assigned " + e.describe());
  Buffer l = {1, 2, 3};
  print("list " + l.describe());
  Holder h;
  print("holder " + h.b.describe() + " live " + live_buffers());
}
weakref<Target> wt;
const_weakref<Target> cwt;
weakref<Cell> wc;
weakref<Own> wo;
void weak() {
  Target t("t");
  @wt = t;
  @cwt = t;
  Target@ again = wt;
  print("weak target " + again.name + " " + (wt.get() is t) + " " + (cwt.get() is t) + " live " + live_targets());
  Cell a, b;
  a.link(b);
  b.link(a);                    // a cycle only the collector frees
  @wc = a;
  Own o;
  @wo = o;
  print("own " + wo.get().value());
}
void after() {
  print("target gone " + (wt.get() is null) + " " + (cwt.get() is null) + " live " + live_targets());
  print("own gone " + (wo.get() is null));
  print("cell alive " + (wc.get() !is null) + " live " + live_cells());
}
void after_gc() {
  print("cell gone " + (wc.get() is null) + " live " + live_cells());
}
void nohandle() {
  clock.tick();
  clock.tick();
  main_clock().tick();
  print("clock " + clock.now() + " " + main_clock().now());
}
)";

static int run(asIScriptModule *mod, const char *decl)
{
  asIScriptContext *ctx = mod->GetEngine()->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl(decl));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) std::printf("execute %s: %d %s\n", decl, r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
  ctx->Release();
  return r;
}

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  RegisterScriptWeakRef(e);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC

  int failed = nfcasbind::bind_namespace<^^kinds>(e);
  std::printf("registration failures: %d\n", failed);
  auto flags = [&](const char *n) { asITypeInfo *t = e->GetTypeInfoByName(n); return t ? t->GetFlags() : 0; };
  std::printf("Buffer is scoped: %s, Clock has no handles: %s\n", flags("Buffer") & asOBJ_SCOPED ? "yes" : "no",
              flags("Clock") & asOBJ_NOHANDLE ? "yes" : "no");
  bool advance = false;
  for (asUINT i = 0; i < e->GetGlobalFunctionCount(); i++)
    if (std::string(e->GetGlobalFunctionByIndex(i)->GetName()) == "advance") advance = true;
  std::printf("Buffer self() registered: %s, advance(Clock &) registered: %s\n",
              e->GetTypeInfoByName("Buffer")->GetMethodByName("self") ? "yes" : "no", advance ? "yes" : "no");

  asIScriptModule *mod = e->GetModule("kinds", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("kinds", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }
  int bad = 0;
  bad += run(mod, "void scoped()") != asEXECUTION_FINISHED;
  std::printf("host: buffers live %d\n", kinds::Buffer::live);
  bad += run(mod, "void weak()") != asEXECUTION_FINISHED;
  bad += run(mod, "void after()") != asEXECUTION_FINISHED;
  e->GarbageCollect(asGC_FULL_CYCLE);
  bad += run(mod, "void after_gc()") != asEXECUTION_FINISHED;
  bad += run(mod, "void nohandle()") != asEXECUTION_FINISHED;
  std::printf("host: clock %d\n", kinds::clock.ticks);
  mod->Discard();
  e->ShutDownAndRelease();
  std::printf("host: after shutdown: buffers=%d targets=%d cells=%d owns=%d\n", kinds::Buffer::live, kinds::Target::live,
              kinds::Cell::live, kinds::Own::live);
  bool ok = failed == 0 && bad == 0 && kinds::Buffer::live == 0 && kinds::Target::live == 0 && kinds::Cell::live == 0 &&
            kinds::Own::live == 0 && kinds::clock.ticks == 3;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
