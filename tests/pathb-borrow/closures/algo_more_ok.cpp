// EXIT: 0
// DIAG: ok: local lifetime checks passed
// stable_sort, transform, remove_if, max_element, accumulate, find_if_not, partition, replace_if and copy_if with closures that capture by reference.
#include <algorithm>
#include <numeric>
#include <string>
#include <vector>
int main() {
  std::vector<int> v, o;
  v.push_back(3);
  o.resize(1);
  int k = 2;
  std::stable_sort(v.begin(), v.end(), [&](int a, int b) { return a % k < b % k; });
  std::transform(v.begin(), v.end(), o.begin(), [&](int a) { return a + k; });
  v.erase(std::remove_if(v.begin(), v.end(), [&](int a) { return a == k; }), v.end());
  int s = std::accumulate(v.begin(), v.end(), 0, [&](int a, int b) { return a + b * k; });
  s += *std::max_element(v.begin(), v.end(), [&](int a, int b) { return a % k < b % k; });
  s += *std::find_if_not(v.begin(), v.end(), [&](int a) { return a == k; });
  std::partition(v.begin(), v.end(), [&](int a) { return a == k; });
  std::replace_if(v.begin(), v.end(), [&](int a) { return a == k; }, 0);
  std::copy_if(v.begin(), v.end(), o.begin(), [&](int a) { return a == k; });
  std::vector<std::string> ss;
  std::sort(ss.begin(), ss.end(), [&](const std::string &a, const std::string &b) { return a.size() + k < b.size(); });
  return s;
}
