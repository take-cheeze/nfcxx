// EXIT: 0
// std::sort, reverse, fill, find, accumulate and copy over vector iterators (no comparator or predicate).
#include <algorithm>
#include <numeric>
#include <string>
#include <vector>
static int run(std::vector<int> &v, std::vector<int> &w, std::vector<std::string> &names) {
  std::sort(v.begin(), v.end());
  std::reverse(v.begin(), v.end());
  std::fill(w.begin(), w.end(), 0);
  std::vector<int>::iterator it = std::find(v.begin(), v.end(), 3);
  int hit = it == v.end() ? 0 : *it;
  std::copy(v.begin(), v.end(), w.begin());
  std::sort(names.begin(), names.end());
  std::vector<std::string>::iterator at = std::find(names.begin(), names.end(), std::string("b"));
  return hit + std::accumulate(v.begin(), v.end(), 0) + (at == names.end() ? 0 : 1);
}
int main() {
  std::vector<int> v, w;
  std::vector<std::string> names;
  v.push_back(3);
  v.push_back(1);
  w.resize(2);
  names.push_back("b");
  return run(v, w, names) > 100 ? 1 : 0;
}
