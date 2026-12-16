// EXIT: 0
// DIAG: ok: local lifetime checks passed
// An output argument is written on every path that returns; the path after the [[noreturn]] call is dead.
#include <stdexcept>
#include <string>
struct Jv { int a; int b; };
[[noreturn]] void fail(const std::string &what) { throw std::runtime_error(what); }
void fill(int k, Jv *out) {
  if (k == 0) { out->a = 1; out->b = 2; return; }
  fail("unknown");
}
int use(int k) { Jv j; fill(k, &j); return j.a + j.b; }
