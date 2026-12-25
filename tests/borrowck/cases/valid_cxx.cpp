// Valid C++ that the checker once reported (docs/notes/pathb-borrowck.md, "Valid C++"): no function here is refused.
struct P { int x, y; };
static P mk(int n) { return P{n, 1}; }

// An array that a loop fills, and a variable set under the condition that guards its read.
static int filled(int n) { int a[3]; for (int i = 0; i < 3; i++) a[i] = i + n; return a[0] + a[2]; }
static int guarded(int n) { int x; bool ok = false; if (n > 0) { x = n; ok = true; } return ok ? x : 0; }

// Jumps past a declaration into its scope.
static int in_case(int n) {
  int s = 0;
  switch (n) {
    int x;
  case 0: x = 1; s += x; break;
  case 1: x = 2; s += x; break;
  default: x = 3; s += x;
  }
  return s;
}
static int in_goto(int n) { if (n) goto in; { int x; in: x = 5; n += x; } return n; }
static int back(int n) { again: int x = n; if (x < 3) { n++; goto again; } return x; }

// A temporary lives as long as the reference bound to it.
static int same(int n) { const int &i = n + 1; return i + n; }
static int conv(int n) { const double &d = n; const long &l = n; return (int)d + (int)l; }
static int member(int n) { const int &x = mk(n).x; return x; }
static int leave(int n) {
  int s = 0;
  for (int k = 0; k < 4; k++) {
    const int &i = n + k;
    if (i == 3) break;
    if (i == 1) continue;
    s += i;
  }
  return s;
}
static int rvalue(int n) { int &&r = n + 1; r++; return r; }

// The pointer that was thrown, not the exception object.
static const char *thrown() { try { throw "text"; } catch (const char *s) { return s; } }
static int caught(int n) { try { if (n) { P q{n, 2}; throw q; }; } catch (P &p) { return p.x + p.y; } return 0; }

// The unwind destroys the temporary that the exception object is made from, which the next round makes again.
struct T { int v; T(int n) : v(n) {} ~T() { v = 0; } };
static int again(int n) {
  int s = 0;
  for (int i = 0; i < 3; i++) {
    try { throw T(n).v; } catch (int e) { s += e; }
  }
  return s;
}

// A temporary bound to a reference member of an aggregate lives as long as the aggregate.
struct W { const int &r; int k; };
struct V { int z; W w; };
static int in_aggregate(int n) { W w{n + 1, 2}; V v{3, {n + 2, 4}}; return w.r + v.w.r; }

// GNU: a compound literal lives as long as its block, and a class value of a statement expression is copied out of it.
static int literal(int n) { int *p = (int[]){n, 2}; P *s = &(P){n, 4}; s->x++; const int *c = (int[]){n, n}; return p[0] + s->x + c[1] - n; }
static int statement(int n) { P p = ({ P q{n, 1}; q.x += 10; q; }); return p.x + p.y; }

// Which member of a union a callee set is not known.
struct U { union { int a[4]; char c; struct { int pad, b; } s; }; };
static U make_union(int n) { U u{}; u.s.b = n; return u; }
static int from_union(int n) { U u = make_union(n), v = u; return v.s.b; }

// A function that is not inlined.
__attribute__((noinline)) static int apart(int *p) { return *p; }

// A compound literal in each arm lives as long as the pointer, and so do the parts of a temporary that are constant.
static int literals(int n) {
  int s = 0;
  for (int i = 0; i < 2; i++) {
    int *p = n > 2 ? (int[]){n, 1} : (int[]){2, n};
    int *q = n > i ? (int[]){n, n} : (int[]){i, n};
    const P &r = P{n, 1};
    s += p[0] + p[1] + q[0] + r.y;
  }
  return s;
}

// A switch without a case, a debugger break (a call whose result nothing uses), and a function that only itself calls.
static int no_case(int n) {
  switch (n) {}
  if (n < 0) __asm__ volatile("int $3\n" : :);
  return n;
}
int digits(int n) { return n == 0 ? 0 : n % 10 + digits(n / 10); }

int main() {
  int bad = 0;
  bad += filled(1) != 4;
  bad += guarded(2) != 2 || guarded(0) != 0;
  bad += in_case(0) != 1 || in_case(1) != 2 || in_case(7) != 3;
  bad += in_goto(1) != 6 || in_goto(0) != 5;
  bad += back(0) != 3;
  bad += same(1) != 3 || conv(2) != 4 || member(6) != 6;
  bad += leave(0) != 2 || rvalue(1) != 3;
  bad += thrown()[0] != 't' || caught(3) != 5 || again(2) != 6;
  bad += in_aggregate(1) != 5 || literal(3) != 7 || statement(1) != 12 || from_union(9) != 9 || apart(&bad) != bad;
  bad += literals(1) != 10 || literals(3) != 16;
  bad += no_case(4) != 4;
  return bad;
}
