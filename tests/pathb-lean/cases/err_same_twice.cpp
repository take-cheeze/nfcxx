// One variable passed twice by reference, and written: the checker rejects it.
static void add_into(int &out, int &in) { out += in; }
int twice_over(int a) {
  add_into(a, a);
  return a;
}
