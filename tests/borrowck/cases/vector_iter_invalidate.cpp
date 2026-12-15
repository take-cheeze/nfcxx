// push_back inside a range-based for over the same vector, which may move the elements the loop's iterators point into.
#include <vector>
int main() {
  std::vector<int> xs;
  xs.push_back(1);
  int s = 0;
  for (int x : xs) {
    xs.push_back(x);
    s += x;
  }
  return s;
}
