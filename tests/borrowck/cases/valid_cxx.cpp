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
  return bad;
}
