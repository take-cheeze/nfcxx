// A vector moved into a std::optional takes its elements with it: a pointer to one dies when the optional does.
#include <optional>
#include <utility>
#include <vector>
typedef std::vector<int> V;
int by_constructor() { V v{1, 2}; int *p = &v[0]; { std::optional<V> o(std::move(v)); } return *p; }
int by_assignment() { V v{1, 2}; int *p = &v[0]; { std::optional<V> o; o = std::move(v); } return *p; }
int main() { return by_constructor() + by_assignment(); }
