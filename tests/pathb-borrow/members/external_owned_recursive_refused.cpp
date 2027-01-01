// A function that calls itself passes `g` on to fprintf only where it stands, but hands it to its own second argument, which it
// keeps: the self call hides that, so neither argument is `(passed K ...)`. `w.e` would be read after `a` freed it.
// EXIT: 3
// DIAG: refused: external-only call argument that the callee may keep names memory a place owns
// ALL: 3
#include <cstdio>
#include <string>
struct W { [[nfcxx::external]] const char *e; };
void keep(W &w, const char *h) { w.e = h; }
void set(W &w, const char *g, const char *h, int n) {
  if (n) {
    set(w, h, g, n - 1);
  } else {
    fprintf(stderr, g);
    keep(w, h);
  }
}
int main() {
  W w{};
  { std::string a("hello, a string that is long enough for the heap"); set(w, a.data(), "x", 1); }
  return w.e[0];
}
