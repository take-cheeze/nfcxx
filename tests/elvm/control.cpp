// EXPECT: 120
// OUT: fib 0 1 1 2 3 5 8 13 21 34
// OUT: classify neg zero small big big
// OUT: varargs 6 -5
// Recursion, switch with fallthrough, goto, function pointers, variadic functions, a VLA and bit-fields.
#include <cstdio>
#include <cstdarg>
static int fib(int n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }
static const char* classify(int v) {
  switch (v) {
  case 0: return "zero";
  case 1: case 2: case 3: return "small";
  default: if (v < 0) return "neg"; return "big";
  }
}
static long total(int n, ...) {
  va_list ap; va_start(ap, n);
  long s = 0;
  for (int i = 0; i < n; i++) s += va_arg(ap, int);
  va_end(ap);
  return s;
}
struct Flags { unsigned a : 3; int b : 5; unsigned c : 1; };
static int twice(int v) { return 2 * v; }
static int thrice(int v) { return 3 * v; }
int main() {
  printf("fib");
  for (int i = 0; i < 10; i++) printf(" %d", fib(i));
  printf("\nclassify");
  int vals[] = {-4, 0, 2, 9, 100};
  for (int v : vals) printf(" %s", classify(v));
  printf("\nvarargs %ld %ld\n", total(3, 1, 2, 3), total(2, -2, -3));
  int (*ops[2])(int) = {twice, thrice};
  int r = ops[0](ops[1](1));             // 6
  int n = r - 1, i = 0;
  int vla[n];
  again:
  vla[i] = i + 1;
  if (++i < n) goto again;
  int prod = 1;
  for (int j = 0; j < n; j++) prod *= vla[j];   // 120
  Flags f{};
  f.a = 7; f.b = -3; f.c = 1;
  f.a += 1;                                       // wraps to 0
  if (f.a != 0 || f.b != -3 || f.c != 1) return 1;
  return prod;
}
