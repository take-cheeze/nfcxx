// A reference into a vector that grew, in a function with calls that the checker knows nothing of.
#include <vector>
int g(int);
int main() {
  std::vector<int> v(3, g(1));
  int &r = v[0];
  v.push_back(g(2));
  return r;
}
