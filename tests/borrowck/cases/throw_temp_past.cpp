// The unwind destroys the temporary that the exception object is made from: a pointer kept to it dangles in the handler.
struct S { int v; S(int n) : v(n) {} ~S() { v = 0; } };
static int f(int n) {
  const S *p = nullptr;
  for (int i = 0; i < 2; i++) {
    try { throw (p = &static_cast<const S &>(S(n)))->v; } catch (int) { n += p->v; }
  }
  return n;
}
int main() { return f(1); }
