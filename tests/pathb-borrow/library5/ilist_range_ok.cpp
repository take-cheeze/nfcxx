// EXIT: 0
// A vector built from an initializer_list or from a range of pointers copies its elements into storage it owns: for scalars, plain
// structs and std::string (the copies hold no local address) the constructor, _M_range_initialize and the uninitialized copies it
// calls have contracts (scripts/pathb-containers.effects, "Fifth batch").
#include <string>
#include <vector>
struct Pair { int a; int b; };
static int f() {
  std::vector<long> v{1, 2, 3};
  std::vector<Pair> w{{1, 2}, {3, 4}};
  const long a[3] = {4, 5, 6};
  std::vector<long> r(a, a + 2);
  const Pair c[3] = {{1, 2}, {3, 4}, {5, 6}};
  std::vector<Pair> u(c, c + 2);
  return (int)(v.size() + w.size() + r.size() + u.size());
}
int main() { return f() > 100; }
