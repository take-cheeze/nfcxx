// EXIT: 1
// DIAG: uninitialized: x
// A function declared [[noreturn]] whose body returns gets no noreturn summary: the path after its call is live, so the
// uninitialized read there is reported.
[[noreturn]] void liar(int) { }
int g(int k) {
  int x;
  if (k) x = 1; else liar(k);
  return x;
}
