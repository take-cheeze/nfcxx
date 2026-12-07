// nfcasbind (lib/asbind) when a conversion fails, and with containers in callbacks, against the real AngelScript engine. An
// argument that does not convert (a std::array of the wrong length, a dictionary value of another type) keeps the function
// from being called: free functions, a method and its default-argument overload, a static member function's overload,
// free operators (either operand), a value type's constructor, a reference type's factory and a std::function the host
// gave the script, each counted in `calls`, which stays put; an &inout vector, std::array or dictionary is not written back;
// a value class or string result is not leaked, a reference result not read. Callbacks (funcdefs) with std::array,
// std::span, std::map and std::optional<T *> parameters and results, called by the host while the script runs and after
// it returned: arrays and dictionaries in, written back through a non-const reference (a span's elements), returned (a
// wrong length or a value of another type a script exception in the calling script), handles and null; a pointer to a
// value type as the script function's `int &inout` (`const Point &in` for a pointer to const), and a null one refused.
// Every object freed in the end. tests/angelscript/run.sh builds it like game.cpp and compares the output with
// conversions.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptdictionary.h>
#include <scriptstdstring.h>

#include <array>
#include <cstdio>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace cv {
inline int calls = 0; // each C++ function below that takes a converted argument counts its calls

// a value class counting its objects: a constructor converting, a result by value
struct Box {
  inline static int live = 0;
  int w = 0, h = 0;
  Box() { live++; }
  Box(std::array<int, 2> a) : w(a[0]), h(a[1]) { calls++; live++; }
  Box(const Box &o) : w(o.w), h(o.h) { live++; }
  Box &operator=(const Box &) = default;
  ~Box() { live--; }
  int area() const { return w * h; }
  int grow(std::array<int, 2> d, int k = 1) // and grow(d)
  {
    calls++;
    w += d[0] * k;
    h += d[1] * k;
    return area();
  }
  static int count(const std::map<std::string, int> &m, int k = 1) // and Box::count(m)
  {
    calls++;
    return (int)m.size() * k;
  }
};
Box operator+(const Box &b, std::array<int, 2> d) // opAdd
{
  calls++;
  Box r = b;
  r.w += d[0];
  r.h += d[1];
  return r;
}
int operator*(std::array<int, 2> d, const Box &b) // opMul_r
{
  calls++;
  return d[0] * b.w + d[1] * b.h;
}

// a counted reference type made by a converting factory
struct [[=nfcasbind::ref]] Crate {
  inline static int live = 0;
  int total = 0;
  Crate(const std::map<std::string, int> &m)
  {
    calls++;
    live++;
    for (const auto &[k, v] : m) total += v;
  }
  ~Crate() { live--; }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
private:
  int refs = 1;
};

struct [[=nfcasbind::ref]] Item {
  inline static int live = 0;
  std::string name;
  Item(const std::string &n) : name(n) { live++; }
  ~Item() { live--; }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
  int count() const { return refs; }
private:
  int refs = 1;
};

struct Point {
  int x = 0, y = 0;
};

// free functions converting their arguments
int sum2(std::array<int, 2> a, int k = 1) { calls++; return (a[0] + a[1]) * k; } // and sum2(a)
std::string label(const std::array<int, 2> &a) { calls++; return std::to_string(a[0]) + "x" + std::to_string(a[1]); }
Box make_box(std::array<int, 2> a) { calls++; return Box(a); }
inline int slot_value = 7;
int &slot(std::array<int, 2>) { calls++; return slot_value; }
// an &inout argument next to one that fails: the vector is not written back
void push_sum(std::vector<int> &v, std::array<int, 2> a) { calls++; v.push_back(a[0] + a[1]); }
// an &inout argument that fails itself: neither changed nor resized
void bump(std::array<int, 3> &a) { calls++; for (int &x : a) x++; }
void bump_all(std::map<std::string, int> &m) { calls++; for (auto &[k, v] : m) v++; }
Item *find(const std::map<std::string, Item *> &m, const std::string &k)
{
  calls++;
  auto it = m.find(k);
  return it == m.end() ? nullptr : it->second;
}

// a std::function the script gets, holding a native callable: called through the same wrapper
std::function<int(std::array<int, 2>)> adder(int base)
{
  return [base](std::array<int, 2> a) { calls++; return base + a[0] + a[1]; };
}

// callbacks with containers: the host calls the script's function
int with_array(const std::function<int(std::array<int, 3>)> &f) { return f({1, 2, 3}); }
std::string fill_array(const std::function<void(std::array<int, 3> &)> &f)
{
  std::array<int, 3> a{1, 1, 1};
  f(a);
  return std::to_string(a[0]) + "," + std::to_string(a[1]) + "," + std::to_string(a[2]);
}
std::string get_pair(const std::function<std::array<int, 2>(int)> &f)
{
  std::array<int, 2> p = f(5);
  return std::to_string(p[0]) + "," + std::to_string(p[1]);
}
int with_span(const std::function<int(std::span<const int>)> &f)
{
  std::vector<int> v{4, 5, 6, 7};
  return f(v);
}
std::string scale_span(const std::function<void(std::span<int>)> &f)
{
  int raw[3] = {1, 2, 3};
  f(raw);
  return std::to_string(raw[0]) + "," + std::to_string(raw[1]) + "," + std::to_string(raw[2]);
}
std::string names(const std::function<std::string(std::span<Item *const>)> &f, const std::vector<Item *> &v) { return f(v); }
int with_map(const std::function<int(const std::map<std::string, int> &)> &f) { return f({{"a", 1}, {"b", 2}}); }
std::string edit_map(const std::function<void(std::map<std::string, int> &)> &f)
{
  std::map<std::string, int> m{{"x", 1}};
  f(m);
  std::string r;
  for (const auto &[k, v] : m) r += k + "=" + std::to_string(v) + " ";
  return r;
}
std::string get_map(const std::function<std::map<std::string, std::string>()> &f)
{
  std::string r;
  for (const auto &[k, v] : f()) r += k + "=" + v + " ";
  return r;
}
std::string with_item(const std::function<std::string(std::optional<Item *>)> &f, Item *i) { return f(i) + "/" + f(std::nullopt); }
std::string pick(const std::function<std::optional<Item *>(Item *, int)> &f, Item *i)
{
  std::optional<Item *> a = f(i, 0), b = f(i, 1);
  return (a ? (*a)->name : "none") + "/" + (b ? (*b)->name : "none");
}
// a pointer to a value type: the script function's reference to the object
int twice(const std::function<void(int *)> &f)
{
  int x = 21;
  f(&x);
  return x;
}
int nowhere(const std::function<void(int *)> &f)
{
  f(nullptr); // refused: the script function is not run
  return 0;
}
int measure(const std::function<int(const Point *)> &f)
{
  Point p{3, 4};
  return f(&p);
}

// callbacks the host keeps and calls once the script has returned (no script running)
struct Keeper {
  std::function<int(const std::map<std::string, int> &)> on_map;
  std::function<std::array<int, 2>(std::span<const int>)> on_span;
  std::function<void(std::vector<int> &, std::map<std::string, int> &)> on_both;
};
inline Keeper keeper;
void keep(const Keeper &k) { keeper = k; }
Keeper &kept() { return keeper; }
} // namespace cv

static void print(const std::string &s) { std::printf("script: %s\n", s.c_str()); }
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
string join(const array<int> &in a) {
  string s;
  for (uint i = 0; i < a.length(); i++) s += (i > 0 ? "," : "") + a[i];
  return "[" + s + "]";
}
string keys(const dictionary &in d) {
  array<string> @k = d.getKeys();
  k.sortAsc();
  string s;
  for (uint i = 0; i < k.length(); i++) s += (i > 0 ? "," : "") + k[i];
  return s;
}

void failures() {
  print("start: calls=" + calls);
  print("sum2: " + sum2({1, 2}) + " " + sum2({1, 2}, 10) + " calls=" + calls);
  try { sum2({1, 2, 3}); } catch { print("caught: " + exception_info()); }
  try { sum2({1}, 10); } catch { print("caught: " + exception_info()); }
  try { string s = label({4}); print("not reached " + s); } catch { print("caught: " + exception_info()); }
  try { Box b = make_box({1, 2, 3}); print("not reached " + b.w); } catch { print("caught: " + exception_info()); }
  array<int> none;
  try { int x = slot(none); print("not reached " + x); } catch { print("caught: " + exception_info()); }
  print("after functions: calls=" + calls + " live boxes=" + Box_live);

  array<int> v = {1};
  try { push_sum(v, {1, 2, 3}); } catch { print("caught: " + exception_info()); }
  push_sum(v, {1, 2});
  print("push_sum: " + join(v));
  array<int> a = {1, 2};
  try { bump(a); } catch { print("caught: " + exception_info()); }
  print("bump kept: " + join(a));
  a = {1, 2, 3};
  bump(a);
  print("bump: " + join(a));
  dictionary d = {{"n", 1}, {"s", "text"}};
  try { bump_all(d); } catch { print("caught: " + exception_info()); }
  print("bump_all kept: " + keys(d) + " n=" + int(d["n"]) + " s=" + string(d["s"]));
  Item i("pear");
  dictionary h = {{"p", @i}, {"q", 3}};
  try { Item @f = find(h, "p"); print("not reached " + f.name); } catch { print("caught: " + exception_info()); }
  print("find kept: count=" + i.count() + " calls=" + calls);

  Box b({2, 3});
  dictionary one = {{"a", 1}};
  print("box: " + b.area() + " grow=" + b.grow({1, 1}) + " grow2=" + b.grow({1, 1}, 2) + " count=" + Box::count(one));
  try { b.grow({1}); } catch { print("caught: " + exception_info()); }
  try { b.grow({1, 1, 1}, 5); } catch { print("caught: " + exception_info()); }
  dictionary bad = {{"a", "x"}};
  try { Box::count(bad); } catch { print("caught: " + exception_info()); }
  try { Box::count(bad, 3); } catch { print("caught: " + exception_info()); }
  print("box kept: " + b.w + "x" + b.h + " calls=" + calls);
  array<int> d11 = {1, 1}, d110 = {1, 10}, d1 = {1}, d123 = {1, 2, 3};
  Box c = b + d11;
  print("opAdd: " + c.w + "x" + c.h + " opMul_r: " + d110 * c);
  try { Box e = b + d1; print("not reached " + e.w); } catch { print("caught: " + exception_info()); }
  try { int m = d123 * c; print("not reached " + m); } catch { print("caught: " + exception_info()); }
  try { Box n({1, 2, 3}); print("not reached " + n.w); } catch { print("caught: " + exception_info()); }
  print("after box: calls=" + calls + " live boxes=" + Box_live);

  dictionary cgood = {{"a", 1}, {"b", 2}};
  Crate @k = Crate(cgood);
  print("crate: " + k.total + " live=" + Crate_live);
  dictionary cbad = {{"a", 1}, {"b", 2.5}, {"c", "three"}};
  try { Crate @z = Crate(cbad); print("not reached " + z.total); } catch { print("caught: " + exception_info()); }
  print("after crate: calls=" + calls + " live=" + Crate_live);

  fn_int_array_int_in @add = adder(100);
  print("adder: " + add({1, 2}) + " calls=" + calls);
  try { add({1, 2, 3}); } catch { print("caught: " + exception_info()); }
  print("after adder: calls=" + calls);
}

void callbacks() {
  print("with_array: " + with_array(function(a) { return a.length() * 100 + a[0] + a[1] + a[2]; }));
  print("fill_array: " + fill_array(function(a) { a[0] = 7; a[2] = 9; }));
  try {
    fill_array(function(a) { a.insertLast(4); });
  } catch { print("caught: " + exception_info()); }
  print("get_pair: " + get_pair(function(n) { array<int> r = {n, n * 2}; return r; }));
  try {
    get_pair(function(n) { array<int> r = {n}; return r; });
  } catch { print("caught: " + exception_info()); }
  print("with_span: " + with_span(function(s) { return s.length() * 100 + s[3]; }));
  print("scale_span: " + scale_span(function(s) { for (uint i = 0; i < s.length(); i++) s[i] *= 10; s.insertLast(5); }));
  Item a("ant"), b("bee");
  print("names: " + names(function(s) { return s[0].name + "+" + s[1].name; }, {a, b}) + " count(a)=" + a.count());
  print("with_map: " + with_map(function(d) { return int(d["a"]) * 10 + int(d["b"]) + d.getSize() * 100; }));
  print("edit_map: " + edit_map(function(d) { d["x"] = int(d["x"]) + 1; d["y"] = 5; }));
  try {
    edit_map(function(d) { d["x"] = "no"; });
  } catch { print("caught: " + exception_info()); }
  print("get_map: " + get_map(function() { dictionary d = {{"fr", "Paris"}, {"jp", "Tokyo"}}; return d; }));
  try {
    get_map(function() { dictionary d = {{"n", 1}}; return d; });
  } catch { print("caught: " + exception_info()); }
  print("with_item: " + with_item(function(i) { return i is null ? "null" : i.name; }, b) + " count(b)=" + b.count());
  print("pick: " + pick(function(i, n) { return n == 0 ? i : null; }, a) + " count(a)=" + a.count());
  print("twice: " + twice(function(x) { x *= 2; }));
  try {
    nowhere(function(x) { print("not reached"); });
  } catch { print("caught: " + exception_info()); }
  print("measure: " + measure(function(p) { return p.x * 10 + p.y; }));

  Keeper k;
  @k.on_map = function(d) { return int(d["a"]) + int(d["b"]); };
  @k.on_span = function(s) { array<int> r = {int(s.length()), s[0]}; return r; };
  @k.on_both = function(v, d) { v.insertLast(v.length()); d["n"] = v.length(); };
  keep(k);
}

void main() {
  failures();
  callbacks();
}
)";

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  e->SetEngineProperty(asEP_ALLOW_UNSAFE_REFERENCES, true); // (the int * callback parameter: `int &inout`)
  RegisterStdString(e);
  RegisterScriptArray(e, true);
  RegisterScriptDictionary(e);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print)));
  e->RegisterGlobalFunction("string exception_info()", NFCASBIND_FN(cdecl_, (&exception_info)));
  e->RegisterGlobalProperty("int Box_live", &cv::Box::live);
  e->RegisterGlobalProperty("int Crate_live", &cv::Crate::live);

  int failed = nfcasbind::bind_namespace<^^cv>(e);
  std::printf("registration failures: %d\n", failed);

  asIScriptModule *mod = e->GetModule("conversions", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("conversions", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }

  asIScriptContext *ctx = e->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl("void main()"));
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) {
    std::printf("execute: %d %s\n", r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
    return 1;
  }
  ctx->Release();

  // the kept callbacks, called with no script running
  std::printf("host: on_map %d\n", cv::keeper.on_map({{"a", 2}, {"b", 3}}));
  std::vector<int> nums{9, 8, 7};
  std::array<int, 2> got = cv::keeper.on_span(nums);
  std::printf("host: on_span %d,%d\n", got[0], got[1]);
  std::map<std::string, int> m{{"k", 1}};
  cv::keeper.on_both(nums, m);
  std::printf("host: on_both %zu %d n=%d\n", nums.size(), nums.back(), m["n"]);
  cv::keeper = {};

  e->ShutDownAndRelease();
  std::printf("host: calls=%d live boxes=%d crates=%d items=%d\n", cv::calls, cv::Box::live, cv::Crate::live, cv::Item::live);
  bool ok = failed == 0 && cv::Box::live == 0 && cv::Crate::live == 0 && cv::Item::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
