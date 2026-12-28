// The same moves where the elements are still alive.
#include <optional>
#include <utility>
#include <vector>
typedef std::vector<int> V;
int kept() { V v{1, 2}; int *p = &v[0]; std::optional<V> o(std::move(v)); return *p; }
int moved_out() { V v{1, 2}; int *p = &v[0]; V w; { std::optional<V> o(std::move(v)); w = std::move(*o); } return *p; }
int copied() { V v{1, 2}; int *p; { std::optional<V> o{v}; p = &v[0]; } return *p; }
int main() { return kept() + moved_out() + copied() - 3; }
