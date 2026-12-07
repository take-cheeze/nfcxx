// nfcasbind (lib/asbind) with C++ class templates as AngelScript template types, against the real AngelScript engine: a
// class template annotated [[=nfcasbind::script_template]] is registered as a script template (`Box<class T>`, asOBJ_TEMPLATE)
// whose instances are the C++ specializations a type alias of the template's namespace names, each one an explicit template
// specialization of the script template (`Box<int>`, `Box<string>`, `Box<Vec2>`) with the C++ instance's members:
// - Box, a value class template, and Stack, a counted reference class template ([[=nfcasbind::ref]] on the template applies
//   to each instance), instances of a primitive, string, a bound value class and another instance (`Stack<Box<int>>`);
// - Pair, a class template of two type parameters in a nested namespace (`util::Pair<int, string>` from the outer one);
// - instances as parameters, results, data members, a funcdef's parameter, an array's element type, a list factory's
//   element type; a member whose instance is not bound (Stack<float>::boxed, Box<float> has no alias) is left out;
// - a script naming an instance that has no C++ one (`Stack<double>`) fails to build: the template callback refuses it.
// tests/angelscript/run.sh builds it like game.cpp and compares the output with templates.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptstdstring.h>

#include <cstdio>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>

namespace tmpl {
struct Vec2 {
  float x = 0, y = 0;
  Vec2() = default;
  Vec2(float x, float y) : x(x), y(y) {}
  Vec2 operator+(const Vec2 &o) const { return {x + o.x, y + o.y}; }
};

// the instances' text (not bound: a skipped namespace)
namespace [[=nfcasbind::skip]] fmt {
inline std::string text(int v) { return std::to_string(v); }
inline std::string text(float v) { return std::to_string((int)v) + "f"; }
inline std::string text(const std::string &v) { return "'" + v + "'"; }
inline std::string text(const Vec2 &v) { return "(" + text(v.x) + "," + text(v.y) + ")"; }
} // namespace fmt

inline int boxes_live = 0; // (a namespace variable: a global property)

// a value class template
template <class T> struct [[=nfcasbind::script_template]] Box {
  T value{};
  Box() { boxes_live++; }
  Box(const T &v) : value(v) { boxes_live++; }
  Box(const Box &o) : value(o.value) { boxes_live++; }
  Box &operator=(const Box &) = default;
  ~Box() { boxes_live--; }
  T get() const { return value; }
  void set(const T &v) { value = v; }
  Box with(const T &v) const { return Box(v); } // a result of its own instance
  std::string describe() const { return "Box(" + fmt::text(value) + ")"; }
  static Box made() { return Box(); } // (a global function in the namespace of the instance's alias: IntBox::made())
};
inline std::string box_text(const Box<int> &b) { return b.describe(); }
namespace [[=nfcasbind::skip]] fmt {
template <class T> std::string text(const Box<T> &b) { return b.describe(); }
} // namespace fmt

inline int stacks_live = 0;

// a counted reference class template: its constructors are each instance's factories
template <class T> struct [[=nfcasbind::script_template, =nfcasbind::ref]] Stack {
  Stack() { stacks_live++; }
  Stack(std::initializer_list<T> l) : items(l) { stacks_live++; } // `Stack<int> s = {1, 2, 3};`
  ~Stack() { stacks_live--; }
  void add_ref() { refs++; }
  void release()
  {
    if (--refs == 0) delete this;
  }
  void push(const T &v) { items.push_back(v); }
  T pop()
  {
    T v = items.back();
    items.pop_back();
    return v;
  }
  const T &top() const { return items.back(); }
  int size() const { return (int)items.size(); }
  Box<T> boxed() const { return Box<T>(items.back()); } // (left out of an instance whose Box<T> is not bound)
  std::string describe() const
  {
    std::string s = "[";
    for (std::size_t i = 0; i < items.size(); i++) s += (i ? " " : "") + fmt::text(items[i]);
    return s + "]";
  }

private:
  int refs = 1;
  std::vector<T> items;
};

// the instances: a type alias of the template's namespace names each
using IntBox = Box<int>;
using TextBox = Box<std::string>;
using VecBox = Box<Vec2>;
using IntStack = Stack<int>;
using FloatStack = Stack<float>;
using TextStack = Stack<std::string>;
using VecStack = Stack<Vec2>;
using BoxStack = Stack<Box<int>>; // after Box<int>: its subtype
using Ints = Stack<int>;          // (a second alias of an instance: registered once)

// instances as data members
struct Inventory {
  Box<int> count;
  Box<std::string> label;
  Box<Vec2> where;
  Box<float> unbound; // (no alias: no script type, left out)
};

// as parameters and results
inline Box<int> twice(const Box<int> &b) { return Box<int>(b.value * 2); }
inline int total(Stack<int> *s) // a handle (`Stack<int>@+`)
{
  int t = 0;
  while (s->size()) t += s->pop();
  return t;
}
inline void fill(Stack<std::string> *s, const std::string &w, int n)
{
  for (int i = 0; i < n; i++) s->push(w + std::to_string(i));
}
inline Vec2 sum(Stack<Vec2> *s)
{
  Vec2 r;
  while (s->size()) r = r + s->pop();
  return r;
}
inline int apply(const std::function<int(const Box<int> &)> &f, int v) { return f(Box<int>(v)); } // a funcdef's parameter
inline std::vector<Box<int>> range(int n) // array<Box<int>>
{
  std::vector<Box<int>> v;
  for (int i = 0; i < n; i++) v.push_back(Box<int>(i));
  return v;
}
inline int count(const std::vector<Box<int>> &v)
{
  int t = 0;
  for (const auto &b : v) t += b.value;
  return t;
}
inline Box<float> unbound_result() { return Box<float>(1.0f); } // (left out)

namespace util {
// two type parameters, in a nested namespace
template <class A, class B> struct [[=nfcasbind::script_template]] Pair {
  A first{};
  B second{};
  Pair() = default;
  Pair(const A &a, const B &b) : first(a), second(b) {}
  Pair swapped_first(const A &a) const { return Pair(a, second); }
};
using Entry = Pair<int, std::string>;
} // namespace util
inline util::Pair<int, std::string> entry(int k, const std::string &v) { return {k, v}; } // `util::Pair<int, string>`
inline std::string key_text(const util::Pair<int, std::string> &p) { return std::to_string(p.first) + "=" + p.second; }
} // namespace tmpl

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }

static void message(const asSMessageInfo *msg, void *)
{
  std::printf("%s (%d, %d) %s: %s\n", msg->section, msg->row, msg->col,
              msg->type == asMSGTYPE_ERROR ? "ERR" : msg->type == asMSGTYPE_WARNING ? "WARN" : "INFO", msg->message);
}

static const char *script = R"(
int doubled(const Box<int> &in b) { return b.get() * 2; }
void values() {
  Box<int> a(3);
  Box<int> b = a.with(5);
  Box<string> s("hi");
  Box<Vec2> v(Vec2(1, 2));
  print(a.describe() + " " + b.describe() + " " + s.describe() + " " + v.describe());
  a.set(a.get() + b.get());
  s.set(s.get() + "!");
  v = v.with(v.get() + Vec2(3, 4));
  print(a.describe() + " " + s.describe() + " " + v.describe() + " " + box_text(twice(a)));
  Inventory inv;
  inv.count.set(7);
  inv.label = Box<string>("bag");
  inv.where.value = Vec2(5, 6);
  print("inventory " + inv.count.describe() + " " + inv.label.describe() + " " + inv.where.describe());
  print("funcdef " + apply(doubled, 21) + " " + apply(function(b) { return b.get() + 1; }, 1));
  array<Box<int>>@ r = range(4);
  print("array " + r.length() + " " + r[3].describe() + " " + count(r));
  util::Pair<int, string> p = entry(1, "one");
  util::Pair<int, string> q = p.swapped_first(2);
  print("pair " + key_text(p) + " " + key_text(q) + " " + q.second);
  print("boxes live " + boxes_live);
}
void refs() {
  Stack<int> si;
  si.push(1);
  si.push(2);
  si.push(3);
  Stack<int>@ h = si;
  print("ints " + h.describe() + " top " + h.top() + " size " + h.size() + " boxed " + h.boxed().describe());
  print("total " + total(si) + " size " + si.size());
  Stack<int> l = {4, 5, 6};
  print("list " + l.describe() + " " + l.pop());
  Stack<float> sf;
  sf.push(1.5f);
  print("floats " + sf.describe());
  Stack<string> ss;
  fill(ss, "w", 3);
  print("strings " + ss.describe() + " " + ss.pop() + " " + ss.boxed().describe());
  Stack<Vec2> sv = {Vec2(1, 1), Vec2(2, 3)};
  Vec2 t = sum(sv);
  print("vecs " + t.x + "," + t.y + " size " + sv.size());
  Stack<Box<int>> sb;
  sb.push(Box<int>(8));
  sb.push(twice(Box<int>(8)));
  print("boxes " + sb.describe() + " " + sb.top().describe());
  print("stacks live " + stacks_live);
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

  int failed = nfcasbind::bind_namespace<^^tmpl>(e);
  std::printf("registration failures: %d\n", failed);
  auto flags = [&](const char *d) { asITypeInfo *t = e->GetTypeInfoByDecl(d); return t ? t->GetFlags() : 0; };
  std::printf("Box is a template: %s, Box<int> a value type: %s, Stack<string> a reference type: %s\n",
              e->GetTypeInfoByName("Box") && (e->GetTypeInfoByName("Box")->GetFlags() & asOBJ_TEMPLATE) ? "yes" : "no",
              flags("Box<int>") & asOBJ_VALUE ? "yes" : "no", flags("Stack<string>") & asOBJ_REF ? "yes" : "no");
  asITypeInfo *sf = e->GetTypeInfoByDecl("Stack<float>");
  asITypeInfo *inv = e->GetTypeInfoByName("Inventory");
  bool unbound_result = false;
  for (asUINT i = 0; i < e->GetGlobalFunctionCount(); i++)
    if (std::string(e->GetGlobalFunctionByIndex(i)->GetName()) == "unbound_result") unbound_result = true;
  std::printf("Stack<float> boxed() registered: %s, Inventory properties: %u, unbound_result() registered: %s\n",
              sf && sf->GetMethodByName("boxed") ? "yes" : "no", inv ? inv->GetPropertyCount() : 0u, unbound_result ? "yes" : "no");

  asIScriptModule *mod = e->GetModule("templates", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("templates", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }
  int bad = 0;
  bad += run(mod, "void values()") != asEXECUTION_FINISHED;
  bad += run(mod, "void refs()") != asEXECUTION_FINISHED;
  std::printf("host: boxes live %d, stacks live %d\n", tmpl::boxes_live, tmpl::stacks_live);

  // an instance the C++ side has not: the template callback refuses it, and the script does not build
  asIScriptModule *wrong = e->GetModule("wrong", asGM_ALWAYS_CREATE);
  wrong->AddScriptSection("wrong", "void f() { Stack<double> s; }");
  int r = wrong->Build();
  std::printf("Stack<double> builds: %s\n", r < 0 ? "no" : "yes");
  wrong->Discard();

  mod->Discard();
  e->ShutDownAndRelease();
  std::printf("host: after shutdown: boxes=%d stacks=%d\n", tmpl::boxes_live, tmpl::stacks_live);
  bool ok = failed == 0 && bad == 0 && r < 0 && tmpl::boxes_live == 0 && tmpl::stacks_live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
