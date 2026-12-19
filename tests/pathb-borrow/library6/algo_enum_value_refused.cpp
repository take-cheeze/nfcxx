// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// The element is an int but the value is an enum with a program-defined comparison against int.
#include <algorithm>
#include <vector>
enum E { A, B };
static bool operator==(int, E) { return false; }
static int f(std::vector<int> &v) { return (int)std::count(v.begin(), v.end(), B); }
int main() { std::vector<int> v(3); return f(v); }
