// nfcasbind (lib/asbind) against the real AngelScript engine (scripts/setup-angelscript.sh): the enums, classes and functions
// of namespace game are registered by reflection alone (no declaration strings, offsets or method pointers written by hand),
// then a script uses them and the host checks the objects it changed. tests/angelscript/run.sh builds it with
// nfcxx -std=c++26 -freflection on each backend and compares the output with expected.txt.
#include "nfcasbind.hpp"

#include <scriptstdstring.h>

#include <cstdio>
#include <string>

namespace game {
enum Team { Red, Blue = 5, Green };

struct Vec2 {
  float x, y;
  [[=nfcasbind::skip]] float cache;
  Vec2() : x(0), y(0), cache(0) {}
  Vec2(float x, float y) : x(x), y(y), cache(0) {}
  float length2() const { return x * x + y * y; }
  void scale(float k) { x *= k; y *= k; }
  void scale(const Vec2 &k) { x *= k.x; y *= k.y; } // an overload: its exact address comes from &[:m:]
  Vec2 operator+(const Vec2 &o) const { return {x + o.x, y + o.y}; }
  Vec2 operator-() const { return {-x, -y}; }
  bool operator==(const Vec2 &o) const { return x == o.x && y == o.y; }
  [[=nfcasbind::rename{"dot"}]] float inner(const Vec2 &o) const { return x * o.x + y * o.y; }
  static Vec2 unit_x() { return {1, 0}; }
};

struct Stats {
  int hp = 100;
  int level = 1;
  long long xp = 0;
};

struct Player {
  std::string name;
  Vec2 pos;
  Team team = Red;
  Stats stats;
  void hit(int dmg) { stats.hp -= dmg; }
  bool alive() const { return stats.hp > 0; }
  std::string describe() const { return name + "@" + std::to_string((int)pos.x) + "," + std::to_string((int)pos.y); }
  void moved(Vec2 &out) const { out = pos; } // a non-const reference: &out in the script
  const char *tag = "p";                      // no script type for a pointer: left out
private:
  int secret = 42;                            // not public: left out
};

struct [[=nfcasbind::skip]] HostOnly {        // skipped: not registered at all
  int x;
};

float distance2(const Vec2 &a, const Vec2 &b) { return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y); }
int twice(int v) { return 2 * v; }
} // namespace game

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
void main() {
  Vec2 a(3, 4);
  print("a.length2 = " + a.length2());
  Vec2 b = a + Vec2(1, 1);
  b.scale(2);
  b.scale(Vec2(0.5f, 1));
  print("b = " + b.x + "," + b.y);
  print("dot = " + a.dot(b) + " neg.x = " + (-a).x + " eq = " + (a == Vec2(3, 4)));
  print("unit_x = " + Vec2::unit_x().x + " distance2 = " + distance2(a, b) + " twice = " + twice(21));
  player.name = "hero";
  player.pos = b;
  player.team = Blue;
  player.hit(30);
  player.stats.level += 2;
  player.stats.xp = 1234567890123;
  Vec2 m;
  player.moved(m);
  print(player.describe() + " hp=" + player.stats.hp + " alive=" + player.alive() + " team=" + player.team + " moved=" + m.x + " green=" + Green);
}
)";

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC

  int failed = nfcasbind::bind_namespace<^^game>(e);
  std::printf("registration failures: %d\n", failed);

  // what was left out: the skipped class, the skipped, private and pointer members
  asITypeInfo *vec2 = e->GetTypeInfoByName("Vec2"), *player = e->GetTypeInfoByName("Player");
  bool left_out = e->GetTypeInfoByName("HostOnly") == nullptr && vec2 && player && vec2->GetPropertyCount() == 2;
  for (asUINT i = 0; player && i < player->GetPropertyCount(); i++) {
    const char *name = nullptr;
    player->GetProperty(i, &name);
    if (std::string(name) == "secret" || std::string(name) == "tag") left_out = false;
  }
  std::printf("types: %s %s; Player properties: %u, methods: %u; left out: %s\n", vec2 ? vec2->GetName() : "?",
              player ? player->GetName() : "?", player ? player->GetPropertyCount() : 0, player ? player->GetMethodCount() : 0,
              left_out ? "yes" : "NO");
  failed += left_out ? 0 : 1;

  game::Player p;
  e->RegisterGlobalProperty("Player player", &p);

  asIScriptModule *mod = e->GetModule("game", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("game", script);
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

  // the host sees what the script did
  std::printf("host: name=%s pos=%g,%g team=%d hp=%d level=%d xp=%lld\n", p.name.c_str(), p.pos.x, p.pos.y, (int)p.team,
              p.stats.hp, p.stats.level, p.stats.xp);
  bool ok = failed == 0 && p.name == "hero" && p.pos.x == 4 && p.pos.y == 10 && p.team == game::Blue && p.stats.hp == 70 &&
            p.stats.level == 3 && p.stats.xp == 1234567890123LL;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
