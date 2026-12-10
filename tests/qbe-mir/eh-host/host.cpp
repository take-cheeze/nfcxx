// The native side of tests/qbe-mir/eh-host.sh: a g++-built program that runs jit.cpp's IL through qbemir and catches
// the exceptions it throws, through the MIR frames (qbemir's unwind tables) and the JIT code's destructors.
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

#include "qbemir.h"

int main(int argc, char **argv) {
  if (argc != 2)
    return 2;
  FILE *f = fopen(argv[1], "rb");
  if (!f)
    return 2;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  rewind(f);
  char *t = (char *)malloc(n);
  if (fread(t, 1, n, f) != (size_t)n)
    return 2;
  fclose(f);
  QbeMir *q = qbemir_new(2);
  if (qbemir_add_il(q, argv[1], t, n) || qbemir_link(q, 1)) {
    fprintf(stderr, "eh-host: %s\n", qbemir_error(q));
    return 2;
  }
  qbemir_init(q);
  long (*e)(int, int *) = (long (*)(int, int *))qbemir_sym(q, "jit_entry");
  volatile long k1 = 11, k2 = 22, k3 = 33;
  int g = 0, bad = 0;
  for (int i = 0; i < 5; i++) {
    try {
      e(4 + i, &g);
      bad |= 1;
    } catch (const std::out_of_range &x) {
      if (std::string(x.what()) != "deep")
        bad |= 2;
    }
    if (k1 + k2 + k3 != 66 + 3 * i)
      bad |= 4;
    k1 = k1 + 1;
    k2 = k2 + 1;
    k3 = k3 + 1;
  }
  if (g != 50)   // jit_entry's guard ran on each unwind
    bad |= 8;
  return bad;
}
