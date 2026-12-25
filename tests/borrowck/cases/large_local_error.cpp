// A dangling pointer next to a local that is too large to follow.
#include <cstdio>
__attribute__((noinline)) static int f(int n) {
  char buf[8192];
  int *p;
  {
    int inner = n;
    p = &inner;
  }
  snprintf(buf, sizeof buf, "%d", n);
  return *p + buf[0];
}
int main() { return f(1) & 0; }
