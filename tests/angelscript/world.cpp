// nfcasbind (lib/asbind) beyond value types, against the real AngelScript engine: reference types (counted, with factories and
// handles, and host-owned), inheritance (members of public bases, at a non-zero offset too, virtual calls, handle casts), the
// operators (opCmp from <=>, bitwise, shifts, prefix ++, free operators and their reversed forms), get_/set_ accessors as
// properties, enums in classes, scoped enums and namespace variables. tests/angelscript/run.sh builds it like game.cpp and
// compares the output with world.expected.txt.
#include "nfcasbind.hpp"

#include <scriptstdstring.h>

#include <compare>
#include <cstdio>
#include <string>

namespace world {
enum class Kind { Orc = 1, Elf = 2 };

// a counted reference type: script handles own it, the last release deletes it
struct [[=nfcasbind::ref]] Entity {
  inline static int live = 0;
  std::string name;
  int hp;
  Entity(const std::string &n, int hp) : name(n), hp(hp) { live++; }
  virtual ~Entity() { live--; }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
  virtual std::string describe() const { return "entity " + name; }
  int get_health() const { return hp; }      // the property `health`
  void set_health(int v) { hp = v < 0 ? 0 : v; }
private:
  int refs = 1;
};

struct [[=nfcasbind::ref]] Monster : Entity {
  Kind kind;
  Monster(const std::string &n, int hp, Kind k) : Entity(n, hp), kind(k) {}
  std::string describe() const override { return "monster " + name + " kind " + std::to_string((int)kind); }
  void roar() { hp += 5; }
};

// handles in and out: Entity@+, so the C++ side does no counting
Entity *strongest(Entity *a, Entity *b) { return a->hp >= b->hp ? a : b; }
void heal(Entity &e, int n) { e.hp += n; } // a reference to a reference type: &inout

// a reference type the host owns: no factory, no counting; its object is a global property
struct [[=nfcasbind::nocount]] Registry {
  int spawned = 0;
  std::string last;
  void note(Entity *e) { spawned++; last = e->name; }
};
Registry registry;

int difficulty = 2;
const double gravity = 9.5;

struct Version {
  int major = 0, minor = 0;
  Version() = default;
  Version(int a, int b) : major(a), minor(b) {}
  auto operator<=>(const Version &) const = default; // opCmp, and the == it declares: opEquals
};

struct Flags {
  unsigned bits = 0;
  Flags() = default;
  explicit Flags(unsigned b) : bits(b) {}
  Flags operator|(Flags o) const { return Flags(bits | o.bits); }
  Flags operator&(Flags o) const { return Flags(bits & o.bits); }
  Flags operator~() const { return Flags(~bits); }
  Flags &operator<<=(int n) { bits <<= n; return *this; }
  Flags &operator++() { bits++; return *this; }
};

struct V {
  float x = 0, y = 0;
  V() = default;
  V(float x, float y) : x(x), y(y) {}
};
V operator*(V v, float k) { return {v.x * k, v.y * k}; }        // a free operator: opMul on V
V operator*(float k, const V &v) { return {k * v.x, k * v.y}; } // with V on the right: opMul_r

struct Door {
  enum State { Open, Closed };                                  // Door::State, Door::Open in the script
  State state = Closed;
  void toggle() { state = state == Open ? Closed : Open; }
};

// value types with bases: Named sits at a non-zero offset in Crate, so its members and methods need the adjustment
struct Shape {
  float w = 1, h = 1;
  float area() const { return w * h; }
};
struct Named {
  std::string label;
  std::string bracketed() const { return "[" + label + "]"; }
};
struct Crate : Shape, Named {
  int count = 0;
};
} // namespace world

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
void main() {
  Monster@ m = Monster("orc", 30, Kind::Orc);
  Entity@ e = m;
  Entity@ elf = Entity("elf", 50);
  m.roar();
  e.health = e.health - 3;
  print(e.describe() + " health=" + m.health + " name=" + m.name);
  Monster@ back = cast<Monster>(e);
  print("cast back: " + (back is m) + ", elf as monster: " + (cast<Monster>(elf) is null));
  Entity@ s = strongest(e, elf);
  heal(s, 7);
  print("strongest: " + s.name + " hp=" + s.hp);
  registry.note(m);
  registry.note(elf);
  print("registry: " + registry.spawned + " last=" + registry.last);
  difficulty += 1;
  print("difficulty=" + difficulty + " gravity=" + gravity);
  Version a(1, 2), b(1, 3);
  print("version: " + (a < b) + " " + (a == Version(1, 2)) + " " + (b >= a) + " " + (a != b));
  Flags f(1);
  f = f | Flags(4);
  ++f;
  f <<= 1;
  print("flags: " + f.bits + " and=" + (f & Flags(2)).bits + " com=" + (~Flags(0)).bits);
  V v(1, 2);
  V w = 2.0f * v;
  V u = v * 3.0f;
  print("v: " + w.x + "," + w.y + " " + u.y);
  Door d;
  d.state = Door::Open;
  d.toggle();
  print("door closed: " + (d.state == Door::Closed));
  Crate c;
  c.w = 2;
  c.h = 3;
  c.label = "box";
  c.count = 4;
  Crate c2 = c;
  print("crate: " + c2.bracketed() + " area=" + c2.area() + " count=" + c2.count);
}
)";

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC

  int failed = nfcasbind::bind_namespace<^^world>(e);
  std::printf("registration failures: %d\n", failed);

  // the counting functions are behaviours, not methods; a host-owned type has no factory
  asITypeInfo *entity = e->GetTypeInfoByName("Entity"), *reg = e->GetTypeInfoByName("Registry");
  bool shape = entity && reg && entity->GetFactoryCount() == 1 && reg->GetFactoryCount() == 0 &&
               entity->GetMethodByName("add_ref") == nullptr && (entity->GetFlags() & asOBJ_REF) &&
               (reg->GetFlags() & asOBJ_NOCOUNT);
  std::printf("reference types: %s\n", shape ? "yes" : "NO");
  failed += shape ? 0 : 1;

  asIScriptModule *mod = e->GetModule("world", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("world", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }

  asIScriptContext *ctx = e->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl("void main()"));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) {
    std::printf("execute: %d %s\n", r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
    return 1;
  }
  ctx->Release();
  e->ShutDownAndRelease();

  // every entity the script made was released (and so deleted) by the engine
  std::printf("host: live=%d spawned=%d last=%s difficulty=%d\n", world::Entity::live, world::registry.spawned,
              world::registry.last.c_str(), world::difficulty);
  bool ok = failed == 0 && world::Entity::live == 0 && world::registry.spawned == 2 && world::difficulty == 3;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
