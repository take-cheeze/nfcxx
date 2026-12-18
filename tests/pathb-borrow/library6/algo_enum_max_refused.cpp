// EXIT: 3
// DIAG: refused: calls require lifetime/effect contracts
#include <algorithm>
#include <vector>
enum E { A, B };
static std::vector<E> G(4, A);
static bool operator<(E, E) { G.clear(); G.shrink_to_fit(); return false; }
static int f(std::vector<E> &v) { return (int)*std::max_element(v.begin(), v.end()); }
int main() { return f(G); }
