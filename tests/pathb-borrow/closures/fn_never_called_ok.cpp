// EXIT: 0
// DIAG: ok: local lifetime checks passed
// A helper builds a function that would grow its parameter and never calls it: the summary reflects the calls made.
#include <functional>
#include <vector>
static void g(std::vector<int> &v, int &e) {
  std::function<void()> f = [&] { v.push_back(1); };
  std::function<void()> h = f;
  (void)h;
  (void)e;
}
int main() {
  std::vector<int> v;
  v.push_back(1);
  g(v, v[0]);
  return 0;
}
