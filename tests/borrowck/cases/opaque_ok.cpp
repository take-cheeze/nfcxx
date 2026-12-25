// Valid programs whose functions call others that the checker knows nothing of (opaque_callee.cpp): such a call is taken as opaque and
// the rest of the function is checked, so none of these may be an error (docs/notes/pathb-borrowck.md, "Calls without a contract").
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <sys/stat.h>
#include <vector>

struct Node { int v; Node *next; };
struct Pair { int a; double b; };
int fill(int *out);
void fill_node(Node *n, Node *next);
void repoint(int **p, int *to);
int *pass(int *p);
void keep(int *p);
int kept();

static int out_param() { int x; fill(&x); return x; }
static int out_through_copy() { Pair p, q; fill(&p.a); q = p; return q.a; }
static int linked() { Node a, b; fill_node(&a, &b); fill_node(&b, nullptr); return a.next->v + a.v; }
static int repointed() {
  int far = 7, *p;
  { int near = 1; p = &near; repoint(&p, &far); }
  return *p; // the callee made it point at FAR
}
static int through_result() { int x = 3; int *p = pass(&x); *p += 1; return x; }
static int kept_and_set() { int x; keep(&x); kept(); return x; }

// A pointer that is null, or into the vector, where the vector grows only if it is null.
static int null_or_inside(const std::vector<int> &in) {
  std::vector<Pair> seen;
  int t = 0;
  for (int k : in) {
    const Pair *hit = nullptr;
    for (unsigned j = 0; j < seen.size() && !hit; j++) if (seen[j].a == k) hit = &seen[j];
    if (!hit) { seen.push_back({k, 1.0}); hit = &seen.back(); }
    t += (int)hit->b;
  }
  return t;
}
// Elements of a node container stay where they are.
static int nodes() { std::map<std::string, int> m; int &r = m["a"]; m["b"] = 2; r = 3; return m["a"]; }
// A vector with room does not move its elements.
static int roomy() { std::vector<int> v; v.reserve(8); v.push_back(1); int &r = v[0]; v.push_back(2); return r; }
static int two_iterators() { std::vector<int> v = {3, 1, 2}; auto b = v.begin(); auto e = v.end(); *b = 5; return (int)(e - v.begin()) + v[0]; }
static int short_circuit() {
  struct stat a, b;
  const char *p = ".";
  if (p[0] == '.' && !stat(p, &a) && !stat(".", &b) && a.st_ino == b.st_ino) return 1;
  return 0;
}
static int streamed() { std::istringstream is("12 3.5"); int a; double b; is >> a >> b; return a + (int)b; }
static int padded() { Pair p = {4, 2.5}, q; memcpy(&q, &p, sizeof q); return q.a; }
static bool named(const std::string &s) { static const std::set<std::string> known = {"x", "y"}; return known.count(s) != 0; }
// The IR declares K in one arm of the ?: only.
static int in_condition(int c) { if (std::string k = c ? "" : std::to_string(c + 7); k.empty() || k[0] == 'x') return 1; return 0; }
static int emplaced(const std::vector<Pair> &v) { std::map<int, double> m; for (const Pair &p : v) m.emplace(p.a, p.b); return (int)m.size(); }
struct Bits { unsigned lo : 3, hi : 5; };
static int bits() { Bits b; b.lo = 2; b.hi = 9; if (__builtin_expect(b.lo > 6, 0)) return 0; return b.lo + b.hi; }
static int sum(int n, ...) { va_list ap; va_start(ap, n); int t = 0; while (n--) t += va_arg(ap, int); va_end(ap); return t; }
// A getter that never has a value: what it would have set is read only where it says that it did.
struct Nothing { bool get(int &) { return false; } };
static int stubbed() { Nothing n; int x; if (n.get(x)) return x; return 6; }
// Temporaries that an argument points into live to the end of the full expression.
struct Guard { int v; Guard(int v) : v(v) {} ~Guard() {} };
static int first(const char *p, const Guard &g) { return p[0] + g.v; }
static int temporaries(int c) { return first(std::string(40, 'x').c_str(), Guard(c)) + std::max(c + 1, c + 2); }
// A temporary that one arm makes by a call and the other of a constant, in a loop.
static std::vector<std::string> split(const std::string &s) { std::vector<std::string> v; v.push_back(s); return v; }
static int made_in_arm(int n) {
  std::vector<std::vector<std::string>> all;
  std::string s = "a";
  for (int i = 0; i < n; i++) all.push_back(i % 2 ? split(s) : std::vector<std::string>());
  return (int)all.size() + (int)all[1].size();
}
static int owner_ends() { const char *p; int r; { std::string z = "zz"; p = z.c_str(); r = p[0]; } p = "n"; return r + p[0]; }
// A buffer declared after a loop that sets the flag its uses are under.
static int flagged(const char *f) {
  int rest = 0;
  for (; *f; f++) if (*f == '*') rest = 1;
  if (f[-1] == '*') {
    char msg[40], what[8];
    if (rest) snprintf(what, sizeof what, "%d+", 4);
    else snprintf(what, sizeof what, "%d", 4);
    snprintf(msg, sizeof msg, "%s", what);
    return msg[1];
  }
  return 0;
}

// A local of over 4096 bytes or a volatile one is not followed; the rest of the function is checked.
static int large(int n) {
  char buf[8192];
  int *p = &n;
  snprintf(buf, sizeof buf, "%d", *p);
  for (int i = 0; i < 2; i++) {
    int table[2000];
    table[i] = n;
    n += table[i];
  }
  volatile int seen = n;
  seen = seen + 1;
  return seen > n ? buf[0] : 0;
}

// The end of an inner handler ends the inner exception, not the one that the outer handler holds.
static int in_handler(int n) {
  try {
    if (n) throw std::string("outer");
  } catch (std::string &t) {
    try {
      throw 3;
    } catch (int &) {
      n += 1;
    }
    return n + (int)t.size();
  }
  return 0;
}

int main() {
  int bad = 0;
  bad += flagged("a*") != '+';
  bad += made_in_arm(3) != 4;
  bad += stubbed() != 6;
  bad += temporaries(1) != 'x' + 4;
  bad += owner_ends() != 'z' + 'n';
  bad += out_param() != 5;
  bad += out_through_copy() != 5;
  bad += linked() != 2;
  bad += repointed() != 7;
  bad += through_result() != 4;
  bad += kept_and_set() != 9;
  bad += null_or_inside({1, 2, 1}) != 3;
  bad += nodes() != 3;
  bad += roomy() != 1;
  bad += two_iterators() != 8;
  bad += short_circuit() != 1;
  bad += streamed() != 15;
  bad += padded() != 4;
  bad += !named("x");
  bad += in_condition(1) != 1 || in_condition(0) != 0;
  bad += emplaced({{1, 2.0}, {1, 3.0}, {2, 1.0}}) != 2;
  bad += bits() != 11;
  bad += sum(3, 1, 2, 3) != 6;
  bad += in_handler(1) != 7;
  bad += large(7) != '7';
  if (bad) printf("bad %d\n", bad);
  return bad;
}
