// EXIT: 1
// DIAG: uninitialized: j
// A helper that may throw but also returns does not end the path: fill leaves the output unwritten there, so its caller reads it uninitialized.
#include <stdexcept>
#include <string>
struct Jv { int a; int b; };
void warn(int n) { if (n > 100) throw std::runtime_error("big"); }
void fill(int k, Jv *out) {
  if (k == 0) { out->a = 1; out->b = 2; return; }
  warn(k);
}
int use(int k) { Jv j; fill(k, &j); return j.a + j.b; }
