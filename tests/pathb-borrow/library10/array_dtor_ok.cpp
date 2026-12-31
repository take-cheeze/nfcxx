// EXIT: 0
// A local array of a class with a destructor. The front end calls __cxa_vec_ctor(array, N, size, ctor, dtor) where the array is
// declared, __cxa_vec_dtor(array, N, size, dtor) at its end, and __cxa_vec_cleanup on the unwinding path. With N and the size
// constant, and a constructor and a destructor that have summaries and do not throw, each is N calls of the function, checked as
// calls the program wrote: ~W writes through the pointer each element holds, which is live here.
static int live;
struct S {
  int v;
  int *p;
  S() : v(1), p(0) { live++; }
  ~S() { live--; }
};
struct W {
  int *p;
  W() : p(0) {}
  ~W() { *p = 0; }
};
int sum(int n) {
  S a[3];
  return a[0].v + a[2].v + n + live;
}
int zero() {
  int k = 5;
  int j = 6;
  {
    W a[2];
    a[0].p = &k;
    a[1].p = &j;
  }
  return k + j;
}
int main() { return sum(0) + zero() - 5; }
