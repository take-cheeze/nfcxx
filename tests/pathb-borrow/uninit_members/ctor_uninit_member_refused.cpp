// An object with a destructor and a scalar member its constructor leaves alone: the constructor and destructor summaries
// are `write` (not every byte is initialized), which must not read as a read of the uninitialized member. The call is refused.
// EXIT: 3
// DIAG: constructor or destructor call on an object with uninitialized members
#include <vector>
struct Meta { std::vector<int> v; long n; };
int make() {
  Meta m;
  m.n = 1;
  return 0;
}
int main() { return make(); }
