// The same moves where the elements are still alive.
#include <optional>
#include <utility>
#include <vector>
typedef std::vector<int> V;
int kept() { V v{1, 2}; int *p = &v[0]; std::optional<V> o(std::move(v)); return *p; }
int moved_out() { V v{1, 2}; int *p = &v[0]; V w; { std::optional<V> o(std::move(v)); w = std::move(*o); } return *p; }
int copied() { V v{1, 2}; int *p; { std::optional<V> o{v}; p = &v[0]; } return *p; }
int reset_after() { V v{1, 2}; int *p = &v[0]; std::optional<V> o(std::move(v)); int r = *p; o.reset(); return r; }
// (growing a vector of vectors moves the vectors, and their elements stay)
int nest_grown() { std::vector<V> all; V v{1, 2}; int *p = &v[0]; all.push_back(std::move(v)); all.push_back(V{3}); all.push_back(V{4}); return *p; }
int nest_moved_out() { std::vector<V> all; V v{1, 2}; int *p = &v[0]; all.push_back(std::move(v)); V w = std::move(all[0]); all.clear(); return *p; }
int main() { return kept() + moved_out() + copied() + reset_after() + nest_grown() + nest_moved_out() - 6; }
