// EXIT: 1
// DIAG: loan-conflict
// The helper's std::function writes its out parameter: the summary says write, so the caller's element reference conflicts.
#include <functional>
#include <vector>
static void fill(std::vector<int> &out, int n) {
  std::function<void(int)> f = [&](int i) { out.push_back(i); };
  for (int i = 0; i < n; i++) f(i);
}
int main() {
  std::vector<int> v;
  v.push_back(0);
  int &r = v[0];
  fill(v, 3);
  return r;
}
