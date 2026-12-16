// EXIT: 1
// DIAG: inactive-loan
// An element reference outlives its vector.
#include <vector>
int main() {
  int *p;
  {
    std::vector<int> v;
    v.push_back(1);
    v.push_back(2);
    p = &v[1];
  }
  return *p;
}
