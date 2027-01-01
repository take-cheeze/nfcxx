// Local arrays and array reference parameters, constant indexes and indexes checked when run.
int sum() {
  int a[4] = {1, 2, 3, 4};
  int s = 0;
  for (int i = 0; i < 4; ++i)
    s += a[i];
  return s;
}
void set(int (&a)[4], int x) { a[1] = x; }
int local(int k) {
  int a[4] = {1, 2, 3, 4};
  set(a, 7);
  a[k] += 10;
  int &r = a[k];
  r *= 2;
  return a[0] + a[1] * 10 + a[k] * 100;
}
// References to elements: two may be one, and an index may change after the reference is taken.
int two(int i, int j) { int a[4] = {1,2,3,4}; int &x = a[i]; int &y = a[j]; x = 10; y = 20; return x * 100 + a[i]; }
int after(int i, int j) { int a[4] = {1,2,3,4}; int &x = a[i]; a[j] = 50; return x; }
int moving(int i) { int a[4] = {1,2,3,4}; int &x = a[i]; i = i + 1; x += 100; return a[0] + a[i]; }
int looped() { int a[4] = {1,2,3,4}; for (int i = 0; i < 4; ++i) { int &r = a[i]; r *= r; } return a[0] + a[1] * 10 + a[2] * 100 + a[3] * 1000; }
// A reference to an element that is kept while its index changes would move with it: left out.
int carried() { int a[4] = {1,2,3,4}; int s = 0; int *p = &a[0]; for (int i = 0; i < 4; ++i) { int *q = &a[i]; s = s * 10 + *p; p = q; } return s; }
