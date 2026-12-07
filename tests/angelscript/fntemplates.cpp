// nfcasbind (lib/asbind) with C++ function templates and member function templates, against the real AngelScript engine:
// AngelScript has no function templates of the application's, so each specialization an nfcasbind::instances variable
// lists (`inline constexpr nfcasbind::instances twice_of{^^twice<int>, ^^twice<float>};`, in the template's namespace or class)
// is a function of its own, of the template's name (overloads by parameter types), or the variable's rename:
// - free function templates instantiated with a primitive, string, an enum, a value class and a class template instance
//   (a script template's `Box<int>`), overloads among the instantiations, and a rename where two would differ in their
//   result only; a template's own rename; a default argument; string_view, std::vector and std::function (a funcdef)
//   parameters through the converting wrappers; a free operator template; a template in a nested namespace;
// - member function templates of a value class (methods, a static member function, an operator), of a counted reference
//   class (instantiations differing in their result only, renamed), of a base (inherited), and of a script template (an
//   instances variable of the class template, listing `^^as<int>` for every instance);
// - a specialization no instances variable lists (twice<double>, instantiated by the host) is not bound, nor one a skipped
//   variable lists or of a skipped template.
// tests/angelscript/run.sh builds it like game.cpp and compares the output with fntemplates.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptstdstring.h>

#include <cstdio>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace fnt {
enum Color { Red, Green = 4 };

struct Vec2 {
  float x = 0, y = 0;
  Vec2() = default;
  Vec2(float x, float y) : x(x), y(y) {}
  Vec2 operator+(const Vec2 &o) const { return {x + o.x, y + o.y}; }
  // member function templates of a value class
  template <class T> T dot_as(const Vec2 &o) const { return T(x * o.x + y * o.y); }
  template <class T> Vec2 scaled(T k) const { return {x * (float)k, y * (float)k}; }
  template <class T> static Vec2 splat(T v) { return {(float)v, (float)v}; } // a static member function: Vec2::splat
  template <class T> Vec2 operator/(T k) const { return {x / (float)k, y / (float)k}; } // opDiv
  static constexpr nfcasbind::instances dot_of{^^dot_as<float>};
  static constexpr nfcasbind::instances scaled_of{^^scaled<int>, ^^scaled<float>, ^^splat<int>, ^^operator/<int>};
};

// the text of a value (not bound: a skipped namespace)
namespace [[=nfcasbind::skip]] fmt {
inline std::string text(int v) { return std::to_string(v); }
inline std::string text(float v) { return std::to_string((int)v) + "f"; }
inline std::string text(const std::string &v) { return "'" + v + "'"; }
inline std::string text(Color c) { return c == Red ? "Red" : "Green"; }
inline std::string text(const Vec2 &v) { return "(" + text(v.x) + "," + text(v.y) + ")"; }
} // namespace fmt

inline int boxes_live = 0;
// a script template whose member function template is instantiated for every instance
template <class T> struct [[=nfcasbind::script_template]] Box {
  T value{};
  Box() { boxes_live++; }
  Box(const T &v) : value(v) { boxes_live++; }
  Box(const Box &o) : value(o.value) { boxes_live++; }
  Box &operator=(const Box &) = default;
  ~Box() { boxes_live--; }
  template <class U> Box<U> as() const { return Box<U>((U)value); }
  std::string describe() const { return "Box(" + fmt::text(value) + ")"; }
  // as<int> and as<float> differ in their result only: each in a variable of its own with a rename
  [[=nfcasbind::rename{"as_int"}]] static constexpr nfcasbind::instances as_int_of{^^as<int>};
  [[=nfcasbind::rename{"as_float"}]] static constexpr nfcasbind::instances as_float_of{^^as<float>};
};
using IntBox = Box<int>;
using FloatBox = Box<float>;
namespace [[=nfcasbind::skip]] fmt {
template <class T> std::string text(const Box<T> &b) { return b.describe(); }
} // namespace fmt

// free function templates: one name, an overload per listed specialization
template <class T> T twice(const T &v) { return v + v; }
inline Box<int> operator+(const Box<int> &a, const Box<int> &b) { return Box<int>(a.value + b.value); }
inline constexpr nfcasbind::instances twice_of{^^twice<int>, ^^twice<float>, ^^twice<std::string>, ^^twice<Vec2>, ^^twice<Box<int>>};
// (listed twice: bound once)
inline constexpr nfcasbind::instances twice_again{^^twice<int>};

template <class T> std::string describe(T v) { return "<" + fmt::text(v) + ">"; }
inline constexpr nfcasbind::instances describe_of{^^describe<Color>, ^^describe<Vec2>, ^^describe<Box<int>>};

// two type parameters; convert<int, float> and convert<double, float> differ in their result only: a rename
template <class To, class From> To convert(From v) { return (To)v; }
inline constexpr nfcasbind::instances convert_of{^^convert<int, float>};
[[=nfcasbind::rename{"to_double"}]] inline constexpr nfcasbind::instances to_double_of{^^convert<double, float>};

// a template's own rename, for all its specializations
template <class T> [[=nfcasbind::rename{"biggest"}]] T max_of(T a, T b) { return a < b ? b : a; }
inline constexpr nfcasbind::instances max_of_of{^^max_of<int>, ^^max_of<std::string>};

// a default argument: also scaled_by(int)
template <class T> T scaled_by(T v, int k = 3) { return v * k; }
inline constexpr nfcasbind::instances scaled_by_of{^^scaled_by<int>};

// converted parameters: std::string_view, std::vector (array<T>), std::function (a funcdef)
template <class T> std::string label(std::string_view prefix, T v) { return std::string(prefix) + ":" + fmt::text(v); }
template <class T> T sum(const std::vector<T> &v)
{
  T t{};
  for (const T &x : v) t = t + x;
  return t;
}
template <class T> T apply(const std::function<T(T)> &f, T v) { return f(f(v)); }
inline constexpr nfcasbind::instances converted_of{^^label<int>, ^^label<Color>, ^^sum<int>, ^^sum<std::string>, ^^apply<int>,
                                                   ^^apply<std::string>};

// a free operator template: Vec2's opMul(int) and opMul(float)
template <class T> Vec2 operator*(const Vec2 &v, T k) { return {v.x * (float)k, v.y * (float)k}; }
inline constexpr nfcasbind::instances mul_of{^^operator*<int>, ^^operator*<float>};

// not bound: a skipped template's specialization, a skipped variable's list, and twice<double>, which the host
// instantiates (EDG's members_of lists it) but no variable lists
template <class T> [[=nfcasbind::skip]] T hidden(T v) { return v; }
inline constexpr nfcasbind::instances hidden_of{^^hidden<int>};
template <class T> T quiet(T v) { return v; }
[[=nfcasbind::skip]] inline constexpr nfcasbind::instances quiet_of{^^quiet<int>};
inline double host_twice(double v) { return twice(v) + quiet(0) + hidden(0); }

inline int bags_live = 0;
// a counted reference class with member function templates
struct [[=nfcasbind::ref]] Bag {
  Bag() { bags_live++; }
  ~Bag() { bags_live--; }
  void add_ref() { refs++; }
  void release()
  {
    if (--refs == 0) delete this;
  }
  template <class T> void put(const T &v) { items.push_back(fmt::text(v)); }
  template <class T> int count() const { return (int)items.size() * (int)sizeof(T); }
  std::string describe() const
  {
    std::string s;
    for (const auto &i : items) s += (s.empty() ? "" : " ") + i;
    return "[" + s + "]";
  }
  static constexpr nfcasbind::instances put_of{^^put<int>, ^^put<std::string>, ^^put<Vec2>, ^^put<Color>};
  // count<char> and count<int> differ in their template argument only
  [[=nfcasbind::rename{"count_bytes"}]] static constexpr nfcasbind::instances bytes_of{^^count<char>};
  [[=nfcasbind::rename{"count_ints"}]] static constexpr nfcasbind::instances ints_of{^^count<int>};

private:
  int refs = 1;
  std::vector<std::string> items;
};

// a base's member function template specializations, inherited
struct Named {
  std::string name;
  template <class T> std::string tagged(T v) const { return name + "#" + fmt::text(v); }
  static constexpr nfcasbind::instances tagged_of{^^tagged<int>, ^^tagged<std::string>};
};
struct Item : Named {
  int qty = 0;
};

namespace util {
// in a nested namespace: util::clamp_to
template <class T> T clamp_to(T v, T lo, T hi) { return v < lo ? lo : hi < v ? hi : v; }
inline constexpr nfcasbind::instances clamp_of{^^clamp_to<int>, ^^clamp_to<float>};
} // namespace util
} // namespace fnt

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
int inc(int v) { return v + 1; }
void free_functions() {
  Vec2 v = twice(Vec2(1, 2));
  print("twice " + twice(21) + " " + twice(1.25f) + " " + twice("ab") + " " + describe(v) + " " + twice(Box<int>(4)).describe());
  print("describe " + describe(Green) + " " + describe(Vec2(3, 4)) + " " + describe(Box<int>(5)));
  print("convert " + convert(2.75f) + " " + to_double(0.5f));
  print("biggest " + biggest(3, 9) + " " + biggest("pear", "apple"));
  print("scaled_by " + scaled_by(5) + " " + scaled_by(5, 10));
  print("label " + label("n", 7) + " " + label("c", Red));
  array<int> ints = {1, 2, 3};
  array<string> words = {"a", "b", "c"};
  print("sum " + sum(ints) + " " + sum(words));
  print("apply " + apply(inc, 1) + " " + apply(function(s) { return s + "!"; }, "hey"));
  Vec2 m = Vec2(1, 2) * 3;
  Vec2 f = Vec2(1, 2) * 1.5f;
  print("operator " + describe(m) + " " + describe(f));
  print("clamp " + util::clamp_to(15, 0, 10) + " " + util::clamp_to(-1.5f, 0.0f, 1.0f));
}
void members() {
  Vec2 a(1, 2);
  print("vec2 " + a.dot_as(Vec2(3, 4)) + " " + describe(a.scaled(2)) + " " + describe(a.scaled(1.5f)) + " " + describe(Vec2::splat(7)) +
        " " + describe(Vec2(8, 4) / 2));
  Box<int> b(7);
  Box<float> c(2.5f);
  print("box " + b.as_float().describe() + " " + b.as_int().describe() + " " + c.as_int().describe() + " " + c.as_float().describe());
  Bag@ bag = Bag();
  bag.put(1);
  bag.put("two");
  bag.put(Vec2(3, 3));
  bag.put(Green);
  print("bag " + bag.describe() + " " + bag.count_bytes() + " " + bag.count_ints());
  Item it;
  it.name = "item";
  it.qty = 2;
  print("item " + it.tagged(it.qty) + " " + it.tagged("x"));
  print("boxes live " + boxes_live + ", bags live " + bags_live);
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
  RegisterScriptArray(e, true);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC

  int failed = nfcasbind::bind_namespace<^^fnt>(e);
  std::printf("registration failures: %d\n", failed);
  auto names = [&](const char *n) {
    int k = 0;
    for (asUINT i = 0; i < e->GetGlobalFunctionCount(); i++)
      if (std::string(e->GetGlobalFunctionByIndex(i)->GetName()) == n) k++;
    return k;
  };
  std::printf("twice: %d overloads, twice(double) registered: %s, describe: %d, max_of: %d, biggest: %d\n", names("twice"),
              e->GetGlobalFunctionByDecl("double twice(const double &in)") ? "yes" : "no", names("describe"), names("max_of"),
              names("biggest"));
  std::printf("hidden: %d, quiet: %d, scaled_by: %d, global properties (no instances variable): %u\n", names("hidden"), names("quiet"),
              names("scaled_by"), e->GetGlobalPropertyCount());
  asITypeInfo *bag = e->GetTypeInfoByName("Bag");
  std::printf("Bag methods: %u, Box<int> methods: %u\n", bag ? bag->GetMethodCount() : 0u,
              e->GetTypeInfoByDecl("Box<int>") ? e->GetTypeInfoByDecl("Box<int>")->GetMethodCount() : 0u);
  std::printf("host twice(1.5): %g\n", fnt::host_twice(1.5));

  asIScriptModule *mod = e->GetModule("fntemplates", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("fntemplates", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }
  int bad = 0;
  bad += run(mod, "void free_functions()") != asEXECUTION_FINISHED;
  bad += run(mod, "void members()") != asEXECUTION_FINISHED;
  std::printf("host: boxes live %d, bags live %d\n", fnt::boxes_live, fnt::bags_live);

  mod->Discard();
  e->ShutDownAndRelease();
  std::printf("host: after shutdown: boxes=%d bags=%d\n", fnt::boxes_live, fnt::bags_live);
  bool ok = failed == 0 && bad == 0 && fnt::boxes_live == 0 && fnt::bags_live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
