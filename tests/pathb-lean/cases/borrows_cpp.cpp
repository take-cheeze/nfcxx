// Returned references in C++, and the backward functions that give back through them.
struct P { int a; int b; };
int &second(P &p) { return p.b; }
void bump(int &r, int &s) { r += 1; s += 10; }
// Two returned references to one field: C++ allows it.
int then_source() { P p{1,2}; int &x = second(p); x = 4; return p.b + p.a; }
int loop(int n) { int a = 0, b = 100; for (int i = 0; i < n; i++) { int &r = (i % 2) ? a : b; r += i; } return a * 1000 + b; }
int &pick(bool c, int &x, int &y) { return c ? x : y; }
int loop_call(int n) { int a = 0, b = 100; for (int i = 0; i < n; i++) { int &r = pick(i % 2 != 0, a, b); r += i; } return a * 1000 + b; }
int shadow(int second) { P p{1,2}; int &r = ::second(p); r += second; return p.b; }
