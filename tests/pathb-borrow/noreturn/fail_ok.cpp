// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A [[noreturn]] helper that throws ends the path: the aggregate result is initialized on every path that returns.
#include <stdexcept>
#include <string>
struct Jv { int a; int b; };
[[noreturn]] void fail(const std::string &what) { throw std::runtime_error(what); }
Jv make(int k) {
  switch (k) {
  case 0: return Jv{1, 2};
  case 1: return Jv{3, 4};
  }
  fail("unknown");
}
int use(int k) { Jv j = make(k); return j.a + j.b; }
