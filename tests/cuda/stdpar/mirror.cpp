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

  // pointers kept in device-readable memory to small objects of the host, which a DSP has no copy of: the host's loop
  std::vector<int> small[8];
  for (int k = 0; k < 8; k++) small[k].assign(16, 100 * k);
  std::vector<const int *> far(100000);
  for (size_t i = 0; i < far.size(); i++) far[i] = small[i % 8].data() + i % 16;
  std::transform(par, far.begin(), far.end(), got.begin(), [](const int *p) { return *p + 2; });
  for (size_t i = 0; i < got.size(); i += 991) wrong += got[i] != 100 * (int)(i % 8) + 2;
  // and after the host made them point into device-readable memory again
  for (size_t i = 0; i < far.size(); i++) far[i] = &a[i];
  std::transform(par, far.begin(), far.end(), got.begin(), [](const int *p) { return *p + 3; });
  for (size_t i = 0; i < got.size(); i += 991) wrong += got[i] != (int)i + 3;

  // a body with unused bytes between its members, which hold whatever was there before
  {
    const float scale = 0.5f;
    const short add = 3;
    const int *ap = a.data();
    float *out = new float[n];
    std::for_each_n(par, out, n, [scale, ap, add, out](float &v) { v = scale * (float)ap[&v - out] + add; });
    for (size_t i = 0; i < n; i += 997) wrong += out[i] != 0.5f * (float)a[i] + 3;
    delete[] out;
  }

  // memory that is freed and allocated again
  for (int round = 0; round < 3; round++) {
    std::vector<int16_t> p(70000 + 4096 * round, (int16_t)round), q(p.size());
    std::transform(par, p.begin(), p.end(), q.begin(), [](int16_t x) { return (int16_t)(x + 100); });
    wrong += q[q.size() - 1] != 100 + round;
  }
  std::printf("stdpar mirror: %d wrong\n", wrong);
  return wrong != 0;
}
