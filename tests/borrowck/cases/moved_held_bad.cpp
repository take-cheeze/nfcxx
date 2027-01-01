// A vector moved into a std::optional, or pushed into a vector of vectors, takes its elements with it: a pointer to one dies
// where the new owner destroys what it holds.
#include <optional>
#include <utility>
#include <vector>
typedef std::vector<int> V;
int by_constructor() { V v{1, 2}; int *p = &v[0]; { std::optional<V> o(std::move(v)); } return *p; }
int by_assignment() { V v{1, 2}; int *p = &v[0]; { std::optional<V> o; o = std::move(v); } return *p; }
int reset() { V v{1, 2}; int *p = &v[0]; std::optional<V> o(std::move(v)); o.reset(); return *p; }
int emptied() { V v{1, 2}; int *p = &v[0]; std::optional<V> o(std::move(v)); o = std::nullopt; return *p; }
int nest_cleared() { std::vector<V> all; V v{1, 2}; int *p = &v[0]; all.push_back(std::move(v)); all.push_back(V{3}); all.clear(); return *p; }
int nest_ended() { V v{1, 2}; int *p = &v[0]; { std::vector<V> all; all.push_back(std::move(v)); } return *p; }
int main() { return by_constructor() + by_assignment() + reset() + emptied() + nest_cleared() + nest_ended(); }
