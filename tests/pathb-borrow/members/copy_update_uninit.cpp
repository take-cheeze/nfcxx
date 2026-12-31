// The same function is no init argument's: its caller must have set the member that it copies out.
// EXIT: 1
// DIAG: uninitialized
// ALL: 1
struct P { long a, b; };
struct Acc { P sum; int n; };
void twice(P *r, const P *x) { r->a = x->a * 2; r->b = x->b * 2; }
void dbl(Acc &a) { P t = a.sum; P u; twice(&u, &t); a.sum = u; }
int main() {
  Acc a;
  a.n = 0;
  dbl(a);
  return (int)(a.sum.a + a.sum.b);
}
