// A pointer to a vector element used after push_back, which may move the elements.
#include <vector>
int main() {
  std::vector<int> xs;
  xs.push_back(1);
  int *p = &xs[0];
  xs.push_back(2);
  return *p == 1 ? 0 : 1;
}
