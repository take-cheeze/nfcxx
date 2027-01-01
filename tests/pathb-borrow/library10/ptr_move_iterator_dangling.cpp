// EXIT: 1
// DIAG: main: inactive-loan
// The moved iterator still holds the array's loan: its pointer read after the array's scope is reported.
#include <iterator>
int main() {
  std::move_iterator<int *> it;
  {
    int a[4] = {1, 2, 3, 4};
    it = std::move_iterator<int *>(a);
    ++it;
  }
  return *it.base();
}
