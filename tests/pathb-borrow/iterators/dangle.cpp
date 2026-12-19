// EXIT: 1
// DIAG: main: inactive-loan: &_ZNSt6vectorIiSaIiEE5beginEv#1
// An iterator dereferenced after its vector's scope ends.
#include <vector>
int main() {
  std::vector<int>::iterator it;
  {
    std::vector<int> xs;
    xs.push_back(1);
    it = xs.begin();
  }
  return *it;
}
