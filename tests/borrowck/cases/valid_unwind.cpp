// Objects around a try that a return leaves, and const temporaries that a landing pad destroys: nothing may be reported.
#include <set>
#include <stdexcept>
#include <string>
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
int main() {
  if (guarded([] { return std::string("r"); }) != "r" || said != "xxx") return 1;
  try {
    guarded([]() -> std::string { throw std::runtime_error("t"); });
    return 2;
  } catch (const std::logic_error &) {
  }
  if (said != "xxxxxx") return 3;
  return each({"a", "b", "c"}) == 3 && said == "xxxxxxbad<c" ? 0 : 4;
}
