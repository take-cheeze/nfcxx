// EXIT: 1
// DIAG: main: use-after-scope: a
// The moved pointer still names the array: a read through it after the array's scope is reported.
#include <iterator>
int main() {
  const int *p;
  {
    int a[4] = {1, 2, 3, 4};
    p = a;
    std::advance(p, 2);
  }
  return *p;
}
