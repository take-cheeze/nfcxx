// The same object with every member initialized by its constructor: the constructor is an init, and the call is accepted.
// EXIT: 0
// DIAG: ok: local lifetime checks passed
#include <vector>
struct Meta { std::vector<int> v; long n = 0; };
int make() {
  Meta m;
  m.n = 1;
  return 0;
}
int main() { return make(); }
