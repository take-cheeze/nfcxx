// nfcasbind (lib/asbind) with more containers, against the real AngelScript engine:
// - std::deque, std::list, std::set, std::multiset, std::unordered_set as array<T> (copied in, written back through a
//   non-const reference, returned; a set collapses an array's duplicates), as data members (property accessors), a list of
//   handles, a garbage collected class whose std::list of handles the collector follows;
// - std::span<T, N> of fixed extent (a wrong length a script exception, the function not called) and a vector of pointers to
//   const (array<const T@>);
// - containers of containers: std::vector<std::vector<int>> as array<array<int>@> (a null inner handle an empty vector), a
//   std::deque of vectors of strings, a vector of std::arrays (each length checked), a vector of maps as array<dictionary@>,
//   std::map<std::string, std::vector<int>> as a dictionary of array<int>@ (a value of another type a script exception), a
//   map of maps;
// - std::pair<A, B> as the value type pair<A, B> (first, second as properties, opEquals, opCmp; by value, by reference
//   `&inout`, results, data members the script writes in place, arrays of pairs, a pair of a pair, an optional of one);
// - std::map<K, V> and std::unordered_map<K, V> with other keys than std::string as map<K, V> and unordered_map<K, V>
//   (opIndex, exists, delete, size, isEmpty, keys, values, clear; a missing key read through a const map a script
//   exception), by value, by reference, as results and as data members written in place;
// - callbacks taking and returning these, through script functions and lambdas.
// tests/angelscript/run.sh builds it like game.cpp (native and generic calls) and compares the output with
// containers2.expected.txt.
#include "nfcasbind.hpp"

#include <scriptarray.h>
#include <scriptdictionary.h>
#include <scriptstdstring.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <deque>
#include <functional>
#include <list>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace c2 {
enum class Color { red, green, blue };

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
  Point() = default;
  Point(int x, int y) : x(x), y(y) {}
  bool operator==(const Point &) const = default;
};

// a garbage collected node whose links are a std::list of handles (the collector follows them)
struct [[=nfcasbind::gc]] Node : nfcasbind::gc_counted {
  inline static int live = 0;
  std::string name;
  std::list<Node *> links;
  Node(const std::string &n) : name(n) { live++; }
  ~Node() override
  {
    for (Node *n : links) n->release();
    live--;
  }
  void link(Node *n)
  {
    n->add_ref();
    links.push_back(n);
  }
};

// a value type with the new containers as data members
struct Bag {
  std::deque<int> queue;
  std::list<std::string> words;
  std::set<int> ids;
  std::vector<std::vector<int>> grid;
  std::map<std::string, std::vector<int>> groups;
  std::pair<int, std::string> tag{1, "one"};
  std::map<int, std::string> names;
  std::unordered_map<Color, int> counts;
  const std::set<std::string> fixed{"b", "a"}; // const: a getter only
  std::string text() const
  {
    std::string s = "queue";
    for (int x : queue) s += " " + std::to_string(x);
    s += " | words";
    for (const auto &w : words) s += " " + w;
    s += " | ids";
    for (int x : ids) s += " " + std::to_string(x);
    s += " | grid " + std::to_string(grid.size());
    s += " | groups";
    for (const auto &[k, v] : groups) s += " " + k + "=" + std::to_string(v.size());
    s += " | tag " + std::to_string(tag.first) + " " + tag.second + " | names";
    for (const auto &[k, v] : names) s += " " + std::to_string(k) + ":" + v;
    s += " | counts";
    for (Color c : {Color::red, Color::green, Color::blue})
      if (counts.count(c)) s += " " + std::to_string((int)c) + ":" + std::to_string(counts.at(c));
    return s;
  }
};

// sequences
inline int dq_sum(const std::deque<int> &d)
{
  int t = 0;
  for (int x : d) t += x;
  return t;
}
inline std::deque<std::string> dq_words(int n)
{
  std::deque<std::string> d;
  for (int i = 0; i < n; i++) d.push_front("w" + std::to_string(i));
  return d;
}
inline void dq_wrap(std::deque<int> &d)
{
  d.push_front(0);
  d.push_back(99);
}
inline std::list<double> halve(std::list<double> l)
{
  for (double &x : l) x /= 2;
  return l;
}
inline void list_reverse(std::list<std::string> &l) { l.reverse(); }
inline std::set<int> uniq(const std::vector<int> &v) { return std::set<int>(v.begin(), v.end()); }
inline int count_set(const std::set<int> &s) { return (int)s.size(); }
inline void add_word(std::set<std::string> &s, const std::string &w) { s.insert(w); }
inline int uset_sum(const std::unordered_set<int> &s)
{
  int t = 0;
  for (int x : s) t += x;
  return t;
}
inline std::unordered_set<int> squares(int n)
{
  std::unordered_set<int> s;
  for (int i = 1; i <= n; i++) s.insert(i * i);
  return s;
}
inline std::multiset<int> twice(const std::multiset<int> &m)
{
  std::multiset<int> r = m;
  r.insert(m.begin(), m.end());
  return r;
}
inline int list_values(const std::list<Item *> &l)
{
  int t = 0;
  for (Item *i : l) t += i->value;
  return t;
}
inline std::list<Item *> list_keep(const std::list<Item *> &l, int min)
{
  std::list<Item *> r;
  for (Item *i : l)
    if (i->value >= min) r.push_back(i);
  return r;
}

inline int calls = 0; // (a global property: the calls of the functions an argument may fail to convert for)

// a fixed-extent span and pointers to const
inline int span3(std::span<const int, 3> s)
{
  calls++;
  return s[0] * 100 + s[1] * 10 + s[2];
}
inline void span2_swap(std::span<int, 2> s)
{
  calls++;
  std::swap(s[0], s[1]);
}
inline int const_values(const std::vector<const Item *> &v)
{
  int t = 0;
  for (const Item *i : v) t += i->value;
  return t;
}
inline std::vector<const Item *> const_first(const std::vector<const Item *> &v)
{
  return v.empty() ? std::vector<const Item *>{} : std::vector<const Item *>{v.front()};
}

// containers of containers
inline std::vector<std::vector<int>> grid(int w, int h)
{
  std::vector<std::vector<int>> g(h);
  for (int y = 0; y < h; y++)
    for (int x = 0; x < w; x++) g[y].push_back(y * 10 + x);
  return g;
}
inline int grid_sum(const std::vector<std::vector<int>> &g)
{
  int t = 0;
  for (const auto &r : g)
    for (int x : r) t += x;
  return t;
}
inline std::string grid_shape(const std::vector<std::vector<int>> &g)
{
  std::string s;
  for (const auto &r : g) s += (s.empty() ? "" : ",") + std::to_string(r.size());
  return "[" + s + "]";
}
inline void transpose(std::vector<std::vector<int>> &g)
{
  std::vector<std::vector<int>> t(g.empty() ? 0 : g[0].size());
  for (const auto &r : g)
    for (std::size_t x = 0; x < r.size() && x < t.size(); x++) t[x].push_back(r[x]);
  g = t;
}
inline std::deque<std::vector<std::string>> chunks(const std::vector<std::string> &v, int n)
{
  std::deque<std::vector<std::string>> d;
  for (std::size_t i = 0; i < v.size(); i++) {
    if (i % n == 0) d.emplace_back();
    d.back().push_back(v[i]);
  }
  return d;
}
inline int pairs_sum(const std::vector<std::array<int, 2>> &v)
{
  calls++;
  int t = 0;
  for (const auto &a : v) t += a[0] * a[1];
  return t;
}
inline std::vector<std::map<std::string, int>> tallies()
{
  return {{{"a", 1}}, {{"b", 2}, {"c", 3}}};
}
inline int tally_total(const std::vector<std::map<std::string, int>> &v)
{
  int t = 0;
  for (const auto &m : v)
    for (const auto &[k, x] : m) t += x;
  return t;
}
inline std::map<std::string, std::vector<int>> groups()
{
  return {{"odd", {1, 3, 5}}, {"even", {2, 4}}};
}
inline int group_total(const std::map<std::string, std::vector<int>> &m)
{
  calls++;
  int t = 0;
  for (const auto &[k, v] : m)
    for (int x : v) t += x;
  return t;
}
inline void group_add(std::map<std::string, std::vector<int>> &m, const std::string &k, int x) { m[k].push_back(x); }
inline std::map<std::string, std::map<std::string, int>> nested()
{
  return {{"x", {{"a", 1}}}, {"y", {{"b", 2}, {"c", 3}}}};
}
inline int nested_total(const std::map<std::string, std::map<std::string, int>> &m)
{
  int t = 0;
  for (const auto &[k, v] : m)
    for (const auto &[k2, x] : v) t += x;
  return t;
}

// pairs
inline std::pair<int, std::string> make_tag(int n, const std::string &s) { return {n, s}; }
inline std::string show(const std::pair<int, std::string> &p) { return std::to_string(p.first) + "/" + p.second; }
inline int psum(std::pair<int, int> p) { return p.first + p.second; }
inline std::pair<double, double> halves(std::pair<double, double> p) { return {p.first / 2, p.second / 2}; }
inline void bump(std::pair<int, int> &p)
{
  p.first++;
  p.second--;
}
inline std::vector<std::pair<std::string, int>> ranks() { return {{"gold", 1}, {"silver", 2}}; }
inline std::pair<Color, Point> colored(Color c, int x) { return {c, Point(x, -x)}; }
inline std::pair<int, std::pair<int, int>> nest(int a) { return {a, {a + 1, a + 2}}; }
inline std::optional<std::pair<int, int>> maybe_pair(int a)
{
  if (a < 0) return std::nullopt;
  return std::pair<int, int>(a, a * a);
}

// maps with other keys
inline std::map<int, std::string> numbers() { return {{1, "one"}, {2, "two"}, {3, "three"}}; }
inline std::string name_at(const std::map<int, std::string> &m, int k)
{
  auto it = m.find(k);
  return it == m.end() ? "?" : it->second;
}
inline void renumber(std::map<int, std::string> &m)
{
  std::map<int, std::string> r;
  for (const auto &[k, v] : m) r[k * 10] = v;
  m = r;
}
inline int count_all(std::unordered_map<Color, int> m)
{
  int t = 0;
  for (const auto &[k, v] : m) t += v;
  return t;
}
inline std::map<int, Point> points(int n)
{
  std::map<int, Point> m;
  for (int i = 0; i < n; i++) m[i] = Point(i, i * 2);
  return m;
}

// callbacks
inline int apply_grid(const std::function<int(const std::vector<std::vector<int>> &)> &f, int n) { return f(grid(n, n)); }
inline std::string through_set(const std::function<std::set<int>(std::set<int>)> &f)
{
  std::set<int> s = f({3, 1, 2});
  std::string r;
  for (int x : s) r += std::to_string(x);
  return r;
}
inline std::string each_pair(const std::function<std::string(std::pair<int, std::string>)> &f)
{
  return f({7, "seven"}) + "," + f({8, "eight"});
}
inline std::string fill_map(const std::function<void(std::map<int, std::string> &)> &f)
{
  std::map<int, std::string> m{{0, "zero"}};
  f(m); // the script function adds to it
  std::string r;
  for (const auto &[k, v] : m) r += std::to_string(k) + "=" + v + " ";
  return r;
}
inline std::string deque_back(const std::function<void(std::deque<int> &)> &f)
{
  std::deque<int> d{1, 2};
  f(d);
  std::string r;
  for (int x : d) r += std::to_string(x);
  return r;
}
inline std::function<std::map<int, int>(int)> map_maker()
{
  return [](int n) {
    std::map<int, int> m;
    for (int i = 0; i < n; i++) m[i] = i * i;
    return m;
  };
}
inline int groups_cb(const std::function<std::map<std::string, std::vector<int>>()> &f) { return group_total(f()); }

// a nested namespace (the script namespace geo): arrays of its types in a dictionary, a map keyed by its enum
namespace geo {
enum class Kind { hill, lake };
struct Spot {
  int h = 0;
};
inline std::map<std::string, std::vector<Spot>> spots() { return {{"a", {Spot{6}, Spot{7}}}}; }
inline int spot_total(const std::map<std::string, std::vector<Spot>> &m)
{
  int t = 0;
  for (const auto &[k, v] : m)
    for (const Spot &s : v) t += s.h;
  return t;
}
inline std::map<Kind, std::pair<Spot, int>> kinds() { return {{Kind::lake, {Spot{3}, 4}}}; }
} // namespace geo
} // namespace c2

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
string joins(const array<string> &in a) {
  string s;
  for (uint i = 0; i < a.length(); i++) s += (i > 0 ? "," : "") + a[i];
  return "[" + s + "]";
}
string sorted(array<int> @a) {
  a.sortAsc();
  return join(a);
}
string keys(const dictionary &in d) {
  array<string> @k = d.getKeys();
  k.sortAsc();
  return joins(k);
}

void sequences() {
  print("dq_sum: " + dq_sum({1, 2, 3}) + " empty=" + dq_sum(array<int>()));
  print("dq_words: " + joins(dq_words(3)));
  array<int> d = {5, 6};
  dq_wrap(d);
  print("dq_wrap: " + join(d));
  array<double> @h = halve({1, 3});
  print("halve: " + h.length() + " " + h[0] + " " + h[1]);
  array<string> l = {"a", "b", "c"};
  list_reverse(l);
  print("list_reverse: " + joins(l));
  print("uniq: " + join(uniq({3, 1, 3, 2, 1})));
  print("count_set: " + count_set({4, 4, 4, 5}));
  array<string> s = {"b", "a", "b"};
  add_word(s, "c");
  print("add_word: " + joins(s));
  print("uset_sum: " + uset_sum({1, 2, 2, 3}) + " squares: " + sorted(squares(4)));
  print("twice: " + join(twice({2, 1, 2})));
  Item a("a", 1), b("b", 20);
  print("list_values: " + list_values({a, b}));
  array<Item@> @k = list_keep({a, b}, 10);
  print("list_keep: " + k.length() + " " + k[0].name + " count(b)=" + b.count());
  @k = null;
}

void spans() {
  print("span3: " + span3({1, 2, 3}));
  array<int> two = {1, 2};
  span2_swap(two);
  print("span2_swap: " + join(two));
  try {
    span3({1, 2});
  } catch {
    print("caught: " + exception_info());
  }
  array<int> three = {1, 2, 3};
  try {
    span2_swap(three);
  } catch {
    print("caught: " + exception_info());
  }
  print("kept: " + join(three) + " calls=" + calls);
  Item a("ca", 3), b("cb", 4);
  array<const Item@> cs = {a, b};
  print("const_values: " + const_values(cs));
  array<const Item@> @f = const_first(cs);
  print("const_first: " + f.length() + " " + f[0].name + " count(a)=" + a.count());
}

void nesting() {
  array<array<int>@> @g = grid(3, 2);
  print("grid: " + g.length() + " " + join(g[0]) + " " + join(g[1]) + " sum=" + grid_sum(g));
  array<array<int>@> m = {{1, 2}, null, {3}};
  print("grid_shape: " + grid_shape(m) + " sum=" + grid_sum(m));
  array<array<int>@> t = {{1, 2, 3}, {4, 5, 6}};
  transpose(t);
  print("transpose: " + t.length() + " " + join(t[0]) + " " + join(t[1]) + " " + join(t[2]));
  array<array<string>@> @c = chunks({"a", "b", "c", "d", "e"}, 2);
  print("chunks: " + c.length() + " " + joins(c[0]) + " " + joins(c[2]));
  print("pairs_sum: " + pairs_sum({{2, 3}, {4, 5}}));
  try {
    pairs_sum({{2, 3}, {4}});
  } catch {
    print("caught: " + exception_info() + " calls=" + calls);
  }
  array<dictionary@> @ts = tallies();
  print("tallies: " + ts.length() + " " + keys(ts[1]) + " c=" + int(ts[1]["c"]) + " total=" + tally_total(ts));
  dictionary @gr = groups();
  array<int> @odd = cast<array<int>>(gr["odd"]);
  print("groups: " + keys(gr) + " odd=" + join(odd) + " total=" + group_total(gr));
  dictionary mine = {{"x", array<int> = {10, 20}}};
  mine["y"] = @odd;
  print("group_total: " + group_total(mine));
  group_add(mine, "z", 7);
  group_add(mine, "x", 30);
  print("group_add: " + keys(mine) + " x=" + join(cast<array<int>>(mine["x"])) + " z=" + join(cast<array<int>>(mine["z"])));
  dictionary bad = {{"x", array<int> = {1}}, {"s", "text"}};
  try {
    group_total(bad);
  } catch {
    print("caught: " + exception_info() + " calls=" + calls);
  }
  dictionary wrong = {{"x", array<string> = {"a"}}};
  try {
    group_total(wrong);
  } catch {
    print("caught: " + exception_info() + " calls=" + calls);
  }
  dictionary @n = nested();
  print("nested: " + keys(n) + " " + keys(cast<dictionary>(n["y"])) + " total=" + nested_total(n));
}

void pairs() {
  pair<int, string> p = make_tag(3, "three");
  print("make_tag: " + p.first + " " + p.second + " show=" + show(p));
  p.first = 4;
  p.second += "!";
  print("show: " + show(p) + " " + show(pair<int, string>(5, "five")));
  print("psum: " + psum(pair<int, int>(2, 40)));
  pair<double, double> h = halves(pair<double, double>(3, 5));
  print("halves: " + h.first + " " + h.second);
  pair<int, int> b(1, 1);
  bump(b);
  print("bump: " + b.first + " " + b.second);
  print("equals: " + (b == pair<int, int>(2, 0)) + " " + (b == pair<int, int>(0, 2)) + " less: " + (b < pair<int, int>(2, 1)) + " " + (b < pair<int, int>(1, 9)));
  array<pair<string, int>> @r = ranks();
  print("ranks: " + r.length() + " " + r[0].first + "=" + r[0].second + " " + r[1].first + "=" + r[1].second);
  pair<Color, Point> c = colored(Color::blue, 3);
  print("colored: " + int(c.first) + " " + c.second.x + "," + c.second.y);
  pair<int, pair<int, int>> n = nest(1);
  print("nest: " + n.first + " " + n.second.first + " " + n.second.second);
  optional<pair<int, int>> m = maybe_pair(3), e = maybe_pair(-1);
  print("maybe_pair: " + m.has_value() + " " + m.value().second + " " + e.has_value());
}

void maps() {
  map<int, string> m = numbers();
  print("numbers: " + m.size() + " " + m[2] + " exists(3)=" + m.exists(3) + " exists(4)=" + m.exists(4));
  m[4] = "four";
  m[1] += "!";
  print("keys: " + join(m.keys()) + " values: " + joins(m.values()) + " name_at(1)=" + name_at(m, 1) + " name_at(9)=" + name_at(m, 9));
  print("delete: " + m.delete(2) + " " + m.delete(2) + " size=" + m.size());
  renumber(m);
  print("renumber: " + join(m.keys()));
  const map<int, string> cm = m;
  print("const: " + cm[10] + " equal=" + (cm == m));
  try {
    print(cm[5]);
  } catch {
    print("caught: " + exception_info());
  }
  m.clear();
  print("clear: " + m.isEmpty() + " " + m.size() + " equal=" + (cm == m));
  unordered_map<Color, int> u;
  u[Color::red] = 2;
  u[Color::blue] = 5;
  u[Color::red] += 1;
  print("count_all: " + count_all(u) + " size=" + u.size());
  map<int, Point> pts = points(3);
  print("points: " + pts.size() + " " + pts[2].x + "," + pts[2].y);
  array<map<int, string>> ms = {numbers(), map<int, string>()};
  print("array of maps: " + ms.length() + " " + ms[0].size() + " " + ms[1].isEmpty());
}

void fields(Bag &inout bag) {
  bag.queue = {3, 2, 1};
  bag.words = {"x", "y"};
  bag.ids = {5, 1, 5};
  bag.grid = {{1}, {2, 3}};
  dictionary g = {{"k", array<int> = {1, 2, 3}}};
  bag.groups = g;
  bag.tag.first = 9;
  bag.tag.second = "nine";
  bag.names[7] = "seven";
  bag.names[8] = "eight";
  bag.counts[Color::green] = 4;
  array<int> @q = bag.queue;
  q.insertLast(100); // a copy: the field keeps three
  print("bag: queue=" + join(bag.queue) + " ids=" + join(bag.ids) + " grid=" + bag.grid.length() + " groups=" + keys(bag.groups) + " fixed=" + joins(bag.fixed));
  print("bag: " + bag.text());
  Node x("x"), y("y");
  x.link(y);
  y.link(x); // a cycle through the lists
  print("links: " + x.links.length() + " " + x.links[0].name);
}

int twice_sum(const array<array<int>@> &in g) { return 2 * grid_sum(g); }
string show_pair(pair<int, string> p) { return p.second + "#" + p.first; }
void callbacks() {
  print("apply_grid: " + apply_grid(twice_sum, 2) + " " + apply_grid(function(g) { return g.length(); }, 4));
  print("through_set: " + through_set(function(s) { array<int> r = s; r.insertLast(0); r.insertLast(3); return r; }));
  print("each_pair: " + each_pair(show_pair));
  print("fill_map: " + fill_map(function(m) { m[5] = "five"; m[0] += "!"; }));
  print("deque_back: " + deque_back(function(d) { d.insertAt(0, 9); d.removeLast(); }));
  fn_map_int_int_int @mk = map_maker();
  map<int, int> sq = mk(4);
  print("map_maker: " + join(sq.keys()) + " " + join(sq.values()));
  print("groups_cb: " + groups_cb(function() { dictionary d = {{"a", array<int> = {4, 5}}}; return d; }));
}

void spaces() {
  dictionary @d = geo::spots();
  print("spots: " + keys(d) + " " + cast<array<geo::Spot>>(d["a"]).length() + " total=" + geo::spot_total(d));
  map<geo::Kind, pair<geo::Spot, int>> k = geo::kinds();
  print("kinds: " + k.size() + " " + k[geo::Kind::lake].first.h + " " + k[geo::Kind::lake].second);
}

void main() {
  spaces();
  sequences();
  spans();
  nesting();
  pairs();
  maps();
  callbacks();
}
)";

static int run(asIScriptModule *mod, const char *decl, void *arg0 = nullptr)
{
  asIScriptContext *ctx = mod->GetEngine()->CreateContext();
  ctx->Prepare(mod->GetFunctionByDecl(decl));
  if (arg0) ctx->SetArgAddress(0, arg0);
  int r = ctx->Execute();
  if (r != asEXECUTION_FINISHED) std::printf("execute %s: %d %s\n", decl, r, r == asEXECUTION_EXCEPTION ? ctx->GetExceptionString() : "");
  ctx->Release();
  return r;
}

int main()
{
  asIScriptEngine *e = asCreateScriptEngine();
  e->SetMessageCallback(asFUNCTION(message), nullptr, asCALL_CDECL);
  e->SetEngineProperty(asEP_ALLOW_UNSAFE_REFERENCES, true); // before binding: pair<int, int> &inout needs it
  RegisterStdString(e);
  RegisterScriptArray(e, true);
  RegisterScriptDictionary(e);
  e->RegisterGlobalFunction("void print(const string &in)", NFCASBIND_FN(cdecl_, (&print))); // generic with NFCASBIND_GENERIC
  e->RegisterGlobalFunction("string exception_info()", NFCASBIND_FN(cdecl_, (&exception_info)));

  int failed = nfcasbind::bind_namespace<^^c2>(e);
  std::printf("registration failures: %d\n", failed);
  for (const char *t : {"pair", "map", "unordered_map"}) {
    asITypeInfo *ti = e->GetTypeInfoByName(t);
    std::printf("%s is a template: %s\n", t, ti && (ti->GetFlags() & asOBJ_TEMPLATE) ? "yes" : "no");
  }

  asIScriptModule *mod = e->GetModule("containers2", asGM_ALWAYS_CREATE);
  mod->AddScriptSection("containers2", script);
  if (mod->Build() < 0) { std::puts("build failed"); return 1; }
  int bad = run(mod, "void main()") != asEXECUTION_FINISHED;
  {
    c2::Bag bag;
    bad += run(mod, "void fields(Bag &inout)", &bag) != asEXECUTION_FINISHED;
    std::printf("host: %s\n", bag.text().c_str());
  }
  e->GarbageCollect();
  std::printf("host: nodes live after collecting %d\n", c2::Node::live);
  e->ShutDownAndRelease();
  std::printf("host: live items=%d nodes=%d\n", c2::Item::live, c2::Node::live);
  bool ok = failed == 0 && bad == 0 && c2::Item::live == 0 && c2::Node::live == 0;
  std::puts(ok ? "OK" : "MISMATCH");
  return ok ? 0 : 1;
}
