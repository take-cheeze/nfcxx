// EXIT: 1
// DIAG: use-after-scope
// The address of an object that ended is not printed: the place must be live at the call.
#include <sstream>
static int f(std::ostream &o) {
  const void *p;
  {
    int x = 1;
    p = &x;
  }
  o << p;
  return 0;
}
int main() {
  std::ostringstream os;
  return f(os);
}
