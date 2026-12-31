// EXIT: 1
// DIAG: uninitialized: i
// `a || get(v, i)` returning early leaves the paths where the call failed, and those where it did not run.
struct O { int cls; unsigned n; int e[4]; };
static bool get_index(double d, unsigned &out) {
  if (!(d >= 0) || d >= 4294967295.0) return false;
  out = (unsigned)d;
  return true;
}
static bool init_elem(O *o, double d, int v) {
  unsigned i;
  if (o->cls != 3 || get_index(d, i)) return false;
  o->e[0] = v + (int)i;
  return true;
}
int main() { O o = {3, 4, {0, 0, 0, 0}}; return init_elem(&o, 2.0, 7) ? 0 : 1; }
