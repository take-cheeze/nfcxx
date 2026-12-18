// EXIT: 3
// DIAG: refused: range end is not tied to its begin
// The range is over a vector's buffer with an end of unknown extent.
#include <vector>
static long f() {
  std::vector<long> s{1,2,3};
  const long *p = s.data();
  std::vector<long> v(p, p + 100);   // reads far past the heap buffer
  return v.size();
}
int main() { return f() > 1000; }
