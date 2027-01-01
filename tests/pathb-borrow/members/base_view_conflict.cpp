// A function that writes the base of its argument, and nothing else of it, has the summary (write (struct "P")), a write of the
// base (base_view_ok.cpp): a reference to a member of the base that is live across the call still conflicts with it.
// EXIT: 1
// DIAG: main: loan-conflict
// ALL: 1
struct P { int a; int b; };
struct Q : P {
  int y;
};
void set(P &p) { p.a += 7; }
int &pick(Q &q) { return q.b; }
void through(Q &q) { set(q); }
int main() {
  Q q;
  q.a = 1;
  q.b = 3;
  q.y = 2;
  int &r = pick(q);
  through(q);
  r += 1;
  return q.a + q.y;
}
