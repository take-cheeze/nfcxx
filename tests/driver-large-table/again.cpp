// A constexpr member defined again outside its class with the type of an instance (C++11 needs the definition; dragonbox in yaml-cpp has it).
// The member's own type says array<int, hi - lo + 1>.
typedef decltype(sizeof 0) size;
template <class T, size N> struct array { T d[N]; };
struct F {};
template <class F, class D = void> struct Table;
template <class D> struct Table<F, D> {
  static constexpr int lo = -1, hi = 1;
  static constexpr array<int, size(hi - lo + 1)> cache = {{1, 2, 3}};
};
template <class D> constexpr decltype(Table<F>::cache) Table<F, D>::cache;
int main() {
  int n = 0;
  for (const int &x : Table<F>::cache.d) n += x;
  return n;
}
