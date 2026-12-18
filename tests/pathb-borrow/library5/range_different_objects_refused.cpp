// EXIT: 3
// DIAG: refused: range end is not tied to its begin
// The beginning and the end of a range name different objects.
#include <vector>
static long f() {
  long a[4] = {1,2,3,4}; long b[4] = {5,6,7,8};
  std::vector<long> v(a, b + 2);   // begin/end of different objects (UB; huge/negative length)
  return v.size();
}
int main() { return f() > 100; }
