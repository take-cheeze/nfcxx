// A member that the body copies out, changes and copies back (`P t = a.sum; ...; a.sum = t;`, and `a.off += v` of an __int128
// member, which the IR does that way): the argument is a write argument. The search tried it as init, where the copy takes unset
// bytes without a diagnostic and the use of the copy names the local, which blamed no argument: the function had no summary
// (`uninitialized: t`). "Sixteen-byte scalar members" in docs/notes/pathb-borrowck.md.
// EXIT: 0
// ALL: 0
struct P { long a, b; };
struct Acc { P sum; int n; };
void twice(P *r, const P *x) { r->a = x->a * 2; r->b = x->b * 2; }
void dbl(Acc &a) { P t = a.sum; P u; twice(&u, &t); a.sum = u; }
int main() {
  Acc a;
  a.sum.a = 1;
  a.sum.b = 2;
  a.n = 0;
  dbl(a);
  return (int)(a.sum.a + a.sum.b) - 6;
}
