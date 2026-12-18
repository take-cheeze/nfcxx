// EXIT: 1
// DIAG: inactive-loan
// A pointer to an element of a vector built from a range outlives the vector.
#include <vector>
static int f() {
  const long a[2] = {1, 2};
  const long *p;
  {
    std::vector<long> v(a, a + 1);
    p = &v[0];
  }
  return (int)*p;
}
int main() { return f(); }
