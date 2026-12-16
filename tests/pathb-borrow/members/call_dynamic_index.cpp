// A call whose write argument is an element of a local array at a dynamic index (a ranged view; here the move
// assignment of a struct with a std::vector member) has no constant offset to range-check. The checker used to crash
// (NoMethodError on a nil offset) in the call effects; it now refuses the function.
// EXIT: 3
// DIAG: refused: memory call arguments at a dynamic index are not supported
// ALL: 3
#include <vector>
struct C {
  int kind;
  int id;
};
struct Src {
  std::vector<C> v;
  bool neg = false;
};
bool pick(int i, Src a) {
  Src x[3];
  x[i] = static_cast<Src &&>(a);
  return x[0].neg;
}
