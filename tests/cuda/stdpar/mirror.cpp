// par_unseq on a processor (scripts/stdpar-build.rb --target=cpu or hexagon): what the host and the device see of each other's
// writes. On a DSP the large allocations have a copy there, which the launches and the host's reads and writes keep up to date;
// a loop that points to other host memory is the host's.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <execution>
#include <numeric>
#include <vector>

int main() {
  const size_t n = 200000;
  int wrong = 0;
  std::vector<int> a(n), b(n), c(n);
  for (size_t i = 0; i < n; i++) a[i] = (int)i, b[i] = (int)(3 * i);
  const auto par = std::execution::par_unseq;

  // two launches in a row: the second reads what the first wrote, and the host reads the result
  std::transform(par, a.begin(), a.end(), b.begin(), c.begin(), [](int x, int y) { return x + y; });
  std::transform(par, c.begin(), c.end(), c.begin(), [](int x) { return x * 2; });
  for (size_t i = 0; i < n; i += 997) wrong += c[i] != (int)(8 * i);

  // the host writes one element of an input and one of the output between launches
  a[5] = 1000;
  c[7] = -1;
  std::transform(par, a.begin(), a.end(), c.begin(), c.begin(), [](int x, int y) { return x + y; });
  wrong += c[5] != 1000 + 40;
  wrong += c[7] != 7 - 1;
  wrong += c[n - 1] != (int)(9 * (n - 1));
  wrong += b[11] != 33;   // an input that no loop wrote, read after the launches

  // a reduction, twice: its partial results come back each time
  const long long s1 = std::transform_reduce(par, a.begin(), a.end(), 0LL, std::plus<>(), [](int x) { return (long long)x; });
  a[5] = 5;
  const long long s2 = std::reduce(par, a.begin(), a.end(), 0LL);
  wrong += s2 != (long long)n * (n - 1) / 2;
  wrong += s1 != s2 + 995;

  // a body with a pointer to a small array of the host's stack: the same result, wherever it runs
  int weight[4] = {1, 2, 3, 4};
  const int *w = weight;
  std::for_each(par, c.begin(), c.end(), [w](int &x) { x = x * w[2] + w[0]; });
  wrong += c[n - 1] != (int)(9 * (n - 1)) * 3 + 1;

  // pointers kept in device-readable memory: an array of rows
  std::vector<int *> rows(100000);
  for (size_t i = 0; i < rows.size(); i++) rows[i] = &a[i];
  std::vector<int> got(rows.size());
  std::transform(par, rows.begin(), rows.end(), got.begin(), [](const int *p) { return *p + 1; });
  for (size_t i = 0; i < got.size(); i += 991) wrong += got[i] != (int)i + 1;

  // memory that is freed and allocated again
  for (int round = 0; round < 3; round++) {
    std::vector<int16_t> p(70000 + 4096 * round, (int16_t)round), q(p.size());
    std::transform(par, p.begin(), p.end(), q.begin(), [](int16_t x) { return (int16_t)(x + 100); });
    wrong += q[q.size() - 1] != 100 + round;
  }
  std::printf("stdpar mirror: %d wrong\n", wrong);
  return wrong != 0;
}
