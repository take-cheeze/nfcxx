// stdexec on a device (lib/stdpar/nfcxx_stdexec.hpp): the bulk algorithms of work that runs on nfcxx_stdexec::device_scheduler
// are kernels; the results are the host's. Needs stdexec's headers (the test's script skips without them).
#include <nfcxx_stdexec.hpp>

#include <cstdint>
#include <cstdio>
#include <numeric>
#include <vector>

int main() {
  const std::size_t n = 150000;
  int wrong = 0;
  nfcxx_stdexec::device_scheduler dev;
  std::vector<int> a(n), b(n), c(n);
  std::iota(a.begin(), a.end(), 0);
  int *ap = a.data(), *bp = b.data(), *cp = c.data();

  // a chain of loops, each a kernel, then the host reads
  auto chain = stdexec::schedule(dev)
             | stdexec::bulk(stdexec::par_unseq, n, [ap, bp](std::size_t i) { bp[i] = 2 * ap[i]; })
             | stdexec::bulk(stdexec::par, n, [ap, bp, cp](std::size_t i) { cp[i] = ap[i] + bp[i]; })
             | stdexec::then([cp, n] { return cp[n - 1]; });
  auto [last] = stdexec::sync_wait(std::move(chain)).value();
  wrong += last != 3 * (int)(n - 1);
  for (std::size_t i = 0; i < n; i += 991) wrong += c[i] != 3 * (int)i;

  // a chunked loop: the function takes a range of indices
  stdexec::sync_wait(stdexec::schedule(dev) | stdexec::bulk_chunked(stdexec::par, n, [cp](std::size_t from, std::size_t to) {
                       for (std::size_t i = from; i < to; i++) cp[i] += 1;
                     }));
  wrong += c[0] != 1 || c[n - 1] != 3 * (int)(n - 1) + 1;

  // an int shape, and a loop that is sequential by its policy (the host's, in order)
  int order = 0;
  int *op = &order;
  stdexec::sync_wait(stdexec::schedule(dev) | stdexec::bulk(stdexec::par, 1000, [bp](int i) { bp[i] = -i; })
                     | stdexec::bulk(stdexec::seq, 1000, [op](int i) { *op = *op * 3 + i; }));
  int want = 0;
  for (int i = 0; i < 1000; i++) want = want * 3 + i;
  wrong += b[999] != -999 || b[1000] != 2000 || order != want;

  // values from the work before: the loop takes them by reference and they go on
  auto with = stdexec::just(std::vector<int>(64, 1), 5) | stdexec::continues_on(dev)
            | stdexec::bulk(stdexec::par, 64, [](int i, std::vector<int> &v, int &k) { v[i] += i * k; })
            | stdexec::then([](std::vector<int> v, int k) { return v[63] + k; });
  auto [sum] = stdexec::sync_wait(std::move(with)).value();
  wrong += sum != 1 + 63 * 5 + 5;

  // work that is moved to the device, and two pieces of work at once
  auto moved = stdexec::starts_on(dev, stdexec::just() | stdexec::bulk(stdexec::par, n, [ap](std::size_t i) { ap[i] += 7; }));
  auto other = stdexec::schedule(dev) | stdexec::bulk(stdexec::par, n, [bp](std::size_t i) { bp[i] = 11; });
  stdexec::sync_wait(stdexec::when_all(std::move(moved), std::move(other)));
  wrong += a[n - 1] != (int)(n - 1) + 7 || b[n / 2] != 11;

  std::printf("stdpar exec: %d wrong\n", wrong);
  return wrong != 0;
}
