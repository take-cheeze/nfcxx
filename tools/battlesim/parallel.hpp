// parallel(n, f): f(0) .. f(n - 1) on all cores. The result does not depend on the number of cores as long as f(i) takes its seed from i.
#pragma once
#include <atomic>
#include <thread>
#include <vector>

namespace battlesim {
template <class F>
void parallel(int n, F f) {
  std::atomic<int> next{0};
  std::vector<std::thread> pool;
  for (unsigned t = std::max(1u, std::thread::hardware_concurrency()); t-- > 0;)
    pool.emplace_back([&] { for (int i; (i = next++) < n;) f(i); });
  for (auto& t : pool) t.join();
}
}  // namespace battlesim
