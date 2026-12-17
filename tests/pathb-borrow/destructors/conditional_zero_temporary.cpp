// A temporary made on one branch of ?: whose initializer is all zero (`V{}`): EDG zero-fills it before the expression and
// calls no constructor, and destroys it under the guard flag only if the arm made it. It is registered where the arm
// uses it, not at the zero-fill, so the path through the other arm has no object to drop (this was a missing-drop).
// EXIT: 0
// OUT: ok: local lifetime checks passed (supported subset only)
struct V {
  long *b = nullptr, *e = nullptr, *c = nullptr;
  V() = default;
  V(const V &o) : b(o.b), e(o.e), c(o.c) {}
  ~V() { b = nullptr; }   // not empty: with exception tables an empty inline destructor is not called at all
};
long pick(const V *a) { V r = a ? *a : V{}; return r.b == nullptr; }
