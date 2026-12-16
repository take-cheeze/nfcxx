// EXIT: 0
// operator==, operator!= and the ordering operators of std::vector (scalar and std::string elements), and std::string's and
// std::pair's comparisons.
#include <string>
#include <utility>
#include <vector>
static int compare(const std::vector<int> &a, const std::vector<int> &b, const std::string &s, const std::string &t,
                   const std::vector<std::string> &x, const std::vector<std::string> &y) {
  int r = 0;
  if (a == b) r++;
  if (a != b) r++;
  if (a < b) r++;
  if (s == t) r++;
  if (s < t) r++;
  if (s != t) r++;
  if (x == y) r++;
  if (x != y) r++;
  std::pair<int, int> p(1, 2), q(1, 3);
  if (p == q) r++;
  if (p < q) r++;
  return r;
}
int main() {
  std::vector<int> a, b;
  std::vector<std::string> x, y;
  return compare(a, b, "x", "y", x, y) > 100 ? 1 : 0;
}
