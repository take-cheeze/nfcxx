// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
// An enum lowers to an int, but its operator== and operator< can be program code the algorithm calls unseen: only builtin element types.
#include <algorithm>
#include <vector>
enum E { A, B };
static std::vector<E> G(4, A);
static bool operator==(E, E) { G.clear(); return false; }
static int f(std::vector<E> &v) { return (int)std::count(v.begin(), v.end(), B); }
int main() { return f(G); }
