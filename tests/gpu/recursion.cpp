// Recursive device functions (PTX .func with a call cycle): a kernel fills out[i] for i < n with a function that calls
// itself twice (with a local array that must survive the calls), a mutually recursive pair, and a recursion that
// returns a struct. tests/gpu/run_recursion.sh runs the PTX in the CPU interpreter and checks the values.
extern "C" unsigned __nfcxx_tid_x(void);

extern "C" int fib(int x) {
  if (x < 2) return x;
  int keep[2];
  // (indexed by a value, so the array stays in the frame: each call has its own)
  int at = x & 1;
  keep[at] = fib(x - 1);
  keep[1 - at] = fib(x - 2);
  return keep[0] + keep[1];
}

extern "C" int odd(int x);
extern "C" int even(int x) { return x == 0 ? 1 : odd(x - 1); }
extern "C" int odd(int x) { return x == 0 ? 0 : even(x - 1); }

struct Sum {
  int count, total;
};

extern "C" Sum sum_to(int x) {
  if (x <= 0) return Sum{0, 0};
  Sum s = sum_to(x - 1);
  s.count += 1;
  s.total += x;
  return s;
}

// a helper that writes through a struct's address: inlined, the struct is registers; not inlined, it is memory
struct Pair {
  int a, b;
};
extern "C" inline __attribute__((always_inline)) int twice(int x) { return 2 * x; }
extern "C" void bump(Pair *p) {
  p->a += 1;
  p->b += twice(p->a);
}

extern "C" void k(int *out, int n) {
  int i = (int)__nfcxx_tid_x();
  if (i >= n) return;
  int x = i & 15;
  Sum s = sum_to(x);
  // a choice between comparisons: the front end gives it an int and sets bools into it
  int less = (x & 1) ? (unsigned)(x - 4) < 5u : x - 4 < 5;
  Pair p{x, 0};
  bump(&p);
  out[i] = p.b * 0 + (p.b - 2 * x - 2) + less * 100000000 + fib(x) * 100000 + even(x) * 10000 + s.count * 100 + s.total;
}
