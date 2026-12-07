// nfcasbind (lib/asbind) with std::optional<T> of value types, against the real AngelScript engine: each std::optional<T> a
// bound declaration uses (a primitive, double, string, an enum, a value class, a script template's instance) is the script
// type optional<T>, an explicit specialization of the script template `optional<class T>` registered once per engine
// (has_value, value, value_or, reset, opAssign, opEquals; value() of an empty one a script exception the script catches):
// - parameters by value (a value converting implicitly: `or_zero(9)`), by const reference and by non-const reference
//   (`optional<int> &inout`, with asEP_ALLOW_UNSAFE_REFERENCES), results by value (optional<double> too, which g++ would
//   return in two kinds of register) and by reference, data members as properties (the host sees the script's writes), a
//   virtual base's as accessors, a namespace variable as a global property, a constructor's (with a default argument) and a
//   factory's parameter;
// - std::function callbacks taking and returning optionals (one by reference, `&inout`), a std::function data member, a
//   native std::function returned to the script;
// - std::vector<std::optional<int>> as array<optional<int>>;
// - a nested namespace bound twice (into the global namespace and into `app`): optional<Point> of each script type;
// - without asEP_ALLOW_UNSAFE_REFERENCES (a second engine, which gets its own optional types) the functions with an
//   `optional<int> &inout` parameter are left out;
// - an optional of a type with no script type is left out, and a script naming an optional<T> the C++ side has not
//   (`optional<float>`) does not build;
// - a script template instance's static member function as a global function in the namespace of its alias
//   (`IntBox::make(5)`), and an instance whose subtype is an optional (`Box<optional<int>>`).
// tests/angelscript/run.sh builds it like game.cpp and compares the output with optionals.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptstdstring.h>

#include <cstdint>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace opt {
enum class Mood { calm, angry };

struct Vec2 {
  float x = 0, y = 0;
  Vec2() = default;
  Vec2(float x, float y) : x(x), y(y) {}
  bool operator==(const Vec2 &) const = default;
};

inline int tags_live = 0; // (a global property)

// a value class with a string member, counted while it lives
struct Tag {
  std::string name;
  Tag() { tags_live++; }
  Tag(const std::string &n) : name(n) { tags_live++; }
  Tag(const Tag &o) : name(o.name) { tags_live++; }
  Tag &operator=(const Tag &) = default;
  ~Tag() { tags_live--; }
  bool operator==(const Tag &o) const { return name == o.name; }
};

struct [[=nfcasbind::skip]] Hidden {
  int v = 0;
};

// a value class template (its instance Box<int>, and an optional of it)
template <class T> struct [[=nfcasbind::script_template]] Box {
  T value{};
  Box() = default;
  Box(const T &v) : value(v) {}
  bool operator==(const Box &) const = default;
  static Box make(const T &v) { return Box(v); } // `IntBox::make(5)`
};
using IntBox = Box<int>;
using MaybeBox = Box<std::optional<int>>; // an instance of an optional: optional<int> registered before it

// results by value
inline std::optional<int> parse(const std::string &s)
{
  if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos) return std::nullopt;
  return std::stoi(s);
}
inline std::optional<double> half(std::optional<double> v) // (a double and a flag: not in registers)
{
  if (!v) return std::nullopt;
  return *v / 2;
}
inline std::optional<Mood> mood_of(int anger)
{
  if (anger < 0) return std::nullopt;
  return anger > 5 ? Mood::angry : Mood::calm;
}
inline std::optional<Tag> find_tag(const std::string &n)
{
  if (n.empty()) return std::nullopt;
  return Tag("#" + n);
}
inline std::optional<Vec2> mid(const std::optional<Vec2> &a, std::optional<Vec2> b) // const & and by value
{
  if (!a || !b) return std::nullopt;
  return Vec2((a->x + b->x) / 2, (a->y + b->y) / 2);
}
inline std::optional<Box<int>> boxed(std::optional<int> v)
{
  if (!v) return std::nullopt;
  return Box<int>(*v);
}
// parameters
inline int or_zero(std::optional<int> v) { return v.value_or(0); }
inline std::string describe(const std::optional<std::string> &s) { return s ? "'" + *s + "'" : "none"; }
inline void bump(std::optional<int> &v) { v = v ? *v + 1 : 1; } // `optional<int> &inout`: read and written
inline std::string mood_text(std::optional<Mood> m) { return !m ? "unknown" : *m == Mood::angry ? "angry" : "calm"; }
inline bool flag(std::optional<bool> b) { return b.value_or(true); }
inline std::int64_t big(std::optional<std::int64_t> v) { return v.value_or(-1) * 2; }
// an unmapped subtype: left out
inline std::optional<Hidden> hidden() { return Hidden{}; }
// callbacks
inline std::optional<int> apply(const std::function<std::optional<int>(std::optional<int>)> &f, std::optional<int> v) { return f(v); }
inline std::optional<int> through(const std::function<void(std::optional<int> &)> &f)
{
  std::optional<int> v;
  f(v); // the script function sets it
  f(v); // and changes it
  return v;
}
// arrays of optionals
inline std::vector<std::optional<int>> sparse(int n)
{
  std::vector<std::optional<int>> v;
  for (int i = 0; i < n; i++) v.push_back(i % 2 ? std::optional<int>(i) : std::nullopt);
  return v;
}
inline int count_set(const std::vector<std::optional<int>> &v)
{
  int k = 0;
  for (const auto &o : v) k += o.has_value();
  return k;
}

inline std::optional<int> best; // a global property

// a value type's constructor with optional parameters (a default argument too)
struct Range {
  std::optional<int> lo, hi;
  Range(std::optional<int> l, std::optional<int> h = std::nullopt) : lo(l), hi(h) {}
  bool contains(int v) const { return (!lo || v >= *lo) && (!hi || v <= *hi); }
};

// an optional field of a virtual base: property accessors converting a copy
struct Stats {
  std::optional<int> level;
};
inline int units_live = 0;
struct [[=nfcasbind::ref]] Unit : virtual Stats {
  Unit() { units_live++; }
  ~Unit() { units_live--; }
  void add_ref() { refs++; }
  void release()
  {
    if (--refs == 0) delete this;
  }

private:
  int refs = 1;
};

// a native callable the script gets (a delegate) and calls with optionals
inline std::function<std::optional<int>(std::optional<int>)> halver()
{
  return [](std::optional<int> v) -> std::optional<int> {
    if (!v || *v % 2) return std::nullopt;
    return *v / 2;
  };
}

// optionals as data members of a value type: properties at their offsets
struct Profile {
  std::optional<std::string> nick;
  std::optional<int> age;
  std::optional<Vec2> home;
  std::optional<double> score;
  std::optional<Tag> tag;
  std::function<std::optional<int>(int)> rule; // a callback data member
  std::optional<int> &age_ref() { return age; } // a reference result
  const std::optional<std::string> &nick_ref() const { return nick; }
  std::optional<int> rule_of(int v) const { return rule ? rule(v) : std::nullopt; }
  std::string text() const
  {
    std::string s = "nick=" + describe(nick) + " age=" + (age ? std::to_string(*age) : "none");
    s += " home=" + (home ? std::to_string((int)home->x) + "," + std::to_string((int)home->y) : std::string("none"));
    s += " score=" + (score ? std::to_string((int)(*score * 10)) : std::string("none"));
    return s + " tag=" + (tag ? tag->name : std::string("none"));
  }
};

inline int accounts_live = 0;

// a counted reference type: a factory with an optional parameter, an optional data member and results
struct [[=nfcasbind::ref]] Account {
  std::optional<int> limit;
  int spent = 0;
  Account(std::optional<int> l) : limit(l) { accounts_live++; }
  ~Account() { accounts_live--; }
  void add_ref() { refs++; }
  void release()
  {
    if (--refs == 0) delete this;
  }
  std::optional<int> remaining() const
  {
    if (!limit) return std::nullopt;
    return *limit - spent;
  }

private:
  int refs = 1;
};

// bound twice: into the global namespace and into app
namespace geo {
struct Point {
  int x = 0, y = 0;
  Point() = default;
  Point(int x, int y) : x(x), y(y) {}
};
inline std::optional<Point> nearest(int k)
{
  if (k < 0) return std::nullopt;
  return Point(k, k + 1);
}
inline int norm(const std::optional<Point> &p) { return p ? p->x + p->y : -1; }
} // namespace geo
} // namespace opt

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }
// the script exception a catch block caught (as the scripthelper add-on's getExceptionInfo)
static std::string exception_text()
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
string show(const optional<int> &in o) { return o.has_value() ? "" + o.value() : "none"; }
void values() {
  optional<int> a;
  optional<int> b(5);
  optional<int> c = b;
  print("a " + show(a) + " b " + show(b) + " c " + show(c) + " a==b " + (a == b) + " b==c " + (b == c) + " b==5 " + (b == 5));
  a = 7;
  c.reset();
  print("a " + show(a) + " c " + show(c) + " value_or " + c.value_or(-1) + " " + a.value_or(-1));
  a.value() += 1;
  print("a " + a.value());
  try {
    print("c.value() " + c.value());
  } catch {
    print("caught: " + exception_text());
  }
  print("parse " + show(parse("42")) + " " + show(parse("x")));
  print("half " + half(optional<double>(5)).value() + " " + half(optional<double>()).has_value());
  print("or_zero " + or_zero(optional<int>(3)) + " " + or_zero(optional<int>()));
  print("describe " + describe(optional<string>("hi")) + " " + describe(optional<string>()));
  optional<int> n;
  bump(n);
  bump(n);
  print("bump " + show(n));
  print("mood " + mood_text(mood_of(9)) + " " + mood_text(mood_of(1)) + " " + mood_text(mood_of(-1)) + " " + (mood_of(9) == Mood::angry));
  print("bool " + flag(optional<bool>(false)) + " " + flag(optional<bool>()) + " int64 " + big(optional<int64>(21)) + " " + big(optional<int64>()));
  optional<Tag> t = find_tag("x");
  print("tag " + t.value().name + " " + find_tag("").has_value() + " " + (t == Tag("#x")));
  optional<Vec2> m = mid(optional<Vec2>(Vec2(0, 0)), optional<Vec2>(Vec2(4, 2)));
  print("mid " + m.value().x + "," + m.value().y + " " + mid(m, optional<Vec2>()).has_value());
  optional<Box<int>> bx = boxed(optional<int>(4));
  print("boxed " + bx.value().value + " " + boxed(optional<int>()).has_value() + " IntBox::make " + IntBox::make(5).value);
  Box<optional<int>> mb = MaybeBox::make(optional<int>(7));
  print("maybe box " + show(mb.value) + " " + (mb == Box<optional<int>>()) + " " + show(Box<optional<int>>().value));
  best = 3;
  print("best " + show(best));
  optional<int> i = 6;
  print("implicit " + show(i) + " " + or_zero(9) + " " + describe("s"));
  Range r(optional<int>(2), optional<int>(5));
  Range open(optional<int>(3));
  print("range " + r.contains(1) + " " + r.contains(4) + " " + r.hi.value() + " " + open.contains(100) + " " + open.hi.has_value());
  Unit u;
  print("unit " + show(u.level));
  u.level = 4;
  print("unit " + show(u.level) + " " + u.level.value());
}
optional<int> doubled(optional<int> v) { return v.has_value() ? optional<int>(v.value() * 2) : optional<int>(); }
void callbacks() {
  print("halver " + show(halver()(optional<int>(8))) + " " + show(halver()(optional<int>(3))) + " " + show(apply(halver(), optional<int>(6))));
  print("apply " + show(apply(doubled, optional<int>(4))) + " " + show(apply(doubled, optional<int>())));
  print("lambda " + show(apply(function(v) { return optional<int>(v.value_or(10) + 1); }, optional<int>())));
  print("through " + show(through(function(v) { if (v.has_value()) v = v.value() * 10; else v = 2; })));
  array<optional<int>>@ s = sparse(5);
  print("sparse " + s.length() + " " + show(s[0]) + " " + show(s[3]) + " set " + count_set(s));
  s[0] = 9;
  s.insertLast(optional<int>(1));
  print("count_set " + count_set(s));
  try {
    print("" + s[2].value());
  } catch {
    print("caught: " + exception_text());
  }
}
void members(Profile &inout p, Account@ acc) {
  p.nick = "neo";
  p.age = 30;
  p.age.value() += 1;
  p.home = Vec2(3, 4);
  p.score = 2.5;
  p.tag = Tag("hero");
  @p.rule = function(v) { return v > 0 ? optional<int>(v * v) : optional<int>(); };
  p.age_ref() = 40;
  print("profile " + p.nick_ref().value() + " " + p.age.value() + " " + p.home.value().y + " " + p.score.value() + " rule " + show(p.rule_of(3)) + " " + show(p.rule_of(0)));
  Profile q = p;
  q.nick.reset();
  print("copy " + q.nick.has_value() + " " + q.tag.value().name + " " + p.nick.has_value());
  Account a(optional<int>(100));
  a.spent = 30;
  print("account " + show(a.remaining()) + " " + show(Account(optional<int>()).remaining()));
  acc.limit = 50;
  acc.spent = 20;
  print("acc " + show(acc.remaining()));
  try {
    print("" + Account(optional<int>()).limit.value());
  } catch {
    print("caught: " + exception_text());
  }
}
void spaces() {
  print("geo " + geo::norm(geo::nearest(2)) + " " + geo::norm(geo::nearest(-1)) + " app " + app::norm(app::nearest(5)));
}
namespace geo {
  int inside() { optional<Point> p = nearest(1); return p.value().x + norm(p); }
}
namespace app {
  int inside() { optional<Point> p = nearest(3); return p.value().y; }
}
void spaces2() { print("inside " + geo::inside() + " " + app::inside()); }
)";

static int run(asIScriptModule *mod, const char *decl, void *arg0 = nullptr, void *arg1 = nullptr)
{
  asIScriptContext *ctx = mod->GetEngine()->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl(decl));
  if (arg0) ctx->SetArgAddress(0, arg0);
  if (arg1) ctx->SetArgObject(1, arg1);
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) std::printf("execute %s: %d %s\n", decl, r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
  ctx->Release();
  return r;
}

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  e->SetEngineProperty(asEP_ALLOW_UNSAFE_REFERENCES, true); // before binding: optional<int> &inout needs it
  RegisterStdString(e);
  RegisterScriptArray(e, true);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC
  e->RegisterGlobalFunction("string exception_text()", NFCASBIND_FN(cdecl_, (&exception_text)));

  int failed = nfcasbind::bind_namespace<^^opt>(e);
  e->SetDefaultNamespace("app");
  failed += nfcasbind::bind_namespace<^^opt::geo>(e);
  e->SetDefaultNamespace("");
  std::printf("registration failures: %d\n", failed);
  asITypeInfo *oi = e->GetTypeInfoByDecl("optional<int>");
  std::printf("optional is a template: %s, optional<int> a value type: %s, of %u bytes\n",
              e->GetTypeInfoByName("optional") && (e->GetTypeInfoByName("optional")->GetFlags() & asOBJ_TEMPLATE) ? "yes" : "no",
              oi && (oi->GetFlags() & asOBJ_VALUE) ? "yes" : "no", oi ? oi->GetSize() : 0u);
  bool hidden = false;
  for (asUINT i = 0; i < e->GetGlobalFunctionCount(); i++)
    if (std::string(e->GetGlobalFunctionByIndex(i)->GetName()) == "hidden") hidden = true;
  asITypeInfo *pi = e->GetTypeInfoByName("Profile");
  std::printf("hidden() registered: %s, Profile properties: %u\n", hidden ? "yes" : "no", pi ? pi->GetPropertyCount() : 0u);

  asIScriptModule *mod = e->GetModule("optionals", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("optionals", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }
  int bad = 0;
  bad += run(mod, "void values()") != asEXECUTION_FINISHED;
  bad += run(mod, "void callbacks()") != asEXECUTION_FINISHED;
  {
    opt::Profile p;
    auto *acc = new opt::Account(std::nullopt);
    bad += run(mod, "void members(Profile &inout, Account@)", &p, acc) != asEXECUTION_FINISHED;
    std::printf("host: %s rule(4)=%d limit=%d\n", p.text().c_str(), p.rule_of(4).value_or(-1), acc->limit.value_or(-1));
    acc->release();
  }
  bad += run(mod, "void spaces()") != asEXECUTION_FINISHED;
  bad += run(mod, "void spaces2()") != asEXECUTION_FINISHED;
  std::printf("host: best=%d tags live %d accounts live %d units live %d\n", opt::best.value_or(-1), opt::tags_live,
              opt::accounts_live, opt::units_live);

  // an optional the C++ side has not: the template callback refuses it, and the script does not build
  asIScriptModule *wrong = e->GetModule("wrong", asGM_ALWAYS_CREATE);
  wrong->AddScriptSection("wrong", "void f() { optional<float> o; }");
  int r = wrong->Build();
  std::printf("optional<float> builds: %s\n", r < 0 ? "no" : "yes");
  wrong->Discard();

  mod->Discard();
  e->ShutDownAndRelease();
  std::printf("host: after shutdown: tags=%d accounts=%d units=%d\n", opt::tags_live, opt::accounts_live, opt::units_live);

  // a second engine (maybe at the same address: the optional types are registered again, once per engine), without
  // asEP_ALLOW_UNSAFE_REFERENCES: the functions with an `optional<int> &inout` parameter (or a callback's) are left out
  asIScriptEngine *e2 = asCreateScriptEngine();
  e2->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e2);
  RegisterScriptArray(e2, true);
  int failed2 = nfcasbind::bind_namespace<^^opt>(e2);
  bool bump2 = false, through2 = false, parse2 = false;
  for (asUINT i = 0; i < e2->GetGlobalFunctionCount(); i++) {
    std::string fn = e2->GetGlobalFunctionByIndex(i)->GetName();
    bump2 |= fn == "bump";
    through2 |= fn == "through";
    parse2 |= fn == "parse";
  }
  std::printf("second engine: registration failures: %d, parse: %s, bump: %s, through: %s\n", failed2, parse2 ? "yes" : "no",
              bump2 ? "yes" : "no", through2 ? "yes" : "no");
  e2->ShutDownAndRelease();
  bool ok = failed == 0 && failed2 == 0 && parse2 && !bump2 && !through2 && bad == 0 && r < 0 && !hidden && opt::tags_live == 0 && opt::accounts_live == 0 && opt::units_live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
