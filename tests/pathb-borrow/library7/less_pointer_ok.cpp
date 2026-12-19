// EXIT: 0
// std::less<T *> orders two pointer values: it reads neither object.
#include <functional>
static int f(const char *p, int *q) {
  int x = 0;
  char b[2] = {'a', 0};
  return (int)std::less<const char *>()(p, b) + (int)std::less<int *>()(q, &x);
}
int main(int argc, char **argv) {
  int y = argc;
  return f(argv[0], &y);
}
