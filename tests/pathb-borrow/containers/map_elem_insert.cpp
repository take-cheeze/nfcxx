// EXIT: 1
// DIAG: loan-conflict
// A reference to a mapped value used after insert() through another loan of the map.
#include <map>
int main() {
  std::map<int, int> m;
  int &r = m[1];
  m.insert({2, 3});
  return r;
}
