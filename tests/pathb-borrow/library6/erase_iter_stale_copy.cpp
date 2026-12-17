// EXIT: 1
// DIAG: inactive-loan
// A copy of the erased iterator that is used afterwards points to an erased node: its loan ended at the call.
#include <map>
static int f() {
  std::map<int, int> m;
  m[1] = 1;
  auto it = m.find(1);
  auto copy = it;
  m.erase(it);
  return copy->second;
}
int main() { return f(); }
