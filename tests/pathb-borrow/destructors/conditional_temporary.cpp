// A temporary made on one branch of ?: is destroyed under EDG's flag test after the expression. The flag is 1 on just
// the paths that made it, so the destructor runs on a made object: accepted (mutations of it in run.sh are refused).
// EXIT: 0
// OUT: ok: local lifetime checks passed (supported subset only)
struct S {
  int v;
  S(int x) : v(x) {}
  ~S() { v = 0; }   // not empty: with exception tables an empty inline destructor is not called at all
};
int conditional(bool c) { return c ? S(1).v : 0; }
