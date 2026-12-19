// EXIT: 3
// DIAG: refused: range end is not tied to its begin
// The range is two pointer parameters: nothing ties the end to the beginning.
#include <vector>
static long f(const long *b, const long *e) { std::vector<long> v(b, e); return v.size(); }
int main() { long a[4]={1,2,3,4}; long c[4]={0}; return f(a, c + 3) > 1000; }
