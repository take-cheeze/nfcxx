// EXIT: 1
// DIAG: loan-conflict
// A reference to an inner vector is stale once the outer vector grows.
#include <utility>
#include <vector>
static int f() {
  std::vector<std::vector<unsigned>> vv;
  std::vector<unsigned> t;
  vv.push_back(std::move(t));
  std::vector<unsigned> &r = vv[0];
  std::vector<unsigned> t2;
  vv.push_back(std::move(t2));
  return (int)r.size();
}
int main() { return f(); }
