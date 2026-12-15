// EXIT: 0
// A range-based for over a vector, const and not, and explicit iterator loops, through the iterator contracts of
// scripts/pathb-containers.effects: begin()/end(), operator*, ++ (prefix and postfix), ==, +, - and operator[].
#include <vector>
static int sum(const std::vector<int> &xs) {
  int s = 0;
  for (int x : xs) s += x;
  for (auto it = xs.cbegin(); it != xs.cend(); it++) s += *it;
  return s;
}
static int bump(std::vector<int> &xs) {
  for (int &x : xs) x += 1;
  auto b = xs.begin();
  return b[0] + *(b + 1) + (int)(xs.end() - xs.begin());
}
int main() {
  std::vector<int> xs;
  xs.push_back(1);
  xs.push_back(2);
  for (int &x : xs) x *= 2;
  int r = bump(xs);
  return sum(xs) + r == 22 ? 0 : 1;
}
