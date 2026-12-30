// EXIT: 0
// DIAG: ok: local lifetime checks passed
// `a || b || !get(v, i)` returning early: the || register is set to the negated result in an arm, and where it is zero
// the call succeeded (nfcast::js::aot_init_elem).
struct O { int cls; unsigned n; int e[4]; };
static bool get_index(double d, unsigned &out) {
  if (!(d >= 0) || d >= 4294967295.0) return false;
  out = (unsigned)d;
  return true;
}
static bool init_elem(O *o, int t, double d, int v) {
  unsigned i;
  if (o->cls != 3 || t != 1 || !get_index(d, i)) return false;
  if (i >= o->n) return false;
  o->e[0] = v + (int)i;
  return true;
}
int main() { O o = {3, 4, {0, 0, 0, 0}}; return init_elem(&o, 1, 2.0, 7) ? 0 : 1; }
