// EXIT: 3
// DIAG: refused: range is not tied to one object
// begin() + k names an offset the checker does not know: the range is refused (only exactly begin() to end()).
#include <algorithm>
#include <vector>
static int f(std::vector<int> &v, long k) { return (int)std::count(v.begin() + k, v.end(), 1); }
int main() { std::vector<int> v(10, 1); return f(v, 2000); }
