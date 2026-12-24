// See dv.h. The argument is a shared library with another Fn.
#include "dv.h"
#include <cstdio>
#include <dlfcn.h>
static long sum(const Fn *f) { long s = 0; for (long i = 0; i < 10; i++) s += f->at(i); return s; }
static int guarded(Boom *b, int x) { try { return b->go(x); } catch (int e) { return -e; } }
int main(int, char **argv) {
  Fn *f = make_fn(3);
  printf("fn %ld\n", sum(f));
  delete f;
  for (int i = 0; i < 3; i++) { A *a = make_a(i); printf("a %d\n", a->f(7)); }
  for (int i = 0; i < 2; i++) { B *b = make_b(i); printf("b %d %d %d\n", b->g(), b->self()->b, b->only(6)); }
  D *d = make_d();
  Big q = d->big({1, 2, 3});
  printf("d %d %d %d %g %g\n", d->g(), d->f(1), d->self()->a, q.x, q.z);
  printf("v %d %d\n", make_v()->f(2), make_v()->v(1, 2));
  printf("t %d\n", make_t()->t(8));
  printf("boom %d %d\n", guarded(make_boom(), 2), guarded(make_boom(), 9));
  void *lib = dlopen(argv[1], RTLD_NOW);
  Fn *(*make)() = lib ? (Fn * (*)()) dlsym(lib, "make_plugin") : nullptr;
  if (!make) return 1;
  printf("plugin %ld\n", make()->at(7));
}
