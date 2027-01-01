int counter;
static void add_into(int &out, int &in) { out += in; }
int uninit(bool c) {
  int x;
  if (c) x = 1;
  return x;
}
int uninit_loop(int n) {
  int s = 0;
  for (int i = 0; i < n; ++i) {
    int t;
    if (i == 0) t = 1;
    s += t;
  }
  return s;
}
int twice_over(int a) {
  add_into(a, a);
  return a;
}
int through_pointer(int *p) { return *p; }
int global() { return counter; }
int element(int i) {
  int a[4] = {1, 2, 3, 4};
  return a[i];
}
double half(double x) { return x / 2; }
int caller(int *p) { return through_pointer(p); }
int chosen(bool c) {
  int x = 0, y = 0;
  int &r = c ? x : y;
  r = 1;
  return x;
}
