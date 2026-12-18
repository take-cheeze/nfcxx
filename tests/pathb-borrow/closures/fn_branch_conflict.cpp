// EXIT: 1
// DIAG: loan-conflict
// The function is assigned on one path only: the places it holds are those of either.
#include <functional>
#include <vector>
int main(int argc, char **) {
  std::vector<int> v;
  v.push_back(1);
  std::function<void()> f;
  if (argc > 1) f = [&] { v.push_back(2); };
  int &r = v[0];
  f();
  return r;
}
