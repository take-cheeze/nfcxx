// The deque case of the same getter: a code generator's `inst()` returns `in.insts[i]` through a reference member whose
// object holds a std::deque. A method that calls it gets the member's access as its own (held 0 0 write).
// EXIT: 0
// DIAG: (owned 0 exclusive) (held 0 0 write)
// ALL: 3
#include <deque>
struct Inst { int a; };
struct Infer {
  int pad = 0;
  std::deque<Inst> insts;
};
struct Gen {
  Infer &in;
  int idx;
  Gen(Infer &i, int k) : in(i), idx(k) {}
  Inst &inst() { return in.insts[static_cast<unsigned long>(idx)]; }
  int a() { return inst().a; }
};
int main() {
  Infer inf;
  inf.insts.push_back(Inst{4});
  Gen g(inf, 0);
  return g.a() == 4 ? 0 : 1;
}
