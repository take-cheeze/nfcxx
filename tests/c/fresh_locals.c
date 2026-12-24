// EXPECT: 0
/* A local with no initializer starts anew each time its declaration is reached (NFCXX_IR_FRESH, be/nfcxx_ir.c ir_decl_fresh): the
   SSA conversion drops its old value there, and only there. */
static int get(int kind, double *out, int v) { if (kind == 1) { *out = v; return 1; } if (kind == 2) { *out = v * 0.5; return 1; } return 0; }

/* set on every path that reads it, in a loop with many rounds that do not */
static double sum(const int *op, int n) {
  double acc = 0; int i = 0;
  for (;;) {
    if (i == n) return acc;
    switch (op[i++]) {
    case 0: { double a; double b; if (get(1, &a, i) && get(2, &b, i)) acc += a + b; break; }
    case 1: { double a; int ok; if (i & 1) { a = 3; ok = 1; } else ok = 0; if (ok) acc += a; break; }
    case 2: { double a; double b; if ((i > 2 ? (a = i, 1) : 0) && (i > 3 ? (b = 1, 1) : 0)) acc -= a * b; break; }
    default: acc += 100;
    }
  }
}

/* declared outside of the loop: an earlier round's value is read */
static int outside(int n) { int last; int s = 0; for (int i = 0; i < n; i++) { if (i == 0) last = 7; s += last; last = i; } return s; }

/* a jump back to after the declaration keeps the value */
static int past(int n) {
  int rounds = 0;
  { int x; x = n; again: rounds++; x += 2; if (rounds < 4) goto again; return x; }
}

/* a jump into the block, past the declaration, from outside: the object is written after it */
static int into(int n) {
  int s = 0;
  while (n-- > 0) { switch (n & 1) { int t; case 0: t = n; s += t; break; case 1: t = 2 * n; s += t; } }
  return s;
}

/* its address is taken, and kept for the block only */
static int addressed(int n) { int s = 0; for (int i = 0; i < n; i++) { int v; int *p = &v; if (i & 1) *p = i; else v = 1; s += *p; } return s; }

/* two declarations of one name, and one after the other's use */
static int shadow(int n) { int s = 0; for (int i = 0; i < n; i++) { int x; x = i; { int x; x = 10; s += x; } s += x; } return s; }

struct P { int a, b; };
static int leaves(int n) { int s = 0; for (int i = 0; i < n; i++) { struct P p; p.a = i; if (i > 1) p.b = 2; else p.b = 0; s += p.a + p.b; } return s; }

int main(void) {
  static const int op[] = {0, 1, 2, 3, 2, 1, 0, 2, 1, 0};
  double want = (1 + .5) + 0 + (-0.0) + 100 - 5 + 0 + (7 + 3.5) - 8 + 3 + (10 + 5);
  if (sum(op, 10) != want) return 1;
  if (outside(4) != 7 + 0 + 1 + 2) return 2;
  if (past(1) != 9) return 3;
  if (into(4) != 6 + 2 + 2 + 0) return 4;
  if (addressed(4) != 1 + 1 + 1 + 3) return 5;
  if (shadow(3) != 30 + 3) return 6;
  if (leaves(4) != 6 + 4) return 7;
  return 0;
}
