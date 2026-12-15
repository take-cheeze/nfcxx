// time, strspn/strcspn, the dynamic loader, exit and a function-local static (its guard) have contracts
// (scripts/pathb-libc.effects, scripts/pathb-string.effects): the whole program is checked.
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
static int counter() { static int n = std::strlen("ab"); return ++n; }
int main(int argc, char **argv) {
  long t = (long)time(nullptr);
  size_t k = strspn("aab", "a") + strcspn("aab", "b");
  void *h = dlopen("libm.so.6", RTLD_NOW);
  if (h) { void *s = dlsym(h, "main"); (void)s; dlclose(h); } else { const char *e = dlerror(); (void)e; }
  if (argc > 5) exit(3);
  return (t > 0 && k == 4 && counter() == 3) ? 0 : 1;
}
