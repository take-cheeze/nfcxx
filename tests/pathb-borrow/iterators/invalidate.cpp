// EXIT: 1
// DIAG: main: loan-conflict: xs (&_ZNSt6vectorIiSaIiEE5beginEv#1)
// push_back inside a range-based for over the same vector: the push may move the elements the iterators point into.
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
