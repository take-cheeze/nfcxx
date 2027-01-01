int counter;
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
