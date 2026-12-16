// A getter with a not-found path (`return nullptr`) is summarized by its alias: a null pointer points into nothing. A
// function that returns only a string literal keeps its (external) result, which outlives its arguments.
// EXIT: 0
// DIAG: (call-effects "_Z5firstRK4Pairb" (returns (ptr (const int)) (from-arg 0 0 shared))
// ALL: 0
struct Pair { int a, b; };
const int *first(const Pair &p, bool want) {
  if (want) return &p.a;
  return nullptr;
}
const char *label(const Pair &) { return "pair"; }
const char *named() {
  Pair p{1, 2};
  return label(p);
}
int main() {
  Pair p{1, 2};
  return *first(p, true) == 1 && first(p, false) == nullptr && named()[0] == 'p' ? 0 : 1;
}
