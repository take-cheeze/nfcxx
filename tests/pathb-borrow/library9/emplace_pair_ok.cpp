// EXIT: 0
// vector<std::pair<A, B>>::emplace_back(a, b) with scalar and string-literal arguments (A, B scalars that are not pointers, strings or plain structs).
#include <string>
#include <utility>
#include <vector>
static void add(std::vector<std::pair<int, std::string>> &v, int k) {
  v.emplace_back(1, "x");
  v.emplace_back(k, "yy");
  v.emplace_back(k + 1, "");
}
static void add2(std::vector<std::pair<int, long>> &v, int a, long b) {
  v.emplace_back(a, b);
  const int c = 3;
  v.emplace_back(c, 4L);
}
int main() {
  std::vector<std::pair<int, std::string>> v;
  add(v, 2);
  std::vector<std::pair<int, long>> w;
  add2(w, 1, 2);
  return (int)(v.size() + w.size()) == 5 ? 0 : 1;
}
