// Two translation units with lambdas of file-local functions: each must run its own kernel, though their names can agree.
#include <algorithm>
#include <cstdio>
#include <execution>
#include <vector>
void other(int *p, int n);
static void fill(int *p, int n) { std::for_each_n(std::execution::par_unseq, p, n, [](int &x) { x = 1; }); }
int main() {
  std::vector<int> a(1000), b(1000);
  fill(a.data(), 1000);
  other(b.data(), 1000);
  const int wrong = (a[999] != 1) + (b[999] != 2);
  std::printf("stdpar units: %d wrong (%d %d)\n", wrong, a[999], b[999]);
  return wrong != 0;
}
