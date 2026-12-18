// EXIT: 1
// DIAG: use-after-scope
// A pointer to an object that ended is compared: the place must be live at the call.
#include <functional>
static int f(int *q) {
  int *p;
  {
    int x = 0;
    p = &x;
  }
  return (int)std::less<int *>()(p, q);
}
int main(int argc, char **) {
  int y = argc;
  return f(&y);
}
