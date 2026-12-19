// EXIT: 3
// DIAG: refused:
// qsort calls a comparator of the program, which may delete the object.
#include <cstdio>
#include <cstdlib>
struct A;
static A* g_victim;
static int cmp(const void*, const void*);
struct A {
  int v = 7;
  int go(int* xs) {
    auto f = [this] { return v; };
    qsort(xs, 2, sizeof(int), cmp);
    return f();
  }
};
int main() {
  A* a = new A;
  g_victim = a;
  int xs[2] = {2, 1};
  printf("%d\n", a->go(xs));
}
static int cmp(const void* x, const void* y) {
  delete g_victim;
  g_victim = nullptr;
  return *(const int*)x - *(const int*)y;
}
