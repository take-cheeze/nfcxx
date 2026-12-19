// A range-based for over a std::vector, const and not, and an iterator loop, checked through the iterator contracts of
// scripts/pathb-containers.effects.
#include <vector>
static int sum(const std::vector<int> &xs) {
  int s = 0;
  for (int x : xs) s += x;
  return s;
}
int main() {
  std::vector<int> xs;
  xs.push_back(1);
  xs.push_back(2);
  for (int &x : xs) x += 1;
  int n = 0;
  for (auto it = xs.begin(); it != xs.end(); ++it) n += *it;
  return sum(xs) + n == 10 ? 0 : 1;
}
