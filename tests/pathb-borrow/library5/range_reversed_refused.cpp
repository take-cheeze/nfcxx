// EXIT: 3
// DIAG: refused: range end is not tied to its begin
// The end of the range is before its beginning.
#include <vector>
static long f() {
  long a[4] = {1,2,3,4};
  std::vector<long> v(a + 3, a + 1);   // reversed range
  return v.size();
}
int main() { return f() > 100; }
