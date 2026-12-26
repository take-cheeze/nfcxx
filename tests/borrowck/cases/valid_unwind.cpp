// Objects around a try that a return leaves, const temporaries that a landing pad destroys or that one arm of ?: makes, and an
// iterator that a loop steps with find(): nothing may be reported.
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>
static std::string said;
static void say(const std::string &s) { said += s; }
static void work(const std::string &s) { if (s == "b") throw std::runtime_error("bad"); }
[[noreturn]] static void raise(const std::exception &e) { throw std::logic_error(e.what()); }
struct In { std::string s; In(int n) : s(n, 'x') {} ~In() { said += s; } };
template <class F> static std::string guarded(F &&f) {
  In run(1);
  In in(2);
  try {
    return f();
  } catch (const std::runtime_error &e) {
    raise(e);
  }
}
static int each(const std::set<std::string> &names) {
  int rc = 0;
  for (auto &n : names) try {
      try {
        work(n);
      } catch (std::exception &e) {
        rc |= 1, say(e.what());
      }
      if (n == "c") rc |= 2, say("<" + n);
    } catch (std::exception &e) {
      rc |= 4, say(std::string("e") + e.what());
    }
  return rc;
}
static std::string sum(int n, const std::string &e) {
  std::string s;
  for (int i = 0; i < n; i++) s += (s.empty() ? "" : "+") + (i == 1 ? e : e + "*");
  return s;
}
static void adds(int n, const std::string &e, std::string &s) {
  for (int i = 0; i < n; i++) s += (i == 1 ? e : e + "*");
}
struct Use { std::vector<int> a, b; };
static Use use(int n) { Use u; u.a.push_back(n); return u; }
static int uses(int n) {
  std::vector<Use> v(n);
  int s = 0;
  for (int i = 0; i < n; i++) v[i] = i == 1 ? Use{} : use(i);
  for (auto &u : v) s += u.a.size();
  return s;
}
static int walk(const std::string &a) {
  std::map<std::string, std::string> m;
  m[a] = "b";
  m["b"] = "c";
  int depth = 0;
  std::string up;
  for (auto s = m.find(a); s != m.end() && depth < 64; s = m.find(s->second), ++depth)
    if (s->second == "d") { up = s->second; break; }
  return depth;
}
static bool none(const std::set<std::string> &a, const std::set<std::string> &b, bool ok) {
  for (const char *const n : {"x", "y"}) ok = ok && a.count(n) == 0 && b.count(n) == 0;
  return ok;
}
int main() {
  if (!none({"a"}, {"b"}, true) || none({"a"}, {"y"}, true)) return 6;
  std::string t;
  adds(3, "e", t);
  if (sum(3, "e") != "e*+e+e*" || t != "e*ee*" || uses(3) != 2 || walk("a") != 2) return 5;
  if (guarded([] { return std::string("r"); }) != "r" || said != "xxx") return 1;
  try {
    guarded([]() -> std::string { throw std::runtime_error("t"); });
    return 2;
  } catch (const std::logic_error &) {
  }
  if (said != "xxxxxx") return 3;
  return each({"a", "b", "c"}) == 3 && said == "xxxxxxbad<c" ? 0 : 4;
}
