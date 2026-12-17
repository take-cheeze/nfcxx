// EXIT: 0
// count, max_element, min_element, remove, unique, iota, lower_bound, upper_bound and binary_search over a vector's or a string's scalar
// elements: both ends come from one container and only built-in operations run on the elements.
#include <algorithm>
#include <numeric>
#include <string>
#include <vector>
static int f(std::vector<int> &v, const std::vector<double> &d, std::string &s) {
  std::iota(v.begin(), v.end(), 0);
  std::sort(v.begin(), v.end());
  v.erase(std::unique(v.begin(), v.end()), v.end());
  v.erase(std::remove(v.begin(), v.end(), 3), v.end());
  int n = (int)std::count(v.begin(), v.end(), 1) + *std::max_element(v.begin(), v.end()) + *std::min_element(v.begin(), v.end());
  n += *std::lower_bound(v.begin(), v.end(), 2) + *std::upper_bound(v.begin(), v.end(), 2) + (int)std::binary_search(v.begin(), v.end(), 5);
  n += (int)*std::max_element(d.begin(), d.end()) + (int)std::count(s.begin(), s.end(), 'x');
  return n;
}
int main() {
  std::vector<int> v(8);
  std::vector<double> d(3, 1.5);
  std::string s("xyx");
  return f(v, d, s);
}
