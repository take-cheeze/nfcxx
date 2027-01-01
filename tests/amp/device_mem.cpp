// Data in device memory: more than one block of it, many sources made and freed, arrays captured by reference, and the
// copies to and from the host. The values are checked on the host.
#include <amp.h>
#include <cstdio>
#include <memory>
#include <vector>
using namespace concurrency;

static int wrong = 0;
static void expect(bool ok, const char *what) {
  if (!ok && wrong++ < 10) std::printf("device_mem: %s\n", what);
}

int main() {
  // larger than a block (64 MB), and larger than the staging piece (16 MB)
  const int big = 24 << 20;
  std::vector<int> data(big);
  for (int i = 0; i < big; i++) data[i] = i;
  {
    array_view<int, 1> v(big, data);
    parallel_for_each(v.extent, [=](index<1> i) restrict(amp) { v[i] += 3; });
    v.synchronize();
    int bad = 0;
    for (int i = 0; i < big; i++) bad += data[i] != i + 3;
    expect(!bad, "a large view");
    data[5] = 100;
    v.refresh();
    parallel_for_each(v.extent, [=](index<1> i) restrict(amp) { v[i] += 1; });
    expect(v[5] == 101 && v[big - 1] == big + 3, "after refresh");
  }
  // many sources of mixed sizes, some freed while others live: each keeps its own data
  std::vector<std::unique_ptr<array<int, 1>>> arrays;
  for (int k = 0; k < 64; k++) {
    const int n = 1 + (k % 7) * 1000;
    std::vector<int> init(n, k);
    arrays.push_back(std::make_unique<array<int, 1>>(n, init.begin()));
    array<int, 1> &a = *arrays.back();
    parallel_for_each(a.extent, [&](index<1> i) restrict(amp) { a[i] = a[i] * 2 + i[0]; });
    if (k % 3 == 2) arrays[k - 1].reset();
  }
  for (int k = 0; k < 64; k++) {
    if (!arrays[k]) continue;
    std::vector<int> got = *arrays[k];
    int bad = 0;
    for (size_t i = 0; i < got.size(); i++) bad += got[i] != 2 * k + (int)i;
    expect(!bad, "one of many arrays");
  }
  // two arrays by reference in one kernel: a copy of each object for the launch
  array<int, 1> x(1000), y(1000);
  parallel_for_each(x.extent, [&](index<1> i) restrict(amp) { x[i] = i[0]; });
  for (int k = 0; k < 50; k++) parallel_for_each(x.extent, [&](index<1> i) restrict(amp) { y[i] = y[i] + x[i]; });
  std::vector<int> sum = y;
  expect(sum[999] == 50 * 999 && sum[1] == 50, "arrays by reference");
  std::printf("device_mem %s\n", wrong ? "FAIL" : "ok");
  return wrong != 0;
}
