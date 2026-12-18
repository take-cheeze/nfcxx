// EXIT: 0
// DIAG: ok: local lifetime checks passed
// Predicates that capture by reference, and a named closure used twice.
#include <algorithm>
#include <vector>
int main() {
  std::vector<int> v;
  v.push_back(3);
  int lim = 2;
  auto big = [&](int x) { return x > lim; };
  long n = std::count_if(v.begin(), v.end(), big);
  bool any = std::any_of(v.begin(), v.end(), big);
  bool all = std::all_of(v.begin(), v.end(), [&](int x) { return x < lim; });
  bool none = std::none_of(v.begin(), v.end(), [&](int x) { return x == lim; });
  return (int)n + any + all + none;
}
