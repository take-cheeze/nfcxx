// EXIT: 1
// DIAG: main: use-after-scope: k
// The destructor calls that __cxa_vec_dtor makes are checked with the destructor's own summary: ~W writes through the pointer each
// element holds, and the one that points to a local whose scope ended is reported at the array's end.
struct W {
  int *p;
  W() : p(0) {}
  ~W() { *p = 0; }
};
int main() {
  int j = 6;
  W a[2];
  a[0].p = &j;
  {
    int k = 5;
    a[1].p = &k;
  }
  return 0;
}
