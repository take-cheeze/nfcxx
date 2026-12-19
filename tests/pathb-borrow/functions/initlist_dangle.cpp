// EXIT: 1
// DIAG: main: inactive-loan: &_ZNKSt16initializer_listIiE5beginEv#2
// A pointer into a list's backing array used after the list's scope ends.
#include <initializer_list>
int main() {
  const int *p;
  {
    std::initializer_list<int> xs = {1, 2, 3};
    p = xs.begin();
  }
  return *p;
}
