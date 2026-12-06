// nfcasbind (lib/asbind) with the containers it converts, against the real AngelScript engine: std::vector, std::array and
// std::map data members as property accessors (a value type, a reference type, a virtual base's, a const one with no setter,
// a vector of handles with no setter), std::array<T, N> as a parameter, through a non-const reference and as a result (a
// wrong length is a script exception), std::span<const T> and std::span<T> parameters (written back), std::map and
// std::unordered_map<std::string, V> as the dictionary add-on's dictionary (ints, doubles, bools, strings, a value class
// and handles; in, written back, returned; a value of another type is a script exception), and std::optional<T *> as a
// handle; empty containers too, every object freed in the end. tests/angelscript/run.sh builds it like game.cpp and
// compares the output with containers.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptdictionary.h>
#include <scriptstdstring.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace cont {
struct [[=nfcasbind::ref]] Item {
  inline static int live = 0;
  std::string name;
  int value;
  Item(const std::string &n, int v) : name(n), value(v) { live++; }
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

// a value type with container fields
struct Track {
  std::vector<int> laps;
  std::array<float, 3> pos{};
  std::map<std::string, int> marks;
  const std::vector<std::string> tags{"fast", "wet"}; // const: a getter only
  int total() const
  {
    int t = 0;
    for (int x : laps) t += x;
    return t;
  }
};

// a counted reference type with container fields, one of handles (a getter only: the class counts what it keeps)
struct [[=nfcasbind::ref]] Shelf {
  inline static int live = 0;
  std::vector<std::string> labels;
  std::array<int, 2> size{1, 1};
  std::vector<Item *> items;
  std::optional<Item *> featured; // a counted type's handle: a getter only
  Shelf() { live++; }
  ~Shelf()
  {
    for (Item *i : items) i->release();
    if (featured && *featured) (*featured)->release();
    live--;
  }
  void put(Item *i)
  {
    i->add_ref();
    items.push_back(i);
  }
  void feature(Item *i)
  {
    i->add_ref();
    if (featured && *featured) (*featured)->release();
    featured = i;
  }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
private:
  int refs = 1;
};

// a virtual base's container field: accessors through the derived class
struct [[=nfcasbind::ref]] Store {
  inline static int live = 0;
  std::vector<double> prices;
  Store() { live++; }
  virtual ~Store() { live--; }
  void add_ref() { refs++; }
  void release() { if (--refs == 0) delete this; }
private:
  int refs = 1;
};
struct [[=nfcasbind::ref]] Shop : virtual Store {
  std::string name = "shop";
};

// std::array
int sum3(std::array<int, 3> a) { return a[0] + a[1] + a[2]; }
std::array<double, 2> halves(double x) { return {x / 2, x / 4}; }
void rotate(std::array<int, 3> &a) { std::rotate(a.begin(), a.begin() + 1, a.end()); }
std::string first_of(const std::array<std::string, 2> &a) { return a[0] + "+" + a[1]; }
std::array<Point, 2> corners(int w) { return {Point{0, 0}, Point{w, w}}; }

// std::span
int span_sum(std::span<const int> s)
{
  int t = 0;
  for (int x : s) t += x;
  return t;
}
void span_double(std::span<int> s)
{
  for (int &x : s) x *= 2;
}
std::string span_join(const std::span<const std::string> &s)
{
  std::string r;
  for (std::size_t i = 0; i < s.size(); i++) r += (i ? "," : "") + s[i];
  return r;
}
int span_true(std::span<const bool> s) { return (int)std::count(s.begin(), s.end(), true); }
void span_flip(std::span<bool> s)
{
  for (bool &b : s) b = !b;
}
int span_values(std::span<Item *const> s)
{
  int t = 0;
  for (Item *i : s) t += i->value;
  return t;
}

// maps as dictionaries
std::map<std::string, int> lengths(const std::vector<std::string> &words)
{
  std::map<std::string, int> m;
  for (const auto &w : words) m[w] = (int)w.size();
  return m;
}
int total(const std::map<std::string, int> &m)
{
  int t = 0;
  for (const auto &[k, v] : m) t += v;
  return t;
}
std::string describe(const std::unordered_map<std::string, double> &m)
{
  std::vector<std::string> keys;
  for (const auto &kv : m) keys.push_back(kv.first);
  std::sort(keys.begin(), keys.end());
  std::string r;
  for (const auto &k : keys) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "%s%s=%.2f", r.empty() ? "" : " ", k.c_str(), m.at(k));
    r += buf;
  }
  return r.empty() ? "(empty)" : r;
}
void bonus(std::map<std::string, int> &m)
{
  for (auto &[k, v] : m) v += 10;
  m["bonus"] = 1;
}
std::map<std::string, std::string> capitals() { return {{"fr", "Paris"}, {"jp", "Tokyo"}}; }
std::string flags(const std::map<std::string, bool> &m)
{
  std::string r;
  for (const auto &[k, v] : m) r += k + (v ? "+" : "-");
  return r;
}
std::map<std::string, Point> points() { return {{"a", {1, 2}}, {"b", {3, 4}}}; }
int point_sum(const std::map<std::string, Point> &m)
{
  int t = 0;
  for (const auto &[k, p] : m) t += p.x * 10 + p.y;
  return t;
}
int item_values(const std::unordered_map<std::string, Item *> &m)
{
  int t = 0;
  for (const auto &[k, i] : m)
    if (i) t += i->value;
  return t;
}
std::map<std::string, Item *> by_name(const std::vector<Item *> &v)
{
  std::map<std::string, Item *> m;
  for (Item *i : v) m[i->name] = i;
  return m;
}

// std::optional<T *>: a handle, null for nullopt
std::optional<Item *> pick(const std::vector<Item *> &v, const std::string &name)
{
  for (Item *i : v)
    if (i->name == name) return i;
  return std::nullopt;
}
std::string name_of(std::optional<Item *> i) { return i ? (*i)->name : "nothing"; }
} // namespace cont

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
string join(const array<int> &in a) {
  string s;
  for (uint i = 0; i < a.length(); i++) s += (i > 0 ? "," : "") + a[i];
  return "[" + s + "]";
}
string joinf(const array<float> &in a) {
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

void fields() {
  Track t;
  print("track: " + join(t.laps) + " " + joinf(t.pos) + " marks=" + t.marks.getSize() + " tags=" + t.tags.length() + " " + t.tags[1]);
  t.laps = {3, 4, 5};
  t.pos = {1.5, 2.5, 3.5};
  dictionary m = {{"start", 1}, {"end", 9}};
  t.marks = m;
  array<int> @l = t.laps;
  l.insertLast(100); // a copy: the field keeps three
  print("track: " + join(t.laps) + " total=" + t.total() + " " + joinf(t.pos) + " marks=" + keys(t.marks) + " end=" + int(t.marks["end"]));
  try {
    t.pos = {9, 9};
  } catch {
    print("caught: " + exception_info());
  }
  print("track pos kept: " + joinf(t.pos));
  t.laps = {};
  print("track empty: " + join(t.laps) + " total=" + t.total());

  Shelf s;
  s.labels = {"top", "bottom"};
  s.size = {2, 3};
  Item a("apple", 3), b("bean", 4);
  s.put(a);
  s.put(b);
  array<Item@> @its = s.items;
  print("shelf: " + s.labels[0] + "/" + s.labels[1] + " size=" + join(s.size) + " items=" + its.length() + " " + its[1].name);
  print("featured: " + (s.featured is null) + " count(a)=" + a.count());
  s.feature(a);
  print("featured: " + s.featured.name + " count(a)=" + a.count());

  Shop shop;
  shop.prices = {1.25, 2.5};
  print("shop: " + shop.name + " prices=" + shop.prices.length() + " " + shop.prices[1]);
}

void arrays() {
  print("sum3: " + sum3({1, 2, 3}));
  array<double> @h = halves(10);
  print("halves: " + h.length() + " " + h[0] + " " + h[1]);
  array<int> r = {1, 2, 3};
  rotate(r);
  print("rotate: " + join(r));
  print("first_of: " + first_of({"x", "y"}));
  array<Point> @c = corners(5);
  print("corners: " + c.length() + " " + c[1].x + "," + c[1].y);
  try {
    sum3({1, 2});
  } catch {
    print("caught: " + exception_info());
  }
  array<int> wrong = {1, 2, 3, 4};
  try {
    rotate(wrong);
  } catch {
    print("caught: " + exception_info());
  }
}

void spans() {
  array<int> a = {1, 2, 3, 4};
  print("span_sum: " + span_sum(a) + " empty=" + span_sum(array<int>()));
  span_double(a);
  print("span_double: " + join(a));
  array<int> none;
  span_double(none);
  print("span_double empty: " + none.length());
  print("span_join: " + span_join({"a", "b", "c"}));
  array<bool> bs = {true, false, true};
  print("span_true: " + span_true(bs));
  span_flip(bs);
  print("span_flip: " + bs[0] + " " + bs[1] + " " + bs[2]);
  array<Item@> its = {Item("x", 5), Item("y", 6)};
  print("span_values: " + span_values(its));
}

void dictionaries() {
  dictionary @l = lengths({"one", "three"});
  print("lengths: " + keys(l) + " three=" + int(l["three"]) + " total=" + total(l));
  dictionary m = {{"a", 1}, {"b", 2.9}, {"c", true}};
  print("total: " + total(m));
  print("describe: " + describe(m) + " | " + describe(dictionary()));
  dictionary n = {{"x", 1}, {"y", 2}};
  bonus(n);
  print("bonus: " + keys(n) + " x=" + int(n["x"]) + " bonus=" + int(n["bonus"]));
  dictionary @cap = capitals();
  print("capitals: " + string(cap["fr"]) + " " + string(cap["jp"]));
  dictionary f = {{"on", true}, {"off", false}, {"one", 1}};
  print("flags: " + flags(f));
  dictionary @p = points();
  Point pb;
  p.get("b", pb);
  print("points: " + keys(p) + " b=" + pb.x + "," + pb.y + " sum=" + point_sum(p));
  Item i("pear", 7), j("plum", 8);
  dictionary h = {{"i", @i}, {"j", @j}};
  print("item_values: " + item_values(h) + " count(i)=" + i.count());
  dictionary @bn = by_name({i, j});
  Item @back = cast<Item>(bn["plum"]);
  print("by_name: " + keys(bn) + " plum=" + back.value + " count(j)=" + j.count());
  @bn = null;
  @back = null;
  print("released: count(j)=" + j.count()); // (the dictionary is garbage collected: the collector keeps it until it runs)
  dictionary bad = {{"a", 1}, {"s", "text"}};
  try {
    total(bad);
  } catch {
    print("caught: " + exception_info());
  }
}

void optionals() {
  Item a("ant", 1), b("bee", 2);
  Item @x = pick({a, b}, "bee");
  Item @y = pick({a, b}, "cat");
  print("pick: " + x.name + " " + (y is null) + " count(b)=" + b.count());
  print("name_of: " + name_of(a) + " " + name_of(null));
}

void main() {
  fields();
  arrays();
  spans();
  dictionaries();
  optionals();
}
)";

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  RegisterStdString(e);
  RegisterScriptArray(e, true);
  RegisterScriptDictionary(e);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC
  e->RegisterGlobalFunction("string exception_info()", NFCASBIND_FN(cdecl_, (&exception_info)));

  int failed = nfcasbind::bind_namespace<^^cont>(e);
  std::printf("registration failures: %d\n", failed);

  asIScriptModule *mod = e->GetModule("containers", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("containers", script);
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
  std::printf("host: live items=%d shelves=%d stores=%d\n", cont::Item::live, cont::Shelf::live, cont::Store::live);
  bool ok = failed == 0 && cont::Item::live == 0 && cont::Shelf::live == 0 && cont::Store::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
